// OS-01 to OS-05 (docs/behaviour/occlusion-silhouettes.md): the type tag, the game constant, which units show a
// silhouette and which colour it takes.
#include "eawr/data/xml.hpp"
#include "eawr/presentation/ui/minimap.hpp"
#include "eawr/presentation/ui/occlusion_silhouette.hpp"
#include "ui_test_support.hpp"

#include <array>
#include <iostream>
#include <string>
#include <utility>

namespace {

using namespace eawr;
using test::ui::expect;
namespace ui = presentation::ui;

data::EffectiveObject object_with(const std::string& tag, const std::string& text) {
    data::EffectiveObject object;
    object.object_id = "TEST_UNIT";
    if (!tag.empty()) {
        data::EffectiveValue value;
        value.value.name = tag;
        value.value.raw_text = text;
        object.values.push_back(std::move(value));
    }
    return object;
}

data::XmlNode constants_with(const std::string& text) {
    data::XmlNode root;
    root.name = "GameConstants";
    if (!text.empty()) {
        data::XmlNode child;
        child.name = "Occlusion_Silhouettes_Enabled";
        child.raw_text = text;
        root.children.push_back(std::move(child));
    }
    return root;
}

void type_tag() {
    // OS-01: no tag, off; the retail boolean spellings read as on or off.
    expect(!ui::occlusion_silhouette_type_enabled(object_with("", "")), "a type without the tag shows no silhouette");
    expect(ui::occlusion_silhouette_type_enabled(object_with("Occlusion_Silhouette_Enabled", "1")), "1 enables");
    expect(ui::occlusion_silhouette_type_enabled(object_with("Occlusion_Silhouette_Enabled", " Yes ")), "Yes enables");
    expect(ui::occlusion_silhouette_type_enabled(object_with("occlusion_silhouette_enabled", "True")), "tag names ignore case");
    expect(!ui::occlusion_silhouette_type_enabled(object_with("Occlusion_Silhouette_Enabled", "0")), "0 disables");
    expect(!ui::occlusion_silhouette_type_enabled(object_with("Occlusion_Silhouette_Enabled", "No")), "No disables");
    expect(!ui::occlusion_silhouette_type_enabled(object_with("Occlusion_Silhouette_Enabled", "")), "an empty value keeps the default");
    expect(!ui::occlusion_silhouette_type_enabled(object_with("Occlusion_Silhouette_Enabled", "TBD")), "TBD keeps the default");
}

void constant() {
    // OS-02: the game constant defaults on, and reads like the other GameConstants booleans.
    const auto absent_file = ui::minimap_settings(nullptr, nullptr, nullptr);
    expect(absent_file.occlusion_silhouettes, "a missing GameConstants file keeps the constant on");
    const auto none = constants_with("");
    expect(ui::minimap_settings(nullptr, &none, nullptr).occlusion_silhouettes, "a GameConstants file without the tag keeps it on");
    for (const char* off : {"false", "No", "0"}) {
        const auto node = constants_with(off);
        expect(!ui::minimap_settings(nullptr, &node, nullptr).occlusion_silhouettes, "an explicit off turns the constant off");
    }
    for (const char* on : {"true", "Yes", "1"}) {
        const auto node = constants_with(on);
        expect(ui::minimap_settings(nullptr, &node, nullptr).occlusion_silhouettes, "an explicit on keeps the constant on");
    }
    const auto bad = constants_with("maybe");
    expect(ui::minimap_settings(nullptr, &bad, nullptr).occlusion_silhouettes, "a malformed value keeps the default");
}

void enable_matrix() {
    ui::OcclusionSilhouetteInput input;
    input.lobby_colour = std::array<std::uint8_t, 3>{10, 20, 30};
    input.faction_colour = std::array<std::uint8_t, 3>{200, 150, 100};
    expect(!ui::occlusion_silhouette_style(input), "a type without the tag shows none");
    input.type_enabled = true;
    expect(ui::occlusion_silhouette_style(input).has_value(), "type and constant on: a silhouette");
    input.constant_enabled = false;
    expect(!ui::occlusion_silhouette_style(input), "the constant off removes every silhouette");
    input.constant_enabled = true;
    input.death_clone = true;
    expect(!ui::occlusion_silhouette_style(input), "a death clone shows none");
    input.death_clone = false;
    input.dead = true;
    expect(!ui::occlusion_silhouette_style(input), "a dead unit shows none");
}

void colour_selection() {
    ui::OcclusionSilhouetteInput input;
    input.type_enabled = true;
    input.lobby_colour = std::array<std::uint8_t, 3>{10, 20, 30};
    input.faction_colour = std::array<std::uint8_t, 3>{200, 150, 100};
    // OS-05: a multiplayer mode takes the lobby colour; a solo space game takes the faction colour.
    input.multiplayer_mode = true;
    auto style = ui::occlusion_silhouette_style(input);
    expect(style && style->rgb == std::array<std::uint8_t, 3>{10, 20, 30}, "multiplayer: the lobby colour");
    input.multiplayer_mode = false;
    style = ui::occlusion_silhouette_style(input);
    expect(style && style->rgb == std::array<std::uint8_t, 3>{200, 150, 100}, "otherwise: the faction colour");
    // An owner without the colour the mode needs shows none, not an invented one.
    input.faction_colour.reset();
    expect(!ui::occlusion_silhouette_style(input), "no faction colour: no silhouette");
    input.multiplayer_mode = true;
    input.lobby_colour.reset();
    expect(!ui::occlusion_silhouette_style(input), "no lobby colour: no silhouette");
}

void land_player_colour() {
    ui::OcclusionSilhouetteInput input;
    input.type_enabled = true;
    input.land_player_view = true;
    const std::array<std::uint8_t, 3> faction{203, 91, 61};
    const std::array<std::uint8_t, 3> chosen{37, 149, 211};
    const std::array<std::uint8_t, 3> captured{119, 17, 93};
    input.faction_colour = faction;
    input.lobby_colour = chosen;
    auto style = ui::occlusion_silhouette_style(input);
    expect(style && style->rgb == chosen && style->alpha == 0x80, "solo land uses the chosen player tint");
    input.lobby_colour = captured;
    input.faction_colour.reset();
    style = ui::occlusion_silhouette_style(input);
    expect(style && style->rgb == captured, "new owner needs no faction palette entry");
    input.lobby_colour.reset();
    expect(!ui::occlusion_silhouette_style(input), "no colour retains no prior tint");
    input.faction_colour = faction;
    style = ui::occlusion_silhouette_style(input);
    expect(style && style->rgb == faction, "a non-lobby owner keeps its faction colour");
    input.lobby_colour = chosen;
    input.dead = true;
    expect(!ui::occlusion_silhouette_style(input), "a dead land unit loses the overlay");
    input.dead = false;
    input.constant_enabled = false;
    expect(!ui::occlusion_silhouette_style(input), "disabled silhouettes override the chosen tint");
}

void alpha() {
    // OS-04: 0x80 for every owner and mode.
    expect(ui::occlusion_silhouette_alpha == 0x80, "the alpha byte is 0x80");
    for (const bool multiplayer : {false, true}) {
        ui::OcclusionSilhouetteInput input;
        input.type_enabled = true;
        input.multiplayer_mode = multiplayer;
        input.lobby_colour = std::array<std::uint8_t, 3>{1, 2, 3};
        input.faction_colour = std::array<std::uint8_t, 3>{4, 5, 6};
        const auto style = ui::occlusion_silhouette_style(input);
        expect(style && style->alpha == 0x80, "every style carries alpha 0x80");
    }
}

} // namespace

int main() {
    type_tag();
    constant();
    enable_matrix();
    colour_selection();
    land_player_colour();
    alpha();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " occlusion silhouette contract(s) failed\n";
        return 1;
    }
    std::cout << "occlusion silhouette contracts passed\n";
    return 0;
}
