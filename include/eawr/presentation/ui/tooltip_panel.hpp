#pragma once

#include "eawr/data/ui/command_bar.hpp"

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
    // The text sits inside the edge: the padding is measured from the edge's inner side.
    style.padding_pixels = pixels(tooltip_padding_reference_pixels) + style.edge_pixels;
    return style;
}

} // namespace eawr::presentation::ui
