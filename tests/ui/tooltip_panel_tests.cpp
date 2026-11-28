// GC #8601: the shared hover-label panel (GHUD-S72, CARD-19). The synthetic components are invented here; the
// colours are the retail atlas pixels measured in the step-1 report (back 0,0,0 alpha 230; first frame 103,163,255
// alpha 130).

#include "eawr/data/ui/command_bar.hpp"
#include "eawr/presentation/ui/tooltip_panel.hpp"

#include "ui_test_support.hpp"

#include <cstddef>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {
using namespace eawr;
namespace ui = presentation::ui;
using data::ui::Rgba8;

void expect(const bool condition, const char* message) { test::ui::expect(condition, message); }

data::ui::CommandBarCatalog catalog_from(const std::string& xml) {
    data::ui::CommandBarCatalog catalog;
    std::vector<core::Diagnostic> diagnostics;
    vfs::AssetRecord record;
    record.canonical_path = "data/xml/commandbarcomponents.xml";
    expect(data::ui::parse_command_bar_components(std::as_bytes(std::span(xml.data(), xml.size())), record, catalog,
        diagnostics).has_value(), "#8601: synthetic components load");
    return catalog;
}

void art_comes_from_the_authored_component() {
    const auto catalog = catalog_from(R"(<CommandBarComponents>
<CommandBarComponent Name="tooltip_back"><Type>TextButton</Type>
<Blank_Texture_Name>i_tooltip_back.tga</Blank_Texture_Name>
<Icon_Alternate_Texture_Name>i_tooltip_rebel_frame.tga i_tooltip_empire_frame.tga</Icon_Alternate_Texture_Name>
</CommandBarComponent></CommandBarComponents>)");
    const auto art = ui::tooltip_panel_art(catalog);
    expect(art.back == "i_tooltip_back.tga", "#8601: the fill is the component's first Blank_Texture_Name");
    expect(art.frame == "i_tooltip_rebel_frame.tga",
        "#8601: the edge is the first alternate (the small label), never the second (the large cards' glow)");
    // No faction input exists: the same catalogue gives the same art for any player.
    expect(ui::tooltip_panel_art(catalog) == art, "#8601: the label art does not depend on a faction");

    const auto bare = catalog_from(R"(<CommandBarComponents>
<CommandBarComponent Name="tooltip_back"><Type>TextButton</Type></CommandBarComponent></CommandBarComponents>)");
    expect(ui::tooltip_panel_art(bare) == ui::TooltipPanelArt{}, "#8601: a component without art names none");
    expect(ui::tooltip_panel_art({}) == ui::TooltipPanelArt{}, "#8601: no component names none");
}

void style_takes_colours_from_data_and_pads() {
    const Rgba8 fill{0, 0, 0, 230};
    const Rgba8 edge{103, 163, 255, 130};
    const auto style = ui::tooltip_panel_style(fill, edge, 768);
    expect(style.fill && *style.fill == fill, "#8601: the fill colour is the authored back pixel");
    const Rgba8 flat{53, 83, 130, 255};
    expect(style.edge && *style.edge == flat,
        "#8601: the edge is the authored frame pixel flattened onto the fill (103,163,255 at alpha 130 on black = 53,83,130) and opaque");
    expect(ui::flatten_edge(edge, fill) == flat, "#8601: flatten_edge gives the same colour");
    expect(ui::flatten_edge({10, 20, 30, 255}, fill) == Rgba8{10, 20, 30, 255}, "#8601: an opaque edge is unchanged");
    expect(ui::flatten_edge({255, 255, 255, 0}, Rgba8{40, 50, 60, 255}) == Rgba8{40, 50, 60, 255},
        "#8601: a fully transparent edge shows the fill (the Remake mod's transparent frame art)");
    expect(style.edge_pixels == 1, "#8601: retail's edge is 1 reference pixel");
    expect(style.padding_pixels == 5, "#8601: retail's 4 px of padding sit inside the 1 px edge");

    const Rgba8 recoloured{200, 30, 30, 255};
    const auto modded = ui::tooltip_panel_style(fill, recoloured, 768);
    expect(modded.edge && *modded.edge == recoloured && modded.edge->a == 255,
        "#8601: a mod that recolours the frame texture recolours the edge");

    // Retail measures at the native size, one solid pixel and no inner gap: 1280x720 (c06 pathfinder-slot still) and
    // 1920x1080 (2026-11-27 rig capture of the credit-reserve hover). Both heights round to the same single pixel.
    expect(ui::tooltip_panel_style(fill, edge, 720).edge_pixels == 1, "#8601: retail's edge is 1 px at 1280x720");
    expect(ui::tooltip_panel_style(fill, edge, 1080).edge_pixels == 1, "#8601: retail's edge is still 1 px at 1920x1080");

    const auto tall = ui::tooltip_panel_style(fill, edge, 1536);
    expect(tall.edge_pixels == 2 && tall.padding_pixels == 10, "#8601: edge and padding scale with the screen height");
    const auto tiny = ui::tooltip_panel_style(fill, edge, 100);
    expect(tiny.edge_pixels == 1 && tiny.padding_pixels >= 2, "#8601: the edge never vanishes on a small screen");

    const auto no_edge = ui::tooltip_panel_style(fill, std::nullopt, 768);
    expect(!no_edge.edge && no_edge.edge_pixels == 0 && no_edge.padding_pixels == 4,
        "#8601: unreadable edge art draws no edge and invents no colour");
    const auto nothing = ui::tooltip_panel_style(std::nullopt, std::nullopt, 768);
    expect(!nothing.fill && !nothing.edge, "#8601: unreadable art invents no fill either");
}
} // namespace

int main() {
    art_comes_from_the_authored_component();
    style_takes_colours_from_data_and_pads();
    if (test::ui::failures()) return 1;
    std::cout << "tooltip panel contracts passed\n";
    return 0;
}
