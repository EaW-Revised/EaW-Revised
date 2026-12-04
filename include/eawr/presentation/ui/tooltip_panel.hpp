#pragma once

#include "eawr/data/ui/command_bar.hpp"
#include "eawr/presentation/ui/layout.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eawr::presentation::ui {

// GC #8601 (GHUD-S72, CARD-19): retail draws every pointer hover label as ONE shared panel, whichever faction is
// playing: the `tooltip_back` component's backdrop (near-black) and, around it, a thin edge in the colour of the
// component's first `Icon_Alternate_Texture_Name` (`i_tooltip_rebel_frame`, blue); the second alternate is the glow of
// the large cards and is not part of the small label. The native hover label of the command bar (income readouts,
// button and icon hovers) takes its fill and edge colour from that authored art, so a mod that recolours the textures
// recolours the label. The text is retail's dialog tooltip text (`gui_dialog_tooltip`: Arial Bold 9, white).
inline constexpr std::string_view tooltip_back_component = "tooltip_back";
inline constexpr std::string_view tooltip_text_component = "gui_dialog_tooltip";

// Retail measures (c06 pathfinder-slot still, 1296 x 759): a 1 px edge and about 4 px between the edge and the text.
// Both are reference pixels of a 768 px high screen and scale with the screen height like the HUD's fonts.
inline constexpr float tooltip_reference_height = 768.0F;
inline constexpr float tooltip_edge_reference_pixels = 1.0F;
inline constexpr float tooltip_padding_reference_pixels = 4.0F;

// Hover text size (owner presentation choice, 2026-12-02, K1202: "the font size should be reduced by quite a bit, 20-30%";
// 0.75 is the middle of that range). NOT a retail value and not a player option. Every hover tooltip takes its text size
// through the helpers below, so the factor is applied in this one place, and only to a natural size: the font face and
// point size still come from the mod data, and the helpers read points (never a pixel size an earlier call already
// shrank), so a tooltip nested in another one cannot be shrunk twice.
inline constexpr double tooltip_text_factor = 0.75;

// A natural pixel length (a font height, a line gap or a margin) scaled by the factor, rounded, never below 1 for a
// positive input. Call it on a natural length only, never on a result of these helpers.
[[nodiscard]] inline std::int32_t tooltip_scaled_pixels(const std::int32_t natural) noexcept {
    if (natural <= 0) return natural;
    return std::max<std::int32_t>(1, static_cast<std::int32_t>(std::lround(static_cast<double>(natural) * tooltip_text_factor)));
}

// The same for a fractional length (viewer-drawn padding).
[[nodiscard]] inline float tooltip_scaled_length(const float natural) noexcept {
    return natural * static_cast<float>(tooltip_text_factor);
}

// UI-F1 for a hover tooltip: the authored point size at this screen height, then the factor.
[[nodiscard]] inline std::int32_t tooltip_font_pixel_height(const std::int32_t point_size, const std::uint32_t screen_height,
    const bool static_size = false) noexcept {
    return tooltip_scaled_pixels(font_pixel_height(point_size, screen_height, static_size));
}

// UI-F1/UI-F2 for a hover tooltip: the em height, the glyph height and the kept glyph width all follow the factor, so the
// Stretch_Factor ratio of the face is unchanged.
[[nodiscard]] inline FontPixels tooltip_font_pixels(const FontSpec& font, const std::uint32_t screen_height) noexcept {
    FontPixels result = font_pixels(font, screen_height);
    result.em_height = tooltip_scaled_pixels(result.em_height);
    result.glyph_height = tooltip_scaled_pixels(result.glyph_height);
    result.width_em = tooltip_scaled_pixels(result.width_em);
    return result;
}

// The texture names the panel is cut from; either is empty when the component does not name one.
struct TooltipPanelArt final {
    std::string back;  // first Blank_Texture_Name
    std::string frame; // first Icon_Alternate_Texture_Name
    [[nodiscard]] friend bool operator==(const TooltipPanelArt&, const TooltipPanelArt&) noexcept = default;
};

[[nodiscard]] inline TooltipPanelArt tooltip_panel_art(const data::ui::CommandBarCatalog& catalog) {
    TooltipPanelArt art;
    const auto* component = catalog.find(tooltip_back_component);
    if (component == nullptr) return art;
    if (const auto backs = component->list(data::ui::Field::blank_texture_name); !backs.empty()) art.back = backs.front();
    if (const auto frames = component->list(data::ui::Field::icon_alternate_texture_name); !frames.empty()) {
        art.frame = frames.front();
    }
    return art;
}

// The panel in screen pixels. A missing colour means the art was not readable: the viewer then draws no fill (or no
// edge) rather than invent one. Content margins keep the text off the edge.
struct TooltipPanelStyle final {
    std::optional<data::ui::Rgba8> fill;
    std::optional<data::ui::Rgba8> edge;
    std::int32_t edge_pixels{};
    std::int32_t padding_pixels{};
    [[nodiscard]] friend bool operator==(const TooltipPanelStyle&, const TooltipPanelStyle&) noexcept = default;
};

// The engine draws a native tooltip in a transparent popup window and blits that window over the scene, so a coloured
// semi-transparent panel colour is weighted by its alpha twice: the retail edge (alpha 130 of 255) read about 0.2
// instead of 0.5 on the rig (edge (28,48,90) on a (2,11,48) scene where retail shows (56,87,139)). A black fill is
// unaffected. The edge is therefore flattened onto the fill colour (what retail's edge sits against) and drawn opaque:
// out = edge * alpha + fill * (1 - alpha), alpha 255.
[[nodiscard]] inline data::ui::Rgba8 flatten_edge(const data::ui::Rgba8& edge,
    const std::optional<data::ui::Rgba8>& fill) noexcept {
    const float alpha = static_cast<float>(edge.a) / 255.0F;
    const auto mix = [alpha](const std::uint8_t over, const std::uint8_t under) {
        return static_cast<std::uint8_t>(std::lround(static_cast<float>(over) * alpha + static_cast<float>(under) * (1.0F - alpha)));
    };
    const data::ui::Rgba8 base = fill.value_or(data::ui::Rgba8{0, 0, 0, 255});
    return {mix(edge.r, base.r), mix(edge.g, base.g), mix(edge.b, base.b), 255};
}

[[nodiscard]] inline TooltipPanelStyle tooltip_panel_style(const std::optional<data::ui::Rgba8>& fill,
    const std::optional<data::ui::Rgba8>& edge, const std::uint32_t screen_height) noexcept {
    const float scale = static_cast<float>(screen_height) / tooltip_reference_height;
    const auto pixels = [scale](const float reference) {
        return std::max<std::int32_t>(1, static_cast<std::int32_t>(std::lround(reference * scale)));
    };
    TooltipPanelStyle style;
    style.fill = fill;
    style.edge = edge ? std::optional<data::ui::Rgba8>(flatten_edge(*edge, fill)) : std::nullopt;
    style.edge_pixels = edge ? pixels(tooltip_edge_reference_pixels) : 0;
    // The text sits inside the edge: the padding is measured from the edge's inner side. Retail's 4 px sit around retail's
    // text size; the panel shrinks with the text, so the padding takes the same factor (the 1 px edge stays one pixel).
    style.padding_pixels = pixels(tooltip_scaled_length(tooltip_padding_reference_pixels)) + style.edge_pixels;
    return style;
}

} // namespace eawr::presentation::ui
