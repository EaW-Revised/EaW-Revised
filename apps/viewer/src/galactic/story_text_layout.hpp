#pragma once

#include "story_text_state.hpp"

#include "eawr/core/text.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {

// WGP-208: a screen text line's colour, as 8-bit red, green and blue. A line names one of the game constants' text colours
// by its style word (none: the speech colour); an authored colour replaces the red, green and blue of that.
struct StoryTextColours final {
    using Rgb = std::array<std::uint8_t, 3>;
    std::optional<Rgb> speech, hint, system, task; // absent when the game constants do not author it

    [[nodiscard]] static StoryTextColours load(const data::XmlNode& constants) {
        StoryTextColours out;
        const auto read = [&](std::string_view tag) -> std::optional<Rgb> {
            const data::XmlNode* found{};
            for (const auto& child : constants.children)
                if (core::iequals(child.name, tag)) found = &child;
            if (!found) return std::nullopt;
            const auto channels = StoryTextState::colour(core::trim_view(found->raw_text, core::xml_whitespace));
            if (!channels) return std::nullopt;
            data::tag_trace::used(found);
            return channel_bytes(*channels);
        };
        out.speech = read("Speech_Text_Color");
        out.hint = read("Hint_Text_Color");
        out.system = read("System_Text_Color");
        out.task = read("Task_Text_Color");
        return out;
    }

    // The line's colour, or nothing when neither the line nor the constants give one (the caller draws its default).
    [[nodiscard]] std::optional<Rgb> of(const StoryTextState::Line& line) const {
        std::optional<Rgb> base = speech;
        switch (line.style) {
        case StoryTextState::Style::hint: base = hint; break;
        case StoryTextState::Style::system: base = system; break;
        case StoryTextState::Style::task: base = task; break;
        case StoryTextState::Style::plain: break;
        }
        if (line.colour) return channel_bytes(*line.colour);
        return base;
    }

private:
    // Each channel is taken as a whole number and kept to its low eight bits, as a byte cast keeps them.
    [[nodiscard]] static Rgb channel_bytes(const std::array<float, 3>& channels) {
        Rgb out{};
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i] = static_cast<std::uint8_t>(static_cast<std::int64_t>(channels[i]) & 0xff);
        return out;
    }
};

// WGP-207: where a story's screen text lines sit, the same on the galaxy map and in a battle. The lines run down from the
// screen's top-left corner, one row per wrapped line, over one dark backing panel that is as high as the rows. Sizes are in
// the reference units of UI-L1 (`scale` screen pixels each); the line height and the panel width come from the command
// bar's tutorial text components (their authored sizes), so a mod that changes them moves the text the same way.
struct StoryTextMetrics final {
    double line_height{}; // the tutorial text component's height: the distance between two rows
    double back_width{};  // the tutorial text backing component's width
    // The tutorial text component's Text_Offset, y up: it moves every row's text from its place, not the panel.
    double text_offset_x{}, text_offset_y{};
};

struct StoryTextPlacement final {
    double left{};         // screen pixels from the left edge to each row's text
    double first_centre{}; // screen pixels from the top edge to the first row's vertical centre
    double step{};         // screen pixels from one row's centre to the next
    double wrap{};         // screen pixels: the widest a row may be before the text wraps to the next one
    double back_left{}, back_top{}, back_width{}, back_height{}; // the backing panel; no height without rows
};

// `cinematic`: while a cinematic holds the screen the rows and the panel span the whole screen width instead of the panel's
// authored width. `screen_width` is in screen pixels.
[[nodiscard]] inline StoryTextPlacement story_text_placement(const StoryTextMetrics& metrics, double scale, double screen_width,
                                                             bool cinematic, std::size_t rows) noexcept {
    StoryTextPlacement out;
    if (!(scale > 0.0)) return out;
    constexpr double inset = 5.0, drop = 10.0;           // reference units from the corner to the first row
    constexpr double wrap_margin = 9.0, back_extra = 5.0; // reference units
    constexpr double back_shift = 3.0, back_pad = 4.0;    // screen pixels
    const double width_units = cinematic ? screen_width / scale : metrics.back_width;
    out.left = std::round((inset + metrics.text_offset_x) * scale);
    out.first_centre = std::floor(drop * scale) + 0.5 - metrics.text_offset_y * scale;
    out.step = metrics.line_height * scale;
    out.wrap = std::max(0.0, (width_units - wrap_margin) * scale);
    if (rows == 0) return out;
    out.back_left = back_shift;
    out.back_width = (cinematic ? width_units : metrics.back_width + back_extra) * scale;
    out.back_height = static_cast<double>(rows) * out.step + back_pad;
    out.back_top = (drop - metrics.line_height / 2.0) * scale - back_pad / 2.0;
    return out;
}

// WGP-210: an objective's text broken into rows of fewer than `wrap` UTF-16 units. A row ends at the last space before the
// limit (the space is dropped); a row with no space ends at the limit. On a screen exactly 800 pixels wide the limit is 95%
// of `wrap`. Text shorter than the limit is one row; text longer than 1024 units gives none.
[[nodiscard]] inline std::vector<std::u16string> wrap_objective_text(std::u16string_view text, std::size_t wrap, double screen_width) {
    auto limit = static_cast<std::int64_t>(wrap);
    if (screen_width == 800.0) limit = static_cast<std::int64_t>(static_cast<float>(limit) * 0.95F);
    std::vector<std::u16string> rows;
    if (text.empty()) return rows;
    if (static_cast<std::int64_t>(text.size()) < limit) { rows.emplace_back(text); return rows; }
    if (text.size() > 1024U) return rows;
    const auto length = static_cast<std::int64_t>(text.size());
    std::int64_t position = 0;
    while (position < length) {
        std::u16string row;
        std::int64_t space = -1, space_position = -1;
        while (true) {
            row.push_back(text[static_cast<std::size_t>(position)]);
            if (static_cast<std::int64_t>(row.size()) >= limit) {
                if (space > -1) { row.resize(static_cast<std::size_t>(space)); position = space_position + 1; }
                else row.pop_back();
                rows.push_back(std::move(row));
                break;
            }
            if (row.back() == u' ') { space = static_cast<std::int64_t>(row.size()) - 1; space_position = position; }
            if (++position == length) { rows.push_back(std::move(row)); return rows; }
        }
    }
    return rows;
}

// WGP-209..212: the story's objective list as the command bar draws it. Sizes come from the command bar's objective
// components; distances are reference units (UI-L1) from the screen's centre, y up.
struct ObjectivePanelMetrics final {
    double anchor_x{}, anchor_y{}; // objective_back's default offset (the widescreen one at aspect 1.75 or more): the bottom centre
    double width{};                // objective_back's width
    double pad_x{}, pad_y{};       // objective_back's offset
    double header_row{};           // objective_header_text's height: a header's row
    double header_gap{};           // objective_header_text's width: the room the divider under a header takes
    double row{};                  // objective_text's height: one text row
    std::size_t wrap{};            // objective_text's width: the row limit in characters (WGP-210)
    double icon{};                 // objective_icon's width
};

struct ObjectivePanelRow final {
    std::int64_t number{};
    sim::galactic::story::ObjectiveStatus status{sim::galactic::story::ObjectiveStatus::incomplete};
    bool suggestion{};
    std::u16string text; // the localized text
};

struct ObjectivePanelItem final {
    enum class Kind { header, divider, text, complete_icon, failed_icon };
    enum class Tone { normal, complete, failed }; // a text row's colour: the text's, its second, the header's second
    Kind kind{Kind::text};
    Tone tone{Tone::normal};
    double x{}, y{}; // screen pixels: a header or text row's left edge and centre line; a divider or icon's centre
    std::u16string text;
};

struct ObjectivePanelPlacement final {
    double back_left{}, back_top{}, back_width{}, back_height{}; // screen pixels; no panel without objectives
    std::vector<ObjectivePanelItem> items; // in drawing order
};

// WGP-209: suggestion objectives ("battle info") come first under their own header, numbered by their place in the list
// and with no status shown; the rest follow under the objectives header, numbered by their objective number, a complete one
// with the check box in the text's second colour, a failed one with the failed box in the header's second colour. Each
// header has a divider under it. The panel grows upwards from its anchor; it is as high as the headers, their dividers and
// the text rows, plus the back's offset above and below.
[[nodiscard]] inline ObjectivePanelPlacement objective_panel_placement(const ObjectivePanelMetrics& metrics,
    const std::vector<ObjectivePanelRow>& objectives, std::u16string_view battle_header, std::u16string_view objectives_header,
    double scale, double screen_width, double screen_height) {
    using Status = sim::galactic::story::ObjectiveStatus;
    using Kind = ObjectivePanelItem::Kind;
    using Tone = ObjectivePanelItem::Tone;
    ObjectivePanelPlacement out;
    if (objectives.empty() || !(scale > 0.0)) return out;
    const auto numbered = [](std::int64_t number, std::u16string_view text) {
        std::u16string line;
        for (const char c : std::to_string(number) + ". ") line.push_back(static_cast<char16_t>(c));
        line += text;
        return line;
    };
    struct Unit final { Kind kind; Tone tone; std::u16string text; };
    std::vector<Unit> battle, listed;
    bool battle_info = false;
    std::size_t rows = 0;
    for (std::size_t index = 0; index < objectives.size(); ++index) {
        const auto& objective = objectives[index];
        if (!objective.suggestion) continue;
        battle_info = true;
        for (auto& part : wrap_objective_text(numbered(static_cast<std::int64_t>(index) + 1, objective.text), metrics.wrap, screen_width)) {
            if (part.empty()) continue;
            battle.push_back({Kind::text, Tone::normal, std::move(part)});
            ++rows;
        }
    }
    for (const auto& objective : objectives) {
        if (objective.suggestion) continue;
        Tone tone = Tone::normal;
        if (objective.status == Status::complete) { listed.push_back({Kind::complete_icon, Tone::complete, {}}); tone = Tone::complete; }
        if (objective.status == Status::failed) { listed.push_back({Kind::failed_icon, Tone::failed, {}}); tone = Tone::failed; }
        for (auto& part : wrap_objective_text(numbered(objective.number, objective.text), metrics.wrap, screen_width)) {
            if (part.empty()) continue;
            listed.push_back({Kind::text, tone, std::move(part)});
            ++rows;
        }
    }
    const double headers = battle_info ? 2.0 : 1.0;
    const double height = headers * (metrics.header_row + metrics.header_gap) + static_cast<double>(rows) * metrics.row + 2.0 * metrics.pad_y;
    const auto screen = [&](double x, double y) { return std::pair{screen_width / 2.0 + x * scale, screen_height / 2.0 - y * scale}; };
    const auto corner = screen(metrics.anchor_x - metrics.width / 2.0, metrics.anchor_y + height);
    out.back_left = corner.first; out.back_top = corner.second;
    out.back_width = metrics.width * scale; out.back_height = height * scale;
    const double icon_x = metrics.anchor_x - metrics.width / 2.0 + metrics.pad_x + metrics.icon / 2.0;
    const double text_x = icon_x + metrics.icon / 2.0;
    double y = height + metrics.anchor_y - metrics.pad_y - metrics.header_row / 2.0;
    const auto place = [&](Kind kind, Tone tone, double x, std::u16string text) {
        const auto at = screen(x, y);
        out.items.push_back({kind, tone, at.first, at.second, std::move(text)});
    };
    // Each section runs down from its header; the next header takes the row after the last text row.
    const auto section = [&](std::u16string_view header, const std::vector<Unit>& units) {
        place(Kind::header, Tone::normal, icon_x, std::u16string(header));
        y -= (metrics.header_row + metrics.header_gap) / 2.0;
        place(Kind::divider, Tone::normal, metrics.anchor_x, {});
        y -= (metrics.header_gap + metrics.row) / 2.0;
        for (const auto& unit : units) {
            place(unit.kind, unit.tone, unit.kind == Kind::text ? text_x : icon_x, unit.text);
            if (unit.kind == Kind::text) y -= metrics.row; // a status icon shares its text's row
        }
    };
    if (battle_info) section(battle_header, battle);
    section(objectives_header, listed);
    return out;
}

} // namespace eawr::viewer::galactic
