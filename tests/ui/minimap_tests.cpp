// #455: the tactical minimap's model (docs/behaviour/foc-minimap.md). Settings, the world square,
// point mapping, blips (visibility, colour, size, facing, order), the camera guide and the fog
// layer's row-by-row update. The Godot half (drawing, the pointer) runs in the viewer
// (tests/presentation/renderer/test_tactical_hud.py and test_battle_input.py).

#include "eawr/presentation/camera/controller.hpp"
#include "eawr/presentation/ui/minimap.hpp"
#include "eawr/presentation/ui/faction_colour.hpp"
#include "eawr/presentation/ui/flash_wave.hpp"
#include "eawr/presentation/ui/radar_event_pool.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/ui/battle_messages.hpp"
#include "eawr/presentation/space/fog_field.hpp"
#include "eawr/presentation/space/snapshot_index.hpp"
#include "ui_test_support.hpp"
#include "minimap_legacy_footprint.hpp"
#include "../../apps/viewer/src/land_minimap.hpp"
#include "../../apps/viewer/src/minimap_frame.hpp"
#include "../../apps/viewer/src/minimap_squadrons.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace eawr;
namespace ui = presentation::ui;
using test::ui::expect;

[[nodiscard]] bool near(const double a, const double b, const double tolerance = 1e-9) { return std::abs(a - b) <= tolerance; }

data::XmlAttribute attribute(std::string name, std::string value) {
    data::XmlAttribute result;
    result.name = std::move(name);
    result.value = std::move(value);
    return result;
}

data::XmlNode tag(std::string name, std::string text) {
    data::XmlNode node;
    node.name = std::move(name);
    node.raw_text = std::move(text);
    return node;
}

// MM-01, MM-05.
void test_settings() {
    data::XmlNode settings = tag("RadarMapSettings", "");
    settings.children = {tag("Space_Backdrop_Texture_Name", "i_radar_map_grid.tga"),
                         tag("Space_FOW_Color", "25, 66, 120, 100 "), tag("Space_Is_Guide_Rectangle", "No"),
                         tag("Space_Asteroid_Field_Color", "103, 130, 139, 127"),
                         tag("Space_Asteroid_Field_Border_Color", "174, 171, 200, 127")};
    data::XmlNode space_colour = tag("Color", "12, 30, 51, 255");
    space_colour.attributes.push_back(attribute("name", "space"));
    data::XmlNode dirt_colour = tag("Color", "0, 0, 0, 0");
    dirt_colour.attributes.push_back(attribute("name", "dirt"));
    settings.children.push_back(space_colour);
    settings.children.push_back(dirt_colour);
    data::XmlNode radar = tag("RadarMap", "");
    radar.children = {settings};
    radar.children.front().children.push_back(tag("Land_Backdrop_Texture_Name", "mod_grid.tga"));
    radar.children.front().children.push_back(tag("Land_FOW_Color", "4, 8, 12, 144"));
    radar.children.front().children.push_back(tag("Land_Is_Guide_Rectangle", "Yes"));
    // MM-20: passability colours by environment, over the Default entry.
    const auto entry = [](std::string name, std::vector<std::pair<std::string, std::string>> colours) {
        data::XmlNode node = tag("Passability_Color_Settings", "");
        node.attributes.push_back(attribute("name", std::move(name)));
        for (auto& [key, value] : colours) {
            data::XmlNode child = tag("Color", std::move(value));
            child.attributes.push_back(attribute("name", key));
            node.children.push_back(std::move(child));
        }
        return node;
    };
    radar.children.front().children.push_back(
        entry("Temperate", {{"passability_clear", "152,203,95,255"}, {"passability_impassable", "43,105,33,255"}}));
    radar.children.front().children.push_back(
        entry("Default", {{"passability_clear", "228,228,228,255"}, {"passability_steep", "124,124,124,255"}}));
    data::XmlNode constants = tag("GameConstants", "");
    constants.children = {tag("Radar_Colorize_Selected_Units", "Yes"), tag("Radar_Selected_Units_Color", "209, 255, 209, 255"),
                          tag("Nebula_Effect_Color", "255, 255, 255, 64"),
                          tag("Radar_Colorize_Multiplayer_Enemy", "Yes"), tag("Radar_Multiplayer_Enemy_Color", "1, 2, 3, 255")};
    const ui::MinimapSettings read = ui::minimap_settings(&radar, &constants);
    const auto land = ui::minimap_settings(&radar, &constants, nullptr, true);
    expect(land.land && land.backdrop == "mod_grid.tga" && land.fog == data::ui::Rgba8{4, 8, 12, 144}
        && land.guide_rectangle, "land selects its own authored backdrop, fog and guide");
    const auto temperate = ui::minimap_passability(land, 0);
    expect(temperate.clear == data::ui::Rgba8{152, 203, 95, 255} && temperate.impassable == data::ui::Rgba8{43, 105, 33, 255}
        && temperate.steep == data::ui::Rgba8{124, 124, 124, 255} && temperate.water == data::ui::Rgba8{0, 0, 0, 255},
        "an environment overrides the Default entry; an unnamed colour is black");
    expect(ui::minimap_passability(land, 1).clear == data::ui::Rgba8{228, 228, 228, 255}
        && ui::minimap_passability(land, -1) == ui::minimap_passability(land, 7),
        "an environment without an entry takes Default");
    expect(read.diagnostics.empty(), "the FoC settings parse without warnings");
    expect(read.backdrop == "i_radar_map_grid.tga" && read.fog == data::ui::Rgba8{25, 66, 120, 100} && !read.guide_rectangle,
           "MM-01 space backdrop, fog colour and trapezoid guide");
    expect(read.colorize_enemy && read.enemy == data::ui::Rgba8{1, 2, 3, 255}, "Radar_*_Multiplayer_Enemy tags are read");
    expect(read.colorize_selected && read.selected == data::ui::Rgba8{209, 255, 209, 255}, "MM-05 selected colour");
    expect(read.background == data::ui::Rgba8{12, 30, 51, 255}, "MM-14: the space colour fills the background");
    // Missing singleton colours diagnose while preserving the same FoC default.
    for (const auto name : {"Space_FOW_Color", "Space_Asteroid_Field_Color", "Space_Asteroid_Field_Border_Color",
                           "Radar_Selected_Units_Color", "Nebula_Effect_Color", "Radar_Multiplayer_Enemy_Color"}) {
        auto missing_radar = radar;
        auto missing_constants = constants;
        std::erase_if(missing_radar.children[0].children, [&](const auto& child) { return child.name == name; });
        std::erase_if(missing_constants.children, [&](const auto& child) { return child.name == name; });
        const auto absent = ui::minimap_settings(&missing_radar, &missing_constants);
        expect(absent.diagnostics.size() == 1 && absent.diagnostics.front().code == "EAWR-UI-0330"
                   && absent.diagnostics.front().message.find(name) != std::string::npos,
               "each missing minimap singleton colour is diagnosed");
        expect(absent.fog == read.fog && absent.field == read.field && absent.field_border == read.field_border
                   && absent.selected == read.selected && absent.nebula == read.nebula,
               "missing colours keep the unchanged FoC defaults");
    }
    data::XmlNode broken_settings = tag("RadarMapSettings", "");
    broken_settings.children = {tag("Space_FOW_Color", "blue"), tag("Space_Is_Guide_Rectangle", "Yes")};
    data::XmlNode broken = tag("RadarMap", "");
    broken.children = {broken_settings};
    const ui::MinimapSettings fallback = ui::minimap_settings(&broken, nullptr);
    expect(fallback.fog == data::ui::Rgba8{25, 66, 120, 100} && fallback.guide_rectangle && fallback.diagnostics.size() == 6,
           "malformed and missing colours keep FoC defaults with warnings; a rectangle guide is read");
    const ui::MinimapSettings missing = ui::minimap_settings(nullptr, nullptr);
    expect(missing.backdrop == "i_radar_map_grid.tga" && missing.colorize_selected, "missing files keep FoC's values");
    expect(missing.diagnostics.size() == 6, "missing roots diagnose all singleton colour fallbacks");

    // MM-07: owners without a lobby colour take their faction's Factions.xml colour.
    data::XmlNode factions = tag("Factions", "");
    for (const auto& [name, value] : std::vector<std::pair<std::string, std::string>>{
             {"Neutral", "100, 100, 100, 255"}, {"Pirates", "255, 128, 0, 255"}, {"Broken", "orange"}}) {
        data::XmlNode faction = tag("Faction", "");
        faction.attributes.push_back(attribute("Name", name));
        faction.children = {tag("Color", value)};
        factions.children.push_back(faction);
    }
    const ui::MinimapSettings coloured = ui::minimap_settings(nullptr, nullptr, &factions);
    expect(ui::faction_colour(coloured, "PIRATES") == data::ui::Rgba8{255, 128, 0, 255}
               && ui::faction_colour(coloured, "Neutral") == data::ui::Rgba8{100, 100, 100, 255},
           "MM-07: faction colours by name, in any case");
    expect(!ui::faction_colour(coloured, "Broken") && !ui::faction_colour(coloured, "Hutts"),
           "a faction without a readable colour has none");
    expect(ui::neutral_fog_colour(coloured) == std::array<float, 3>{100 / 255.0F, 100 / 255.0F, 100 / 255.0F},
           "FW-30: a capture point's fog copy takes the neutral faction's authored colour");
    expect(!ui::neutral_fog_colour(missing), "FW-30: without an authored neutral colour the copy has none");
}

// Legacy #9305, WGUI-187: the simplified-faction-colours resolver and the tactical drag-select box colour.
void test_third_faction(const ui::MinimapSettings& settings) {
    namespace t = sim::tactical;
    const std::vector<t::SnapshotPlayer> players{{1, 1}, {2, 2}, {9, 3}};
    t::TacticalInstance planet, gun, contact;
    planet.entity_id = 10;
    planet.owner = gun.owner = 1;
    planet.team = gun.team = 1;
    planet.planetary_weapon.emplace();
    planet.planetary_weapon->valid_targets = 1;
    gun.entity_id = 20;
    gun.target_stealth = true;
    auto weapon = std::make_shared<t::WeaponProfile>();
    weapon->hardpoint = 0;
    weapon->requires_manual_target = true;
    weapon->range = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
    weapon->shot.emplace();
    auto& manual = gun.manual_weapons.emplace_back();
    manual.available = true;
    manual.admission_profile = weapon;
    contact.entity_id = 30;
    contact.owner = 9;
    contact.team = 3;
    contact.category_bits = 1;
    contact.visible_to = 1;
    contact.stealth_invisible = true;

    const auto check = [&](bool campaign, bool ally, bool enemy) {
        t::CombatTable combat;
        // The third faction always sees us as hostile, even when we consider it an ally.
        if (campaign) combat.campaign_relations = {{1, 4, ally ? 4U : 0U, enemy ? 4U : 0U}, {2}, {4, 1, 0, 1}};
        const auto stances = t::TacticalSnapshot::publish_stances(combat, nullptr);
        auto snapshot = std::make_shared<const t::TacticalSnapshot>(t::TacticalSnapshot{
            0, players, {planet, gun, contact}, {},
            {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {},
            {{1, 11}, {9, 12}}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, stances});
        expect(t::TacticalSnapshot::publish_stances(combat, snapshot.get()) == stances,
            "unchanged published relations share storage");
        expect(snapshot->relations().hostile(1, 9) == enemy && snapshot->relations().allied(1, 9) == ally
            && snapshot->relations().hostile(9, 1), "the contact uses the viewer's direction");
        const auto beacons = snapshot->visible_beacons(1);
        expect(beacons.size() == (ally ? 2U : 1U) && snapshot->visible_beacons(9).size() == 1,
            "only the observer who considers the other player allied sees both beacons");
        presentation::space::SnapshotIndex index;
        index.refresh(snapshot, 1);
        const std::vector<sim::EntityId> visible = enemy ? std::vector<sim::EntityId>{} : std::vector<sim::EntityId>{30};
        expect(snapshot->visible_entities(1) == visible && index.visible() == visible,
            "only hostile cloaked contacts disappear from both visibility readers");
        const auto planetary = t::manual_special_fire_admission(*snapshot, 10, 30, false);
        const auto ordinary = t::manual_special_fire_admission(*snapshot, 20, 30, false);
        expect(planetary && planetary.value().has_value() == !ally && ordinary && ordinary.value().has_value() == enemy,
            "the planetary cursor permits neutrals but the manual gun requires hostility");

        ui::TacticalColourInput input{settings, "Empire", "Rebel", campaign, false, true};
        input.apply_relations(*snapshot, 1, 9);
        ui::MinimapUnit live;
        ui::MinimapMemory memory;
        live.owner_colour = memory.owner_colour = {7, 8, 9, 255};
        const auto expected = campaign && enemy ? *settings.enemy_colour : live.owner_colour;
        expect(ui::tactical_radar_unit(live, input).owner_colour == expected
            && ui::tactical_radar_memory(memory, input).owner_colour == expected,
            "only a campaign enemy takes the simplified enemy colour on live and remembered radar");
    };
    check(true, false, false);
    check(true, false, true);
    check(true, true, false);
    check(false, false, true);
}

void test_faction_colour_resolver() {
    using Role = ui::FactionColourRole;
    expect(ui::faction_colour_role("Rebel", "Rebel", true, false) == Role::ordinary
               && ui::faction_colour_role("Rebel", "", true, true) == Role::ordinary,
           "WGUI-187: no option (or no controllable local player) leaves the ordinary colour");
    expect(ui::faction_colour_role("REBEL", "rebel", true, true) == Role::player
               && ui::faction_colour_role("Empire", "Rebel", true, true) == Role::enemy
               && ui::faction_colour_role("Neutral", "Rebel", true, true) == Role::ordinary
               && ui::faction_colour_role("Pirates", "Rebel", false, true) == Role::ordinary,
           "WGUI-187: local faction player colour, other playable factions enemy colour, neutral and non-playable ordinary");

    data::XmlNode factions = tag("Factions", "");
    for (const auto& [name, colour, playable] : std::vector<std::tuple<std::string, std::string, std::string>>{
             {"Rebel", "20, 30, 40, 255", "Yes"}, {"Empire", "50, 60, 70, 255", "Yes"},
             {"Neutral", "100, 100, 100, 255", "No"}, {"Pirates", "255, 128, 0, 255", "No"}}) {
        data::XmlNode faction = tag("Faction", "");
        faction.attributes.push_back(attribute("Name", name));
        faction.children = {tag("Color", colour), tag("Is_Playable", playable)};
        factions.children.push_back(faction);
    }
    data::XmlNode constants = tag("GameConstants", "");
    constants.children = {tag("Player_Color", "50, 209, 63, 255"), tag("Enemy_Color", "239, 9, 9, 255"),
                          tag("Use_Neutral_UI_Color", "false"), tag("Neutral_UI_Color", "150, 150, 150, 255")};
    const ui::MinimapSettings read = ui::minimap_settings(nullptr, &constants, &factions);
    // A diagnostic's message starts with the tag it is about.
    expect(std::none_of(read.diagnostics.begin(), read.diagnostics.end(), [](const auto& diagnostic) {
               return diagnostic.message.starts_with("Player_Color") || diagnostic.message.starts_with("Enemy_Color")
                      || diagnostic.message.starts_with("Neutral_UI_Color") || diagnostic.message.starts_with("Use_Neutral_UI_Color");
           }) && read.player_colour == data::ui::Rgba8{50, 209, 63, 255}
               && read.enemy_colour == data::ui::Rgba8{239, 9, 9, 255} && !read.use_neutral_ui
               && read.neutral_ui == data::ui::Rgba8{150, 150, 150, 255},
           "Player_Color, Enemy_Color and the neutral UI colour are read from GameConstants");
    const auto own = [&](const char* faction) { return ui::faction_colour(read, faction); };
    expect(ui::resolved_faction_colour(read, "Rebel", "Rebel", false) == own("Rebel")
               && ui::resolved_faction_colour(read, "Empire", "Rebel", false) == own("Empire"),
           "WGUI-187: the option off keeps every faction's own colour");
    expect(ui::resolved_faction_colour(read, "Rebel", "Rebel", true) == read.player_colour
               && ui::resolved_faction_colour(read, "Empire", "Rebel", true) == read.enemy_colour
               && ui::resolved_faction_colour(read, "Neutral", "Rebel", true) == own("Neutral")
               && ui::resolved_faction_colour(read, "Pirates", "Rebel", true) == own("Pirates"),
           "WGUI-187: the option on swaps in the GameConstants colours for the local and the other playable factions");
    expect(!ui::resolved_faction_colour(read, "Hutts", "Rebel", true), "an unknown faction has no colour");
    expect(ui::campaign_tactical_colour(read, "Rebel", "Rebel", true, false, true) == read.player_colour
               && ui::campaign_tactical_colour(read, "Empire", "Rebel", true, false, true) == read.enemy_colour
               && ui::campaign_tactical_colour(read, "Pirates", "Rebel", true, false, true) == own("Pirates")
               && ui::campaign_tactical_colour(read, "Neutral", "Rebel", true, false, true) == own("Neutral"),
           "campaign tactical colours use the faction resolver");
    expect(!ui::campaign_tactical_colour(read, "Rebel", "Rebel", true, false, false)
               && !ui::campaign_tactical_colour(read, "Rebel", "Rebel", false, false, true)
               && !ui::campaign_tactical_colour(read, "Rebel", "Rebel", true, true, true)
               && !ui::campaign_tactical_colour(read, "Rebel", "", true, false, true),
           "option off, skirmish, multiplayer and observers preserve their existing tactical colours");
    const data::ui::Rgba8 fallback{11, 22, 33, 255};
    const auto extents = ui::minimap_extents(-100, 100, -100, 100);
    ui::MinimapTypeLooks radar_type;
    radar_type.visible = true;
    const auto looks = [&](std::string_view) -> const ui::MinimapTypeLooks& { return radar_type; };
    for (const bool campaign : {false, true}) for (const bool simplified : {false, true}) {
        for (const auto& [faction, enabled] : std::vector<std::pair<std::string, data::ui::Rgba8>>{
                 {"Rebel", *read.player_colour}, {"Empire", *read.enemy_colour}, {"Pirates", *own("Pirates")}}) {
            const ui::TacticalColourInput input{read, faction, "Rebel", campaign, false, simplified};
            const auto expected = campaign && simplified ? enabled : fallback;
            ui::MinimapUnit live;
            live.id = 42;
            live.owner_colour = fallback;
            live = ui::tactical_radar_unit(std::move(live), input);
            ui::MinimapMemory memory;
            memory.id = live.id;
            memory.owner_colour = fallback;
            memory.previously_revealed = memory.retained_model = true;
            memory = ui::tactical_radar_memory(std::move(memory), input);
            const auto live_blips = ui::minimap_blips(std::span(&live, 1), looks, extents, read);
            const auto memory_blips = ui::minimap_blips({}, looks, extents, read, std::span(&memory, 1));
            expect(live_blips.size() == 1 && memory_blips.size() == 1
                && live_blips.front().colour == expected && memory_blips.front().colour == expected
                && memory_blips.front().remembered, "tactical live and remembered radar use the row colour");
            expect(ui::tactical_capture_endpoint(fallback, input) == expected,
                "tactical capture endpoint uses its owner's row colour");
            expect(ui::tactical_world_icon({11,22,33}, input) == std::array<std::uint8_t, 3>{expected.r, expected.g, expected.b},
                "tactical world icon uses its owner's row colour");
        }
    }
    test_third_faction(read);
    const ui::TacticalColourInput local{read, "Rebel", "Rebel", true, false, true};
    const ui::TacticalColourInput enemy{read, "Empire", "Rebel", true, false, true};
    ui::MinimapUnit changing;
    changing.owner_colour = fallback;
    changing.capture = ui::MinimapCaptureColour{false, ui::tactical_capture_endpoint(fallback, enemy),
        ui::tactical_capture_endpoint(fallback, local), 0.0};
    changing = ui::tactical_radar_unit(std::move(changing), enemy);
    auto draw = [&](const ui::MinimapSettings& settings) { return ui::minimap_blips(std::span(&changing, 1), looks, extents, settings); };
    expect(draw(read).front().colour == *read.enemy_colour, "capture starts with old owner's colour");
    changing.capture->progress = 1.0;
    expect(draw(read).front().colour == *read.player_colour, "capture ends with new owner's colour");
    changing.capture->raw_local_fog = true;
    expect(draw(read).front().colour == ui::neutral_faction_colour(read), "fog still masks capture ownership");
    changing.capture.reset();
    auto overrides = read;
    overrides.colorize_enemy = overrides.colorize_selected = true;
    changing.hostile = true;
    expect(draw(overrides).front().colour == overrides.enemy, "enemy override follows campaign colour");
    changing.selected = true;
    expect(draw(overrides).front().colour == overrides.selected, "selection overrides enemy and campaign colours");
    // The drag box: the local faction's resolved colour, or Neutral_UI_Color while Use_Neutral_UI_Color is on.
    expect(ui::select_box_colour(read, "Rebel", false) == own("Rebel")
               && ui::select_box_colour(read, "Rebel", true) == read.player_colour,
           "the drag box takes the local faction's resolved colour");
    data::XmlNode neutral_constants = constants;
    neutral_constants.children[2] = tag("Use_Neutral_UI_Color", "true");
    const ui::MinimapSettings neutral = ui::minimap_settings(nullptr, &neutral_constants, &factions);
    expect(ui::select_box_colour(neutral, "Rebel", false) == data::ui::Rgba8{150, 150, 150, 255}
               && ui::select_box_colour(neutral, "Rebel", true) == data::ui::Rgba8{150, 150, 150, 255},
           "Use_Neutral_UI_Color replaces the faction colour, option on or off");
    for (const bool malformed : {false, true}) {
        auto missing = neutral_constants;
        missing.children.pop_back();
        if (malformed) missing.children.push_back(tag("Neutral_UI_Color", "not a colour"));
        const auto invalid = ui::minimap_settings(nullptr, &missing, &factions);
        expect(!invalid.neutral_ui && !ui::select_box_colour(invalid, "Rebel", true)
                   && std::any_of(invalid.diagnostics.begin(), invalid.diagnostics.end(), [](const auto& diagnostic) {
                       return diagnostic.message.starts_with("Neutral_UI_Color");
                   }), "missing or malformed Neutral_UI_Color emits a diagnostic and supplies no invented colour");
    }
    // Absent GameConstants colours keep the ordinary faction colour.
    const ui::MinimapSettings bare = ui::minimap_settings(nullptr, nullptr, &factions);
    expect(ui::resolved_faction_colour(bare, "Rebel", "Rebel", true) == ui::faction_colour(bare, "Rebel"),
           "without Player_Color the local faction keeps its ordinary colour");
}

void test_faction_registry() {
    test::ui::TempTree tree("radar-factions");
    test::ui::write_text(tree.root / "XML/RadarMap.xml", "<RadarMap><RadarMapSettings><Space_FOW_Color>25,66,120,100</Space_FOW_Color>"
        "<Space_Asteroid_Field_Color>103,130,139,127</Space_Asteroid_Field_Color>"
        "<Space_Asteroid_Field_Border_Color>174,171,200,127</Space_Asteroid_Field_Border_Color></RadarMapSettings></RadarMap>");
    test::ui::write_text(tree.root / "XML/GameConstants.xml", "<GameConstants><Nebula_Effect_Color>255,255,255,64</Nebula_Effect_Color>"
        "<Radar_Selected_Units_Color>209,255,209,255</Radar_Selected_Units_Color>"
        "<Radar_Multiplayer_Enemy_Color>255,0,0</Radar_Multiplayer_Enemy_Color></GameConstants>");
    test::ui::write_text(tree.root / "XML/FactionFiles.xml",
        "<Faction_Files><File>Factions.xml</File><File>Data/XML/extra.xml</File></Faction_Files>");
    test::ui::write_text(tree.root / "XML/Factions.xml", R"xml(<Factions>
<Faction Name="Neutral"><Color>100,100,100,255</Color></Faction>
<Faction Name="Pirates"><Color>255,128,0,255</Color><No_Colorization_Color>1,2,3,255</No_Colorization_Color></Faction>
</Factions>)xml");
    test::ui::write_text(tree.root / "XML/extra.xml", R"xml(<Factions>
<Faction Name="Hutts"><Color>255,128,0,255</Color><No_Colorization_Color>231,221,67,255</No_Colorization_Color></Faction>
<Faction Name="PIRATES"><Color>9,8,7,255</Color></Faction>
</Factions>)xml");
    const std::array mounts{vfs::MountSpec{"synthetic", tree.root, "data", {}}};
    auto filesystem = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "WNO-40: faction registry fixture mounts");
    if (!filesystem) return;
    const auto settings = ui::minimap_settings(filesystem.value());
    expect(settings.diagnostics.empty(), "WNO-40: registry includes load without fallback");
    expect(ui::faction_colour(settings, "Hutts") == data::ui::Rgba8{255,128,0,255}
        && ui::faction_colour(settings, "Hutts", true) == data::ui::Rgba8{231,221,67,255},
        "WNO-40/43: an additional faction file supplies ordinary and unassigned colours");
    expect(ui::faction_colour(settings, "Pirates") == data::ui::Rgba8{9,8,7,255}
        && !ui::faction_colour(settings, "Pirates", true),
        "WNO-40: a later definition replaces the complete earlier faction colour input");
}

// PROVISIONAL (#8359): Factions.xml `Coop_Player_Colours` (list honoured, bad lists rejected, absent list = no entry).
void test_coop_player_colours() {
    const auto faction = [](const std::string& name, const std::vector<std::string>& entries, const bool list = true) {
        data::XmlNode node = tag("Faction", "");
        node.attributes.push_back(attribute("Name", name));
        node.children = {tag("Color", "10,20,30,255"), tag("No_Colorization_Color", "40,50,60,255")};
        data::XmlNode colours = tag("Coop_Player_Colours", "");
        colours.source.logical_path = "data/xml/" + name + ".xml";
        for (const auto& entry : entries) colours.children.push_back(tag("Coop_Player_Colour", entry));
        if (list) node.children.push_back(colours);
        return node;
    };
    data::XmlNode factions = tag("Factions", "");
    factions.children = {
        faction("Good", {"0 128 128 255", "200,10,10", "1 2 3 4"}),   // honoured, in order, alpha optional
        faction("Short", {"9 9 9"}),                                   // a shorter list is just a shorter list
        faction("Absent", {}, false),                                  // no list: no entry
        faction("Bad", {"0 128 128", "300 0 0"}),                      // not a colour: rejected whole
        faction("Twice", {"5 5 5", "5 5 5 255"}),                      // duplicate (alpha ignored)
        faction("Own", {"7 7 7", "10 20 30"}),                         // equals the faction's own Color
        faction("OwnNo", {"40 50 60"}),                                // equals its No_Colorization_Color
        faction("Many", {"1 0 0", "2 0 0", "3 0 0", "4 0 0", "5 0 0", "6 0 0", "7 0 0", "8 0 0"})}; // 8 > 7
    const ui::MinimapSettings settings = ui::minimap_settings(nullptr, nullptr, &factions);
    const auto good = ui::faction_coop_colours(settings, "GOOD");
    expect(good.size() == 3 && good[0] == data::ui::Rgba8{0, 128, 128, 255} && good[1] == data::ui::Rgba8{200, 10, 10, 255}
               && good[2] == data::ui::Rgba8{1, 2, 3, 4},
           "#8359: a Coop_Player_Colours list is read in order, any case of the faction name");
    expect(ui::faction_coop_colours(settings, "Short").size() == 1, "#8359: a shorter list keeps its length");
    for (const char* name : {"Absent", "Bad", "Twice", "Own", "OwnNo", "Many", "Unknown"})
        expect(ui::faction_coop_colours(settings, name).empty(), "#8359: an absent or rejected list gives the faction no entry");
    std::vector<core::Diagnostic> coop; // the null radar and constants roots add their own fallback diagnostics
    for (const auto& diagnostic : settings.diagnostics)
        if (diagnostic.code == ui::diagnostic_codes::coop_player_colours) coop.push_back(diagnostic);
    expect(coop.size() == 5, "#8359: each rejected list is diagnosed once");
    bool named = true;
    for (const auto& diagnostic : coop)
        named = named && diagnostic.logical_path && diagnostic.message.find("Faction ") == 0
            && diagnostic.logical_path->find("data/xml/") == 0 && diagnostic.logical_path->find(".xml") != std::string::npos;
    expect(named && !coop.empty() && coop[0].message.find("Bad") != std::string::npos
               && *coop[0].logical_path == "data/xml/Bad.xml",
           "#8359: the diagnostic names the faction and the file");
}

// MM-09: the outline's lines stop at the minimap's edge.
void test_clip() {
    const auto inside = ui::minimap_clip({-0.5, -0.5}, {0.5, 0.5});
    expect(inside && (*inside)[0] == ui::MinimapPoint{-0.5, -0.5} && (*inside)[1] == ui::MinimapPoint{0.5, 0.5},
           "a segment inside the minimap is kept whole");
    const auto crossing = ui::minimap_clip({0.0, 0.0}, {2.0, 1.0});
    expect(crossing && near((*crossing)[1].x, 1.0) && near((*crossing)[1].y, 0.5),
           "a segment leaving the minimap stops on its edge along the same line");
    const auto through = ui::minimap_clip({-3.0, 0.25}, {3.0, 0.25});
    expect(through && near((*through)[0].x, -1.0) && near((*through)[1].x, 1.0) && near((*through)[0].y, 0.25),
           "a segment across the minimap is cut on both sides");
    expect(!ui::minimap_clip({1.5, -2.0}, {1.5, 2.0}) && !ui::minimap_clip({2.0, 0.0}, {0.0, 2.5}),
           "a segment wholly outside draws nothing");
}

// MM-02, MM-03.
void test_mapping() {
    const ui::MinimapExtents extents = ui::minimap_extents(-6100.0, 6100.0, -4000.0, 2000.0);
    expect(near(extents.min_x, -6100.0) && near(extents.max_x, 6100.0) && near(extents.min_y, -7100.0)
               && near(extents.max_y, 5100.0),
           "MM-02: the square around the bounds' centre with their larger half extent");
    expect(near(extents.playable_min_y, -4000.0) && near(extents.playable_max_y, 2000.0), "the playable rectangle stays the bounds");
    const ui::MinimapPoint corner = ui::minimap_point(extents, 6100.0, 5100.0);
    const ui::MinimapPoint centre = ui::minimap_point(extents, 0.0, -1000.0);
    expect(near(corner.x, 1.0) && near(corner.y, 1.0) && near(centre.x, 0.0) && near(centre.y, 0.0),
           "MM-03: the square maps to -1..1, +y up");
    const auto back = ui::minimap_world(extents, {0.5, -0.25});
    const ui::MinimapPoint again = ui::minimap_point(extents, back[0], back[1]);
    expect(near(again.x, 0.5) && near(again.y, -0.25), "minimap_world inverts minimap_point");
}

// MM-06, MM-07, MM-08, MM-12.
void test_blips() {
    const ui::MinimapExtents extents = ui::minimap_extents(-1000.0, 1000.0, -1000.0, 1000.0);
    std::map<std::string, ui::MinimapTypeLooks, std::less<>> types;
    types["Frigate"].visible = true;
    types["Frigate"].size = {0.08F, 0.08F};
    types["Hidden"] = {};
    ui::MinimapTypeLooks unseen;
    unseen.visible = true;
    unseen.visible_to_enemy = false;
    types["Probe"] = unseen;
    ui::MinimapTypeLooks fixed;
    fixed.visible = true;
    fixed.show_facing = false;
    fixed.icon = "mini_map_structure.tga";
    types["Station"] = fixed;
    const auto looks = [&](const std::string_view type) -> const ui::MinimapTypeLooks& { return types.find(type)->second; };
    const data::ui::Rgba8 red{255, 0, 0, 255};
    const data::ui::Rgba8 blue{0, 0, 255, 255};
    std::vector<ui::MinimapUnit> units{
        {1, "Frigate", red, false, false, 500.0, 0.0, 90.0},
        {2, "Frigate", blue, true, false, -500.0, 500.0, 30.0},
        {3, "Hidden", red, false, false, 0.0, 0.0, 0.0},
        {4, "Probe", blue, true, false, 0.0, 0.0, 0.0},
        {5, "Probe", red, false, true, 0.0, 0.0, 0.0},
        {6, "Station", red, false, false, 0.0, -500.0, 45.0},
        {7, "Frigate", red, false, false, 5000.0, 0.0, 0.0},
    };
    ui::MinimapSettings settings;
    const std::vector<ui::MinimapBlip> blips = ui::minimap_blips(units, looks, extents, settings);
    expect(blips.size() == 4, "MM-12: hidden types, enemy-hidden enemies and units off the square are left out");
    expect(blips.size() == 4 && blips[0].id == 6 && blips[1].id == 5 && blips[2].id == 2 && blips[3].id == 1,
           "MM-08: the list is drawn from the back, the first unit on top");
    if (blips.size() != 4) return;
    expect(near(blips[3].centre.x, 0.5) && near(blips[3].centre.y, 0.0) && near(blips[3].half_size[0], 0.08, 1e-6),
           "MM-06: centre and Radar_Icon_Size half extents");
    expect(near(blips[3].rotation_degrees, 0.0) && near(blips[2].rotation_degrees, -60.0),
           "MM-08: facing less a quarter turn");
    expect(near(blips[0].rotation_degrees, 0.0) && blips[0].icon == "mini_map_structure.tga",
           "a type without Radar_Show_Facing stays upright with its own icon");
    expect(blips[3].colour == red && blips[2].colour == blue && blips[1].colour == settings.selected,
           "MM-07: owner colour, the selection's colour when selected");
    units[0].beacon = true;
    const auto marked = ui::minimap_blips(units, looks, extents, settings);
    expect(!marked.empty() && marked.back().id == 1 && marked.back().beacon,
        "beacon identity survives the minimap admission and colour pipeline");
    settings.colorize_selected = false;
    const std::vector<ui::MinimapBlip> plain = ui::minimap_blips(units, looks, extents, settings);
    expect(plain.size() == 4 && plain[1].colour == red, "without Radar_Colorize_Selected_Units a selected unit keeps its colour");
    {
        const data::ui::Rgba8 green{0, 255, 0, 255};
        ui::MinimapSettings enemy_settings;
        enemy_settings.colorize_enemy = true;
        enemy_settings.enemy = green;
        const auto recoloured = ui::minimap_blips(units, looks, extents, enemy_settings);
        expect(recoloured.size() == 4 && recoloured[2].colour == green && recoloured[3].colour == red,
            "Radar_Colorize_Multiplayer_Enemy recolours hostile blips only");
        enemy_settings.colorize_enemy = false;
        const auto stock = ui::minimap_blips(units, looks, extents, enemy_settings);
        expect(stock.size() == 4 && stock[2].colour == blue, "stock No keeps the owner colour of a hostile blip");
    }
    units[5].owner_colour = blue;
    const auto claimed = ui::minimap_blips(units, looks, extents, settings);
    expect(claimed.size() == 4 && claimed[0].id == 6 && claimed[0].colour == blue,
        "WBP-37 MM-07 a standing pad's blip takes its live captured owner colour");
    units[1].in_nebula = true;
    units[0].in_nebula = true;
    const auto obscured = ui::minimap_blips(units, looks, extents, settings);
    expect(obscured.size() == 3 && std::none_of(obscured.begin(), obscured.end(), [](const auto& blip) { return blip.id == 2; }),
        "WHZ-70: nebula suppresses enemy blips while own units remain on radar");
    types["Frigate"].hazard = true;
    const auto hazards = ui::minimap_blips(units, looks, extents, settings);
    expect(hazards.size() == 2, "WHZ-70: hazard types never produce ordinary blips");
}

// MM-09.
void test_skirmish_footprint_independent_geometry() {
    // A top-down 45-degree camera sees half-height distance * tan(pi/8).
    // tan(pi/8) = sqrt(2)-1, independently of the footprint/ray implementation.
    const auto extents = ui::minimap_extents(-6100, 6100, -6100, 6100);
    for (const auto size : {std::array<std::uint32_t, 2>{1280,720}, {3440,1440}}) {
        const presentation::FixedCamera camera{
            .width = size[0], .height = size[1], .vertical_fov_degrees = 45,
            .near_plane = 10, .far_plane = 5000,
            .eye = {250,1000,400}, .target = {250,0,400}, .up = {0,0,-1}};
        for (const double height : {0.0, 50.0, -25.0}) {
            const double half_height = (1000.0-height) * (std::sqrt(2.0)-1.0);
            const double half_width = half_height * size[0] / size[1];
            const std::array<std::array<double, 2>, 4> expected{{
                {250-half_width, -400+half_height}, {250+half_width, -400+half_height},
                {250+half_width, -400-half_height}, {250-half_width, -400-half_height}}};
            const auto ground = ui::minimap_ground_corners(camera, height);
            expect(ground.has_value(), "fixed skirmish camera has a ground footprint");
            if (!ground) continue;
            const auto rectangle = ui::minimap_guide(*ground, extents, true);
            for (std::size_t corner = 0; corner < expected.size(); ++corner) {
                expect(near((*ground)[corner][0], expected[corner][0], 0.001)
                    && near((*ground)[corner][1], expected[corner][1], 0.001),
                    "1280x720 and 3440x1440 footprints match independent perspective geometry");
                expect(near(rectangle[corner].x, expected[corner][0]/6100, 0.000001)
                    && near(rectangle[corner].y, expected[corner][1]/6100, 0.000001),
                    "skirmish rectangle matches independent world-to-radar scale");
            }
        }
    }
}

void test_skirmish_footprint_before_after() {
    const auto extents = ui::minimap_extents(-6100, 6100, -6100, 6100);
    for (const auto size : {std::array<std::uint32_t, 2>{1280,720}, {3440,1440}}) {
        for (const float pitch : {12.0F, 21.5F, 60.0F}) {
            const float radians = pitch * 3.14159265358979323846F / 180.0F;
            for (const float near_plane : {10.0F, 1500.0F}) {
                const presentation::FixedCamera camera{
                    .width = size[0], .height = size[1], .vertical_fov_degrees = 45,
                    .near_plane = near_plane, .far_plane = 5000,
                    .eye = {250, std::sin(radians)*1000, std::cos(radians)*1000},
                    .target = {250,0,0}, .up = {0,1,0}};
                const test::skirmish_footprint_before::Footprint before(camera);
                for (const double height : {0.0, 50.0, -25.0}) {
                    const auto previous = before.ground_corners(height);
                    const auto shared = ui::minimap_ground_corners(camera, height);
                    expect(previous && shared, "skirmish footprint exists before/after at both viewport sizes");
                    if (!previous || !shared) continue;
                    expect(*previous == *shared, "skirmish ground footprint is byte-for-byte numerically unchanged");
                    for (const bool rectangle : {false, true})
                        expect(ui::minimap_guide(*previous, extents, rectangle)
                            == ui::minimap_guide(*shared, extents, rectangle),
                            "skirmish minimap rectangle/trapezoid is identical before/after at 1280x720 and 3440x1440");
                }
            }
        }
    }
}

// CAMIN-NEG-1: a mod's signed Space_Mode distance (-200..4000) takes the eye through the pivot. Neither the view nor
// the minimap's camera outline may turn around, by zoom or by the wheel, and the eye keeps the signed distance.
void test_signed_distance_never_flips() {
    namespace camera = eawr::presentation::camera;
    camera::Constants c;
    c.distance_min = -200.0F;
    c.distance_max = 4000.0F;
    c.distance_default = 1000.0F;
    c.distance_per_mouse_unit = 200.0F;
    c.pitch_min = -90.0F;
    c.pitch_max = 90.0F;
    c.pitch_default = 50.0F;
    c.pitch_when_zoomed_in = 50.0F;
    c.pitch_zoom_begin_fraction = -1.0F;
    c.yaw_min = -1000.0F;
    c.yaw_max = 1000.0F;
    c.fov_min = 55.0F;
    c.fov_max = 55.0F;
    c.fov_default = 55.0F;
    c.near_clip = 1.0F;
    c.far_clip = 200000.0F;
    const camera::SourceTargetBounds bounds{-6100.0F, 6100.0F, -6100.0F, 6100.0F, "map", "synthetic", "rectangle"};
    const std::array<float, 3> pivot{250.0F, 0.0F, -400.0F};
    const float radians = 3.14159265358979323846F / 180.0F;

    const auto check = [&](const camera::BoundedTacticalController& controller, const float yaw) {
        const camera::TacticalFrame& frame = controller.frame();
        const float distance = controller.state().distance;
        const float pitch = controller.state().pitch_degrees * radians;
        const std::array<float, 3> back{std::cos(pitch) * std::sin(yaw * radians), std::sin(pitch),
            std::cos(pitch) * std::cos(yaw * radians)};
        std::array<float, 3> forward{};
        float length = 0.0F;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            forward[axis] = frame.target[axis] - frame.eye[axis];
            length += forward[axis] * forward[axis];
            expect(near(frame.eye[axis], pivot[axis] + distance * back[axis], 0.01),
                "the eye stands at the signed distance from the pivot");
        }
        length = std::sqrt(length);
        float along = 0.0F;
        for (std::size_t axis = 0; axis < 3; ++axis) along -= forward[axis] * back[axis];
        expect(length > 0.0F && along / length > 0.9999F, "the view keeps the direction of its yaw and pitch");

        const presentation::FixedCamera shown{.width = frame.width, .height = frame.height,
            .vertical_fov_degrees = frame.vertical_fov_degrees, .near_plane = frame.near_plane,
            .far_plane = frame.far_plane, .eye = frame.eye, .target = frame.target, .up = frame.up};
        const auto ground = ui::minimap_ground_corners(shown, 0.0);
        expect(ground.has_value(), "the outline exists at every zoom");
        if (!ground) return;
        // Source XY: the screen's right and the view's forward on the map plane at this yaw.
        const double right_x = std::cos(yaw * radians), right_y = std::sin(yaw * radians);
        const double ahead_x = -std::sin(yaw * radians), ahead_y = std::cos(yaw * radians);
        const auto span = [&](const std::size_t from, const std::size_t to, const double x, const double y) {
            return ((*ground)[to][0] - (*ground)[from][0]) * x + ((*ground)[to][1] - (*ground)[from][1]) * y;
        };
        expect(span(0, 1, right_x, right_y) > 0.0 && span(3, 2, right_x, right_y) > 0.0,
            "the outline's left corners stay on the left");
        expect(span(3, 0, ahead_x, ahead_y) > 0.0 && span(2, 1, ahead_x, ahead_y) > 0.0,
            "the outline's far edge stays ahead of its near edge");
    };

    for (const float yaw : {0.0F, 37.0F}) {
        for (const float distance : {4000.0F, 1000.0F, 200.0F, 10.0F, 2.0F, 1.0F, 0.5F, 0.0F, -0.5F, -10.0F, -200.0F}) {
            const float zoom = (distance - c.distance_min) / (c.distance_max - c.distance_min);
            const auto made = camera::BoundedTacticalController::create(c, bounds, pivot, zoom, yaw, 1280, 720);
            expect(made.has_value(), "the AotR camera creates at every distance");
            if (made) check(made.value(), yaw);
        }
        auto made = camera::BoundedTacticalController::create(c, bounds, pivot, 1.0F, yaw, 1280, 720);
        expect(made.has_value(), "the AotR camera creates zoomed out");
        if (!made) continue;
        auto controller = made.value();
        for (const float detents : {-1.0F, 1.0F}) {
            for (int step = 0; step < 100; ++step) {
                camera::TacticalStep input;
                input.wheel_detents = step < 25 ? detents : 0.0F;
                input.delta_seconds = 1.0F / 30.0F;
                expect(controller.advance(input).has_value(), "the wheel step is taken");
                check(controller, yaw);
            }
            expect(near(controller.state().distance, detents < 0.0F ? -200.0 : 4000.0, 0.5),
                "the wheel reaches the authored limit");
        }
    }
}

// CAMIN-FOV-1: the wheel turns the field of view by Fov_Per_Mouse_Unit beside the dolly, inside Fov_Min..Fov_Max; a
// camera that authors 0 (unmodded) keeps its angle.
void test_wheel_turns_the_field_of_view() {
    namespace camera = eawr::presentation::camera;
    camera::Constants c;
    c.distance_min = -200.0F;
    c.distance_max = 4000.0F;
    c.distance_default = 1000.0F;
    c.distance_per_mouse_unit = 200.0F;
    c.pitch_min = -90.0F;
    c.pitch_max = 90.0F;
    c.pitch_default = 50.0F;
    c.pitch_zoom_begin_fraction = -1.0F;
    c.yaw_min = -1000.0F;
    c.yaw_max = 1000.0F;
    c.fov_min = 25.0F;
    c.fov_max = 75.0F;
    c.fov_default = 55.0F;
    c.fov_per_mouse_unit = 5.0F;
    c.near_clip = 1.0F;
    c.far_clip = 200000.0F;
    const camera::SourceTargetBounds bounds{-6100.0F, 6100.0F, -6100.0F, 6100.0F, "map", "synthetic", "rectangle"};
    const auto wheel = [](camera::BoundedTacticalController& controller, const float detents) {
        camera::TacticalStep input;
        input.wheel_detents = detents;
        input.delta_seconds = 1.0F / 30.0F;
        expect(controller.advance(input).has_value(), "the wheel step is taken");
    };
    const auto at = [](const camera::BoundedTacticalController& controller, const double distance, const double fov) {
        const float angle = controller.state().fov_degrees;
        const auto vertical = camera::vertical_fov_degrees(angle);
        return near(controller.state().distance, distance, 0.5) && near(angle, fov, 0.001) && vertical
            && near(controller.frame().vertical_fov_degrees, vertical.value(), 0.001);
    };
    auto made = camera::BoundedTacticalController::create(c, bounds, {0.0F, 0.0F, 0.0F}, 1.0F, 0.0F, 1280, 720);
    expect(made.has_value(), "the AotR camera creates");
    if (!made) return;
    auto controller = made.value();
    expect(at(controller, 4000.0, 55.0), "it starts at Fov_Default");
    wheel(controller, -1.0F);
    expect(at(controller, 3800.0, 50.0), "one notch in dollies 200 and narrows 5 degrees");
    for (int notch = 0; notch < 7; ++notch) wheel(controller, -1.0F);
    expect(at(controller, 2400.0, 25.0), "the angle stops at Fov_Min while the dolly goes on");
    wheel(controller, 1.0F);
    expect(at(controller, 2600.0, 30.0), "a notch out widens it again");
    for (int notch = 0; notch < 20; ++notch) wheel(controller, 1.0F);
    expect(at(controller, 4000.0, 75.0), "wheeling out past Distance_Max widens to Fov_Max");
    expect(controller.set_field_of_view(10.0F).has_value() && at(controller, 4000.0, 25.0),
        "a restored angle is clamped to the authored range");

    c.fov_per_mouse_unit = 0.0F;
    auto fixed = camera::BoundedTacticalController::create(c, bounds, {0.0F, 0.0F, 0.0F}, 1.0F, 0.0F, 1280, 720);
    expect(fixed.has_value(), "a camera that authors no FOV step creates");
    if (!fixed) return;
    auto still = fixed.value();
    wheel(still, -3.0F);
    expect(at(still, 3400.0, 55.0), "without a FOV step the wheel only dollies");
}

void test_guide() {
    const ui::MinimapExtents extents = ui::minimap_extents(-1000.0, 1000.0, -1000.0, 1000.0);
    const std::array<std::array<double, 2>, 4> ground{{{-600.0, 800.0}, {600.0, 800.0}, {200.0, -200.0}, {-200.0, -200.0}}};
    const auto trapezoid = ui::minimap_guide(ground, extents, false);
    expect(near(trapezoid[0].x, -0.6) && near(trapezoid[0].y, 0.8) && near(trapezoid[2].x, 0.2) && near(trapezoid[3].y, -0.2),
           "MM-09: the four ground points as they are");
    const auto box = ui::minimap_guide(ground, extents, true);
    expect(near(box[0].x, -0.6) && near(box[0].y, 0.8) && near(box[2].x, 0.6) && near(box[2].y, -0.2),
           "a rectangle guide draws the points' bounding box");
}

// MM-06: Is_Visible_On_Enemy_Radar is read from the resolved object whatever its element is called, and hides
// the blip from a hostile player only.
void test_enemy_radar_visibility() {
    for (const std::string spelling : {"SpaceUnit", "SpecialStructure", "SecondaryStructure", "GenericHeroUnit", "Template"}) {
        test::ui::TempTree tree("radar-enemy");
        test::ui::write_text(tree.root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>objects.xml</File></Game_Object_Files>");
        const auto object = [&](const std::string& name, const std::string& body) {
            return "<" + spelling + " Name=\"" + name + "\">" + body + "</" + spelling + ">";
        };
        test::ui::write_text(tree.root / "XML/objects.xml", "<Objects>"
            + object("Plain", "<Is_Visible_On_Radar>Yes</Is_Visible_On_Radar>")
            + object("Secret", "<Is_Visible_On_Radar>Yes</Is_Visible_On_Radar><Is_Visible_On_Enemy_Radar>No</Is_Visible_On_Enemy_Radar>")
            + object("Inherited", "<Variant_Of_Existing_Type>Secret</Variant_Of_Existing_Type>")
            + object("Overridden", "<Variant_Of_Existing_Type>Secret</Variant_Of_Existing_Type>"
                "<Is_Visible_On_Enemy_Radar>Yes</Is_Visible_On_Enemy_Radar>") + "</Objects>");
        const std::array mounts{vfs::MountSpec{"synthetic", tree.root, "data", {}}};
        auto filesystem = vfs::Vfs::mount(mounts);
        expect(static_cast<bool>(filesystem), "enemy radar fixture mounts");
        if (!filesystem) continue;
        auto loaded = data::load_catalog(filesystem.value(), data::Profile::foc);
        expect(static_cast<bool>(loaded), "enemy radar fixture loads");
        if (!loaded) continue;
        std::map<std::string, ui::MinimapTypeLooks, std::less<>> types;
        for (const auto name : {"Plain", "Secret", "Inherited", "Overridden"})
            types[name] = ui::minimap_type_looks(name, &loaded.value().catalog);
        const auto looks = [&](const std::string_view type) -> const ui::MinimapTypeLooks& { return types.find(type)->second; };
        const auto shown = [&](const std::string& type, const bool hostile) {
            const std::vector<ui::MinimapUnit> units{{1, type, {255, 0, 0, 255}, hostile, false, 0.0, 0.0, 0.0}};
            return ui::minimap_blips(units, looks, ui::minimap_extents(-1000.0, 1000.0, -1000.0, 1000.0), {}).size() == 1;
        };
        expect(shown("Plain", true) && shown("Overridden", true) && !shown("Secret", true) && !shown("Inherited", true),
            ("MM-06: an authored or inherited No hides a hostile " + spelling + ", an overriding Yes shows it").c_str());
        expect(shown("Secret", false) && shown("Inherited", false), ("MM-06: the owner's side still sees its " + spelling).c_str());
    }
}

// MM-16/17: the empty-name path is distinct from a missing name; point clipping and
// conditional world scaling must stay independent of squadron member spread and camera zoom.
void test_point_and_scale() {
    test::ui::TempTree tree("radar-style");
    test::ui::write_text(tree.root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>objects.xml</File></Game_Object_Files>");
    test::ui::write_text(tree.root / "XML/objects.xml", R"xml(<Objects>
<Container Name="Fixed"><Is_Visible_On_Radar>Yes</Is_Visible_On_Radar><Visible_On_Radar_When_Fogged>Yes</Visible_On_Radar_When_Fogged><No_Colorization_Color>11,22,33,255</No_Colorization_Color><Radar_Icon_Scale_Space>200</Radar_Icon_Scale_Space><Radar_Icon_Scale_Land>25</Radar_Icon_Scale_Land></Container>
<Container Name="Point"><Variant_Of_Existing_Type>Fixed</Variant_Of_Existing_Type><Radar_Icon_Name></Radar_Icon_Name><Radar_Blip_Size>2.9</Radar_Blip_Size></Container>
<Container Name="Scaled"><Variant_Of_Existing_Type>Fixed</Variant_Of_Existing_Type><Radar_Draw_To_Scale>Yes</Radar_Draw_To_Scale></Container>
<Container Name="Bad"><Variant_Of_Existing_Type>Point</Variant_Of_Existing_Type><Radar_Blip_Size>NaN</Radar_Blip_Size></Container>
<Container Name="BlankColour"><Variant_Of_Existing_Type>Fixed</Variant_Of_Existing_Type><No_Colorization_Color></No_Colorization_Color></Container>
<Container Name="TbdColour"><Variant_Of_Existing_Type>BlankColour</Variant_Of_Existing_Type><No_Colorization_Color>TBD</No_Colorization_Color></Container>
<Container Name="OwnColour"><Variant_Of_Existing_Type>TbdColour</Variant_Of_Existing_Type><No_Colorization_Color>1,2,3,255</No_Colorization_Color></Container>
<Container Name="LoneBlank"><No_Colorization_Color></No_Colorization_Color></Container>
<Container Name="Landing"><Behavior>REVEAL, reinforcement_point, CAPTURE_POINT</Behavior><Radar_Range_Icon_Name>landing.tga</Radar_Range_Icon_Name></Container>
<Container Name="Dome"><LandBehavior>SELECTABLE, BASE_SHIELD</LandBehavior><Base_Shield_Radius>75</Base_Shield_Radius></Container>
<Container Name="Down"><Variant_Of_Existing_Type>Dome</Variant_Of_Existing_Type><Base_Shield_Always_Off>Yes</Base_Shield_Always_Off></Container>
<Container Name="Other"><LandBehavior>BASE_SHIELD_TARGET, REINFORCEMENT_POINT_PROXY</LandBehavior></Container>
<Container Name="Huge"><Is_Visible_On_Radar>Yes</Is_Visible_On_Radar><SpaceBehavior>IDLE, SPACE_OBSTACLE</SpaceBehavior><Radar_Clip_To_Visible_Region>Yes</Radar_Clip_To_Visible_Region></Container>
<Container Name="HugeUnclipped"><Variant_Of_Existing_Type>Huge</Variant_Of_Existing_Type><Radar_Clip_To_Visible_Region>No</Radar_Clip_To_Visible_Region></Container>
<Container Name="HugeShip"><Is_Visible_On_Radar>Yes</Is_Visible_On_Radar><SpaceBehavior>IDLE</SpaceBehavior><LandBehavior>SPACE_OBSTACLE</LandBehavior><Radar_Clip_To_Visible_Region>Yes</Radar_Clip_To_Visible_Region></Container>
<Container Name="Background"><Is_Visible_On_Radar>Yes</Is_Visible_On_Radar><In_Background>Yes</In_Background><Radar_Icon_Name>custom.tga</Radar_Icon_Name></Container>
<Container Name="Foreground"><Variant_Of_Existing_Type>Background</Variant_Of_Existing_Type><Radar_Register_As_Foreground_Object>Yes</Radar_Register_As_Foreground_Object></Container>
</Objects>)xml");
    const std::array mounts{vfs::MountSpec{"synthetic", tree.root, "data", {}}};
    auto filesystem = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "radar style fixture mounts");
    if (!filesystem) return;
    auto loaded = data::load_catalog(filesystem.value(), data::Profile::foc);
    expect(static_cast<bool>(loaded), "radar style fixture loads");
    if (!loaded) return;
    const auto landing = ui::minimap_type_looks("Landing", &loaded.value().catalog);
    const auto dome = ui::minimap_type_looks("Dome", &loaded.value().catalog);
    const auto down = ui::minimap_type_looks("Down", &loaded.value().catalog);
    const auto other = ui::minimap_type_looks("Other", &loaded.value().catalog);
    expect(landing.reinforcement_point && landing.range_icon == "landing.tga" && dome.base_shield
        && dome.shield_radius == 75 && down.base_shield && down.shield_radius == 0,
        "range icons and active radii follow effective land behaviour and variant settings");
    expect(!other.base_shield && !other.reinforcement_point, "behaviour substrings cannot expose a hidden contact");
    const auto background = ui::minimap_type_looks("Background", &loaded.value().catalog);
    const auto foreground = ui::minimap_type_looks("Foreground", &loaded.value().catalog);
    expect(background.visible && background.background && background.icon == "custom.tga" && !background.register_foreground
        && foreground.background && foreground.register_foreground && foreground.icon == "custom.tga",
        "background admission reads effective inherited object flags and icon");
    std::map<std::string, ui::MinimapTypeLooks, std::less<>> types;
    for (const auto name : {"Fixed", "Point", "Scaled", "Bad", "BlankColour", "TbdColour", "OwnColour", "LoneBlank"}) types[name] = ui::minimap_type_looks(name, &loaded.value().catalog);
    expect(types["Point"].visible_when_fogged && types["Point"].no_colorization == data::ui::Rgba8{11,22,33,255}
        && !ui::minimap_type_looks("Absent", &loaded.value().catalog).visible_when_fogged,
        "WNO-41/43: effective inherited fogged flag and unassigned colour, absent flag defaults false");
    // ML-24 (#3631): a blank or TBD variant colour inherits (The_Peacebringer), a real one replaces it.
    expect(types["BlankColour"].no_colorization == data::ui::Rgba8{11,22,33,255}
        && types["TbdColour"].no_colorization == data::ui::Rgba8{11,22,33,255}
        && types["OwnColour"].no_colorization == data::ui::Rgba8{1,2,3,255} && !types["LoneBlank"].no_colorization,
        "ML-24: blank and TBD variant No_Colorization_Color inherit; a real colour replaces; a lone blank has none");
    expect(types["Fixed"].icon == "i_radar_default_blip.tga" && !types["Fixed"].draw_to_scale
        && near(types["Fixed"].space_scale, 200), "MM-17: authored scale alone preserves default fixed icon size");
    expect(types["Point"].icon.empty() && near(types["Point"].point_size, 2.9, 1e-6)
        && near(types["Bad"].point_size, 2), "MM-16: explicit empty name plots points; invalid size keeps default");
    const auto looks = [&](const std::string_view name) -> const ui::MinimapTypeLooks& { return types.find(name)->second; };
    const auto extents = ui::minimap_extents(-1000, 1000, -1000, 1000);
    // WHP-6: only a SPACE_OBSTACLE with the flag is clamped, to the playable bounds less 400 units on each side.
    for (const auto name : {"Huge", "HugeUnclipped", "HugeShip"}) types[name] = ui::minimap_type_looks(name, &loaded.value().catalog);
    const auto obstacle_at = [&](const char* name, const double x, const double y, const ui::MinimapSettings& settings = {}) {
        ui::MinimapUnit huge{9, name, {12, 34, 56, 255}, false, false, x, y};
        huge.radar.capital_layer = true;
        huge.radar.locally_visible = true;
        const auto found = ui::minimap_blips(std::span(&huge, 1), looks, extents, settings);
        return found.size() == 1 ? std::optional(found.front().centre) : std::nullopt;
    };
    const auto is_at = [&](const std::optional<ui::MinimapPoint>& at, const double x, const double y) {
        return at && near(at->x, x, 1e-9) && near(at->y, y, 1e-9);
    };
    expect(is_at(obstacle_at("Huge", 950, -3000), 0.6, -0.6), "WHP-6: a flagged obstacle near or past the edge is drawn at the clip bounds");
    expect(is_at(obstacle_at("Huge", 100, -599), 0.1, -0.599), "WHP-6: a flagged obstacle inside the clip bounds stays in place");
    expect(is_at(obstacle_at("HugeUnclipped", 950, 100), 0.95, 0.1), "WHP-6: without the flag the icon sits at the object");
    expect(!obstacle_at("HugeUnclipped", 0, -3000), "without the flag an object past the map has no icon");
    expect(is_at(obstacle_at("HugeShip", 950, 100), 0.95, 0.1), "WHP-6: the flag does nothing on a type that is no space obstacle");
    expect(ui::radar_clipped_position(ui::minimap_extents(-300, 300, -1000, 1000), 250, 900) == std::array<double, 2>{0, 600},
        "WHP-6: bounds narrower than the margins leave their centre");
    ui::MinimapUnit unit{7, "Point", {12, 34, 56, 255}, false, true};
    auto blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, {});
    expect(blips.size() == 1 && blips.front().icon.empty() && blips.front().point_pixels == 2
        && blips.front().colour == ui::MinimapSettings{}.selected, "MM-16: selected point survives ordinary admission");
    if (blips.empty()) return;
    auto point = blips.front();
    expect(ui::minimap_point_pixels(point, 10, 8) == ui::MinimapPixelRect{5, 4, 2, 2}, "MM-16: centre is truncated in texture pixels");
    point.centre = {0.99, -0.99};
    expect(ui::minimap_point_pixels(point, 10, 8) == ui::MinimapPixelRect{9, 7, 1, 1}, "MM-16: final row and column clip extra texels");
    point.centre = {-1, 1};
    expect(ui::minimap_point_pixels(point, 10, 8) == ui::MinimapPixelRect{0, 0, 2, 2}, "MM-16: top and left edges remain admitted");
    point.centre = {1, 0};
    expect(!ui::minimap_point_pixels(point, 10, 8), "MM-16: right-edge centre is outside");
    point.centre = {0, -1};
    expect(!ui::minimap_point_pixels(point, 10, 8), "MM-16: bottom-edge centre is outside");
    point.centre = {0, 0};
    point.point_pixels = 3;
    expect(ui::minimap_point_pixels(point, 10, 8) == ui::MinimapPixelRect{5, 4, 1, 1}, "MM-16: every other integer size writes one texel");
    unit.type = "Scaled";
    unit.team = true;
    blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, {});
    expect(blips.size() == 1 && near(blips[0].half_size[0], 0.2) && near(blips[0].half_size[1], 0.2),
        "MM-17: model-free team scale is a world extent, not a multiplier of icon size");
    ui::MinimapSettings land;
    land.land = true;
    blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, land);
    expect(blips.size() == 1 && near(blips[0].half_size[0], 0.025), "team icon uses inherited land radar scale");
    unit.team = false;
    unit.world_half_size = {3, 5};
    blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, {});
    expect(blips.size() == 1 && near(blips[0].half_size[0], 0.6) && near(blips[0].half_size[1], 1.0),
        "MM-17: model bounds are multiplied by authored scale then projected");
    unit.type = "Fixed";
    blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, {});
    expect(blips.size() == 1 && near(blips[0].half_size[0], 0.05, 1e-6), "MM-17: fixed-size path ignores world bounds and space scale");
    unit.radar.model_present.reset();
    blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, {});
    expect(blips.size() == 1, "MM-17: no population or unknown placement preserves ordinary icons");
    unit.hostile = true;
    unit.radar.model_hidden = true;
    unit.radar.radar_faded = true;
    types["Fixed"].visible_when_fogged = true;
    blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, {});
    expect(blips.size() == 1, "MM-17: admitted fogged enemy with unknown model identity keeps its icon");
    unit.radar.model_present = true;
    blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, {});
    expect(blips.size() == 1, "MM-17: composed fogged model keeps its icon without a visible pick box");
    unit.hostile = false;
    unit.radar.model_present = false;
    unit.radar.replay = true;
    blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, {});
    expect(blips.empty(), "MM-17: model-free ordinary textured icon stays absent in a revealed replay");
    unit.hostile = true;
    blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, {});
    expect(blips.empty(), "MM-17: model admission is independent of ownership");
    unit.hostile = false;
    unit.team = true;
    blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, {});
    expect(blips.size() == 1, "MM-17: a populated model-free team retains its textured icon");
    unit.team = false;
    unit.type = "Point";
    blips = ui::minimap_blips(std::span(&unit, 1), looks, extents, {});
    expect(blips.size() == 1 && blips.front().icon.empty(), "MM-16: model-free empty-icon point remains admitted");
}

void test_background_projection() {
    const auto extents = ui::minimap_extents(-100, 100, -100, 100);
    const presentation::FixedCamera camera{.eye = {4, 5, 6}, .target = {4, 5, 5}, .up = {0, 1, 0}};
    const ui::MinimapBackground object{"custom.tga", {30, 50, 90}, 10};
    const auto result = ui::minimap_background(object, {10, 20, 40}, camera, extents);
    expect(result && near(result->centre.x, 0.2) && near(result->centre.y, 0.3)
        && near(result->half_size[0], 0.1) && near(result->half_size[1], 0.1),
        "background projection uses reference origin and camera axes with model extents");
    auto invalid = camera;
    invalid.target = invalid.eye;
    expect(!ui::minimap_background(object, {}, invalid, extents), "degenerate camera does not submit a background icon");
    auto empty = object;
    empty.icon.clear();
    expect(!ui::minimap_background(empty, {}, camera, extents), "an empty background icon is not submitted");
}

// MM-10, MM-04.
void test_fog() {
    const ui::MinimapExtents extents = ui::minimap_extents(-1000.0, 1000.0, -500.0, 500.0);
    ui::MinimapFog fog;
    expect(!fog.advance(extents, std::span<const ui::MinimapRevealer>{}, {25, 66, 120, 100}, true), "no size, no layer");
    fog.resize(20, 20);
    const std::vector<ui::MinimapRevealer> revealers{{-500.0, 0.0, 300.0}};
    const data::ui::Rgba8 colour{25, 66, 120, 100};
    expect(fog.advance(extents, revealers, colour, true) && fog.passes() == 1 && fog.next_row() == 0,
           "a new size fills every row at once");
    const auto texel = [&](const std::uint32_t column, const std::uint32_t row) {
        return fog.texels().data() + (static_cast<std::size_t>(row) * fog.width() + column) * 4U;
    };
    // Rows 0 to 4 are above the playable rectangle (y > 500); column 5 at row 10 is x -500, y 0.
    expect(texel(10, 2)[3] == 0, "MM-10: outside the playable rectangle stays clear");
    expect(texel(5, 10)[3] == 0, "a revealer's circle is clear");
    expect(texel(15, 10)[0] == 25 && texel(15, 10)[3] == 100, "an unrevealed playable texel takes the fog colour");
    const std::size_t fogged = fog.fogged();
    expect(fogged > 0 && fogged < 20U * 20U, "part of the layer is fogged");
    // Move the revealer: the shown layer changes only once a complete pass is done.
    const std::vector<ui::MinimapRevealer> moved{{500.0, 0.0, 300.0}};
    expect(fog.advance(extents, moved, colour, true) && fog.next_row() == ui::MinimapFog::rows_per_frame,
           "MM-04: nine rows a frame");
    expect(texel(15, 10)[3] == 100 && fog.passes() == 1, "the shown layer waits for the pass");
    static_cast<void>(fog.advance(extents, moved, colour, true));
    static_cast<void>(fog.advance(extents, moved, colour, true));
    expect(fog.passes() == 2 && texel(15, 10)[3] == 0 && texel(5, 10)[3] == 100, "the finished pass replaces the shown layer");
    fog.resize(10, 10);
    static_cast<void>(fog.advance(extents, moved, colour, false));
    expect(fog.fogged() == 0 && fog.passes() == 3, "fog off leaves the layer clear");
}

// MM-10 read from the fog cells (#494): a cell above zero is revealed, a zero cell or a point
// outside the grid is fogged.
void test_fog_cells() {
    const ui::MinimapExtents extents = ui::minimap_extents(-1000.0, 1000.0, -500.0, 500.0);
    ui::MinimapFog fog;
    fog.resize(20, 20);
    // Four by two cells of 500 from (-1000, 500): (1, 0) held, (2, 1) fading, the rest fogged.
    auto values = std::make_shared<std::vector<std::uint8_t>>(8U, std::uint8_t{0});
    (*values)[1] = 255;
    (*values)[6] = 7;
    const ui::MinimapFogCells cells{-1000.0, 500.0, 500.0, 4, 2, values};
    const data::ui::Rgba8 colour{25, 66, 120, 100};
    expect(fog.advance(extents, cells, colour, true) && fog.passes() == 1, "the cells fill a new size at once");
    const auto alpha = [&](const std::uint32_t column, const std::uint32_t row) {
        return fog.texels()[(static_cast<std::size_t>(row) * fog.width() + column) * 4U + 3U];
    };
    // Texel (column, row) is world x -1000 + 100 column, y 1000 - 100 row.
    expect(alpha(6, 7) == 0, "a held cell is clear");
    expect(alpha(12, 12) == 0, "a fading cell is still clear");
    expect(alpha(15, 7) == 100, "a zero cell is fogged");
    expect(!cells.revealed(-1200.0, 0.0) && !cells.revealed(0.0, 600.0), "outside the grid is fogged");
    auto rows = std::make_shared<std::vector<std::shared_ptr<const std::vector<std::uint8_t>>>>();
    rows->push_back(std::make_shared<const std::vector<std::uint8_t>>(values->begin(), values->begin() + 4));
    rows->push_back(std::make_shared<const std::vector<std::uint8_t>>(values->begin() + 4, values->end()));
    const ui::MinimapFogCells shared{-1000.0, 500.0, 500.0, 4, 2, {}, rows};
    ui::MinimapFog from_rows;
    from_rows.resize(20, 20);
    expect(from_rows.advance(extents, shared, colour, true)
            && std::equal(fog.texels().begin(), fog.texels().end(), from_rows.texels().begin()),
        "shared rows produce the same minimap fog texels as flat cells");
    expect(!shared.revealed(-1200.0, 0.0) && !shared.revealed(0.0, 600.0), "shared rows keep grid clipping");
}

void test_initial_radar_knowledge() {
    using Fixed = sim::math::Fixed;
    const auto fixed = [](const std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); };
    std::array<sim::tactical::UnitState, 3> initial{};
    for (std::size_t index = 0; index < initial.size(); ++index) {
        initial[index].entity_id = index + 1;
        initial[index].type_id = 77;
        initial[index].owner = index == 0 ? 1U : 2U;
        initial[index].position = {fixed(static_cast<std::int64_t>(index) * 100), fixed(50), {}};
    }
    const auto start = initial; // the battle's immutable start tick, independent of render cadence
    auto current = initial;
    current[0].owner = 2;
    current[0].position = {fixed(700), fixed(-500), {}};
    current[0].rotation = {};
    const auto* remembered = ui::minimap_initial_identity(start, current[0].entity_id, current[0].type_id);
    expect(remembered && *remembered == start[0],
        "MM-18: hidden ownership/pose changes before the first presentation cannot refresh start knowledge");
    expect(!ui::minimap_initial_identity(start, 99, 77),
        "MM-18: a later spawn or respawn identity cannot supply initial knowledge");
    expect(!ui::minimap_initial_identity(start, start[0].entity_id, 88),
        "MM-18: a replacement type cannot borrow the start identity's model");

    const data::ui::Rgba8 own{20, 140, 230, 255}, enemy{230, 40, 80, 255};
    std::vector<ui::MinimapMemory> memories;
    for (std::size_t index = 0; index < current.size(); ++index) {
        const auto* identity = ui::minimap_initial_identity(start, current[index].entity_id, current[index].type_id);
        expect(identity != nullptr, "MM-18: start identities are available before sensor discovery");
        if (!identity) continue;
        ui::MinimapMemory memory;
        memory.id = identity->entity_id;
        memory.type = "Known";
        memory.owner_colour = identity->owner == 1 ? own : enemy;
        memory.hostile = identity->owner == 2;
        memory.capture_point = index == 2;
        memory.previously_revealed = true;
        memory.retained_model = true;
        memory.x = static_cast<double>(identity->position.x.raw()) / static_cast<double>(Fixed::scale);
        memory.y = static_cast<double>(identity->position.y.raw()) / static_cast<double>(Fixed::scale);
        memories.push_back(memory);
    }
    ui::MinimapTypeLooks type;
    type.visible = true;
    const auto looks = [&](std::string_view) -> const ui::MinimapTypeLooks& { return type; };
    const auto extents = ui::minimap_extents(-1000, 1000, -1000, 1000);
    const auto draw = [&] { return ui::minimap_blips({}, looks, extents, {}, memories); };
    const auto blips = draw();
    expect(blips.size() == 3, "MM-18: owned, enemy-owned and capture-point initial memories draw");
    if (blips.size() == 3) {
        expect(blips[2].colour == own && blips[1].colour == enemy
            && blips[0].colour == data::ui::Rgba8{100, 100, 100, 255},
            "MM-18: ordinary memories retain stored ownership; enemy capture points remain Neutral grey");
        expect(blips[2].remembered && blips[2].centre == ui::minimap_point(extents, 0, 50),
            "MM-18: hidden current position is not substituted for the immutable initial transform");
    }
    type.visible_to_enemy = false;
    expect(draw().size() == 1, "MM-18: initial knowledge retains enemy radar permission");

    auto transform = sim::math::identity_matrix();
    transform.rows[0][0] = fixed(-2);
    transform.rows[1][1] = fixed(3);
    expect(ui::minimap_world_half_size(transform, {-4, -2, -1}, {4, 2, 1}) == std::array<double, 2>{8, 6},
        "MM-17: copied model bounds preserve scale and reflected axes without accumulating old extents");
}

void test_radar_fog_contract() {
    ui::MinimapTypeLooks type;
    type.visible = true;
    const auto looks = [&](std::string_view) -> const ui::MinimapTypeLooks& { return type; };
    const auto extents = ui::minimap_extents(-1000, 1000, -500, 500);
    ui::MinimapUnit unit;
    unit.id = 8;
    unit.owner_colour = {255, 128, 0, 255};
    const auto draw = [&] { return ui::minimap_blips(std::span(&unit, 1), looks, extents, {}); };
    unit.radar.model_hidden = true;
    expect(draw().empty(), "WNO-41: ordinary hidden model rejects radar");
    type.visible_when_fogged = true;
    expect(draw().size() == 1, "WNO-41: true flag bypasses hidden model even for neutral ownership");
    unit.radar.radar_faded = true;
    expect(draw().size() == 1, "WNO-41: true flag also bypasses radar fade");
    type.visible_when_fogged = false;
    unit.radar.replay = true;
    expect(draw().size() == 1, "WNO-41: replay bypasses the same early checks");
    for (const bool replay : {false, true}) {
        type.visible_when_fogged = true;
        unit.radar.replay = replay;
        unit.radar.locally_visible = false;
        expect(draw().size() == 1, "WNO-41: a type shown when fogged needs no local sight");
        type.visible_when_fogged = false;
        // Without the flag, a drawn and unfaded model leaves only the local-sight gate.
        const auto fogged = unit.radar;
        unit.radar.model_hidden = false;
        unit.radar.radar_faded = false;
        expect(draw().empty(), "WNO-41: every other type needs local sight");
        unit.radar.interdicted = true;
        expect(draw().size() == 1, "WNO-41: active interdiction is a separate final admission");
        unit.radar = fogged;
        type.visible_when_fogged = true;
        unit.radar.interdicted = false;
        unit.radar.locally_visible = true;
        for (auto member : {&ui::MinimapLiveState::limbo, &ui::MinimapLiveState::jammed,
                            &ui::MinimapLiveState::stealthed}) {
            unit.hostile = true;
            unit.radar.*member = true;
            expect(draw().empty(), "WNO-41: flag/replay never bypass limbo, jamming or stealth");
            unit.radar.*member = false;
        }
        unit.in_nebula = true;
        expect(draw().empty(), "WNO-41: enemy nebula exclusion survives flag/replay");
        unit.in_nebula = false;
        type.visible_to_enemy = false;
        expect(draw().empty(), "WNO-41: enemy-radar permission survives flag/replay");
        type.visible_to_enemy = true;
        unit.radar.alive = false;
        expect(draw().empty(), "WNO-41: dead live identities never survive flag/replay");
        unit.radar.alive = true;
    }
    unit.hostile = false;
    unit.y = 700;
    expect(draw().empty(), "WNO-41: noncapital outside playable bounds rejects even inside radar square");
    unit.radar.capital_layer = true;
    expect(draw().size() == 1, "WNO-41: capital-layer routing preserves radar square admission");
    unit.y = 0;
    unit.selected = true;
    unit.capture = ui::MinimapCaptureColour{false, {100,100,100,255}, {200,0,100,255}, 0.25};
    expect(draw().front().colour == data::ui::Rgba8{125,75,100,255}, "WNO-43: progress overrides selected colour");
    unit.capture->raw_local_fog = true;
    expect(draw().front().colour == data::ui::Rgba8{100,100,100,255}, "WNO-43: raw fog overrides owner and progress");
    unit.hostile = true;
    unit.radar.display_enemies = false;
    expect(draw().size() == 1, "WNO-41: capture bypasses only enemy-display switch");
    unit.capture.reset();
    expect(draw().empty(), "WNO-41: ordinary enemies respect enemy-display switch");
    unit.hostile = false;
    unit.selected = false;
    expect(draw().front().colour == unit.owner_colour, "WNO-40: ordinary Hutt container keeps owner colour");
    const std::array<ui::MinimapPlayerColour, 5> players{{
        {1,0,false,{10,20,30,255}}, {2,0,false,{40,50,60,255}},
        {3,1,false,{70,80,90,255}}, {4,1,false,{100,110,120,255}}, {5,2,true,{100,100,100,255}}}};
    const data::ui::Rgba8 fallback{1,2,3,255};
    expect(ui::minimap_community_colour(players, 2, 1, true, fallback) == players[0].colour,
        "WNO-43: local allied community property uses local colour");
    expect(ui::minimap_community_colour(players, 4, 1, true, fallback) == players[2].colour,
        "WNO-43: enemy team uses representative colour");
    expect(ui::minimap_community_colour(players, 5, 1, true, fallback) == fallback
        && ui::minimap_community_colour(players, 99, 1, true, fallback) == fallback
        && ui::minimap_community_colour(players, 2, 1, false, fallback) == fallback,
        "WNO-43: neutral, unassigned and nonmultiplayer retain fallback");
    ui::MinimapMemory memory;
    memory.id = unit.id;
    memory.owner_colour = players[3].colour;
    memory.x = 123;
    memory.y = 321;
    memory.yaw_degrees = 40;
    const auto remembered = [&] { return ui::minimap_blips({}, looks, extents, {}, std::span(&memory,1)); };
    expect(remembered().empty(), "WNO-44: undiscovered identity has no remembered icon");
    memory.previously_revealed = true;
    expect(remembered().empty(), "WNO-44: known identity without retained model has no icon");
    memory.retained_model = true;
    type.visible_when_fogged = false;
    auto blips = remembered();
    expect(blips.size() == 1 && blips[0].remembered && blips[0].colour == memory.owner_colour
        && blips[0].centre == ui::minimap_point(extents, 123, 321),
        "WNO-44: stored transform/owner draw independently of live fogged flag");
    unit.owner_colour = memory.owner_colour;
    expect(draw().front().colour == blips.front().colour,
        "WNO-44: a non-capture blip keeps its supplied colour when it becomes remembered");
    memory.capture_point = true;
    expect(remembered().front().colour == data::ui::Rgba8{100,100,100,255}, "WNO-44: capture memory is neutral");
    type.visible = false;
    expect(remembered().size() == 1 && draw().empty(), "WNO-44: memory does not repeat live radar-type admission");
    type.visible = true;
    memory.y = 700;
    expect(remembered().empty(), "WNO-44: remembered transform must lie inside playable bounds");
    memory.y = 321;
    memory.hostile = true;
    memory.display_enemies = false;
    expect(remembered().empty(), "WNO-44: capture memory does not bypass enemy-display switch");
    memory.display_enemies = true;
    type.visible_to_enemy = false;
    expect(remembered().empty(), "WNO-44: remembered enemy requires enemy-radar permission");
    type.visible_to_enemy = true;
    type.hazard = true;
    expect(remembered().empty() && draw().empty(), "WNO-40/44: hazards never produce either identity");
}

void test_authored_radar_event() {
    auto event = tag("Event", "");
    event.attributes.push_back(attribute("name", "Default_Unit_Die"));
    event.children = {tag("Event_Model_Name", "custom.alo"), tag("Event_Model_Scale", "0.125"),
        tag("Event_Duration", "3.25"), tag("Event_Single_Instance", "Yes")};
    auto group = tag("RadarMapEvents", "");
    group.children.push_back(event);
    auto root = tag("RadarMap", "");
    root.children.push_back(group);
    const auto parsed = ui::radar_event_data(&root, "DEFAULT_UNIT_DIE");
    expect(parsed && parsed->model == "custom.alo" && near(parsed->scale, 0.125)
        && near(parsed->duration, 3.25) && parsed->singleton, "authored radar model and policy are loaded by name");
    expect(!ui::radar_event_data(&root, "unknown"), "an absent event supplies no fallback art");
    struct Marker { bool active{}; std::optional<std::uint32_t> beacon_player; std::size_t art{}; double born{}; };
    std::array<Marker, 4> slots{{{true, 2, 4, 0.0}, {true, {}, 5, 1.0}, {true, {}, 6, 2.0}, {false, {}, 0, 0.0}}};
    expect(ui::radar_event_slot(slots, 5, false, true) == &slots[1], "single-instance replaces matching ordinary event");
    expect(ui::radar_event_slot(slots, 5, false, false) == &slots[3], "non-singleton events may coexist");
    expect(ui::radar_event_alive(3.24, parsed ? parsed->duration : 0.0)
        && !ui::radar_event_alive(3.25, parsed ? parsed->duration : 0.0), "authored lifetime controls expiry");
}

void test_beacon_event_pool() {
    struct Marker { bool active{}; std::optional<std::uint32_t> beacon_player; std::size_t art{}; double born{}; };
    std::array<Marker, 4> slots{{{true, 1, 3, 0.0}, {true, {}, 0, 1.0},
                                 {true, {}, 1, 2.0}, {true, 2, 3, 3.0}}};
    // A burst of ordinary clicks must never evict either live beacon, even when the oldest is a beacon.
    for (int i = 0; i < 20; ++i) {
        auto* slot = ui::radar_event_slot(slots, 0, false, false);
        expect(slot && !slot->beacon_player, "ordinary radar events cannot evict live beacons");
        if (slot) { slot->active = true; slot->art = 0; slot->born = 4.0 + i; }
    }
    expect(slots[0].beacon_player == 1U && slots[3].beacon_player == 2U, "multiple beacon slots survive a burst");
    slots[0].active = false; // Replacement by the same owner reuses the released slot.
    auto* replacement = ui::radar_event_slot(slots, 0, false, false);
    expect(replacement == &slots[0], "a replacement reuses the released beacon slot");
    if (replacement) *replacement = {true, 1, 3, 25.0};
    expect(ui::radar_event_alive(2.49, 2.5) && !ui::radar_event_alive(2.5, 2.5),
        "the authored duration expires at its boundary");
    slots[0].active = false; // Expiry releases the slot for the next order.
    expect(ui::radar_event_slot(slots, 0, false, false) == &slots[0], "an expired beacon slot is reusable");
    expect(ui::minimap_beacon_layer_z > ui::minimap_event_layer_z, "beacons draw above ordinary radar events");
    ui::FlashWave battle, galaxy;
    battle.reset(); galaxy.reset();
    for (const double elapsed : {0.0, 0.125, 0.25, 0.5, 0.8}) {
        battle.advance(elapsed); galaxy.advance(elapsed);
        expect(near(battle.level(), galaxy.level()), "battle ring and galaxy radar share the wall-clock waveform");
    }
}

void minimap_frame_types() {
    struct Hud final {
        ui::MinimapTypeLooks ship, obstacle, unknown;
        int reads{};
        const ui::MinimapTypeLooks& minimap_looks(const std::string_view name) {
            ++reads;
            if (name == "ship") return ship;
            if (name == "rock") return obstacle;
            return unknown;
        }
    } hud;
    struct Tables final {
        int ship{};
        mutable int reads{};
        const int* find(const std::string_view name) const {
            ++reads;
            return name == "ship" ? &ship : nullptr;
        }
    } tables;
    constexpr auto high = std::numeric_limits<std::uint64_t>::max();
    std::map<std::uint64_t, std::string> names{{0, "ship"}, {high, "rock"}};
    using Types = presentation::godot_backend::MinimapFrameTypes<Hud, Tables, 1>;
    {
        Types types(names, hud, &tables);
        expect(types.name(0) == &names.at(0) && hud.reads == 0 && tables.reads == 0,
            "a type name alone must not trigger unit or HUD resolution");
        expect(&types.looks(0) == &hud.ship && &types.looks(0) == &hud.ship && hud.reads == 1
            && types.unit(0) == &tables.ship && types.unit(0) == &tables.ship && tables.reads == 1,
            "repeat blips share their type data within the frame");
        expect(types.name(high) == &names.at(high) && &types.looks(high) == &hud.obstacle
            && !types.unit(high) && !types.unit(high) && tables.reads == 2,
            "a colliding obstacle must replace the whole row and remember its missing unit");
        expect(!types.name(7) && !types.unit(7) && &types.looks(7) == &hud.unknown
            && types.unit(0) == &tables.ship && &types.looks(0) == &hud.ship,
            "unknown types use the empty label and collisions never leak names or looks");
    }
    names.at(0) = "rock";
    Types next(names, hud, nullptr);
    expect(&next.looks(0) == &hud.obstacle && !next.unit(0),
        "a new frame must see new bindings and allow a missing table");
}

void test_land_minimap_surface() {
    using namespace presentation::godot_backend;
    using Fixed = sim::math::Fixed;
    const auto fixed = [](std::int64_t n) { return Fixed::from_raw(n * Fixed::scale); };
    sim::tactical::LandTerrainInput input;
    input.width = 5;
    input.height = 3;
    input.spacing = fixed(100);
    for (int y = 0; y < 3; ++y) input.heights.insert(input.heights.end(), 5, fixed(y * 10));
    input.surfaces.resize(15);
    input.passability.resize(15);
    const auto built = sim::tactical::LandTerrain::build(sim::tactical::LandTerrainInput(input));
    expect(static_cast<bool>(built), "land radar terrain fixture");
    if (!built) return;
    const auto& terrain = built.value();
    const auto extents = land_minimap_extents(terrain);
    expect(extents.playable_max_x == 400 && extents.playable_max_y == 200
        && extents.min_y == -100 && extents.max_y == 300, "terrain sample bounds, square radar and vertical padding");
    expect(ui::minimap_world(extents, {-0.5, 0.25}) == std::array<double, 2>{100, 150}
        && ui::minimap_point(extents, 100, 150) == ui::MinimapPoint{-0.5, 0.25}, "land input and terrain share source XY");
    // MM-23: the cell classes, bottom row (y 0) then middle row (y 100).
    ui::MinimapPassabilityColours colours;
    colours.clear = {10, 0, 0, 255};
    colours.steep = {20, 0, 0, 255};
    colours.impassable = {30, 0, 0, 255};
    colours.water = {40, 0, 0, 255};
    colours.obstacle = {50, 0, 0, 255};
    auto classes = input;
    classes.passability = {1, 2, 256, 32, 1, 256, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    const auto classed = sim::tactical::LandTerrain::build(std::move(classes));
    expect(static_cast<bool>(classed), "land radar passability fixture");
    if (!classed) return;
    sim::tactical::LandOccupation building;
    building.primary_passability = 16;
    building.primary_cells = {7};
    const auto occupations = std::span(&building, 1); // a vector copy trips gcc 14 -Warray-bounds
    const std::vector<sim::tactical::LandMovementMask> masks{{"Obstacle", 16}, {"Water", 256}};
    const auto pixels = land_minimap_passability(classed.value(), occupations, colours, extents, {4, 4}, masks);
    const auto red = [&](const std::size_t column, const std::size_t row) { return pixels[(row * 4 + column) * 4]; };
    // Pixel corners: x 0, 100, 200, 300 and y 300 (clamped, outside), 200, 100, 0.
    expect(pixels.size() == 64 && red(0, 0) == 0 && pixels[3] == 255, "beyond the playable box is black");
    expect(red(0, 3) == 10 && red(1, 3) == 20 && red(2, 3) == 30 && red(3, 3) == 40,
        "clear, steep, impassable and water cells take their colours");
    expect(red(0, 2) == 30 && red(1, 2) == 10 && red(2, 2) == 50, "north is up; a static occupant is an obstacle");
    building.primary_passability = 256;
    const auto wet = land_minimap_passability(classed.value(), std::span(&building, 1), colours, extents, {4, 4}, masks);
    expect(wet[(2 * 4 + 2) * 4] == 40, "primary Water override uses binding bit 256 despite map Water bit 32");
    expect(land_minimap_passability(classed.value(), {}, colours, extents, {8, 8}).size() == 256
        && land_minimap_passability(classed.value(), {}, colours, extents, {0, 0}).empty(), "resize and deferred layout");
    const auto framed = land_minimap_extents(classed.value(), std::array<double, 4>{100, 0, 300, 100});
    expect(framed.playable_min_x == 100 && framed.min_x == 100 && framed.max_x == 300 && framed.min_y == -50
        && framed.max_y == 150, "the authored playable box frames the radar, squared");

    presentation::FixedCamera camera;
    camera.width = camera.height = 100;
    camera.vertical_fov_degrees = 90;
    camera.eye = {200, 80, -100};
    camera.target = {200, 0, -100};
    camera.up = {0, 0, -1};
    const auto start = land_minimap_ground(camera, terrain);
    // Top-left ray (200-t,100+t,80-t) hits z=y/10 at t=700/11.
    expect(start && near((*start)[0][0], 200 - 700.0 / 11, 0.001)
        && near((*start)[0][1], 100 + 700.0 / 11, 0.001), "guide intersects the pitched terrain");
    camera.eye[0] = camera.target[0] = 220;
    const auto moved = land_minimap_ground(camera, terrain);
    camera.width = 150;
    const auto wider = land_minimap_ground(camera, terrain);
    expect(start && moved && wider && near((*moved)[0][0] - (*start)[0][0], 20, 0.001)
        && (*wider)[0][0] < (*moved)[0][0], "guide follows camera pan and aspect independently of simulation ticks");

    // LC-85: 5x3 cells extend to (500,300). Northern playable pixels
    // sample row one, not row zero. Check the ramp and immediate retirement.
    using Row = std::vector<std::uint8_t>;
    using Rows = std::vector<std::shared_ptr<const Row>>;
    Rows rows{std::make_shared<Row>(5U, std::uint8_t{0}), std::make_shared<Row>(Row{255, 128, 0, 0, 0}), std::make_shared<Row>(5U, std::uint8_t{0})};
    ui::MinimapFogCells cells{0, 300, 100, 5, 3, {}, std::make_shared<Rows>(rows)};
    const data::ui::Rgba8 tint{2, 4, 6, 160};
    ui::MinimapFog fog;
    fog.resize(4, 4);
    expect(fog.advance_land(extents, cells, tint, true) && fog.texels()[3] == 0 && fog.texels()[19] == 0
        && fog.texels()[23] == 80 && fog.texels()[35] == 160, "land fog orientation, regrowth alpha and padding");
    cells.rows = std::make_shared<Rows>(rows);
    expect(!fog.advance_land(extents, cells, tint, true), "unchanged published rows need no upload");
    rows[1] = rows[0];
    cells.rows = std::make_shared<Rows>(rows);
    expect(fog.advance_land(extents, cells, tint, true) && fog.texels()[19] == 160, "old sight clears on the same update");
    fog.resize(8, 8);
    expect(fog.advance_land(extents, cells, tint, true) && fog.fogged() == 32, "resize rebuilds every row");
    expect(fog.advance_land(extents, cells, tint, false) && !fog.fogged(), "reveal clears only the radar overlay");
    expect(fog.advance_land(extents, cells, tint, true) && fog.fogged() == 32, "normal fog is restored");
}

// MM-21: land map objects under fog.
void test_land_minimap_map_objects() {
    ui::MinimapSettings settings;
    settings.land = true;
    const auto extents = ui::minimap_extents(0, 100, 0, 100);
    ui::MinimapTypeLooks type;
    type.visible = true;
    const auto looks = [&](std::string_view) -> const ui::MinimapTypeLooks& { return type; };
    ui::MinimapUnit point;
    point.id = 5;
    point.type = "Point";
    point.x = point.y = 50;
    point.owner_colour = {200, 0, 0, 255};
    point.map_object = true;
    point.radar.locally_visible = false;
    point.radar.radar_faded = true; // the viewer has no fade for what it never saw
    point.capture = ui::MinimapCaptureColour{true, {200, 0, 0, 255}, {200, 0, 0, 255}, 0.0};
    const auto blips = [&](std::span<const ui::MinimapMemory> memories = {}) {
        return ui::minimap_blips(std::span<const ui::MinimapUnit>(&point, 1), looks, extents, settings, memories);
    };
    auto shown = blips();
    expect(shown.size() == 1 && !shown[0].remembered && shown[0].colour == data::ui::Rgba8{200, 0, 0, 255},
        "a map object without the fog behaviour is live under fog in its owner's colour");
    // MM-24: the same point changes colour as ownership changes, even outside sight.
    const auto neutral = ui::neutral_faction_colour(settings);
    type.reinforcement_point = true;
    type.range_icon = "landing.tga";
    point.capture = ui::MinimapCaptureColour{true, neutral, neutral, 0.0};
    shown = blips();
    expect(shown.size() == 1 && shown[0].colour == neutral, "an unclaimed post stays neutral");
    point.capture = ui::MinimapCaptureColour{true, neutral, point.owner_colour, 1.0};
    point.hostile = true;
    shown = blips();
    expect(shown.size() == 1 && shown[0].colour == point.owner_colour && !shown[0].remembered,
        "an enemy capture changes a never-fogged post to the new owner's colour");
    point.hostile = false;
    point.deploy_radius = 15;
    shown = blips();
    expect(shown.size() == 2 && shown[0].icon == "landing.tga" && near(shown[0].half_size[0], 0.3)
        && shown[0].colour.a == 100, "a highlighted landing zone uses its enabling radius");
    point.deploy_radius = 0;
    type.reinforcement_point = false;
    point.map_object = false;
    expect(blips().empty(), "a unit without sight stays hidden");
    point.map_object = true;
    type.hides_when_fogged = true;
    expect(blips().empty(), "a fogging object not known from the start stays hidden");
    type.initially_known = true;
    shown = blips();
    expect(shown.size() == 1 && shown[0].remembered && shown[0].colour == ui::neutral_faction_colour(settings),
        "an initially known capture point is a grey memory");
    point.hostile = true;
    point.capture.reset();
    type.reinforcement_point = true;
    shown = blips();
    expect(shown.size() == 1 && shown[0].remembered && shown[0].colour == point.owner_colour,
        "an initially known enemy landing point retains its owner colour");
    type.reinforcement_point = false;
    type.base_shield = true;
    type.hides_when_fogged = false;
    type.range_icon = "range.tga";
    type.shield_radius = 25;
    shown = blips();
    expect(shown.size() == 2 && shown[0].icon == "range.tga" && near(shown[0].half_size[0], 0.5)
        && shown[0].colour.a == 100 && shown[1].colour == point.owner_colour, "base shield range and live marker");
    point.radar.stealthed = true;
    expect(blips().empty(), "a hidden enemy leaks no range");
    point.radar.stealthed = false;
    settings.land = false;
    expect(blips().empty(), "space keeps its own memory route");
}

void test_land_minimap_contacts() {
    using presentation::godot_backend::land_minimap_contact;
    units::LandCompany company;
    company.team_type = "ModTeam";
    auto& member = company.members.emplace_back();
    member.type = "ModInfantry";
    member.create_team = true;
    const std::array<sim::EntityId, 2> roster{13, 17};
    std::map<sim::EntityId, ui::MinimapUnit> units_by_id;
    for (const auto id : roster) {
        auto& row = units_by_id[id];
        row.id = id;
        row.type = member.type;
        row.x = id == 13 ? 10 : 30;
        row.y = 25;
        row.owner_colour = {28, 99, 150, 255};
        row.team_radar_visible = true;
    }
    const auto lookup = [&](sim::EntityId id) -> std::optional<ui::MinimapUnit> {
        if (!units_by_id.contains(id)) return std::nullopt;
        return units_by_id.at(id);
    };
    const auto contact = [&] { return land_minimap_contact(7, &company, roster, lookup); };
    auto team = contact();
    expect(team && team->team && team->id == 7 && team->type == "ModTeam" && team->x == 20
        && team->owner_colour == data::ui::Rgba8{28, 99, 150, 255}, "one authored team at the visible mean in its lobby colour");
    units_by_id[17].radar.locally_visible = false;
    units_by_id[17].x = 900;
    team = contact();
    expect(team && team->x == 10, "a hidden member cannot shift a visible marker");
    units_by_id[17].radar.locally_visible = true;
    units_by_id[13].radar.locally_visible = false;
    expect(!contact(), "no team marker through a hidden leader");
    units_by_id.erase(13);
    team = contact();
    expect(team && team->id == 7 && team->x == 900, "next surviving member takes over the same root");
    units_by_id[17].team_radar_visible = false;
    expect(!contact(), "team style alone cannot confer radar permission");
    units_by_id[17].team_radar_visible = true;
    const std::array<sim::EntityId, 1> single{17};
    const auto solo = [&] { return land_minimap_contact(7, &company, single, lookup); };
    const auto single_team = solo();
    expect(single_team && single_team->id == 7, "a single created team member still uses its root");
    member.create_team = false;
    const auto vehicle = solo();
    expect(vehicle && vehicle->id == 17 && !vehicle->team && vehicle->type == member.type,
        "an unteamed vehicle keeps the physical identity instead of the command wrapper");
    units_by_id.clear();
    expect(!contact() && !solo(), "a stale roster has no blip after removal");

    ui::MinimapSettings settings;
    settings.land = true;
    const auto bounds = ui::minimap_extents(0, 100, 0, 100);
    ui::MinimapTypeLooks structure;
    structure.visible = true;
    const auto looks = [&](std::string_view) -> const ui::MinimapTypeLooks& { return structure; };
    ui::MinimapUnit post{23, "ModStructure", {22, 56, 88, 255}, true, false};
    post.x = 80;
    post.y = 90;
    post.radar.locally_visible = false;
    ui::MinimapMemory prior;
    prior.id = post.id;
    prior.type = post.type;
    prior.owner_colour = {180, 90, 50, 255};
    prior.x = 25;
    prior.y = 75;
    prior.hostile = prior.previously_revealed = prior.retained_model = true;
    const auto draw = [&] {
        return ui::minimap_blips(std::span(&post, 1), looks, bounds, settings, std::span(&prior, 1));
    };
    const auto remembered = draw();
    expect(remembered.size() == 1 && remembered.front().remembered && remembered.front().colour == prior.owner_colour
        && remembered.front().centre == ui::MinimapPoint{-0.5, 0.5}, "hidden replacements cannot update a remembered post");
    prior.display_enemies = false;
    expect(draw().empty(), "a hostile memory respects the observer's radar permission");
    prior.display_enemies = true;
    prior.retained_model = false;
    expect(draw().empty(), "retiring a remembered model removes its contact");
    structure.visible_when_fogged = true;
    post.radar.display_enemies = false;
    expect(draw().empty(), "a fog exception alone never grants enemy radar permission");
    post.capture = ui::MinimapCaptureColour{true, post.owner_colour, prior.owner_colour, 0.5};
    const auto captured = draw();
    expect(captured.size() == 1 && captured.front().id == post.id
        && captured.front().colour == ui::neutral_faction_colour(settings), "raw fog hides the live capture colour");
    post.radar.stealthed = true;
    expect(draw().empty(), "capture permission never reveals a stealthed enemy");
}

void minimap_ordered_membership() {
    using Entity = std::uint64_t;
    using presentation::godot_backend::MinimapOrderedKeys;
    constexpr Entity high = std::numeric_limits<Entity>::max();
    const std::map<Entity, Entity> members{{0, 3}, {2, 3}, {9, 8}, {high - 1, 8}};
    const std::map<Entity, std::vector<Entity>> teams{{3, {0, 2}}, {8, {9, high - 1}}};
    MinimapOrderedKeys member_ids(members);
    MinimapOrderedKeys team_ids(teams);
    // Duplicate, missing and backwards IDs, including queries after both cursors reach the end.
    for (const Entity id : std::vector<Entity>{0, 0, 1, 2, 3, 3, 5, 2, 3, 7, 8, 9, high - 1, high, 0, 8, 4, high}) {
        const bool grouped = member_ids.contains(id) || team_ids.contains(id);
        expect(grouped == (members.contains(id) || teams.contains(id)),
            "MM-15: the ordered walk must admit exactly the individual radar identities");
    }
    const std::map<Entity, Entity> empty;
    MinimapOrderedKeys none(empty);
    expect(!none.contains(high) && !none.contains(0), "empty rosters leave all solo units eligible");
}

void minimap_squadron_preparation() {
    using Entity = std::uint64_t;
    struct Unit { Entity entity; bool hostile; };
    struct Matrix { std::array<std::array<double, 4>, 3> rows{}; };
    struct Instance { int type_id{}; Matrix fixed_transform; };
    struct Pose { std::array<double, 2> position; double yaw_degrees; };
    struct Frame {
        std::shared_ptr<int> latest = std::make_shared<int>(0);
        std::uint64_t number{1};
        std::vector<Unit> visible{{20, false}, {10, true}};
        std::map<Entity, std::vector<Entity>> teams{{3, {7, 10, 30, 20}}, {4, {30, 20}}, {5, {7}}, {6, {20}}};
        std::map<Entity, Instance> instances;
        mutable int samples{};
        const Frame& battle_frame() const { return *this; }
        std::uint64_t live_frames() const { return number; }
        const auto& visible_units() const { return visible; }
        const auto& squadron_members() const { return teams; }
        const Frame& snapshot_index() const { return *this; }
        const Instance* instance(Entity id) const {
            const auto it = instances.find(id);
            return it == instances.end() ? nullptr : &it->second;
        }
        std::optional<Pose> unit_frame(Entity id) const {
            ++samples;
            if (id == 10) return Pose{{2.0, 7.0}, 45.0};
            if (id == 20) return Pose{{5.0, 8.0}, 90.0};
            return std::nullopt;
        }
    } live;
    for (const int id : {3, 4, 5, 10, 20, 30}) live.instances[static_cast<Entity>(id)].type_id = id;
    live.instances[30].fixed_transform.rows[0][3] = 8.0;
    live.instances[30].fixed_transform.rows[1][3] = 3.0;
    presentation::godot_backend::MinimapSquadrons<Entity, int> prepared;
    const auto convert = [](const double raw) { return raw; };
    prepared.prepare(live, convert);
    const auto samples = live.samples;
    prepared.consume(live, convert);
    expect(live.samples == samples && prepared.rows.size() == 3 && prepared.rows[0].entity == 3
        && prepared.rows[0].hostile && prepared.rows[0].pose && prepared.rows[0].pose->x == 5.0
        && prepared.rows[0].pose->y == 6.0 && prepared.rows[0].pose->yaw_degrees == 45.0,
        "MM-15: use the first survivor, all live positions and the same prepared frame exactly once");
    expect(!prepared.rows[1].pose && !prepared.rows[2].pose && prepared.types == std::vector<int>{10, 30, 20, 30, 20}
        && prepared.rows[1].first_type == 3 && prepared.rows[1].end_type == 5,
        "MM-15: keep type checks in order for hidden leaders and skip absent containers and members");
    expect(prepared.shown(live.visible, 20) == &live.visible.front() && !prepared.shown(live.visible, 30),
        "unsorted visibility lookup preserves the source unit");
    live.visible = {{20, false}};
    prepared.consume(live, convert);
    expect(!prepared.rows[0].pose, "a second consumer rebuilds instead of using stale visibility");
    prepared.prepare(live, convert);
    ++live.number;
    live.visible = {{10, false}, {20, true}};
    prepared.consume(live, convert);
    expect(prepared.rows[0].pose && !prepared.rows[0].hostile, "a new frame on the same tick needs new poses");
    prepared.prepare(live, convert);
    live.latest = std::make_shared<int>(1);
    live.visible.clear();
    prepared.consume(live, convert);
    expect(!prepared.rows[0].pose, "a replacement snapshot cannot reuse the previous pose");
    prepared.prepare(live, convert);
    prepared.invalidate();
    live.visible = {{10, true}};
    prepared.consume(live, convert);
    expect(prepared.rows[0].pose && prepared.rows[0].hostile, "skipped sync invalidates at process entry");
}

} // namespace

int main() {
    test_signed_distance_never_flips();
    test_wheel_turns_the_field_of_view();
    minimap_frame_types();
    test_land_minimap_surface();
    test_land_minimap_map_objects();
    test_land_minimap_contacts();
    minimap_ordered_membership();
    minimap_squadron_preparation();
    const std::array<ui::MinimapSquadronMember, 3> members{{{0, 0, 35, true},
        {6, 3, 70, false}, {0, 0, 100, true}}};
    const auto pose = ui::minimap_squadron_pose(members);
    expect(pose && near(pose->x, 2) && near(pose->y, 1),
        "MM-15: radar uses the member mean, including hidden members, rather than the box centre");
    expect(pose && pose->yaw_degrees == 35,
        "MM-15: facing comes from the first live member");
    auto hidden_leader = members;
    hidden_leader[0].visible = false;
    expect(!ui::minimap_squadron_pose(hidden_leader), "MM-15: another seen member cannot bypass leader fog");
    expect(!ui::minimap_squadron_pose({}), "MM-15: an empty or docked team has no identity");
    const auto survivor = ui::minimap_squadron_pose(std::span(members).last(1));
    expect(survivor && survivor->yaw_degrees == 100 && survivor->x == 0,
        "MM-15: deleting members changes the centre and the first live member together");
    if (const auto filesystem = test::ui::foc_corpus("hazard minimap")) {
        const auto catalog = data::load_catalog(*filesystem, data::Profile::foc);
        expect(static_cast<bool>(catalog), "stock catalog loads for inherited asteroid-base radar policy");
        if (catalog) {
            const auto hutt = ui::minimap_type_looks("Skirmish_Hutt_Asteroid_Base", &catalog.value().catalog);
            expect(hutt.visible && hutt.visible_when_fogged && hutt.icon == "i_radar_station1_p.tga",
                "MM-06/12: the skirmish asteroid base inherits radar permission and icon from its parent type");
            // MM-06/07/15: a no-slot owner supplies colour, not radar type permission.
            const auto settings = ui::minimap_settings(*filesystem);
            const auto pirates = ui::faction_colour(settings, "Pirates");
            expect(pirates == data::ui::Rgba8{255, 128, 0, 255}, "MM-07: Pirates supplies orange without a lobby slot");
            const std::array<ui::MinimapSquadronMember, 2> pirate_members{{{100, 50, 30, true}, {120, 70, 60, true}}};
            const auto pirate_pose = ui::minimap_squadron_pose(pirate_members);
            expect(pirate_pose.has_value(), "MM-15: a visible pirate leader admits the squadron pose");
            if (pirate_pose && pirates) {
                ui::MinimapUnit pirate;
                pirate.id = 4153;
                pirate.type = "Team";
                pirate.team = true;
                pirate.hostile = true;
                pirate.owner_colour = *pirates;
                pirate.x = pirate_pose->x;
                pirate.y = pirate_pose->y;
                pirate.yaw_degrees = pirate_pose->yaw_degrees;
                const auto team = ui::minimap_type_looks("Team", &catalog.value().catalog);
                const auto starviper = ui::minimap_type_looks("StarViper_Team", &catalog.value().catalog);
                const auto looks = [&](const std::string_view type) -> const ui::MinimapTypeLooks& {
                    return type == "Team" ? team : starviper;
                };
                const auto draw = [&] {
                    return ui::minimap_blips(std::span(&pirate, 1), looks,
                        ui::minimap_extents(-1000, 1000, -1000, 1000), settings);
                };
                const auto blips = draw();
                expect(blips.size() == 1 && blips.front().id == pirate.id && blips.front().colour == *pirates,
                    "MM-07/15: a radar-enabled pirate squadron draws one orange blip without a seat");
                pirate.type = "StarViper_Team";
                expect(!starviper.visible && draw().empty(),
                    "MM-06: stock StarViper_Team omits radar permission; owner colour cannot override it");
                pirate.team_radar_visible = ui::minimap_type_looks("Starviper_Fighter", &catalog.value().catalog).visible;
                const auto starviper_blips = draw();
                expect(starviper_blips.size() == 1 && starviper_blips.front().colour == *pirates
                    && starviper_blips.front().icon == starviper.icon,
                    "MM-07/15: radar-visible Starviper craft admit one orange team-styled blip without a seat");
                pirate.team_radar_visible = false;
                expect(draw().empty(), "MM-15: a squadron with no radar-visible live craft remains hidden");
                pirate.team = false;
                pirate.team_radar_visible = true;
                expect(draw().empty(), "MM-06: the member permission override applies only to teams");
            }
        }
        const auto constants = data::load_document(*filesystem, "data/xml/gameconstants.xml");
        expect(static_cast<bool>(constants), "stock GameConstants load for fallback contracts");
        if (constants) {
            expect(presentation::space::fog_looks(constants.value().root).diagnostics.empty(),
                   "stock FoC fog constants load with zero problems");
            expect(ui::battle_message_looks(constants.value().root).diagnostics.empty(),
                   "stock FoC battle-message constants load with zero problems");
        }
        const auto settings = ui::minimap_settings(*filesystem);
        expect(settings.diagnostics.empty(), "WHZ-71/72: installed FoC hazard settings load without fallback diagnostics");
        expect(settings.nebula == data::ui::Rgba8{255, 255, 255, 64}, "WHZ-71: installed nebula effect RGBA matches FoC");
        expect(settings.field == data::ui::Rgba8{103, 130, 139, 127}, "WHZ-72: installed hazard fill RGBA matches FoC");
        expect(settings.field_border == data::ui::Rgba8{174, 171, 200, 127}, "WHZ-72: installed hazard border RGBA matches FoC");
        expect(ui::faction_colour(settings, "Hutts") == data::ui::Rgba8{255,128,0,255},
            "WNO-40: installed expansion Hutt faction supplies ordinary orange radar colour");
    }
    const auto extents = ui::minimap_extents(-1000, 1000, -1000, 1000);
    const ui::MinimapHazard hazard{0, 0, 1000, 600};
    const auto single = ui::minimap_hazards(std::span(&hazard, 1), extents, {}, 80, 80);
    const std::array<ui::MinimapHazard, 2> overlap{hazard, hazard};
    expect(single == ui::minimap_hazards(overlap, extents, {}, 80, 80), "WHZ-72: overlap forms one mask without additive colour");
    expect(single.size() == 80 * 80 * 4 && single[(40 * 80 + 39) * 4 + 3] == 127,
        "WHZ-72: the field interior has the authored fill alpha");
    const auto clear = ui::minimap_hazards({}, extents, {}, 80, 80);
    expect(std::all_of(clear.begin(), clear.end(), [](const auto value) { return value == 0; }),
        "WHZ-72: rebuilding without registered hazards clears the map");
    expect(ui::minimap_hazards(overlap, extents, {}, 0, 80).empty(), "WHZ-72: invalid drawable dimensions leave retry to the view");
    expect(near(ui::flash_level(ui::advance_flash(ui::flash_period_seconds, 0.125)), 0.75),
        "TM-08: the wall-time flash fades through three quarters");
    expect(near(ui::flash_level(ui::advance_flash(ui::flash_period_seconds, 1.0)), 1.0),
        "TM-08: whole periods restart at full intensity");
    expect(near(ui::flash_level(ui::advance_flash(0.125, 0.25)), 0.75),
        "TM-08: a frame crossing the boundary wraps the waveform");
    test_settings();
    test_faction_colour_resolver();
    test_authored_radar_event();
    test_beacon_event_pool();
    test_faction_registry();
    test_coop_player_colours();
    test_mapping();
    test_blips();
    test_enemy_radar_visibility();
    test_point_and_scale();
    test_background_projection();
    test_skirmish_footprint_independent_geometry();
    test_skirmish_footprint_before_after();
    test_guide();
    test_clip();
    test_fog();
    test_fog_cells();
    test_radar_fog_contract();
    test_initial_radar_knowledge();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " minimap check(s) failed\n";
        return 1;
    }
    std::cout << "ui minimap passed\n";
    return 0;
}
