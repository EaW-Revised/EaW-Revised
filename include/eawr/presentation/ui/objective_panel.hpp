#pragma once

#include "eawr/data/ui/command_bar.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/presentation/ui/layout.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace eawr::presentation::ui {

// #9404 (debug build: the story mode sets the sandbox objectives and picks the primary one; the command bar
// rebuilds and renders them): a campaign tactical battle (the story mode's sandbox plot: GC space and land,
// not a skirmish) shows the Mission Objectives panel. The panel is drawn from three authored no-shell components:
//   objective_back          the backdrop (Blank_Texture_Name, tinted by Color), its first Icon_Alternate_Texture_Name
//                           frame, Size (width, ...), Offset (the inner margin) and the Default_Offset(_Widescreen) of
//                           its bottom edge: the panel is centred on x = Default_Offset.x and its bottom edge is at
//                           y = Default_Offset.y, both from the screen centre in 768-high reference units, y up;
//   objective_header_text   the header (font, colour), whose Size is (gap after the divider, line height);
//   objective_text          the numbered lines (font, colour), whose Size is (unused here, line height).
// The header is the master text TEXT_TEST_OBJECTIVE_HEADER, followed by the border art i_encyclopedia_border.tga as a
// divider, then "<n>. <text>" per objective.
inline constexpr std::string_view objective_back_component = "objective_back";
inline constexpr std::string_view objective_header_component = "objective_header_text";
inline constexpr std::string_view objective_text_component = "objective_text";
inline constexpr std::string_view objective_header_key = "TEXT_TEST_OBJECTIVE_HEADER";
inline constexpr std::string_view objective_divider_texture = "i_encyclopedia_border.tga";

struct ObjectiveStyle final {
    std::string back_texture;  // first Blank_Texture_Name
    std::string frame_texture; // first Icon_Alternate_Texture_Name
    data::ui::Rgba8 back_colour{255, 255, 255, 80};
    data::ui::Vec2 size{266.0F, 14.0F};
    data::ui::Vec2 offset{5.0F, 2.0F};
    data::ui::Vec2 default_offset{};
    data::ui::Vec2 default_offset_widescreen{};
    HudShellText header;
    data::ui::Vec2 header_size{5.0F, 18.0F}; // x: the gap after the divider; y: the header's line height
    HudShellText line;
    data::ui::Vec2 line_size{40.0F, 16.0F};  // y: one text line's height
};

// Empty when the catalogue lacks one of the three components (the panel is then not drawn).
[[nodiscard]] inline std::optional<ObjectiveStyle> objective_style(const data::ui::CommandBarCatalog& catalog) {
    const auto* back = catalog.find(objective_back_component);
    const auto* header = catalog.find(objective_header_component);
    const auto* line = catalog.find(objective_text_component);
    if (back == nullptr || header == nullptr || line == nullptr) return std::nullopt;
    ObjectiveStyle style;
    if (const auto blanks = back->list(data::ui::Field::blank_texture_name); !blanks.empty()) style.back_texture = blanks.front();
    if (const auto frames = back->list(data::ui::Field::icon_alternate_texture_name); !frames.empty())
        style.frame_texture = frames.front();
    if (const auto colour = back->color(data::ui::Field::color)) style.back_colour = *colour;
    if (const auto size = back->vec2(data::ui::Field::size)) style.size = *size;
    if (const auto offset = back->vec2(data::ui::Field::offset)) style.offset = *offset;
    if (const auto at = back->vec2(data::ui::Field::default_offset)) style.default_offset = *at;
    style.default_offset_widescreen = back->vec2(data::ui::Field::default_offset_widescreen).value_or(style.default_offset);
    const auto text = [](const data::ui::CommandBarComponent& component, HudShellText& out) {
        out.name = std::string(component.name);
        out.face = std::string(component.text(data::ui::Field::font_name));
        out.point_size = component.integer(data::ui::Field::font_point_size).value_or(8);
        if (const auto colour = component.color(data::ui::Field::text_color)) out.colour = *colour;
        out.outline = component.flag(data::ui::Field::text_outline);
        out.emboss = component.flag(data::ui::Field::text_emboss);
    };
    text(*header, style.header);
    text(*line, style.line);
    if (const auto size = header->vec2(data::ui::Field::size)) style.header_size = *size;
    if (const auto size = line->vec2(data::ui::Field::size)) style.line_size = *size;
    return style;
}

// Primary objective (debug build): "TEXT_TACTICAL_PRIMARY_" + (SPACE in a space battle, else LAND) +
// (_DEFEND when the local player is the sandbox's defender, else _ATTACK). #9404 (the debug build) compares the
// player identities; #9475 extends this to the defending battle team for Revised co-op. No faction is composed into the key.
// Seam: a hero-leader battle replaces the line with PROTECT/KILL_<side>_LEADER, and weather, planet-bonus and spawn
// objectives add numbered lines (Set_Sandbox_Objectives); none of those is built yet.
[[nodiscard]] inline std::string objective_primary_key(const bool space, const bool defender) {
    return std::string("TEXT_TACTICAL_PRIMARY_") + (space ? "SPACE" : "LAND") + (defender ? "_DEFEND" : "_ATTACK");
}

// The panel's height in reference units for `lines` wrapped text lines: the header line, the divider gap, the text
// lines and twice the inner margin (Rebuild_Objectives).
[[nodiscard]] inline float objective_panel_height(const ObjectiveStyle& style, const int lines) noexcept {
    return style.header_size.y + style.header_size.x + style.line_size.y * static_cast<float>(lines < 0 ? 0 : lines)
        + style.offset.y * 2.0F;
}

// The panel's screen rect (left, top, width, height in pixels) for a panel of `height` reference units. The bottom edge
// and the centre come from Default_Offset (Default_Offset_Widescreen from an aspect of 1.75), from the screen's centre;
// units are 768ths of the screen height.
struct ObjectiveRect final {
    double x{}, y{}, width{}, height{};
};
[[nodiscard]] inline ObjectiveRect objective_panel_rect(const ObjectiveStyle& style, const float height,
                                                        const ReferenceSpace& space) noexcept {
    const double screen_width = static_cast<double>(space.viewport.width);
    const double screen_height = static_cast<double>(space.viewport.height);
    const double unit = screen_height / 768.0;
    const bool wide = screen_height > 0.0 && screen_width / screen_height >= 1.75;
    const auto& at = wide ? style.default_offset_widescreen : style.default_offset;
    ObjectiveRect rect;
    rect.width = static_cast<double>(style.size.x) * unit;
    rect.height = static_cast<double>(height) * unit;
    rect.x = screen_width / 2.0 + static_cast<double>(at.x) * unit - rect.width / 2.0;
    rect.y = screen_height / 2.0 - static_cast<double>(at.y) * unit - rect.height;
    return rect;
}

} // namespace eawr::presentation::ui
