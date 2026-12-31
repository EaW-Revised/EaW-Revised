// P2-20a (#83): the tactical HUD shell model. Synthetic shells pin which meshes
// and parts are drawn and where they land at 1280x720 and 1920x1080 under both
// rule sets; with EAWR_EAW_GAME_ROOT set, the FoC shell and Coruscant's planet
// name are read from the game.

#include "eawr/data/ui/text_database.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/presentation/ui/battle_messages.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/presentation/ui/ability_buttons.hpp"
#include "eawr/presentation/ui/hud_flytext.hpp"
#include "eawr/presentation/ui/objective_panel.hpp"
#include "eawr/presentation/ui/unit_cards.hpp"
#include "eawr/presentation/ui/world_encyclopedia.hpp"
#include "eawr/presentation/ui/minimap.hpp"
#include "eawr/presentation/ui/movie_letterbox.hpp"
#include "eawr/presentation/ui/screen_fade.hpp"
#include "eawr/presentation/ui/retreat_button.hpp"
#include "ui_test_support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace eawr;
namespace ui = presentation::ui;
using test::ui::expect;

bool near(const double a, const double b, const double tolerance = 1e-3) { return std::abs(a - b) <= tolerance; }

data::ui::ShellAnchor anchor(std::string name, const data::ui::ReferenceRect rect, std::string shader = "alDefault.fx",
                             std::string texture = {}, const bool visible = false, const float z = 0) {
    data::ui::ShellAnchor out;
    out.alt = data::ui::split_alt(name);
    out.name = std::move(name);
    out.rect = rect;
    out.z_min = out.z_max = z;
    out.visible = visible;
    out.shader = std::move(shader);
    out.base_texture = texture;
    const auto corner = [&](const float x, const float y, const float u, const float v) {
        return data::ui::ShellVertex{{x, y, z}, {u, v}};
    };
    out.triangles.push_back({{corner(rect.x, rect.y, 0, 1), corner(rect.right(), rect.y, 1, 1),
                              corner(rect.right(), rect.top(), 1, 0)}, texture});
    out.triangles.push_back({{corner(rect.x, rect.y, 0, 1), corner(rect.right(), rect.top(), 1, 0),
                              corner(rect.x, rect.top(), 0, 0)}, texture});
    return out;
}

// The FoC tactical shell's parts that P2-20a reads (section 1.3), plus a card
// slot and a faceplate for each faction.
data::ui::ShellAnchors synthetic_shell() {
    data::ui::ShellAnchors shell;
    shell.set_model_path("data/art/models/i_tactical_controls.alo");
    auto card = anchor("s_select_00", {355, 68, 50, 50}, "alDefault.fx", {}, false, 4);
    card.origin = assets::Vec2f{380, 93};
    shell.add(std::move(card));
    auto health = anchor("s_health_00", {355, 62, 50, 6}, "alDefault.fx", {}, false, 5);
    health.origin = assets::Vec2f{380, 65};
    shell.add(std::move(health));
    shell.add(anchor("s_shield_00", {355, 56, 50, 6}, "alDefault.fx", {}, false, 5));
    shell.add(anchor("special_border_00", {353, 4, 54, 119}, "alDefault.fx", {}, false, 2));
    shell.add(anchor("radar", {14.5F, 10.5F, 175, 175}, "MeshAdditive.fx", "i_scan_lines.tga", false, 0));
    auto option = anchor("b_option_t", {205, 7, 24, 24});
    option.origin = assets::Vec2f{217, 19};
    shell.add(std::move(option));
    shell.add(anchor("b_droid_help_tactical", {-2.6F, 243.5F, 52.8F, 68.3F}));
    shell.add(anchor("b_story_arc_t", {36, 243, 24, 24}));
    shell.add(anchor("b_play_pause_t", {2, 206.5F, 34, 35}));
    auto fast = anchor("b_fast_forward_t", {36.5F, 206.5F, 23, 35});
    fast.origin = assets::Vec2f{48, 224};
    shell.add(std::move(fast));
    shell.add(anchor("Text_Planet_tactical", {84.1643F, 228.005F, 189.671F, 21.9909F}));
    shell.add(anchor("Rebel_Faceplate_ALT1", {-1, -1, 1078, 284}, "MeshAlpha.fx", "face_rebel.tga", true, -1));
    shell.add(anchor("b_Help_Droid_Rebel_ALT1", {-12, 252, 92, 67}, "MeshAlpha.fx", "face_rebel.tga", true, -1.25F));
    shell.add(anchor("Empire_Faceplate_ALT0", {-1, -1, 1078, 284}, "MeshAlpha.fx", "face_empire.tga", true, -1));
    shell.add(anchor("Underworld_Faceplate_ALT2", {-1, -8, 1078, 291}, "MeshAlpha.fx", "face_under.tga", true, -1));
    shell.add(anchor("Hidden_Art", {0, 0, 10, 10}, "MeshAlpha.fx", "hidden.tga", false, 0));
    // #530: the build queue's ten slots, the credits text and the reinforcements button.
    for (int index = 0; index < 10; ++index) {
        auto slot = anchor("tqueue0" + std::to_string(index), {300.0F + 40.0F * static_cast<float>(index), 130, 36, 36});
        slot.z_min = slot.z_max = 4;
        shell.add(std::move(slot));
    }
    shell.add(anchor("Text_Credits_tactical", {190, 228, 90, 20}));
    shell.add(anchor("Text_Planetary_Pop", {130, 228, 40, 20}));
    shell.add(anchor("b_reinforcement", {240, 125, 30, 30}));
    shell.add(anchor("b_special_weapon", {210, 125, 30, 30}));
    shell.add(anchor("b_retreat", {200, 160, 36, 36}));
    auto tech = anchor("Text_Tactical_Tech", {64, 214, 50, 12});
    tech.origin = assets::Vec2f{64, 220};
    shell.add(std::move(tech));
    std::size_t order = 0;
    for (const auto name : ui::tactical_order_buttons) {
        shell.add(anchor(std::string(name), {260.0F + 30.0F * static_cast<float>(order++), 205, 24, 24}));
    }
    return shell;
}

data::ui::CommandBarCatalog synthetic_catalog() {
    std::string xml = R"(<CommandBarComponents>
<CommandBarComponent Name="i_main_commandbar"><Type>Shell</Type><Model_Name>i_galactic_controls.alo</Model_Name>
  <Mega_Texture_Name>MT_CommandBar</Mega_Texture_Name></CommandBarComponent>
<CommandBarComponent Name="i_main_skirmish"><Type>Shell</Type><Model_Name>i_tactical_controls.alo</Model_Name></CommandBarComponent>
<CommandBarComponent Name="radar"><Type>Button</Type><Size>171 175</Size></CommandBarComponent>
<CommandBarComponent Name="generic_flytext"><Type>TextButton</Type><No_Shell>True</No_Shell>
  <Font_Name>Custom-Flytext</Font_Name><Font_Point_Size>11</Font_Point_Size><Text_Color>20 40 60 80</Text_Color>
  <Text_Emboss>True</Text_Emboss><Text_Outline>True</Text_Outline><Text_Offset>3 -5</Text_Offset>
  <Left_Justified>True</Left_Justified></CommandBarComponent>
<CommandBarComponent Name="b_special_weapon"><Type>Button</Type><Blank_Texture_Name>back.tga</Blank_Texture_Name>
  <Icon_Alternate_Texture_Name>ion.tga hyper.tga plasma.tga</Icon_Alternate_Texture_Name>
  <Build_Texture_Name>dial.tga</Build_Texture_Name></CommandBarComponent>
<CommandBarComponent Name="b_retreat"><Type>Button</Type><Blank_Texture_Name>retreat-back.tga</Blank_Texture_Name>
  <Icon_Alternate_Texture_Name>retreat-a.tga retreat-b.tga</Icon_Alternate_Texture_Name>
  <Selected_Texture_Name>retreat-over.tga</Selected_Texture_Name><Disabled_Texture_Name>retreat-off.tga</Disabled_Texture_Name>
  <Build_Texture_Name>retreat-dial.tga</Build_Texture_Name><Click_Shift>True</Click_Shift></CommandBarComponent>
<CommandBarComponent Name="s_select_00"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name>
  <Font_Point_Size>6</Font_Point_Size><Text_Outline>True</Text_Outline><Text_Offset2>0 -16</Text_Offset2></CommandBarComponent>
<CommandBarComponent Name="s_health_00"><Type>Bar</Type><Bar_Texture_Name>back.tga back.tga back.tga</Bar_Texture_Name>
  <Bar_Overlay_Name>h0.tga h1.tga h2.tga</Bar_Overlay_Name><Max_Bar_Level>2</Max_Bar_Level><Smooth_Bar>True</Smooth_Bar>
  <Offset>1 -2</Offset></CommandBarComponent>
<CommandBarComponent Name="s_shield_00"><Type>Bar</Type><Bar_Overlay_Name>s.tga s.tga s.tga</Bar_Overlay_Name>
  <Max_Bar_Level>2</Max_Bar_Level></CommandBarComponent>
<CommandBarComponent Name="special_border_00"><Type>TextButton</Type>
  <Icon_Alternate_Texture_Name>full.tga left.tga centre.tga right.tga</Icon_Alternate_Texture_Name></CommandBarComponent>
<CommandBarComponent Name="b_option_t"><Type>TextButton</Type>
  <Icon_Texture_Name>i_button_command_bar_options.tga</Icon_Texture_Name>
  <Mouse_Over_Texture_Name>i_button_command_bar_options_over.tga</Mouse_Over_Texture_Name>
  <Selected_Texture_Name>i_button_command_bar_options_press.tga</Selected_Texture_Name>
  <Disabled_Texture_Name>i_button_command_bar_options_disabled.tga</Disabled_Texture_Name>
  <Tooltip_Text>TEXT_BUTTON_MAIN_MENU</Tooltip_Text></CommandBarComponent>
<CommandBarComponent Name="b_droid_help_tactical"><Type>Button</Type>
  <Blank_Texture_Name>i_button_command_bar_help_disabled.tga</Blank_Texture_Name>
  <Icon_Texture_Name>i_button_command_bar_help.tga</Icon_Texture_Name></CommandBarComponent>
<CommandBarComponent Name="b_story_arc_t"><Type>Button</Type>
  <Icon_Texture_Name>i_button_command_bar_holocron.tga</Icon_Texture_Name></CommandBarComponent>
<CommandBarComponent Name="b_play_pause_t"><Type>Button</Type>
  <Icon_Texture_Name>i_button_command_bar_play.tga</Icon_Texture_Name><Scale>1.0</Scale></CommandBarComponent>
<CommandBarComponent Name="b_fast_forward_t"><Type>Button</Type>
  <Icon_Texture_Name>i_button_command_bar_ff.tga</Icon_Texture_Name><Scale>0.5</Scale></CommandBarComponent>
<CommandBarComponent Name="Text_Planet_tactical"><Type>TextButton</Type><Font_Name>EmpireAtWar-Bold</Font_Name>
  <Font_Point_Size>10</Font_Point_Size><Text_Outline>True</Text_Outline><Text_Color>255 212 33 255</Text_Color>
  <Max_Text_Width>110</Max_Text_Width></CommandBarComponent>
<CommandBarComponent Name="tqueue00"><Type>TextButton</Type><Build_Texture_Name>i_button_build.tga</Build_Texture_Name>
  <Font_Name>EmpireAtWar-Medium</Font_Name><Font_Point_Size>6</Font_Point_Size><Text_Offset>-3 -20</Text_Offset>
  <Text_Color>192 192 255 180</Text_Color><Text_Outline>True</Text_Outline></CommandBarComponent>
<CommandBarComponent Name="tqueue01"><Type>Button</Type></CommandBarComponent>
<CommandBarComponent Name="tqueue02"><Type>Button</Type></CommandBarComponent>
<CommandBarComponent Name="tqueue03"><Type>Button</Type></CommandBarComponent>
<CommandBarComponent Name="tqueue04"><Type>Button</Type></CommandBarComponent>
<CommandBarComponent Name="tqueue05"><Type>Button</Type></CommandBarComponent>
<CommandBarComponent Name="tqueue06"><Type>Button</Type></CommandBarComponent>
<CommandBarComponent Name="tqueue07"><Type>Button</Type></CommandBarComponent>
<CommandBarComponent Name="tqueue08"><Type>Button</Type></CommandBarComponent>
<CommandBarComponent Name="tqueue09"><Type>Button</Type></CommandBarComponent>
<CommandBarComponent Name="Text_Credits_tactical"><Type>TextButton</Type><Icon_Texture_Name>i_icon_money_big.tga</Icon_Texture_Name>
  <Font_Point_Size>7</Font_Point_Size><Text_Color>255 212 33 255</Text_Color><Right_Justified>True</Right_Justified>
  <Blink_Duration>0.5</Blink_Duration><Blink_Rate>0.25</Blink_Rate></CommandBarComponent>
<CommandBarComponent Name="Text_Planetary_Pop"><Type>TextButton</Type><Icon_Texture_Name>population.tga</Icon_Texture_Name>
  <Font_Name>Arial Bold</Font_Name><Font_Point_Size>6</Font_Point_Size><Text_Color>255 212 33 255</Text_Color>
  <Right_Justified>True</Right_Justified><Text_Offset>-10 0</Text_Offset></CommandBarComponent>
<CommandBarComponent Name="b_reinforcement"><Type>Button</Type>
  <Icon_Alternate_Texture_Name>i_button_skirmish_reinforcements.tga i_button_skirmish_reinforcements.tga special.tga</Icon_Alternate_Texture_Name>
  <Blank_Texture_Name>pad.tga</Blank_Texture_Name><Flash_Texture_Name>flash.tga</Flash_Texture_Name>
  <Click_Shift>Yes</Click_Shift><Selected_Alpha>Yes</Selected_Alpha></CommandBarComponent>
<CommandBarComponent Name="Text_Tactical_Tech"><Type>TextButton</Type>
  <Font_Name>Arial Bold</Font_Name><Font_Point_Size>8</Font_Point_Size><Text_Color>255 212 33 255</Text_Color>
  <Left_Justified>True</Left_Justified><Text_Offset>3 -2</Text_Offset></CommandBarComponent>
<CommandBarComponent Name="reinforcement_counter"><Type>TextButton</Type>
  <No_Shell>True</No_Shell><Icon_Texture_Name>reinforce.tga</Icon_Texture_Name>
  <Blank_Texture_Name>dark.tga</Blank_Texture_Name><Build_Texture_Name>timer.tga</Build_Texture_Name>
  <Scale>0.6</Scale><Color>10 20 30 40</Color><Blink_Duration>10</Blink_Duration>
  <Blink_Rate>0.2</Blink_Rate><Blink_Fade>True</Blink_Fade></CommandBarComponent>
<CommandBarComponent Name="garrison_respawn_counter"><Type>TextButton</Type>
  <No_Shell>True</No_Shell><Icon_Texture_Name>garrison.tga</Icon_Texture_Name>
  <Build_Texture_Name>garrison-dial.tga</Build_Texture_Name><Scale>0.9</Scale></CommandBarComponent>
</CommandBarComponents>)";
    for (const auto name : ui::tactical_order_buttons) {
        const std::string component = std::string(name);
        xml.insert(xml.rfind("</CommandBarComponents>"),
            "<CommandBarComponent Name=\"" + component + "\"><Type>Button</Type>"
            "<Icon_Texture_Name>" + component + ".tga</Icon_Texture_Name>"
            "<Mouse_Over_Texture_Name>over.tga</Mouse_Over_Texture_Name>"
            "<Selected_Texture_Name>selected.tga</Selected_Texture_Name>"
            "<Blank_Texture_Name>blank.tga</Blank_Texture_Name>"
            "<Click_Shift>Yes</Click_Shift><Selected_Alpha>Yes</Selected_Alpha></CommandBarComponent>");
    }
    data::ui::CommandBarCatalog catalog;
    std::vector<core::Diagnostic> diagnostics;
    vfs::AssetRecord record;
    record.canonical_path = "data/xml/commandbarcomponents.xml";
    const auto parsed =
        data::ui::parse_command_bar_components(std::as_bytes(std::span(xml.data(), xml.size())), record, catalog, diagnostics);
    expect(parsed.has_value() && diagnostics.empty(), "synthetic command bar parses cleanly");
    return catalog;
}

// #9404: the Mission Objectives panel reads its look and place from the three authored components, and a campaign
// battle's primary line is composed from the layer and the local side (debug build).
void objective_panel_model() {
    const std::string xml = R"(<CommandBarComponents>
<CommandBarComponent Name="objective_back"><Type>TextButton</Type><Blank_Texture_Name>i_tooltip_back.tga</Blank_Texture_Name>
  <Icon_Alternate_Texture_Name>i_tooltip_rebel_frame.tga i_tooltip_empire_frame.tga</Icon_Alternate_Texture_Name>
  <Color>255 255 255 80</Color><Size>266 14</Size><Default_Offset>383 -180</Default_Offset>
  <Default_Offset_Widescreen>530 -350</Default_Offset_Widescreen><Offset>5 2</Offset></CommandBarComponent>
<CommandBarComponent Name="objective_header_text"><Type>TextButton</Type><Font_Name>EmpireAtWar-Medium</Font_Name>
  <Font_Point_Size>8</Font_Point_Size><Text_Color>255 255 255 255</Text_Color><Left_Justified>True</Left_Justified>
  <Size>5 18</Size><Text_Outline>True</Text_Outline></CommandBarComponent>
<CommandBarComponent Name="objective_text"><Type>TextButton</Type><Font_Name>Arial</Font_Name>
  <Font_Point_Size>7</Font_Point_Size><Text_Color>255 255 255 255</Text_Color><Left_Justified>True</Left_Justified>
  <Size>40 16</Size><Text_Outline>True</Text_Outline></CommandBarComponent></CommandBarComponents>)";
    data::ui::CommandBarCatalog catalog;
    std::vector<core::Diagnostic> diagnostics;
    vfs::AssetRecord record;
    record.canonical_path = "data/xml/commandbarcomponents.xml";
    const auto parsed =
        data::ui::parse_command_bar_components(std::as_bytes(std::span(xml.data(), xml.size())), record, catalog, diagnostics);
    expect(parsed.has_value(), "#9404: the objective components parse");
    const auto style = ui::objective_style(catalog);
    expect(style && style->back_texture == "i_tooltip_back.tga" && style->frame_texture == "i_tooltip_rebel_frame.tga"
            && style->back_colour == (data::ui::Rgba8{255, 255, 255, 80}) && near(style->size.x, 266.0) && near(style->offset.y, 2.0)
            && style->header.face == "EmpireAtWar-Medium" && style->header.point_size == 8 && style->line.face == "Arial"
            && near(style->header_size.y, 18.0) && near(style->line_size.y, 16.0),
        "#9404: the panel takes its art, tint, size, margin and both fonts from the data");
    expect(!ui::objective_style(data::ui::CommandBarCatalog{}), "#9404: a catalogue without the components draws no panel");
    expect(ui::objective_primary_key(true, true) == "TEXT_TACTICAL_PRIMARY_SPACE_DEFEND"
            && ui::objective_primary_key(true, false) == "TEXT_TACTICAL_PRIMARY_SPACE_ATTACK"
            && ui::objective_primary_key(false, true) == "TEXT_TACTICAL_PRIMARY_LAND_DEFEND"
            && ui::objective_primary_key(false, false) == "TEXT_TACTICAL_PRIMARY_LAND_ATTACK",
        "#9404: the primary line key follows the layer and whether the local player defends");
    // Height: header 18 + gap 5 + 16 per row + 2 x 2 margin; the placement hugs the right edge at the authored bottom.
    expect(near(ui::objective_panel_height(*style, 3), 18 + 5 + 48 + 4), "#9404: the panel height follows the wrapped rows");
    ui::ReferenceSpace space;
    space.viewport = {1280, 720};
    const auto narrow = ui::objective_panel_rect(*style, 75.0F, space);
    ui::ReferenceSpace wide_space;
    wide_space.viewport = {1920, 1080};
    const auto wide = ui::objective_panel_rect(*style, 75.0F, wide_space);
    // 4:3 offsets from an aspect below 1.75 are not used at 16:9: Default_Offset_Widescreen (530, -350) applies.
    expect(near(wide.x + wide.width, 1920.0 / 2.0 + 530.0 * 1080.0 / 768.0 + 266.0 * 1080.0 / 768.0 / 2.0)
            && near(wide.y + wide.height, 1080.0 / 2.0 + 350.0 * 1080.0 / 768.0)
            && near(wide.width, 266.0 * 1080.0 / 768.0) && near(narrow.width, 266.0 * 720.0 / 768.0),
        "#9404: the panel sits at the authored widescreen offset, scaled by the screen height");
}

// HCB-47: the Death Star switch keeps its authored slot, art, animation rate and three tooltip keys; its countdown
// readout carries the component's font, offset and dial art and is placed by the shell's bone of its name.
void deathstar_switch() {
    data::ui::ShellAnchors shell;
    shell.add(anchor("radar", {14.5F, 10.5F, 175, 175}, "MeshAdditive.fx", "i_scan_lines.tga", false, 0));
    shell.add(anchor("deathstar_switch", {350.04F, 20, 49.92F, 30}));
    const std::string xml = R"(<CommandBarComponents>
<CommandBarComponent Name="deathstar_switch"><Type>TextButton</Type>
  <Icon_Texture_Name>ds_05.tga</Icon_Texture_Name>
  <Icon_Alternate_Texture_Name>ds_00.tga ds_01.tga ds_02.tga ds_03.tga ds_04.tga</Icon_Alternate_Texture_Name>
  <Mouse_Over_Texture_Name>ds_over.tga</Mouse_Over_Texture_Name>
  <Tooltip_Text>TOO_FAR READY FIRED</Tooltip_Text><Can_Animate>True</Can_Animate><Anim_FPS>5</Anim_FPS><Loop_Anim>False</Loop_Anim>
</CommandBarComponent>
<CommandBarComponent Name="DS_Countdown_Timer"><Type>TextButton</Type><Icon_Texture_Name>ds_countdown.tga</Icon_Texture_Name>
  <Font_Name>EmpireAtWar-light</Font_Name><Font_Point_Size>9</Font_Point_Size><Text_Offset>-46 0</Text_Offset>
  <Text_Outline>True</Text_Outline><Left_Justified>True</Left_Justified><Text_Color>255 255 255 212</Text_Color>
</CommandBarComponent></CommandBarComponents>)";
    data::ui::CommandBarCatalog catalog;
    std::vector<core::Diagnostic> diagnostics;
    vfs::AssetRecord record;
    record.canonical_path = "data/xml/commandbarcomponents.xml";
    const auto parsed =
        data::ui::parse_command_bar_components(std::as_bytes(std::span(xml.data(), xml.size())), record, catalog, diagnostics);
    expect(parsed.has_value(), "HCB-47: the switch components parse");
    const auto built = ui::hud_shell(shell, catalog, ui::HudFaction::empire);
    const auto& look = built.deathstar_switch;
    expect(look && near(look->button.rect.x, 350.04) && near(look->button.rect.width, 49.92) && look->button.normal == "ds_05.tga"
            && look->button.mouse_over == "ds_over.tga" && look->button.alternates.size() == 5
            && look->button.alternates.front() == "ds_00.tga" && look->button.alternates.back() == "ds_04.tga"
            && look->anim_fps == 5.0F,
        "HCB-47: the switch keeps its shell slot, base icon, five alternates, mouse-over art and animation rate");
    expect(built.deathstar_tooltips == std::vector<std::string>({"TOO_FAR", "READY", "FIRED"}),
        "HCB-47: the three tooltip keys keep their data order");
    const auto& readout = built.deathstar_countdown;
    expect(readout && readout->icon == "ds_countdown.tga" && readout->text.face == "EmpireAtWar-light" && readout->text.point_size == 9
            && readout->text.outline && readout->left_justified && near(readout->text_offset.x, -46.0),
        "HCB-47: the readout carries the component's dial art, font, outline and text offset");
    expect(readout && !built.deathstar_countdown_anchored,
        "HCB-47: a shell without the countdown bone leaves the readout's placement to the caller");
    // The shell's bone of the component's name (no mesh) places the readout, matched without regard to case.
    data::ui::ShellAnchors bone_shell = shell;
    bone_shell.add_bone({"ds_countdown_timer", {255.5F, 41.0F}});
    const auto placed = ui::hud_shell(bone_shell, catalog, ui::HudFaction::empire).deathstar_countdown;
    expect(placed && ui::hud_shell(bone_shell, catalog, ui::HudFaction::empire).deathstar_countdown_anchored
            && near(placed->origin.x, 255.5) && near(placed->origin.y, 41.0) && near(placed->text_offset.x, -46.0)
            && near(placed->text_offset.y, 0.0) && near(placed->icon_offset.x, 0.0) && near(placed->icon_offset.y, 0.0),
        "HCB-47: the readout's origin is the shell bone, the text offset and the icon offset keep the component's values");
    data::ui::ShellAnchors without;
    without.add(anchor("radar", {14.5F, 10.5F, 175, 175}, "MeshAdditive.fx", "i_scan_lines.tga", false, 0));
    expect(!ui::hud_shell(without, catalog, ui::HudFaction::empire).deathstar_switch,
        "HCB-47: a shell without the deathstar_switch anchor draws no switch");
}

// HCB-15 (#3078): b_retreat keeps its authored slot and art; its state follows the published view.
void retreat_button() {
    const auto retreat = ui::hud_shell(synthetic_shell(), synthetic_catalog(), ui::HudFaction::underworld).retreat;
    expect(retreat && retreat->button.rect.x == 200 && retreat->button.rect.y == 160 && retreat->button.rect.width == 36
        && retreat->button.normal == "retreat-a.tga" && retreat->blank == "retreat-back.tga"
        && retreat->button.pressed == "retreat-over.tga" && retreat->button.disabled == "retreat-off.tga"
        && retreat->build == "retreat-dial.tga" && retreat->button.click_shift,
        "HCB-15: b_retreat keeps its shell slot, first alternate icon, state art and dial");
    data::ui::ShellAnchors without;
    without.add(anchor("radar", {14.5F, 10.5F, 175, 175}, "MeshAdditive.fx", "i_scan_lines.tga", false, 0));
    expect(!ui::hud_shell(without, synthetic_catalog(), ui::HudFaction::rebel).retreat,
        "HCB-15: a shell without the b_retreat anchor draws no retreat control");

    using sim::tactical::RetreatPhase;
    using sim::tactical::RetreatRefusal;
    expect(ui::retreat_button_view(std::nullopt, 100, false) == ui::RetreatButtonView{},
        "HCB-15a: no published view keeps the skirmish glyph disabled, without a dial");
    sim::tactical::RetreatView view;
    view.player = 1; view.lockout_frames = 300; view.refusal = RetreatRefusal::lockout;
    const auto locked = ui::retreat_button_view(view, 75, false);
    expect(!locked.enabled && !locked.flashing && std::abs(locked.dial - 0.25) < 1e-9,
        "HCB-15b: the opening lockout disables the button and fills the dial with the elapsed share");
    view.refusal = RetreatRefusal::none;
    expect(ui::retreat_button_view(view, 400, false) == ui::RetreatButtonView{true, false, 1.0},
        "HCB-15b: an eligible player gets an enabled button without a dial");
    {
        // #8823 (owner rule 1): a joiner barred from the side's retreat gets a disabled, non-flashing button with the reason flag.
        const auto barred = ui::retreat_button_view(view, 400, false, false);
        expect(!barred.enabled && !barred.flashing && barred.joiner_barred
            && ui::retreat_button_view(view, 400, false, true) == ui::retreat_button_view(view, 400, false),
            "#8823: a barred joiner's retreat button is disabled with the reason; an allowed seat is unchanged");
    }
    expect(ui::retreat_button_view(view, 400, true) == ui::RetreatButtonView{},
        "HCB-15b: a decided battle disables the button");
    for (const auto refusal : {RetreatRefusal::prevention, RetreatRefusal::superweapon, RetreatRefusal::other_player}) {
        view.refusal = refusal;
        expect(ui::retreat_button_view(view, 400, false).enabled,
            "HCB-15b: prevention, superweapon and another player's retreat refuse the press, not the button");
    }
    for (const auto refusal : {RetreatRefusal::tutorial, RetreatRefusal::faction, RetreatRefusal::invalid_player,
        RetreatRefusal::wrong_mode, RetreatRefusal::battle_decided}) {
        view.refusal = refusal;
        expect(!ui::retreat_button_view(view, 400, false).enabled, "HCB-15b: gated retreat disables the button");
    }
    view.refusal = RetreatRefusal::none;
    view.state.phase = RetreatPhase::countdown; view.state.player = 1;
    expect(ui::retreat_button_view(view, 400, false) == ui::RetreatButtonView{true, true, 1.0},
        "HCB-15b: the local countdown flashes the still-enabled button, whose press cancels");
    view.state.forced = true;
    expect(ui::retreat_button_view(view, 400, false) == ui::RetreatButtonView{true, true, 1.0},
        "HCB-15b: the local forced countdown keeps the enabled blink, with no command on press");
    view.state.forced = false;
    view.state.player = 2; view.refusal = RetreatRefusal::other_player;
    expect(!ui::retreat_button_view(view, 400, false).flashing, "HCB-15b: another player's countdown does not flash");
    view.state.player = 1; view.refusal = RetreatRefusal::none; view.state.phase = RetreatPhase::escaping;
    expect(!ui::retreat_button_view(view, 400, false).enabled, "the escape phase disables the button");
}

void shell_parts() {
    const auto shell = synthetic_shell();
    const auto catalog = synthetic_catalog();
    expect(ui::tactical_shell_model(catalog) == "i_tactical_controls.alo", "i_main_skirmish names the tactical shell");
    expect(ui::command_bar_mega_texture(catalog) == "Data/Art/Textures/MT_CommandBar.mtd",
           "the command bar's Mega_Texture_Name is the atlas");
    expect(ui::tactical_shell_model({}) == "i_tactical_controls.alo", "an empty catalogue falls back to the retail shell");

    const auto rebel = ui::hud_shell(shell, catalog, ui::HudFaction::rebel);
    expect(rebel.diagnostics.empty(), "the synthetic shell has every P2-20a part");
    data::ui::CommandBarCatalog missing_level_catalog;
    for (auto component : catalog.components()) {
        if (component.name == "s_health_00") {
            std::erase_if(component.fields, [](const auto& field) { return field.field == data::ui::Field::max_bar_level; });
        }
        missing_level_catalog.add(std::move(component));
    }
    const auto missing_level = ui::hud_shell(shell, missing_level_catalog, ui::HudFaction::rebel);
    expect(missing_level.diagnostics.size() == 1 && missing_level.diagnostics.front().code == "EAWR-UI-0320"
               && missing_level.diagnostics.front().message.find("Max_Bar_Level") != std::string::npos,
           "a missing bar level reports the existing HUD diagnostic family");
    expect(!missing_level.card_slots.empty() && missing_level.card_slots.front().health
               && missing_level.card_slots.front().health->max_level == 10,
           "a missing bar level keeps the FoC fallback of ten");
    expect(rebel.order_buttons.size() == 6U, "six authored order controls include waypoint mode");
    for (const auto& button : rebel.order_buttons) {
        expect(button.normal == button.name + ".tga"
                   && button.mouse_over == "over.tga" && button.pressed == "selected.tga"
                   && button.blank == "blank.tga" && button.click_shift && button.selected_alpha,
               "order controls retain their icon, state art and authored pressed flags");
    }
    expect(rebel.ability_buttons.empty(), "#454: a shell without special_button_NN draws no ability buttons");
    // #530 PU-63, PU-65, PU-66.
    expect(rebel.queue_slots.size() == 10U, "the build queue has its ten slots");
    if (rebel.queue_slots.size() == 10U) {
        const auto& front = rebel.queue_slots.front();
        expect(front.button.name == "tqueue00" && front.text && front.build == "i_button_build.tga"
                   && front.face == "EmpireAtWar-Medium" && front.point_size == 6
                   && front.text_offset == (data::ui::Vec2{-3, -20})
                   && front.colour == (data::ui::Rgba8{192, 192, 255, 180}) && front.outline,
               "a queue slot takes its build art and its percent text's font, offset and colour");
        expect(!rebel.queue_slots[5].text && rebel.queue_slots[5].button.name == "tqueue05",
               "a plain button slot has no text");
    }
    expect(rebel.credits && rebel.credits->icon == "i_icon_money_big.tga" && rebel.credits->right_justified
               && rebel.credits->text.point_size == 7 && rebel.credits->text.colour == (data::ui::Rgba8{255, 212, 33, 255})
               && near(rebel.credits->blink_duration, 0.5) && near(rebel.credits->blink_rate, 0.25),
           "the credits text takes its money icon, font and blink");
    expect(rebel.reinforcement && rebel.reinforcement->normal == "i_button_skirmish_reinforcements.tga",
           "the reinforcements button takes its icon");
    expect(rebel.reinforcement && rebel.reinforcement->click_shift && rebel.reinforcement->selected_alpha,
           "the reinforcement pressed state takes its shift and blend flags");
    expect(rebel.reinforcement && rebel.reinforcement->blank == "pad.tga" && rebel.reinforcement->flash == "flash.tga",
           "PU-70/71: alternate-only icon, backing and notification art are preserved");
    std::vector<std::string> names;
    for (const auto& mesh : rebel.meshes) names.push_back(mesh.name);
    expect((names == std::vector<std::string>{"b_Help_Droid_Rebel_ALT1", "Rebel_Faceplate_ALT1", "radar"}),
           "the rebel variant draws its droid, faceplate and radar scan lines, farthest first");
    expect(rebel.meshes[1].blend == ui::ShellBlend::alpha && rebel.meshes[2].blend == ui::ShellBlend::additive,
           "MeshAlpha blends by alpha and MeshAdditive adds");
    expect(ui::shell_blend("MeshAlphaGloss.fx") == ui::ShellBlend::alpha && ui::shell_blend("meshalpha.fx") == ui::ShellBlend::alpha
               && ui::shell_blend("MeshAdditive.fx") == ui::ShellBlend::additive && !ui::shell_blend("other.fx"),
           "a mod shell's MeshAlphaGloss panels blend by alpha like MeshAlpha; unknown shaders draw nothing");
    expect(ui::shell_blend("MeshAlpha.fxo") == ui::ShellBlend::alpha && ui::shell_blend("MeshAdditive.fxo") == ui::ShellBlend::additive
               && !ui::shell_blend("other.fxo"),
           "a shell mesh's compiled effect name blends like its source name");
    expect(ui::shell_blend("MeshGloss.fx") == ui::ShellBlend::opaque && ui::shell_blend("meshgloss.fx") == ui::ShellBlend::opaque,
           "a MeshGloss mesh (the advanced-map backdrop) draws opaque: its alpha is a gloss mask, not transparency");
    expect(rebel.meshes[1].texture == "face_rebel.tga" && rebel.meshes[1].triangles.size() == 2U,
           "a mesh keeps its texture and triangles");
    expect(rebel.minimap && *rebel.minimap == (data::ui::ReferenceRect{14.5F, 10.5F, 175, 175}), "the minimap is the radar rect");
    expect(rebel.options && rebel.options->normal == "i_button_command_bar_options.tga"
               && rebel.options->mouse_over == "i_button_command_bar_options_over.tga"
               && rebel.options->pressed == "i_button_command_bar_options_press.tga"
               && rebel.options->disabled == "i_button_command_bar_options_disabled.tga"
               && rebel.options->tooltip == "TEXT_BUTTON_MAIN_MENU",
           "the options button takes its state textures and tooltip from the catalogue");
    // #349: button art keeps its texture's size around the component's bone,
    // so the options icon overhangs its 24 x 24 mesh instead of squeezing into it.
    const auto options_quad = ui::button_quad(*rebel.options, 36, 25);
    expect(options_quad == (data::ui::ReferenceRect{199, 6.5F, 36, 25}),
           "the options art is its 36 x 25 texture centred on the button's bone");
    std::vector<std::string> panel;
    for (const auto& button : rebel.panel_buttons) panel.push_back(button.name + ":" + button.normal);
    expect((panel == std::vector<std::string>{"b_droid_help_tactical:i_button_command_bar_help.tga",
                                              "b_story_arc_t:i_button_command_bar_holocron.tga",
                                              "b_play_pause_t:i_button_command_bar_play.tga",
                                              "b_fast_forward_t:i_button_command_bar_ff.tga"}),
           "the time panel's four buttons are drawn in their normal (icon) state");
    expect(near(rebel.panel_buttons[1].origin.x, 48) && near(rebel.panel_buttons[1].origin.y, 255),
           "a button without a bone centres on its mesh");
    expect(ui::button_quad(rebel.panel_buttons[3], 24, 36) == (data::ui::ReferenceRect{42, 215, 12, 18}),
           "the component's Scale scales its art");
    expect(rebel.planet_name && rebel.planet_name->face == "EmpireAtWar-Bold" && rebel.planet_name->point_size == 10
               && rebel.planet_name->colour == (data::ui::Rgba8{255, 212, 33, 255}) && rebel.planet_name->outline
               && !rebel.planet_name->emboss && rebel.planet_name->max_text_width == 110,
           "the planet name takes its component font");
    // #425: the card slot with its bars and its column's border.
    expect(rebel.card_slots.size() == 1U && rebel.card_borders.size() == 1U, "one card slot and one border");
    if (!rebel.card_slots.empty()) {
        const auto& slot = rebel.card_slots.front();
        expect(slot.card.name == "s_select_00" && near(slot.card.origin.x, 380) && near(slot.card.origin.y, 93)
                   && slot.face == "EmpireAtWar-Medium" && slot.point_size == 6 && slot.outline
                   && slot.count_offset == (data::ui::Vec2{0, -16}),
               "a card slot takes its bone and its count text's font and offset");
        expect(slot.health && slot.health->overlay == std::vector<std::string>{"h0.tga", "h1.tga", "h2.tga"}
                   && slot.health->back.size() == 3U && slot.health->max_level == 2 && slot.health->smooth
                   && slot.health->offset == (data::ui::Vec2{1, -2}) && near(slot.health->origin.y, 65),
               "the health bar takes its levels, offset and bone");
        expect(slot.shield && !slot.shield->smooth && near(slot.shield->origin.x, 380) && near(slot.shield->origin.y, 59),
               "a bar without a bone centres on its mesh");
    }
    if (!rebel.card_borders.empty()) {
        expect(rebel.card_borders.front().alternates
                   == std::vector<std::string>{"full.tga", "left.tga", "centre.tga", "right.tga"},
               "the border keeps its four pieces");
    }

    const auto empire = ui::hud_shell(shell, catalog, ui::HudFaction::empire);
    expect(empire.meshes.size() == 2U && empire.meshes[0].name == "Empire_Faceplate_ALT0",
           "the empire variant draws its own faceplate");
    const auto underworld = ui::hud_shell(shell, catalog, ui::HudFaction::underworld);
    expect(underworld.meshes.size() == 2U && underworld.meshes[0].texture == "face_under.tga",
           "the underworld variant draws its own faceplate");

    data::ui::ShellAnchors bare;
    bare.add(anchor("Rebel_Faceplate_ALT1", {-1, -1, 1078, 284}, "MeshAlpha.fx", "face_rebel.tga", true, -1));
    const auto partial = ui::hud_shell(bare, catalog, ui::HudFaction::empire);
    expect(partial.diagnostics.size() == 18U && !partial.minimap && partial.queue_slots.empty() && !partial.credits && !partial.population
               && !partial.reinforcement && !partial.options && !partial.planet_name
               && partial.panel_buttons.empty() && partial.order_buttons.empty(),
           "a missing faceplate, radar, options button, panel button, planet name, credits and population text and reinforcements "
           "button and six command buttons are reported once each; a shell without queue slots shows no queue");

    // A mod's panel authored with the gloss alpha shader draws like a plain alpha panel; a shader with no blend is
    // reported once and its mesh is not drawn.
    data::ui::ShellAnchors gloss;
    gloss.add(anchor("Panel_Gloss", {0, 0, 100, 50}, "MeshAlphaGloss.fx", "panel.dds", true, -2));
    const auto base_notes = ui::hud_shell(gloss, catalog, ui::HudFaction::empire).diagnostics.size();
    const auto drawn = ui::hud_shell(gloss, catalog, ui::HudFaction::empire);
    expect(!drawn.meshes.empty() && drawn.meshes.front().name == "Panel_Gloss"
               && drawn.meshes.front().blend == ui::ShellBlend::alpha && drawn.meshes.front().texture == "panel.dds",
           "a MeshAlphaGloss panel is drawn with alpha blending");
    gloss.add(anchor("Panel_Odd_One", {0, 0, 10, 10}, "OtherShader.fx", "odd.tga", true, -1));
    gloss.add(anchor("Panel_Odd_Two", {0, 0, 10, 10}, "OtherShader.fx", "odd2.tga", true, -1));
    const auto odd = ui::hud_shell(gloss, catalog, ui::HudFaction::empire);
    expect(odd.meshes.size() == 1U && odd.diagnostics.size() == base_notes + 1U,
           "a mesh whose shader has no HUD blend is skipped and reported once per shader");

    // #9689: MeshAlphaScroll is the alpha program with a scrolled first UV (CEM-17): it blends by alpha and carries the
    // mesh's authored UVScrollRate.xy; no other shader's HUD draw scrolls, whatever rate the mesh authors.
    expect(ui::shell_blend("MeshAlphaScroll.fx") == ui::ShellBlend::alpha && ui::shell_blend("meshalphascroll.fx") == ui::ShellBlend::alpha,
           "a MeshAlphaScroll mesh blends by alpha, case-insensitively");
    data::ui::ShellAnchors scrolling;
    auto scroll_anchor = anchor("Scroll", {0, 0, 100, 50}, "MeshAlphaScroll.fx", "scroll.dds", true, -3);
    scroll_anchor.uv_scroll_rate = {0.0F, 0.25F};
    scrolling.add(scroll_anchor);
    auto flat_anchor = anchor("Flat", {0, 0, 100, 50}, "MeshAlpha.fx", "flat.dds", true, -2);
    flat_anchor.uv_scroll_rate = {0.5F, 0.5F};
    scrolling.add(flat_anchor);
    scrolling.add(anchor("Still", {0, 0, 100, 50}, "MeshAlphaScroll.fx", "still.dds", true, -1));
    const auto scrolled = ui::hud_shell(scrolling, catalog, ui::HudFaction::empire);
    const auto find_mesh = [&](const std::string_view name) -> const ui::HudShellMesh* {
        for (const auto& mesh : scrolled.meshes) if (mesh.name == name) return &mesh;
        return nullptr;
    };
    const auto* scroll_mesh = find_mesh("Scroll");
    expect(scroll_mesh && scroll_mesh->blend == ui::ShellBlend::alpha && scroll_mesh->uv_scroll_rate[0] == 0.0F
               && scroll_mesh->uv_scroll_rate[1] == 0.25F,
           "a MeshAlphaScroll shell mesh is drawn with its authored scroll rate");
    const auto* flat_mesh = find_mesh("Flat");
    expect(flat_mesh && flat_mesh->uv_scroll_rate[0] == 0.0F && flat_mesh->uv_scroll_rate[1] == 0.0F,
           "a MeshAlpha mesh does not scroll even when it authors a UVScrollRate (the stock HUD is unchanged)");
    const auto* still_mesh = find_mesh("Still");
    expect(still_mesh && still_mesh->uv_scroll_rate[0] == 0.0F && still_mesh->uv_scroll_rate[1] == 0.0F,
           "a MeshAlphaScroll mesh without an authored rate keeps the effect initializer (0, 0)");
    expect(ui::shell_uv_scroll(scroll_anchor) == (std::array<float, 2>{0.0F, 0.25F}), "shell_uv_scroll reads the anchor");
    expect(scroll_mesh && scroll_mesh->scrolls() && flat_mesh && !flat_mesh->scrolls(), "only a mesh with a rate scrolls");
    // #9883: art drawn without the scroll material moves its first UV itself; a repeating texture needs only the fraction.
    const auto moved = ui::scrolled_shell_uv({0.125F, 0.5F}, {0.0F, 0.25F}, 7.0);
    expect(moved.x == 0.125F && moved.y == 1.25F, "HCB-M1: V moves by time x rate, less whole turns, and U stays");
    expect(ui::scrolled_shell_uv({0.125F, 0.5F}, {-0.5F, 0.0F}, 1.0).x == -0.375F, "HCB-M1: a negative rate moves back");
    const auto still_uv = ui::scrolled_shell_uv({0.125F, 0.5F}, {0.0F, 0.0F}, 12345.678);
    expect(still_uv.x == 0.125F && still_uv.y == 0.5F, "HCB-M1: a mesh without a rate keeps its authored UV exactly");
    expect(ui::advance_shell_effect_time(1.0, 0.5) == 1.5 && ui::advance_shell_effect_time(1.0, -0.5) == 1.0
               && std::abs(ui::advance_shell_effect_time(28799.0, 3.0) - 2.0) < 1.0e-6,
           "HCB-M5: the HUD effect clock runs forward and wraps at 28800 s");

    for (const auto* text : {"empire", "Rebel", "UNDERWORLD"}) expect(ui::hud_faction_from(text).has_value(), "factions parse");
    expect(!ui::hud_faction_from("pirate"), "an unknown faction is refused");
    expect(ui::alt_variant(ui::HudFaction::underworld) == 2U, "Underworld is ALT2");
}

// GHUD-S63: the emblem index follows the authored side names, not literal faction names.
void allegiance_emblem_indices() {
    const ui::SideNames retail{"Rebel", "Empire", "Underworld"};
    expect(ui::allegiance_emblem_index("Rebel", retail) == 0, "good side is entry 0");
    expect(ui::allegiance_emblem_index("EMPIRE", retail) == 1, "evil side is entry 1, case-insensitively");
    expect(ui::allegiance_emblem_index("underworld", retail) == 2, "corrupt side is entry 2");
    expect(ui::allegiance_emblem_index("Pirates", retail) == 3, "the Pirates literal is entry 3");
    expect(ui::allegiance_emblem_index("Hutts", retail) == 4, "any other faction is entry 4");
    expect(ui::allegiance_emblem_index("Neutral", retail) == 4, "Neutral is entry 4");
    // A mod-shaped table: sides renamed and reordered, plus an extra faction.
    const ui::SideNames mod{"Alliance", "Imperium", "Cartel"};
    expect(ui::allegiance_emblem_index("Alliance", mod) == 0, "a renamed good side keeps entry 0");
    expect(ui::allegiance_emblem_index("Cartel", mod) == 2, "a renamed corrupt side keeps entry 2");
    expect(ui::allegiance_emblem_index("Rebel", mod) == 4, "a retail name that is no longer a side is entry 4");
    expect(ui::allegiance_emblem_index("Mandalore", mod) == 4, "an extra faction is entry 4");
    // A missing side name matches no faction, not the empty string.
    // #9163: the technology readout follows the configured corrupt side, not the retail name.
    expect(ui::hides_technology("Underworld", retail) && !ui::hides_technology("Rebel", retail) && !ui::hides_technology("Hutts", retail),
        "WGUI-35: only the Consortium hides technology in stock data");
    expect(ui::hides_technology("CARTEL", mod) && !ui::hides_technology("Underworld", mod) && !ui::hides_technology("Mandalore", mod),
        "WGUI-35: a renamed corrupt side hides technology, a mod's own extra faction shows it");
    expect(ui::hides_technology("underworld", ui::SideNames{}) && !ui::hides_technology("", ui::SideNames{}),
        "WGUI-35: data without a corrupt side name keeps the retail name");
    expect(ui::allegiance_emblem_index("", ui::SideNames{}) == 4, "empty names match nothing");
    expect(ui::allegiance_emblem_index("Rebel", ui::SideNames{"", "Empire", ""}) == 4, "an unset good side is not Rebel");
}

// GHUD-S52: the focused organize shell's alternate is the planet's terrain index, not the faction; the
// land_art family is kept with its index for every faction, and nothing is hard-coded to the stock range.
void organize_shell_alternates() {
    data::ui::ShellAnchors organize;
    organize.add(anchor("Planet_structure_00", {0, 0, 4, 4}, "MeshAlpha.fx", "structure.tga", true, 1));
    for (const int index : {0, 1, 2, 3, 12, 40})
        organize.add(anchor("land_art_ALT" + std::to_string(index), {0, 0, 100, 50}, "MeshAlpha.fx",
                            "land.tga", true, 0));
    const auto catalog = synthetic_catalog();
    const auto filtered = ui::hud_shell(organize, catalog, ui::HudFaction::rebel);
    expect(filtered.meshes.size() == 2U, "by faction only the faction's variant panel is kept (the old look)");
    for (const auto faction : {ui::HudFaction::empire, ui::HudFaction::rebel, ui::HudFaction::underworld}) {
        const auto look = ui::hud_shell(organize, catalog, faction, true);
        expect(look.meshes.size() == 7U, "every panel and the plain mesh are kept for any faction");
        std::vector<std::uint32_t> kept;
        std::size_t plain = 0;
        for (const auto& mesh : look.meshes) {
            if (mesh.alternate) kept.push_back(*mesh.alternate); else ++plain;
        }
        std::sort(kept.begin(), kept.end());
        expect(plain == 1U && kept == std::vector<std::uint32_t>{0, 1, 2, 3, 12, 40},
               "panel indexes past the stock range survive (a mod's larger Zoomed_Terrain_Index)");
    }
}

struct Expected {
    ui::Viewport viewport;
    ui::LayoutRules rules;
    ui::PixelRect minimap;
    ui::PixelRect options;
    double planet_centre_y;
    std::int32_t planet_em;
};

// UI-L1/UI-L2 at the eye-check sizes: the shell's origin is the lower-left of
// the (16:9) safe area at scale H/768; both rule sets agree on 16:9 screens.
void shell_layout() {
    const auto shell = ui::hud_shell(synthetic_shell(), synthetic_catalog(), ui::HudFaction::rebel);
    const double k720 = 720.0 / 768.0;
    const double k1080 = 1080.0 / 768.0;
    const std::array cases{
        Expected{{1280, 720}, ui::LayoutRules::aspect_correct,
                 {14.5 * k720, 720 - 185.5 * k720, 175 * k720, 175 * k720}, {205 * k720, 720 - 31 * k720, 24 * k720, 24 * k720},
                 495.94, 15},
        Expected{{1280, 720}, ui::LayoutRules::retail,
                 {14.5 * k720, 720 - 185.5 * k720, 175 * k720, 175 * k720}, {205 * k720, 720 - 31 * k720, 24 * k720, 24 * k720},
                 495.94, 15},
        Expected{{1920, 1080}, ui::LayoutRules::aspect_correct,
                 {14.5 * k1080, 1080 - 185.5 * k1080, 175 * k1080, 175 * k1080},
                 {205 * k1080, 1080 - 31 * k1080, 24 * k1080, 24 * k1080}, 743.91, 23},
        Expected{{1920, 1080}, ui::LayoutRules::retail,
                 {14.5 * k1080, 1080 - 185.5 * k1080, 175 * k1080, 175 * k1080},
                 {205 * k1080, 1080 - 31 * k1080, 24 * k1080, 24 * k1080}, 743.91, 23},
    };
    for (const auto& item : cases) {
        const auto space = ui::reference_space(item.viewport, item.rules);
        const auto placement = ui::place_shell(space, 1077);
        expect(near(placement.left, 0) && near(placement.bottom, item.viewport.height)
                   && near(placement.scale, item.viewport.height / 768.0),
               "a 16:9 screen puts the shell in its lower-left corner at H/768");
        const auto minimap = ui::shell_to_screen(*shell.minimap, placement);
        const auto options = ui::shell_to_screen(shell.options->rect, placement);
        const auto planet = ui::shell_to_screen(shell.planet_name->rect, placement);
        expect(near(minimap.x, item.minimap.x) && near(minimap.y, item.minimap.y, 1e-2)
                   && near(minimap.width, item.minimap.width) && near(minimap.height, item.minimap.height),
               "the minimap frame lands on the radar rect");
        expect(near(options.x, item.options.x) && near(options.y, item.options.y) && near(options.width, item.options.width),
               "the options button lands on b_option_t");
        // Section 1.4: the planet name's centre measured 495.5 (720) and 731.0
        // (1061) px from the top on the rig; 1080 lines predict 743.9.
        expect(near(planet.centre_y(), item.planet_centre_y, 0.01), "the planet name centre matches the prediction");
        const auto em = ui::font_pixels({shell.planet_name->point_size, false, 1.0}, ui::font_screen_height(space)).em_height;
        expect(em == item.planet_em, "the planet name is EaW-Bold 10 pt at UI-F1 size");
        const auto corner = ui::shell_point_to_screen(-1, -1, placement);
        expect(near(corner.x, -placement.scale) && near(corner.y, item.viewport.height + placement.scale),
               "a shell vertex maps with y up to the screen's y down");
    }
    // 21:9: aspect-correct centres the 16:9 safe area, retail keeps the corner.
    const auto wide = ui::reference_space({2560, 1080}, ui::LayoutRules::aspect_correct);
    const auto wide_retail = ui::reference_space({2560, 1080}, ui::LayoutRules::retail);
    expect(near(ui::place_shell(wide, 1077).left, (2560 - 1920) / 2.0), "ultrawide centres the HUD's safe area");
    expect(near(ui::place_shell(wide_retail, 1077).left, 0), "retail rules keep the screen corner");
}

std::vector<std::byte> text_file(const std::string& key, const std::u16string& value) {
    std::vector<std::byte> out;
    const auto u32 = [&](const std::uint32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xFFU));
    };
    u32(1);
    u32(data::ui::text_key_crc(key));
    u32(static_cast<std::uint32_t>(value.size()));
    u32(static_cast<std::uint32_t>(key.size()));
    for (const char16_t c : value) {
        out.push_back(static_cast<std::byte>(c & 0xFF));
        out.push_back(static_cast<std::byte>(c >> 8));
    }
    for (const char c : key) out.push_back(static_cast<std::byte>(c));
    return out;
}

void planet_names() {
    test::ui::TempTree tree("hud-planet");
    const auto xml = tree.root / "XML";
    test::ui::write_text(xml / "GameObjectFiles.xml",
                         "<Game_Object_Files><File>planets.xml</File><File>units.xml</File></Game_Object_Files>");
    test::ui::write_text(xml / "planets.xml", "<Planets><Planet Name=\"Coruscant\"><Text_ID> TEXT_OBJECT_STAR_SYSTEM_CORUSCANT"
                                              " </Text_ID></Planet><Planet Name=\"Modded_System_42\"><Text_ID>"
                                              "TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</Text_ID></Planet><Planet Name=\"Nameless\"/>"
                                              "<Planet Name=\"Unlisted\"><Text_ID>TEXT_NOT_THERE</Text_ID></Planet></Planets>");
    for (const auto* registry : {"HardpointDataFiles.xml", "FactionFiles.xml", "CampaignFiles.xml", "SFXEventFiles.xml"})
        test::ui::write_text(xml / registry, "<Files/>");
    test::ui::write_text(xml / "units.xml", R"xml(<Units>
<SpaceUnit Name="Kuat"><Text_ID>TEXT_UNIT</Text_ID></SpaceUnit>
<SpaceUnit Name="NameBase"><Text_ID> TEXT_OBJECT_STAR_SYSTEM_CORUSCANT </Text_ID></SpaceUnit>
<SpaceUnit Name="NameInherited"><Variant_Of_Existing_Type>NameBase</Variant_Of_Existing_Type></SpaceUnit>
<SpaceUnit Name="NameMissing"><Variant_Of_Existing_Type>NameBase</Variant_Of_Existing_Type><Text_ID> TEXT_MISSING_NAME </Text_ID></SpaceUnit>
<SpaceUnit Name="NameAbsent"/>
<SpaceUnit Name="NameEmpty"><Text_ID> </Text_ID></SpaceUnit>
<SpaceProp Name="HoverAsteroid"><Behavior>SPACE_OBSTACLE, IDLE</Behavior>
<Is_Impassable_Asteroid>Yes</Is_Impassable_Asteroid><Is_Valid_Target>No</Is_Valid_Target><Text_ID/></SpaceProp>
<SpaceProp Name="HoverValid"><Variant_Of_Existing_Type>HoverAsteroid</Variant_Of_Existing_Type>
<Is_Valid_Target>Yes</Is_Valid_Target><Text_ID>TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</Text_ID></SpaceProp>
<SpaceProp Name="HoverSelectable"><Variant_Of_Existing_Type>HoverAsteroid</Variant_Of_Existing_Type>
<SpaceBehavior>selectable</SpaceBehavior></SpaceProp>
<SpaceProp Name="HoverTooltip"><Variant_Of_Existing_Type>HoverAsteroid</Variant_Of_Existing_Type>
<Behavior>SPACE_OBSTACLE, dummy_tooltip</Behavior></SpaceProp>
<SpaceProp Name="HoverInherited"><Variant_Of_Existing_Type>HoverTooltip</Variant_Of_Existing_Type></SpaceProp>
<SpaceProp Name="HoverNearMatch"><Behavior>NOT_SELECTABLE DUMMY_TOOLTIP_EXTRA</Behavior></SpaceProp>
<SpecialStructure Name="HoverFactory"><Behavior>DUMMY_GROUND_STRUCTURE</Behavior>
<LandBehavior>LAND_OBSTACLE, selectable, REVEAL</LandBehavior></SpecialStructure>
<SpecialStructure Name="HoverFactoryVariant"><Variant_Of_Existing_Type>HoverFactory</Variant_Of_Existing_Type></SpecialStructure>
<SpecialStructure Name="HoverFactoryBlank"><Variant_Of_Existing_Type>HoverFactory</Variant_Of_Existing_Type>
<LandBehavior/></SpecialStructure>
<SpecialStructure Name="HoverFactoryTBD"><Variant_Of_Existing_Type>HoverFactory</Variant_Of_Existing_Type>
<LandBehavior>TBD</LandBehavior></SpecialStructure>
<SpecialStructure Name="HoverFactoryReplacement"><Variant_Of_Existing_Type>HoverFactory</Variant_Of_Existing_Type>
<LandBehavior>LAND_OBSTACLE, REVEAL</LandBehavior></SpecialStructure>
<GroundBuildable Name="HoverMarker"><LandBehavior>REVEAL DUMMY_TOOLTIP</LandBehavior></GroundBuildable>
<GroundBuildable Name="HoverPad"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior>
<LandBehavior>LAND_OBSTACLE</LandBehavior><Text_ID>TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</Text_ID></GroundBuildable>
<Container Name="Team"><Behavior>TEAM,SELECTABLE,UNIT_AI,TEAM_LOCOMOTOR</Behavior></Container>
<Container Name="PlainTeam"><Behavior>TEAM</Behavior></Container>
<Container Name="ModTeam"><Behavior>TEAM</Behavior><SpaceBehavior>selectable</SpaceBehavior></Container>
<Squadron Name="HoverSquadron"><Behavior>DUMMY_SPACE_FIGHTER_SQUADRON</Behavior><Squadron_Units>Kuat</Squadron_Units>
<Text_ID>TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</Text_ID></Squadron>
<Squadron Name="HoverModSquadron"><Behavior>DUMMY_SPACE_FIGHTER_SQUADRON</Behavior><Squadron_Units>Kuat</Squadron_Units>
<Create_Team_Type>ModTeam</Create_Team_Type></Squadron>
<Squadron Name="HoverPlainSquadron"><Behavior>DUMMY_SPACE_FIGHTER_SQUADRON</Behavior><Squadron_Units>Kuat</Squadron_Units>
<Create_Team_Type>PlainTeam</Create_Team_Type></Squadron>
<Squadron Name="HoverLoopSquadron"><Create_Team_Type>HoverLoopSquadron</Create_Team_Type></Squadron>
<SpaceUnit Name="Popup"><Encyclopedia_Text>TEXT_OBJECT_STAR_SYSTEM_CORUSCANT, TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</Encyclopedia_Text>
<MP_Encyclopedia_Text>TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</MP_Encyclopedia_Text>
<Encyclopedia_Unit_Class>TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</Encyclopedia_Unit_Class>
<Encyclopedia_Good_Against>CardUpgrade, Missing, Kuat, CardUpgrade</Encyclopedia_Good_Against>
<Encyclopedia_Vulnerable_To>Missing CardUpgrade</Encyclopedia_Vulnerable_To>
<Population_Value>2</Population_Value><Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability>
<Type>POWER_TO_WEAPONS</Type><Alternate_Name_Text>TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</Alternate_Name_Text>
<Alternate_Description_Text>TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</Alternate_Description_Text>
<Alternate_Icon_Name>overridden-ability.tga</Alternate_Icon_Name></Unit_Ability></Unit_Abilities_Data></SpaceUnit>
<Squadron Name="PopupSquadron"><Squadron_Units>Popup, Kuat</Squadron_Units><Population_Value>1</Population_Value></Squadron>
<Squadron Name="CycleA"><Squadron_Units>CycleB</Squadron_Units></Squadron>
<Squadron Name="CycleB"><Squadron_Units>CycleA</Squadron_Units></Squadron>
<SpaceUnit Name="EmptyMP"><Encyclopedia_Text>TEXT_OBJECT_STAR_SYSTEM_CORUSCANT TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</Encyclopedia_Text>
<MP_Encyclopedia_Text> , </MP_Encyclopedia_Text></SpaceUnit>
<SpaceUnit Name="UnknownMP"><Encyclopedia_Text>TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</Encyclopedia_Text>
<MP_Encyclopedia_Text>TEXT_UNKNOWN</MP_Encyclopedia_Text></SpaceUnit>
<UpgradeObject Name="AbilityHolder"><Abilities><Combat_Bonus_Ability Name="CardUpgrade"><Icon_Name>ability-icon.tga</Icon_Name>
<Tactical_Build_Cost_Multiplayer>0</Tactical_Build_Cost_Multiplayer><Is_Visible_On_Radar>Yes</Is_Visible_On_Radar>
<Radar_Icon_Name>ability-radar.tga</Radar_Icon_Name></Combat_Bonus_Ability></Abilities></UpgradeObject>
<UpgradeObject Name="CardUpgrade"><Icon_Name>owner-icon.tga</Icon_Name>
<Text_ID>TEXT_OBJECT_STAR_SYSTEM_CORUSCANT</Text_ID><Tactical_Build_Cost_Multiplayer>950</Tactical_Build_Cost_Multiplayer>
<Is_Visible_On_Radar>No</Is_Visible_On_Radar><Radar_Icon_Name>owner-radar.tga</Radar_Icon_Name></UpgradeObject>
</Units>)xml");
    const std::array mounts{vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "planet fixture mounts");
    if (!mounted) return;
    auto catalog = data::load_catalog(mounted.value(), data::Profile::foc);
    expect(static_cast<bool>(catalog), "planet fixture catalog loads");
    if (!catalog) return;
    const auto bytes = text_file("TEXT_OBJECT_STAR_SYSTEM_CORUSCANT", u"Coruscant");
    assets::Source source;
    source.logical_path = "data/text/mastertextfile_english.dat";
    auto text = data::ui::load_text_database(bytes, source);
    expect(static_cast<bool>(text), "planet fixture text DB loads");
    if (!text) return;
    const auto* objects = &catalog.value().catalog;
    expect(ui::unit_card_looks("NameInherited", objects, &text.value()).name == "Coruscant"
        && ui::unit_card_looks("NameMissing", objects, &text.value()).name == "TEXT_MISSING_NAME"
        && ui::unit_card_looks("NameAbsent", objects, &text.value()).name.empty()
        && ui::unit_card_looks("NameEmpty", objects, &text.value()).name.empty(),
        "object card names use the effective Text_ID, the missing key, or an empty name when no ID is authored");
    expect(!ui::world_encyclopedia_admitted("HoverAsteroid", objects)
        && !ui::world_encyclopedia_admitted("HoverValid", objects),
        "CARD-20: impassable mouse contacts and valid-target/name metadata alone admit no world tooltip");
    expect(ui::world_encyclopedia_admitted("HoverSelectable", objects)
        && ui::world_encyclopedia_admitted("HoverTooltip", objects)
        && ui::world_encyclopedia_admitted("HoverInherited", objects),
        "CARD-20: selectable and dummy-tooltip behaviours, including inherited mod data, admit invalid-target types");
    expect(!ui::world_encyclopedia_admitted("HoverNearMatch", objects)
        && !ui::world_encyclopedia_admitted("Missing", objects)
        && !ui::world_encyclopedia_admitted("HoverSelectable", nullptr),
        "CARD-20: exact behaviour tokens and an effective game-object definition are required");
    expect(ui::world_encyclopedia_admitted("HoverFactory", objects, true)
        && ui::world_encyclopedia_admitted("HoverFactoryVariant", objects, true)
        && ui::world_encyclopedia_admitted("HoverMarker", objects, true)
        && ui::world_encyclopedia_admitted("HoverTooltip", objects, true),
        "CARD-22: land picks admit shared and land behaviours, including inherited factory selectability");
    expect(ui::world_encyclopedia_admitted("HoverFactoryBlank", objects, true)
        && ui::world_encyclopedia_admitted("HoverFactoryTBD", objects, true),
        "CARD-22: blank and TBD land behaviours preserve inherited factory selectability");
    expect(!ui::world_encyclopedia_admitted("HoverFactoryReplacement", objects, true),
        "CARD-22: a replacement land list without an admission token removes the inherited card");
    expect(!ui::world_encyclopedia_admitted("HoverFactory", objects, false)
        && !ui::world_encyclopedia_admitted("HoverMarker", objects, false)
        && !ui::world_encyclopedia_admitted("HoverSelectable", objects, true)
        && !ui::world_encyclopedia_admitted("HoverModSquadron", objects, true)
        && !ui::world_encyclopedia_admitted("HoverPad", objects, true),
        "CARD-22: neither another mode's behaviours nor a named build pad alone opens the encyclopedia");
    // CARD-21: a fighter pick and a squadron icon report the squadron purchase type; it is admitted through
    // the team container it creates (the generic team by default), not by its own dummy behaviour.
    expect(ui::world_encyclopedia_admitted("HoverSquadron", objects)
        && ui::world_encyclopedia_admitted("HoverModSquadron", objects),
        "CARD-21: a squadron type is admitted through its selectable team container, default or authored");
    expect(!ui::world_encyclopedia_admitted("HoverPlainSquadron", objects)
        && !ui::world_encyclopedia_admitted("HoverLoopSquadron", objects)
        && !ui::world_encyclopedia_admitted("Kuat", objects),
        "CARD-21: a non-selectable team container, a self-referencing team and a plain unit stay unadmitted");
    expect(ui::unit_card_looks("HoverSquadron", objects, &text.value()).name == "Coruscant",
        "CARD-21: the squadron hover reads the squadron's own Text_ID through the shared card looks");
    const auto ability = ui::ability_card_looks("PopupSquadron", ui::ability_index("POWER_TO_WEAPONS"), objects, &text.value());
    expect(ability.name == "Coruscant" && ability.description == "Coruscant" && ability.icon == "overridden-ability.tga",
        "squadron ability hover uses first craft and independently authored localized overrides");
    const auto kind = ui::ability_index("POWER_TO_WEAPONS");
    ui::CardUnit card_unit{};
    card_unit.id = 1;
    card_unit.type = "Popup";
    card_unit.ability = kind;
    const std::vector<ui::CardUnit> cards{card_unit};
    ui::ReadyAbilities state;
    state.set_units(cards);
    state.stage({{1, kind, {ui::AbilityStatus::active, 1.0, false}}});
    const auto bar_for = [&](const bool present) {
        const auto icon = ui::resolved_ability_icon("Popup", kind, objects,
            [present](std::string_view) { return present; });
        return ui::ability_bar(ui::layout_unit_cards(cards, 24), cards, state,
            [&](const ui::CardUnit&, bool) -> std::string_view { return icon; });
    };
    const auto authored = bar_for(true);
    expect(authored.buttons.size() == 1 && authored.buttons[0].icon == "overridden-ability.tga"
        && authored.marks.size() == 1 && authored.marks[0].icon == "overridden-ability.tga",
        "CBA-04: authored icon reaches both the button and mark");
    const auto missing = bar_for(false);
    expect(missing.buttons.size() == 1 && missing.buttons[0].icon == ui::ability_icon(kind)
        && missing.marks.size() == 1 && missing.marks[0].icon == ui::ability_icon(kind),
        "CBA-04: missing authored art falls back for button and mark");
    const auto cycle = ui::ability_card_looks("CycleA", ui::ability_index("POWER_TO_WEAPONS"), objects, &text.value());
    expect(cycle.name.empty() && cycle.description.empty() && cycle.icon.empty(),
        "cyclic squadron ability roster terminates without an encyclopedia");
    const auto squadron_popup = ui::unit_card_looks("PopupSquadron", objects, &text.value());
    expect(squadron_popup.ability_icons == std::vector<std::string>{"overridden-ability.tga"} && squadron_popup.population == -1,
        "static ability art is independent of live activation/ownership; population belongs to the company type");
    const auto legacy = objects->resolve("CardUpgrade");
    expect(legacy && legacy.value().category == data::Category::ability, "HUD fixture warms the global ability winner");
    const auto card = ui::unit_card_looks("CardUpgrade", objects, &text.value());
    expect(card.icon == "owner-icon.tga" && card.name == "Coruscant" && card.build_cost == 950,
           "build card icon, title and cost come from the owning game object despite a same-name ability");
    const auto popup = ui::unit_card_looks("Popup", objects, &text.value());
    expect(popup.description == "Coruscant" && popup.unit_class == "Coruscant",
           "P-2/P-3: skirmish uses the multiplayer list and localized class key");
    expect(popup.good_against_icons == std::vector<std::string>{"owner-icon.tga", "", ""}
        && popup.vulnerable_to_icons == std::vector<std::string>{"", "owner-icon.tga"},
        "P-4: three icons maximum, missing type and missing icon occupy blank slots, owning namespace resolves");
    expect(ui::unit_card_looks("Popup", objects, &text.value(), false).description == "Coruscant\nCoruscant",
           "P-1/P-2: campaign retains ordinary comma-separated description lines");
    const auto empty_mp = ui::unit_card_looks("EmptyMP", objects, &text.value());
    expect(empty_mp.description == "Coruscant\nCoruscant" && empty_mp.good_against_icons.empty()
        && empty_mp.vulnerable_to_icons.empty() && empty_mp.unit_class.empty(),
        "P-1/P-2/P-4: empty MP list falls back to space-separated lines and absent matchups stay absent");
    expect(ui::unit_card_looks("UnknownMP", objects, &text.value()).description.empty(),
           "P-2: nonempty MP list replaces generic text even if localization is missing");
    const auto radar = ui::minimap_type_looks("CardUpgrade", objects);
    expect(!radar.visible && radar.icon == "owner-radar.tga", "radar type looks use the same owning object namespace");

    const auto found = ui::planet_name(std::string("coruscant"), objects, &text.value());
    expect(found.source == ui::PlanetNameSource::text && found.text == "Coruscant"
               && found.text_id == "TEXT_OBJECT_STAR_SYSTEM_CORUSCANT" && found.diagnostics.empty(),
           "a map's planet resolves through its Text_ID, case-insensitively");
    const auto renamed = ui::planet_name(std::string("Modded_System_42"), objects, &text.value());
    expect(renamed.source == ui::PlanetNameSource::text && renamed.text == "Coruscant"
        && renamed.context == "Modded_System_42" && renamed.text_id == found.text_id,
        "a renamed campaign planet resolves its authored Text_ID without a stock name list");
    for (const auto* context : {"Nameless", "Unlisted", "Kuat", "Nowhere"}) {
        const auto fallback = ui::planet_name(std::string(context), objects, &text.value());
        expect(fallback.source == ui::PlanetNameSource::context_name && fallback.text == context
                   && fallback.diagnostics.size() == 1U,
               "no Text_ID, no text entry, a non-planet or no object shows the context name with one warning");
    }
    const auto none = ui::planet_name(std::nullopt, objects, &text.value());
    expect(none.source == ui::PlanetNameSource::none && none.text.empty() && none.diagnostics.size() == 1U,
           "a map without a context name shows no planet name");
    expect(ui::planet_name(std::string("Coruscant"), nullptr, nullptr).source == ui::PlanetNameSource::context_name,
           "without a catalogue the context name is shown");
}

void reinforcement_panes() {
    data::ui::ShellAnchors shell;
    for (std::size_t rows = 0; rows < 5; ++rows)
        shell.add(anchor("pool_ALT" + std::to_string(rows), {0, -100, 194, 100},
                         "MeshAlpha.fx", "panel.tga", true));
    auto frame = anchor("frame", {0, -100, 5, 100}, "MeshAlphaScroll.fx", "frame.tga", true);
    frame.uv_scroll_rate = {0.0F, 0.25F};
    shell.add(frame);
    shell.add(anchor("r_close", {50, -280, 100, 20}));
    const std::string xml = R"(<CommandBarComponents><CommandBarComponent Name="r_close">
<Type>TextButton</Type><Icon_Texture_Name>normal.tga</Icon_Texture_Name>
<Mouse_Over_Texture_Name>hover.tga</Mouse_Over_Texture_Name>
<Selected_Texture_Name>pressed.tga</Selected_Texture_Name><Scale>1.25</Scale>
<Font_Name>FixtureFace</Font_Name><Font_Point_Size>9</Font_Point_Size>
<Text_Offset>3 -2</Text_Offset><Text_Color>37 38 47 255</Text_Color>
<Text_Outline>False</Text_Outline><Text_Emboss>True</Text_Emboss><Swap_Texture>True</Swap_Texture>
</CommandBarComponent></CommandBarComponents>)";
    data::ui::CommandBarCatalog catalog;
    std::vector<core::Diagnostic> diagnostics;
    vfs::AssetRecord record;
    record.canonical_path = "data/xml/commandbarcomponents.xml";
    expect(data::ui::parse_command_bar_components(std::as_bytes(std::span(xml.data(), xml.size())),
               record, catalog, diagnostics).has_value(), "close-button fixture parses");
    assets::Source source;
    const auto database = data::ui::load_text_database(text_file("TEXT_BUTTON_CLOSE", u"Fermer"), source);
    expect(database.has_value(), "localized close label loads");
    if (!database) return;
    const auto pane = ui::reinforce_pane(shell, catalog, &database.value());
    for (std::size_t rows = 0; rows < 5; ++rows) {
        expect(pane.meshes[rows].size() == 2
                   && pane.meshes[rows][0].name == "pool_ALT" + std::to_string(rows)
                   && pane.meshes[rows][1].name == "frame",
               "PU-67: each row count chooses only its own background and shared frame");
        expect(!pane.meshes[rows][0].scrolls() && pane.meshes[rows][1].uv_scroll_rate == (std::array<float, 2>{0.0F, 0.25F}),
               "HCB-M1: the pane keeps a MeshAlphaScroll mesh's rate");
    }
    expect(pane.close_label == "Fermer" && pane.close_text_key == "TEXT_BUTTON_CLOSE",
           "PU-72: the close label is resolved from the supplied database, not an English literal");
    expect(pane.close && pane.close->normal == "normal.tga" && pane.close->mouse_over == "hover.tga"
               && pane.close->pressed == "pressed.tga" && near(pane.close->scale, 1.25) && pane.close_swap_texture,
           "PU-72: all button states and their scale come from the component");
    expect(pane.close_text && pane.close_text->text.face == "FixtureFace"
               && pane.close_text->text.point_size == 9 && pane.close_text->text.colour.r == 37
               && pane.close_text->text.colour.g == 38 && pane.close_text->text.emboss
               && !pane.close_text->text.outline && near(pane.close_text->text_offset.x, 3)
               && near(pane.close_text->text_offset.y, -2),
           "PU-72: the label retains its authored font, colour, offset and emboss style");
    const auto missing = ui::reinforce_pane(shell, catalog);
    expect(missing.close_label.empty() && missing.diagnostics.size() == pane.diagnostics.size() + 1,
           "a missing database diagnoses the absent label without substituting hardcoded text");
}

// HCB-65/78 (#9082): the production panel's texts draw in their components' fonts, faceless ones in the GameConstants defaults.
void production_fonts() {
    const std::string xml = R"(<CommandBarComponents>
<CommandBarComponent Name="tqueue00"><Type>TextButton</Type><Font_Name>Queue Face</Font_Name><Font_Point_Size>11</Font_Point_Size></CommandBarComponent>
<CommandBarComponent Name="tqueue05"><Type>TextButton</Type></CommandBarComponent>
<CommandBarComponent Name="r_0000"><Type>TextButton</Type><Font_Name>Pool Face</Font_Name><Font_Point_Size>8</Font_Point_Size></CommandBarComponent>
<CommandBarComponent Name="population"><Type>Text</Type></CommandBarComponent>
<CommandBarComponent Name="r_close"><Type>TextButton</Type><Font_Name>Close Face</Font_Name><Font_Point_Size>9</Font_Point_Size></CommandBarComponent>
</CommandBarComponents>)";
    data::ui::CommandBarCatalog catalog;
    std::vector<core::Diagnostic> diagnostics;
    vfs::AssetRecord record;
    record.canonical_path = "data/xml/commandbarcomponents.xml";
    expect(data::ui::parse_command_bar_components(std::as_bytes(std::span(xml.data(), xml.size())), record, catalog, diagnostics)
               .has_value(), "production font fixture parses");
    ui::BattleMessageLooks looks;
    looks.command_bar_font = "Bar Face"; looks.command_bar_font_size = 5;
    looks.text_button_font = "Button Face"; looks.text_button_font_size = 12;
    std::vector<ui::HudQueueSlot> queue(2);
    queue[0].button.name = "tqueue00"; queue[1].button.name = "tqueue05";
    ui::apply_production_fonts(queue, catalog, looks);
    expect(queue[0].face == "Queue Face" && queue[0].point_size == 11, "a queue slot's percentage takes its component's font");
    expect(queue[1].face == "Button Face" && queue[1].point_size == 12, "a faceless queue slot takes the text button default");
    ui::HudReinforcePane pane;
    pane.slots.emplace_back().name = "r_0000";
    pane.population.emplace().text.name = "population";
    pane.close_text.emplace().text.name = "r_close";
    ui::apply_production_fonts(pane, catalog, looks);
    expect(pane.slot_face == "Pool Face" && pane.slot_point_size == 8, "the pool counts take the pool slot's font");
    expect(pane.population->text.face == "Bar Face" && pane.population->text.point_size == 5,
           "a faceless population text takes the command bar default");
    expect(pane.close_text->text.face == "Close Face" && pane.close_text->text.point_size == 9, "the close label keeps its font");
}

// GHUD-S52: the retail focused organize shell holds one land_art panel per stock terrain index.
void organize_corpus() {
    auto filesystem = test::ui::foc_corpus("organize shell");
    if (!filesystem) return;
    auto catalog = data::ui::load_command_bar(*filesystem);
    if (!catalog) return;
    const auto* component = catalog.value().catalog.find("i_main_organize");
    expect(component != nullptr, "FoC's catalogue names the organize shell");
    if (!component) return;
    auto shell = data::ui::load_shell_anchors(*filesystem, component->text(data::ui::Field::model_name));
    expect(static_cast<bool>(shell), "the FoC organize shell loads");
    if (!shell) return;
    const auto look = ui::hud_shell(shell.value().shell, catalog.value().catalog, ui::HudFaction::empire, true);
    std::set<std::uint32_t> panels;
    for (const auto& mesh : look.meshes) {
        if (mesh.alternate && mesh.name.starts_with("land_art_ALT")) panels.insert(*mesh.alternate);
    }
    std::set<std::uint32_t> stock;
    // land_art_ALT8 (the destroyed-planet alternate) is authored hidden, so it is not a decorative mesh.
    for (std::uint32_t index = 0; index <= 12; ++index) if (index != 8U) stock.insert(index);
    if (panels != stock) {
        for (const auto& anchor : shell.value().shell.anchors()) {
            if (anchor.name.starts_with("land_art_ALT"))
                std::cout << "organize panel " << anchor.name << " shader=" << anchor.shader << " texture=" << anchor.base_texture
                          << " visible=" << anchor.visible << " triangles=" << anchor.triangles.size() << '\n';
        }
    }
    expect(panels == stock, "the organize shell keeps its visible land_art panels whatever the faction");
}

void corpus() {
    auto filesystem = test::ui::foc_corpus("HUD shell");
    if (!filesystem) return;
    auto catalog = data::ui::load_command_bar(*filesystem);
    expect(static_cast<bool>(catalog), "FoC command bar loads");
    if (!catalog) return;
    const auto model = ui::tactical_shell_model(catalog.value().catalog);
    expect(model == "i_tactical_controls.alo", "FoC's i_main_skirmish is the tactical shell");
    auto shell = data::ui::load_shell_anchors(*filesystem, model);
    expect(static_cast<bool>(shell), "the FoC tactical shell loads");
    if (!shell) return;
    const auto timing = ui::encyclopedia_timing(*filesystem);
    expect(timing && near(timing->delay, 0.75) && near(timing->minimum, 1.0) && near(timing->fade_rate, 4.0),
        "encyclopedia timing comes from the mounted effective constants");
    // #349: the retail button art sizes, from MT_CommandBar, around the bones.
    auto atlas = assets::load_mega_texture(*filesystem, ui::command_bar_mega_texture(catalog.value().catalog));
    expect(static_cast<bool>(atlas), "MT_CommandBar's directory loads");
    if (!atlas) return;
    const auto art = [&](const ui::HudShellButton& button) {
        const auto* entry = atlas.value().find(button.normal);
        expect(entry != nullptr, "every drawn button texture is in MT_CommandBar");
        return entry == nullptr ? button.rect
                                : ui::button_quad(button, static_cast<float>(entry->rectangle.width),
                                                  static_cast<float>(entry->rectangle.height));
    };
    const auto retail = ui::hud_shell(shell.value().shell, catalog.value().catalog, ui::HudFaction::rebel);
    expect(retail.options && art(*retail.options) == (data::ui::ReferenceRect{199, 6.5F, 36, 25}),
           "b_option_t draws its 36 x 25 art on its bone at (217, 19), wider than its 24 x 24 mesh");
    // The faceplate's time panel carries divider lines in its texture; FoC hides
    // them under the four panel buttons, whose art must cover the whole panel.
    expect(retail.panel_buttons.size() == 4U, "the retail time panel has four buttons");
    std::vector<data::ui::ReferenceRect> panel;
    for (const auto& button : retail.panel_buttons) panel.push_back(art(button));
    bool covered = true;
    for (float y = 206.5F; y <= 267.0F; y += 0.5F) {
        for (float x = 2.0F; x <= 59.0F; x += 0.5F) {
            covered = covered && std::any_of(panel.begin(), panel.end(), [&](const data::ui::ReferenceRect& rect) {
                return x >= rect.x && x <= rect.right() && y >= rect.y && y <= rect.top();
            });
        }
    }
    expect(covered, "the panel buttons' art covers the faceplate's time panel and its divider lines");
    // #425: 24 unit card slots in 12 columns, each with a health and a shield bar, and a border per
    // column with its four pieces (full, left, centre, right).
    expect(retail.card_slots.size() == 24U && retail.card_borders.size() == 12U, "24 card slots and 12 column borders");
    for (const auto& slot : retail.card_slots) {
        expect(slot.health && slot.shield && slot.health->overlay.size() == 11U && slot.health->max_level == 10
                   && slot.health->smooth && slot.shield->smooth,
               "each card slot has smooth 11-level health and shield bars");
        expect(slot.face == "EmpireAtWar-Medium" && slot.point_size == 6 && slot.outline
                   && slot.count_offset == (data::ui::Vec2{0.0F, -16.0F}),
               "the count text is outlined EmpireAtWar-Medium 6 pt, 16 units below the bone");
    }
    for (const auto& border : retail.card_borders) {
        expect(border.alternates.size() == 4U && border.alternates.front() == "i_special_border_full.tga",
               "each border has its full, left, centre and right pieces");
    }
    if (retail.card_slots.size() == 24U) {
        // A column is two slots: 0 and 1 share an x, 2 is one column to the right.
        const auto& first = retail.card_slots[0].card;
        const auto& second = retail.card_slots[1].card;
        const auto& third = retail.card_slots[2].card;
        std::cout << "card slot 0 " << first.rect.x << ',' << first.rect.y << ' ' << first.rect.width << 'x'
                  << first.rect.height << ", slot 1 " << second.rect.x << ',' << second.rect.y << ", slot 2 "
                  << third.rect.x << ',' << third.rect.y << '\n';
        expect(std::abs(first.rect.x - second.rect.x) < 1.0F && third.rect.x > first.rect.x + 40.0F,
               "slots 2c and 2c + 1 form column c");
    }
    const auto masks = ui::vfs_shell_masks(*filesystem);
    for (const auto faction : {ui::HudFaction::empire, ui::HudFaction::rebel, ui::HudFaction::underworld}) {
        const auto hud = ui::hud_shell(shell.value().shell, catalog.value().catalog, faction);
        expect(hud.diagnostics.empty(), "the FoC shell has every P2-20a part");
        expect(hud.ability_buttons.size() == 24U, "#454: the FoC shell has special_button_00 to _23");
        expect(hud.population && hud.population->text.name == "Text_Planetary_Pop"
            && hud.population->text.point_size == 6 && hud.population->text_offset.x == -10
            && hud.population->right_justified && hud.population->text.colour.r == 255,
            "tactical population retains its own authored component, distinct from galactic Text_Pop_Cap");
        std::cout << "HUD shell corpus " << ui::to_string(faction) << ":";
        for (const auto& mesh : hud.meshes) std::cout << ' ' << mesh.name << '(' << mesh.texture << ')';
        std::cout << '\n';
        expect(hud.meshes.size() == 3U && hud.meshes.back().name == "radar", "droid, faceplate and radar per faction");
        const auto view = ui::hud_view_model(shell.value().shell, catalog.value().catalog, ui::alt_variant(faction), masks);
        expect(view.diagnostics.empty() && !view.faceplates.empty(), "the faction's faceplate masks read from the game");
        // UI-I2 on the real mask: the minimap well is opaque art, the sky over
        // the unit-card strip's right end is not.
        expect(view.hit_test({100, 100}) && !view.hit_test({700, 250}), "the faceplate mask stops only on art");
    }
    auto objects = data::load_catalog(*filesystem, data::Profile::foc);
    auto text = data::ui::load_language_text_database(*filesystem, "ENGLISH");
    expect(objects && text, "FoC objects and text load");
    if (!objects || !text) return;
    // CARD-20: inventory the actual predicate over every effective stock type
    // that the existing space mouse-admission path can publish for world hover.
    std::size_t hover_types{};
    std::size_t admitted_types{};
    std::vector<std::string> excluded_types;
    for (const auto& definition : objects.value().catalog.definitions()) {
        if (!definition.namespace_winner || definition.category != data::Category::game_object) continue;
        const auto effective = objects.value().catalog.resolve(definition.id, data::Category::game_object);
        if (!effective) continue;
        const auto field = [&](const std::string_view tag) {
            const auto* found = effective.value().value(tag);
            return found ? std::string_view(found->value.raw_text) : std::string_view{};
        };
        const auto& kind = definition.type_name;
        if (field("Space_Model_Name").empty() && field("SpaceBehavior").empty()
            && kind != "SpaceUnit" && kind != "SpaceProp" && kind != "SpaceStructure"
            && kind != "StarBase" && kind != "Squadron") continue;
        const auto flag = [&](const std::string_view tag, const bool fallback = false) {
            return data::retail::boolean(field(tag)).value_or(fallback);
        };
        std::set<std::string> behaviors;
        for (const auto tag : {std::string_view{"Behavior"}, std::string_view{"SpaceBehavior"}}) {
            const auto raw = field(tag);
            auto begin = raw.find_first_not_of(" ,\t\r\n");
            while (begin != std::string_view::npos) {
                const auto end = raw.find_first_of(" ,\t\r\n", begin);
                std::string token(raw.substr(begin, end == std::string_view::npos ? end : end - begin));
                for (char& c : token) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
                behaviors.insert(std::move(token));
                begin = end == std::string_view::npos ? end : raw.find_first_not_of(" ,\t\r\n", end);
            }
        }
        const bool mouse = behaviors.contains("SELECTABLE") || behaviors.contains("TACTICAL_BUILD_OBJECTS")
            || behaviors.contains("DUMMY_TOOLTIP") || flag("Is_Impassable_Asteroid")
            || (flag("Collidable_By_Projectile_Living") && flag("Is_Valid_Target", true));
        if (!mouse) continue;
        ++hover_types;
        if (ui::world_encyclopedia_admitted(definition.id, &objects.value().catalog)) ++admitted_types;
        else excluded_types.push_back(definition.id + " [" + kind + "]");
    }
    std::sort(excluded_types.begin(), excluded_types.end());
    std::cout << "CARD-20 stock world-hover audit: " << hover_types << " mouse-admitted types, "
              << admitted_types << " encyclopedia-admitted, " << excluded_types.size() << " excluded\n";
    for (const auto& type : excluded_types) std::cout << "CARD-20 excluded: " << type << '\n';
    // ML-23/24 (#7373): independently read raw definitions in base-first/document order.
    // Do not use the effective scalar accessor whose presentation use this audit checks.
    const auto definition_text = [&](const data::EffectiveObject& object, std::string_view tag) {
        std::string result;
        for (auto layer = object.chain.rbegin(); layer != object.chain.rend(); ++layer) {
            const auto* definition = objects.value().catalog.find(*layer, data::Category::game_object);
            expect(definition != nullptr, "stock icon audit: every resolved layer has a raw definition");
            if (!definition) continue;
            for (const auto& node : definition->root.children) {
                if (!core::iequals(node.name, tag)) continue;
                const auto value = core::trim(node.raw_text, core::xml_whitespace);
                if (!value.empty() && value != "TBD") result = value;
            }
        }
        return result;
    };
    std::size_t own_icons{};
    std::vector<std::string> icon_changes;
    for (const auto& definition : objects.value().catalog.definitions()) {
        if (!definition.namespace_winner || definition.category != data::Category::game_object) continue;
        const auto effective = objects.value().catalog.resolve(definition.id, data::Category::game_object);
        if (!effective) continue;
        const auto* authored = effective.value().value("Icon_Name");
        const std::string before = authored ? core::trim(authored->value.raw_text, core::xml_whitespace) : std::string();
        const std::string after = ui::object_icon_name(effective.value(), objects.value().catalog);
        std::string expected = definition_text(effective.value(), "Icon_Name");
        if (expected.empty()) {
            const auto team = definition_text(effective.value(), "Create_Team_Type");
            if (!team.empty() && !core::iequals(team, definition.id)) {
                const auto container = objects.value().catalog.resolve(team, data::Category::game_object);
                if (container) expected = definition_text(container.value(), "Icon_Name");
            }
        }
        expect(after == expected, ("ML-24: shared icon matches raw definition-chain selection for " + definition.id).c_str());
        if (!before.empty()) ++own_icons;
        if (before != after) icon_changes.push_back(definition.id + " [" + before + " -> " + after + "]");
    }
    std::vector<std::string> expected_changes{
        "Han_Solo [ -> i_button_han_solo.tga]",
        "Mara_Jade_Team [ -> i_button_mara_jade.tga]",
        "Y_Wing_Squadron_Container [ -> i_button_y_wing.tga]",
        "EM6_Prison_Wookies [ -> i_button_han_solo.tga]",
        "MOV_Mothma [ -> i_button_han_solo.tga]",
        "MOV_R2D3 [ -> i_button_han_solo.tga]",
        "UMP_HanSolo [ -> i_button_han_solo.tga]",
    };
    std::sort(icon_changes.begin(), icon_changes.end());
    std::sort(expected_changes.begin(), expected_changes.end());
    std::cout << "#7373 stock icon audit: " << own_icons << " own icons, " << icon_changes.size() << " changed\n";
    for (const auto& change : icon_changes) std::cout << "#7373 icon changed: " << change << '\n';
    expect(own_icons > 0U && icon_changes == expected_changes,
           "ML-24: exactly the seven reviewed stock placeholder icons change; team fallback adds no other changes");
    const auto reactor = ui::unit_card_looks("US_BlackMarket_Reactors_L1_Upgrade", &objects.value().catalog, &text.value());
    expect(reactor.icon == "i_multi_black_market_eng1.tga" && reactor.build_cost == 850,
           "stock same-name Underworld build card keeps its owning upgrade icon and price");
    const auto name = ui::planet_name(std::string("Coruscant"), &objects.value().catalog, &text.value());
    expect(name.source == ui::PlanetNameSource::text && name.text == "Coruscant"
               && name.text_id == "TEXT_OBJECT_STAR_SYSTEM_CORUSCANT",
           "_mp_space_coruscant's planet resolves through Planets.xml and the text DB");
    const auto construction = ui::unit_card_looks("UC_Empire_Mineral_Extractor", &objects.value().catalog, &text.value());
    expect(!construction.name.empty() && !construction.description.empty(),
           "WBP-36 construction portraits resolve their localized name and description");
    const auto mine = ui::unit_card_looks("Empire_Mineral_Extractor", &objects.value().catalog, &text.value());
    expect(mine.description.find('\n') != std::string::npos,
           "WBP-36 comma-separated multiplayer encyclopedia entries retain every paragraph");
}

} // namespace

// #6621: a squadron shows its own Icon_Name, else the icon of the team container it creates, else nothing
// (the card then draws the L-7 fallback). The names are passed through as authored: the atlas lookup compares
// them ASCII case-insensitively, so a container spelled ".tga" and a sheet entry spelled ".TGA" meet there.
void squadron_icon_resolution() {
    test::ui::TempTree tree("hud-squadron-icon");
    const auto xml = tree.root / "XML";
    test::ui::write_text(xml / "GameObjectFiles.xml", "<Game_Object_Files><File>units.xml</File></Game_Object_Files>");
    for (const auto* registry : {"HardpointDataFiles.xml", "FactionFiles.xml", "CampaignFiles.xml", "SFXEventFiles.xml"})
        test::ui::write_text(xml / registry, "<Files/>");
    test::ui::write_text(xml / "units.xml", R"xml(<Units>
<SpaceUnit Name="Test_Craft"><Icon_Name>I_BUTTON_TEST_CRAFT.TGA</Icon_Name></SpaceUnit>
<SpaceUnit Name="Matchup_Craft"><Encyclopedia_Good_Against>Case_Squadron Bare_Squadron</Encyclopedia_Good_Against></SpaceUnit>
<Squadron Name="Own_Icon_Squadron"><Icon_Name> i_button_own.tga </Icon_Name><Squadron_Units>Test_Craft, Test_Craft</Squadron_Units>
<Create_Team_Type>Own_Icon_Container</Create_Team_Type></Squadron>
<Container Name="Own_Icon_Container"><Icon_Name>i_button_container.tga</Icon_Name></Container>
<Squadron Name="Case_Squadron"><!-- <Icon_Name>I_BUTTON_TEST_CRAFT.TGA</Icon_Name> --><Squadron_Units>Test_Craft</Squadron_Units>
<Create_Team_Type>Case_Container</Create_Team_Type></Squadron>
<Container Name="Case_Container"><Icon_Name>I_BUTTON_TEST_CRAFT.tga</Icon_Name></Container>
<Squadron Name="Blank_Icon_Squadron"><Icon_Name /><Squadron_Units>Test_Craft</Squadron_Units>
<Create_Team_Type>Case_Container</Create_Team_Type></Squadron>
<Squadron Name="Bare_Squadron"><Squadron_Units>Test_Craft, Test_Craft</Squadron_Units></Squadron>
<Squadron Name="Plain_Container_Squadron"><Squadron_Units>Test_Craft</Squadron_Units>
<Create_Team_Type>Plain_Container</Create_Team_Type></Squadron>
<Container Name="Plain_Container"><Behavior>TEAM</Behavior></Container>
<Squadron Name="Missing_Container_Squadron"><Squadron_Units>Test_Craft</Squadron_Units>
<Create_Team_Type>No_Such_Container</Create_Team_Type></Squadron>
<Squadron Name="Self_Team_Squadron"><Squadron_Units>Test_Craft</Squadron_Units>
<Create_Team_Type>Self_Team_Squadron</Create_Team_Type></Squadron>
<Container Name="Chained_Container"><Create_Team_Type>Case_Container</Create_Team_Type></Container>
<Squadron Name="Chained_Squadron"><Squadron_Units>Test_Craft</Squadron_Units>
<Create_Team_Type>Chained_Container</Create_Team_Type></Squadron>
<HeroCompany Name="Repeated_Empty"><Icon_Name>i_repeat.tga</Icon_Name><Icon_Name></Icon_Name></HeroCompany>
<HeroCompany Name="Repeated_Whitespace"><Icon_Name>i_repeat.tga</Icon_Name><Icon_Name>
    </Icon_Name></HeroCompany>
<HeroCompany Name="Repeated_TBD"><Icon_Name>i_repeat.tga</Icon_Name><Icon_Name> TBD </Icon_Name></HeroCompany>
<HeroCompany Name="Repeated_Real"><Icon_Name>i_first.tga</Icon_Name><Icon_Name> i_last.tga </Icon_Name>
<Icon_Name/><Icon_Name>TBD</Icon_Name></HeroCompany>
<HeroCompany Name="Inherited_Icon"><Variant_Of_Existing_Type>Repeated_Real</Variant_Of_Existing_Type>
<Icon_Name> </Icon_Name><Icon_Name>TBD</Icon_Name></HeroCompany>
<Squadron Name="Repeated_Own_Icon"><Squadron_Units>Test_Craft</Squadron_Units>
<Icon_Name>i_repeat.tga</Icon_Name><Icon_Name/><Create_Team_Type>Case_Container</Create_Team_Type></Squadron>
<Squadron Name="Repeated_Team_Icon"><Squadron_Units>Test_Craft</Squadron_Units>
<Icon_Name>TBD</Icon_Name><Create_Team_Type>Repeated_Container</Create_Team_Type></Squadron>
<Container Name="Repeated_Container"><Icon_Name>i_container.tga</Icon_Name><Icon_Name/></Container>
<HeroCompany Name="Placeholder_Only"><Icon_Name/><Icon_Name> </Icon_Name><Icon_Name>TBD</Icon_Name></HeroCompany>
<HeroCompany Name="Lowercase_Placeholder"><Icon_Name>i_first.tga</Icon_Name><Icon_Name>tbd</Icon_Name></HeroCompany>
</Units>)xml");
    const std::array mounts{vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "squadron icon fixture mounts");
    if (!mounted) return;
    auto catalog = data::load_catalog(mounted.value(), data::Profile::foc);
    expect(static_cast<bool>(catalog), "squadron icon fixture catalog loads");
    if (!catalog) return;
    const auto* objects = &catalog.value().catalog;
    const auto icon = [&](const char* type) { return ui::unit_card_looks(type, objects, nullptr).icon; };
    const auto world = [&](const char* type) {
        const auto resolved = objects->resolve(type, data::Category::game_object);
        return resolved ? ui::object_icon_name(resolved.value(), *objects) : std::string("<unresolved>");
    };
    expect(icon("Test_Craft") == "I_BUTTON_TEST_CRAFT.TGA", "a craft keeps its own icon, as authored");
    expect(icon("Own_Icon_Squadron") == "i_button_own.tga",
           "#6621: a squadron's own authored icon wins over its container's");
    expect(icon("Case_Squadron") == "I_BUTTON_TEST_CRAFT.tga",
           "#6621: a squadron with its tag commented out shows its container's icon, the spelling kept as authored");
    expect(icon("Blank_Icon_Squadron") == "I_BUTTON_TEST_CRAFT.tga",
           "#6621: a blank own Icon_Name falls through to the container's");
    expect(icon("Bare_Squadron").empty(), "#6621: a squadron with no icon and no team type has none (the card draws the L-7 fallback)");
    expect(icon("Plain_Container_Squadron").empty() && icon("Missing_Container_Squadron").empty(),
           "#6621: a container without an icon, or one that does not exist, adds none");
    expect(icon("Self_Team_Squadron").empty() && icon("Chained_Squadron").empty(),
           "#6621: only the named container is read: its own team type is not followed, and a type naming itself ends");
    // #7373: raw catalog provenance retains the final blank; presentation must use the ML-24 scalar reader.
    const auto repeated = objects->resolve("Repeated_Empty", data::Category::game_object);
    const auto* raw = repeated ? repeated.value().value("Icon_Name") : nullptr;
    expect(raw && raw->value.raw_text.empty() && repeated.value().single_text("Icon_Name") == "i_repeat.tga",
           "ML-24: a repeated empty tag retains the earlier scalar alongside raw authored provenance");
    for (const char* type : {"Repeated_Empty", "Repeated_Whitespace", "Repeated_TBD", "Repeated_Own_Icon"})
        expect(icon(type) == "i_repeat.tga", "#7373: trailing placeholders preserve the last real own icon before team fallback");
    expect(icon("Repeated_Real") == "i_last.tga" && icon("Inherited_Icon") == "i_last.tga",
           "ML-23/24: the last real occurrence wins and survives repeated inherited placeholders");
    expect(icon("Repeated_Team_Icon") == "i_container.tga",
           "#7373: a placeholder-only own icon falls through to the container's last real icon");
    expect(icon("Placeholder_Only").empty() && icon("Lowercase_Placeholder") == "tbd",
           "ML-24: only placeholders leave no icon, while lowercase tbd is an authored value");
    for (const char* type : {"Test_Craft", "Own_Icon_Squadron", "Case_Squadron", "Blank_Icon_Squadron", "Bare_Squadron",
                             "Plain_Container_Squadron", "Missing_Container_Squadron", "Self_Team_Squadron", "Chained_Squadron",
                             "Repeated_Empty", "Repeated_Whitespace", "Repeated_TBD", "Repeated_Real", "Inherited_Icon",
                             "Repeated_Own_Icon", "Repeated_Team_Icon", "Placeholder_Only", "Lowercase_Placeholder"})
        expect(world(type) == icon(type), (std::string("#6621: the world icon and the card icon agree for ") + type).c_str());
    const auto matchup = ui::unit_card_looks("Matchup_Craft", objects, nullptr);
    expect(matchup.good_against_icons == std::vector<std::string>{"I_BUTTON_TEST_CRAFT.tga", ""},
           "#6621: the encyclopedia's matchup icons read the same icon, a squadron without one stays blank");
}

void hud_shell_contracts() {
    const auto fly_style = ui::hud_flytext_style(synthetic_catalog());
    expect(fly_style && fly_style->text.face == "Custom-Flytext" && fly_style->text.point_size == 11
        && fly_style->text.colour.r == 20 && fly_style->text.colour.a == 80
        && fly_style->text.emboss && fly_style->text.outline && fly_style->left_justified
        && fly_style->text_offset.x == 3 && fly_style->text_offset.y == -5,
        "HCB-64: flytext uses the shared XML readout style, including mod font/colour/offset overrides");
    expect(!ui::hud_flytext_style(data::ui::CommandBarCatalog{}), "HCB-64: missing flytext stays absent");
    ui::HudFlyTextView award{"+250", 100, {320, 240}, false};
    const auto fresh = ui::hud_flytext_presentation(award, 100);
    const auto held = ui::hud_flytext_presentation(award, 130);
    const auto faded = ui::hud_flytext_presentation(award, 145);
    const auto end = ui::hud_flytext_presentation(award, 160);
    expect(fresh && fresh->text == "+250" && fresh->alpha == 255 && fresh->position.y == 240
        && held && held->alpha == 255 && near(held->position.y, 205)
        && faded && faded->alpha == 127 && near(faded->position.y, 187.5)
        && end && end->alpha == 0 && near(end->position.y, 170)
        && !ui::hud_flytext_presentation(award, 161) && !ui::hud_flytext_presentation(award, 99),
        "HCB-64: logical age moves 70 screen pixels over 60 frames, fades after 30, expires after 60");
    award.behind_camera = true;
    expect(!ui::hud_flytext_presentation(award, 100), "HCB-64: a behind-camera projection hides the feedback");
    award.behind_camera = false;
    award.text.clear();
    expect(!ui::hud_flytext_presentation(award, 100), "HCB-64: an empty caller value has no feedback");
    award.text = "+1";
    award.created_frame = UINT64_MAX - 30;
    expect(ui::hud_flytext_presentation(award, UINT64_MAX)->alpha == 255,
        "HCB-64: frame subtraction remains safe at the integer limit");
    {
        test::ui::TempTree tree("queue-timing");
        const std::array mounts{vfs::MountSpec{"base", tree.root, "data", {}}};
        for (const auto& [tint, delay] : std::array{
            std::pair{"255, 128, 128, 215", "750"}, std::pair{"12, 34, 56, 78", "125"}}) {
            test::ui::write_text(tree.root / "XML/GameConstants.xml", "<GameConstants><Right_Queue_Tint>"
                + std::string(tint) + "</Right_Queue_Tint><Encyclopedia_Delay>" + delay + "</Encyclopedia_Delay>"
                "<Encyclopedia_Min_Display_Time>1</Encyclopedia_Min_Display_Time>"
                "<Encyclopedia_Fade_Rate>4</Encyclopedia_Fade_Rate></GameConstants>");
            auto mounted = vfs::Vfs::mount(mounts);
            expect(static_cast<bool>(mounted), "queue and timing fixture mounts");
            if (!mounted) continue;
            const auto colour = ui::production_queue_tint(mounted.value());
            auto timing = ui::encyclopedia_timing(mounted.value());
            const bool modified = std::string_view(delay) == "125";
            expect(colour && *colour == (modified ? data::ui::Rgba8{12, 34, 56, 78} : data::ui::Rgba8{255, 128, 128, 215}),
                "PU-63: perturbed XML tint reaches production presentation");
            expect(timing && std::abs(timing->delay - (modified ? 0.125 : 0.75)) < 0.00001,
                "CARD-18: perturbed XML milliseconds become hover seconds");
            if (timing) {
                timing->service(5, 0.0, true);
                timing->service(5, 0.2, true);
                expect((timing->shown == 5) == modified, "CARD-18: XML delay changes hover admission");
            }
        }
        for (const auto raw : {"", "-1,2,3,4", "1,2,3,256", "1,2,3,4,5", "1,2,three,4", "1.5,2,3,4", "1,2,3,99999999999999999"}) {
            test::ui::write_text(tree.root / "XML/GameConstants.xml", "<GameConstants><Right_Queue_Tint>"
                + std::string(raw) + "</Right_Queue_Tint></GameConstants>");
            auto mounted = vfs::Vfs::mount(mounts);
            expect(mounted && !ui::production_queue_tint(mounted.value()), "malformed queue tint has no stock fallback");
        }
    }
    {
        test::ui::TempTree tree("movie-letterbox");
        const std::array mounts{vfs::MountSpec{"base", tree.root, "data", {}}};
        for (const auto& [value, valid] : std::array{
            std::pair{"0.085f", true}, std::pair{"0.12", true}, std::pair{"0", true},
            std::pair{"-0.1", false}, std::pair{"0.5", false}, std::pair{"nan", false},
            std::pair{"0.1junk", false}}) {
            test::ui::write_text(tree.root / "XML/GameConstants.xml",
                std::string("<GameConstants><Camera_FX_Manager_Letterbox_Height> ") + value
                + " </Camera_FX_Manager_Letterbox_Height></GameConstants>");
            auto mounted = vfs::Vfs::mount(mounts);
            expect(static_cast<bool>(mounted), "movie letterbox fixture mounts");
            if (!mounted) continue;
            const auto height = ui::movie_letterbox_height(mounted.value());
            expect(static_cast<bool>(height) == valid, "HCB-11c: letterbox validates the authored fraction");
            if (height && std::string_view(value) == "0.12")
                expect(near(height.value(), 0.12), "HCB-11c: a mod's letterbox height reaches presentation");
        }
    }
    {
        // BCAM-04: the bands slide in over half a second and out over half a second; each band is the
        // authored height (a fraction of the screen height) scaled by that slide.
        expect(near(ui::movie_letterbox_slide_seconds, 0.5, 1e-9), "BCAM-04: the letterbox slide lasts half a second");
        float progress = 0.0F;
        for (int frame = 0; frame < 15; ++frame) progress = ui::advance_movie_letterbox(progress, true, 1.0 / 60.0);
        expect(near(progress, 0.5), "BCAM-04: a quarter of a second in, the bands are half out");
        expect(near(ui::movie_letterbox_band_fraction(0.085F, progress), 0.0425), "HCB-11c: half out is half the authored height");
        for (int frame = 0; frame < 15; ++frame) progress = ui::advance_movie_letterbox(progress, true, 1.0 / 60.0);
        expect(near(progress, 1.0) && near(ui::movie_letterbox_band_fraction(0.085F, progress), 0.085),
               "HCB-11c: fully in, each band is the authored fraction of the height");
        progress = ui::advance_movie_letterbox(progress, true, 5.0);
        expect(near(progress, 1.0), "BCAM-04: the slide stops at fully in");
        progress = ui::advance_movie_letterbox(progress, false, 0.25);
        expect(near(progress, 0.5), "BCAM-04: the slide out takes half a second too");
        progress = ui::advance_movie_letterbox(progress, false, 1.0);
        expect(progress == 0.0F && ui::movie_letterbox_band_fraction(0.12F, progress) == 0.0F,
               "BCAM-04: out again, no band is left");
        expect(ui::advance_movie_letterbox(0.3F, true, -1.0) == 0.3F, "a negative frame time never moves the bands");
        expect(near(ui::movie_letterbox_band_fraction(0.12F, 0.5F), 0.06), "HCB-11c: a mod's height scales the same way");
    }
    {
        // legacy #6634 (HCB-75): one set of bands, two owners. A tactical script's Letter_Box_In / Letter_Box_Out and the battle
        // camera both ask for them; they are up (and the game GUI hidden) while either asks, and slide over the seconds of the
        // owner whose request changed whether they are wanted.
        const auto run = [](ui::CinematicBands& bands, const double seconds) {
            for (int frame = 0; frame < static_cast<int>(seconds * 60.0 + 0.5); ++frame) bands.advance(1.0 / 60.0);
        };
        ui::CinematicBands script;
        expect(!script.wanted() && !script.visible() && script.progress() == 0.0F, "HCB-75: no request, no bands");
        script.request_script(true, 2.0);
        expect(script.wanted() && script.script() && !script.movie(), "HCB-75: Letter_Box_In asks for the bands and the GUI is hidden at once");
        run(script, 1.0);
        expect(near(script.progress(), 0.5, 0.02), "HCB-75: Letter_Box_In(2) is half in after one second");
        run(script, 1.5);
        expect(near(script.progress(), 1.0), "HCB-75: Letter_Box_In(2) is fully in after two seconds");
        script.request_script(false, 1.0);
        expect(!script.wanted() && script.visible(), "HCB-75: Letter_Box_Out gives the GUI back at once while the bands still slide");
        run(script, 0.5);
        expect(near(script.progress(), 0.5, 0.02), "HCB-75: Letter_Box_Out(1) is half out after half a second");
        run(script, 1.0);
        expect(script.progress() == 0.0F && !script.visible(), "HCB-75: Letter_Box_Out(1) leaves no band after a second");
        script.request_script(true, 0.0);
        expect(script.progress() == 1.0F && script.wanted(), "HCB-75: Letter_Box_In(0) is fully in before the next frame");
        script.request_script(false, 0.0);
        expect(script.progress() == 0.0F && !script.visible(), "HCB-75: Letter_Box_Out(0) is fully out before the next frame");
        script.request_script(true, -1.0);
        script.request_script(true, std::numeric_limits<double>::quiet_NaN());
        script.request_script(true, std::numeric_limits<double>::infinity());
        expect(!script.wanted(), "HCB-75: a request with unusable seconds is ignored");

        // The battle camera alone keeps its half-second slide, and Escape's immediate end drops the bands at once.
        ui::CinematicBands camera;
        camera.set_movie(true);
        run(camera, 0.25);
        expect(near(camera.progress(), 0.5, 0.02) && camera.movie() && camera.wanted(), "BCAM-04: the camera still slides in over half a second");
        camera.set_movie(false, true);
        expect(camera.progress() == 0.0F && !camera.visible(), "BCAM-04: an immediate end of the camera drops the bands at once");

        // Overlap: a script lowers while the camera is running, and the camera ends while a script's letterbox is up.
        ui::CinematicBands both;
        both.set_movie(true);
        run(both, 1.0);
        both.request_script(true, 3.0);
        expect(near(both.progress(), 1.0) && both.slide_seconds() == ui::movie_letterbox_slide_seconds,
            "overlap: a script asking while the camera has the bands up changes nothing");
        both.request_script(false, 0.0);
        expect(both.progress() == 1.0F && both.wanted() && both.movie(), "overlap: Letter_Box_Out(0) during a camera shot leaves the bands and hides the GUI");
        both.request_script(true, 0.0);
        both.set_movie(false, true);
        expect(both.progress() == 1.0F && both.wanted(), "overlap: the camera ending (even immediately) leaves a script's letterbox up");
        both.set_movie(true);
        both.set_movie(false);
        expect(both.progress() == 1.0F && both.wanted() && both.script(), "overlap: a later camera shot does not take the script's letterbox away");
        both.request_script(false, 0.5);
        expect(!both.wanted() && both.visible() && both.slide_seconds() == 0.5, "overlap: the script's Out then lowers over the script's seconds");
        run(both, 0.6);
        expect(both.progress() == 0.0F, "overlap: and the bands are gone when it ends");

        // TSC-16: a script that ends a cinematic takes the bands off whoever asked for them, over half a second.
        for (const bool camera_too : {false, true}) {
            ui::CinematicBands ended;
            ended.request_script(true, 0.0);
            if (camera_too) ended.set_movie(true);
            ended.set_movie(false); // the camera goes first, as the viewer ends it
            ended.release(ui::movie_letterbox_slide_seconds);
            expect(!ended.wanted() && !ended.script() && ended.progress() == 1.0F, "TSC-16: the GUI is back at once and the bands still stand");
            run(ended, 0.25);
            expect(near(ended.progress(), 0.5, 0.02), "TSC-16: the bands are half out after a quarter second");
            run(ended, 0.27);
            expect(ended.progress() == 0.0F && !ended.visible(), "TSC-16: and gone after half a second");
        }
        ui::CinematicBands paused;
        paused.request_script(true, 0.0);
        paused.release(0.0);
        expect(!paused.visible(), "TSC-16: a release at once leaves no band");
        ui::CinematicBands leaving;
        leaving.request_script(true, 0.0);
        leaving.request_script(false, 2.0);
        leaving.release(0.5);
        expect(leaving.slide_seconds() == 2.0 && leaving.progress() == 1.0F, "TSC-16: bands already on their way out keep their slide");
        ui::CinematicBands again;
        again.request_script(true, 0.0);
        again.release(0.5);
        again.request_script(true, 0.0);
        expect(again.wanted() && again.progress() == 1.0F, "TSC-16: a Letter_Box_In after the end puts the bands back");
    }
    {
        // TSC-11: a tactical script's screen fade. Fade_Screen_Out(t) goes clear to opaque over t seconds, Fade_Screen_In(t) opaque
        // to clear, Fade_On / Fade_Off are at once, a zero time ends at once, and the state stays until the next call.
        ui::ScreenFade fade;
        expect(!fade.visible() && fade.opacity() == 0.0F && !fade.active(), "TSC-11: a screen starts clear");
        fade.fade_out(2.0);
        expect(fade.active() && fade.opacity() == 0.0F, "TSC-11: Fade_Screen_Out starts from clear");
        fade.advance(1.0);
        expect(near(fade.opacity(), 0.5) && fade.visible(), "TSC-11: half the time is half black");
        fade.advance(0.5);
        expect(near(fade.opacity(), 0.75), "TSC-11: the fade is linear in time");
        fade.advance(5.0);
        expect(fade.opacity() == 1.0F && !fade.active(), "TSC-11: the fade ends opaque and stays");
        fade.advance(1.0);
        expect(fade.opacity() == 1.0F, "TSC-11: a faded-out screen stays black until the script says otherwise");
        fade.fade_in(1.0);
        expect(fade.opacity() == 1.0F && fade.active(), "TSC-11: Fade_Screen_In starts from black");
        fade.advance(0.25);
        expect(near(fade.opacity(), 0.75), "TSC-11: and lightens linearly");
        fade.advance(1.0);
        expect(fade.opacity() == 0.0F && !fade.visible() && !fade.active(), "TSC-11: it ends clear");
        fade.on();
        expect(fade.opacity() == 1.0F && !fade.active(), "TSC-11: Fade_On is black at once");
        fade.off();
        expect(fade.opacity() == 0.0F && !fade.visible(), "TSC-11: Fade_Off is clear at once");
        fade.fade_in(0.0);
        expect(fade.opacity() == 0.0F && !fade.active(), "TSC-11: Fade_Screen_In(0) is clear at once");
        fade.fade_out(0.0);
        expect(fade.opacity() == 1.0F && !fade.active(), "TSC-11: Fade_Screen_Out(0) is black at once");
        fade.fade_in(2.0);
        fade.advance(1.0);
        fade.fade_out(1.0);
        expect(fade.opacity() == 0.0F && fade.active(), "TSC-11: a new fade restarts from its own end (the original clears or blackens first)");
        fade.fade_in(-1.0);
        expect(fade.opacity() == 0.0F && !fade.active(), "TSC-11: a negative time is at once");
    }
    {
        test::ui::TempTree tree("beacon-delay");
        const std::array mounts{vfs::MountSpec{"base", tree.root, "data", {}}};
        for (const auto& [value, valid] : std::array{
            std::pair{"5000", true}, std::pair{"1200", true}, std::pair{"0", true},
            std::pair{"-1", false}, std::pair{"nan", false}, std::pair{"5000ms", false}}) {
            test::ui::write_text(tree.root / "XML/GameConstants.xml",
                std::string("<GameConstants><BeaconPlaceDelay> ") + value + " </BeaconPlaceDelay></GameConstants>");
            auto mounted = vfs::Vfs::mount(mounts);
            expect(static_cast<bool>(mounted), "beacon delay fixture mounts");
            if (!mounted) continue;
            const auto delay = ui::beacon_place_delay(mounted.value());
            expect(delay.has_value() == valid, "HCB-12a: beacon delay validates authored milliseconds");
            if (delay && std::string_view(value) == "1200")
                expect(near(*delay, 1.2), "HCB-12a: a mod's beacon delay reaches presentation in seconds");
        }
    }
    const auto tech_shell = ui::hud_shell(synthetic_shell(), synthetic_catalog(), ui::HudFaction::rebel);
    expect(tech_shell.tactical_tech && tech_shell.tactical_tech->text.face == "Arial Bold"
        && tech_shell.tactical_tech->text.point_size == 8 && tech_shell.tactical_tech->left_justified
        && tech_shell.tactical_tech->origin.x == 64 && tech_shell.tactical_tech->text_offset.y == -2,
        "HCB-61: tactical tech uses authored font, origin, offset and left justification");
    expect(ui::tactical_tech_text("Technologie", {4, false, false, true}) == "Technologie 4",
        "HCB-61: campaign tech uses the supplied localized label and displayed level");
    expect(ui::tactical_tech_text("Tech", {3, false, true, true}).empty(),
        "HCB-61: multiplayer space hides tech");
    expect(ui::tactical_tech_text("Tech", {3, true, false, true}).empty(),
        "HCB-61: Consortium campaign hides tech");
    expect(ui::tactical_tech_text("Tech", {3, true, true, false}) == "Tech 3",
        "HCB-61: multiplayer land retains tech for Consortium");
    expect(tech_shell.reinforcement_counter && tech_shell.garrison_respawn_counter
        && tech_shell.reinforcement_counter->button.normal == "reinforce.tga"
        && tech_shell.reinforcement_counter->button.blank == "dark.tga"
        && tech_shell.reinforcement_counter->build == "timer.tga"
        && near(tech_shell.reinforcement_counter->button.scale, 0.6)
        && tech_shell.reinforcement_counter->colour.a == 40
        && tech_shell.garrison_respawn_counter->button.normal == "garrison.tga"
        && near(tech_shell.garrison_respawn_counter->button.scale, 0.9),
        "HCB-62: independent timer art is authored without any shell or unit-card anchor");
    expect(!ui::hud_timer_style(synthetic_catalog(), "unknown")
        && !ui::hud_timer_style(synthetic_catalog(), "s_select_00"),
        "HCB-62: missing components and shell-bound cards are not timer styles");
    // WSL-29 (#1756): one ready cue for each countdown that reaches its deadline.
    ui::GarrisonReadyCue ready;
    expect(!ready.service(99, std::nullopt), "no countdown gives no cue: a partial loss never starts one");
    expect(!ready.service(100, 700) && !ready.service(699, 700), "a running countdown is silent");
    expect(ready.service(700, std::nullopt), "the countdown that ran out gives the cue");
    expect(!ready.service(701, std::nullopt) && !ready.service(900, std::nullopt), "once only");
    expect(!ready.service(1000, 1600) && ready.service(1700, 2300), "a frame that skips past a deadline still gives its cue");
    expect(!ready.service(1800, std::nullopt), "a countdown dropped before its deadline gives none");
    expect(ui::hud_timer_progress(100, 700, 600) == 0.0
        && ui::hud_timer_progress(400, 700, 600) == 0.5
        && !ui::hud_timer_progress(700, 700, 600)
        && !ui::hud_timer_progress(800, 700, 600)
        && !ui::hud_timer_progress(1, std::nullopt, 600)
        && !ui::hud_timer_progress(1, 2, 0),
        "WSL-29: timer progress starts at zero and disappears at expiry, absent wait or zero delay");
    expect(ui::hud_timer_progress(0, UINT64_MAX, 600) == 0.0,
        "HCB-62: a future deadline clamps without unsigned underflow");
    ui::EncyclopediaTiming timing{0.75, 1.0, 4.0};
    timing.service(5, 0.0, true);
    timing.service(5, 0.74, true);
    expect(timing.shown == 0, "encyclopedia waits for the complete hover delay");
    timing.service(5, 0.01, true);
    expect(timing.shown == 5 && timing.alpha > 0, "encyclopedia admits the delayed candidate");
    timing.service(5, 0.25, true);
    expect(timing.alpha == 1, "encyclopedia fades in at the authored rate");
    timing.service(0, 0.25, true);
    expect(timing.shown == 5, "encyclopedia keeps its minimum display time after hover leaves");
    timing.service(0, 1.0, false);
    expect(timing.shown == 0 && timing.alpha == 0, "an unadmitted candidate cannot restart the popup");
    timing = {0.75, 1.0, 4.0};
    timing.service(5, 0, true);
    timing.service(5, 0.5, true);
    timing.service(6, 0.5, true);
    expect(timing.candidate == 6 && timing.hovered_seconds == 0 && timing.shown == 0,
           "switching hover identities discards the previous candidate's delay");
    timing.service(6, 0.5, true);
    expect(timing.shown == 0, "the replacement candidate waits for its own full delay");
    timing.service(6, 0.25, true);
    expect(timing.shown == 6 && timing.remaining == 1 && timing.alpha == 1,
           "the replacement candidate starts its own minimum display time");
    timing.service(7, 0.25, true);
    expect(timing.candidate == 7 && timing.hovered_seconds == 0 && timing.shown == 6,
           "a new hover identity keeps the displayed popup while restarting admission");
    timing.service(7, 0.5, true);
    expect(timing.shown == 6 && timing.alpha == 1, "the old popup remains during the new hover delay");
    timing.service(7, 0.25, true);
    expect(timing.shown == 7 && timing.remaining == 1 && timing.alpha == 1,
           "switching the displayed popup restarts its minimum time and fade");
    timing.service(7, 0.5, false);
    expect(timing.candidate == 0 && timing.shown == 7 && timing.alpha == 1,
           "disabled admission clears the candidate but retains minimum display");
    timing.service(7, 0.375, false);
    expect(timing.shown == 7 && timing.alpha == 1, "the popup holds until its minimum expires");
    timing.service(7, 0.125, false);
    expect(timing.shown == 7 && timing.remaining == 0 && timing.alpha == 0.5,
           "disabled admission fades the old popup at the authored rate");
    timing.service(7, 0.125, false);
    expect(timing.shown == 0 && timing.alpha == 0, "fade completion clears the displayed identity");
    timing.service(7, 0.5, true);
    expect(timing.candidate == 7 && timing.hovered_seconds == 0 && timing.shown == 0,
           "reenabling admission starts a fresh hover delay");
    timing.service(7, 0.5, true);
    expect(timing.shown == 0, "disabled elapsed time does not count toward admission");
    timing.service(7, 0.25, true);
    expect(timing.shown == 7 && timing.alpha == 1, "the readmitted identity appears after its own delay");
    const auto special = ui::hud_shell(synthetic_shell(), synthetic_catalog(), ui::HudFaction::rebel).special_weapon;
    expect(special && special->button.alternates == std::vector<std::string>{"ion.tga", "hyper.tga", "plasma.tga"}
        && special->build == "dial.tga" && special->button.rect.width == 30,
        "WSW-28/29: special slot retains authored faction icons, dial and hit rectangle");
    for (const auto faction : {ui::HudFaction::rebel, ui::HudFaction::empire, ui::HudFaction::underworld}) {
        const auto shell = ui::hud_shell(synthetic_shell(), synthetic_catalog(), faction);
        const auto expected = faction == ui::HudFaction::rebel ? "ion.tga"
            : faction == ui::HudFaction::empire ? "hyper.tga" : "plasma.tga";
        expect(shell.special_weapon && ui::special_weapon_icon(shell.special_weapon->button, faction) == expected,
               "WSW-28: each faction selects its authored HUD alternate, independently of enum order");
    }
    ui::HudShellButton partial;
    partial.normal = "weapon-build-icon.tga";
    partial.alternates = {"custom-ion.tga", "custom-hyper.tga"};
    expect(ui::special_weapon_icon(partial, ui::HudFaction::rebel) == "custom-ion.tga"
        && ui::special_weapon_icon(partial, ui::HudFaction::empire) == "custom-hyper.tga"
        && ui::special_weapon_icon(partial, ui::HudFaction::underworld).empty(),
        "WSW-28: custom alternates retain their identity; missing slots do not use the build icon");
    partial.alternates.clear();
    expect(ui::special_weapon_icon(partial, ui::HudFaction::rebel).empty(),
           "WSW-28: absent HUD alternates stay absent");
    retreat_button();
    deathstar_switch();
    objective_panel_model();
    shell_parts();
    organize_shell_alternates();
    allegiance_emblem_indices();
    shell_layout();
    planet_names();
    squadron_icon_resolution();
    reinforcement_panes();
    production_fonts();
    corpus();
    organize_corpus();
}
