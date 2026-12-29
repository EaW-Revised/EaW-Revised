// RF-01..RF-08 (docs/ui/ui-settings.md, "Revised features file"): the loader (ours, a mod hiding, fixing and leaving out
// entries, bad files and values) and what readers and the Tweaks page take from the stored settings.
#include "eawr/presentation/ui/revised_features.hpp"
#include "eawr/vfs/vfs.hpp"
#include "ui_test_support.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace {
using namespace eawr;
namespace ui = presentation::ui;
using Feature = ui::RevisedFeature;

void expect(const bool condition, const std::string& message) { test::ui::expect(condition, message.c_str()); }

ui::RevisedFeaturePolicy load(const std::string& ours, const std::string& mod, const std::string& submod = {}) {
    const test::ui::TempTree tree("features");
    const auto layer = [&](const char* name, const std::string& text) {
        const auto root = tree.root / name;
        std::filesystem::create_directories(root / "XML");
        if (!text.empty()) test::ui::write_text(root / "XML" / "RevisedFeatures.xml", text);
        return root;
    };
    const std::array mounts{vfs::MountSpec{"submod", layer("submod", submod), "data", {}},
        vfs::MountSpec{"mod", layer("mod", mod), "data", {}},
        vfs::MountSpec{std::string(vfs::revised_layer_id), layer("revised", ours), "data", {}}};
    const auto files = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(files), "feature layers mount");
    return files ? ui::load_revised_features(files.value()) : ui::default_revised_features();
}

std::string wrap(const std::string& rows) { return "<Revised_Features>" + rows + "</Revised_Features>"; }

void shipped_file_states_the_project_rules(const std::filesystem::path& shipped) {
    std::ifstream stream(shipped, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(stream), {}};
    expect(!text.empty(), "the shipped feature file is readable");
    const auto policy = load(text, {});
    const auto expected = ui::default_revised_features();
    expect(policy.warnings.empty(), "the shipped file loads without warnings");
    // The one entry the file and the code state differently (owner 2026-12-11): the Revised layer's file switches the story-event
    // rule on, the built-in value (no file) stays the original rule's off.
    auto stated = expected.rules;
    stated[static_cast<std::size_t>(Feature::untagged_story_events_mp)].default_value = 1;
    const auto grouping = Feature::space_fleet_grouping;
    const auto forced = load(text, wrap(R"(<Feature Id="space_fleet_grouping" Fixed="No"/>)"));
    ui::PlayerSettings player;
    ui::choose_tweak(player, policy, grouping, 1);
    ui::apply_revised_features(player, policy);
    expect(player.gameplay.space_fleet_grouping, "the player can choose fleet grouping");
    ui::apply_revised_features(player, forced);
    expect(!player.gameplay.space_fleet_grouping, "a mod can force grouping off");
    expect(policy.rules == stated, "the shipped file states the project rules");
    expect(policy.session_value(Feature::untagged_story_events_mp) == 1 && expected.session_value(Feature::untagged_story_events_mp) == 0,
        "WST-D1: the Revised layer's file sets untagged story events on, no file leaves them off");
    expect(load(text, wrap(R"(<Feature Id="untagged_story_events_mp" Default="No"/>)")).session_value(Feature::untagged_story_events_mp) == 0,
        "WST-D1: a mod's file can set the story-event rule off again");
    expect(load(text, wrap(R"(<Feature Id="untagged_story_events_mp" Fixed="No"/>)")).session_value(Feature::untagged_story_events_mp) == 0,
        "WST-D1: a mod's file can fix the story-event rule off");
    expect(load(text, wrap(R"(<Feature Id="energy_bars" Default="Yes"/>)")).session_value(Feature::untagged_story_events_mp) == 1,
        "WST-D1: a mod that leaves the entry out keeps the Revised layer's on");
    for (std::size_t index = 0; index < ui::revised_feature_count; ++index) {
        const auto id = std::string(ui::revised_feature_spec(static_cast<Feature>(index)).id);
        expect(text.find("Id=\"" + id + "\"") != std::string::npos, "the shipped file lists " + id);
    }
    // The project defaults are the settings record's own, so an untouched profile reads as it did before the file.
    ui::PlayerSettings settings;
    auto untouched = settings;
#ifdef EAWR_KIT_FLEET_GROUPING
    untouched.gameplay.space_fleet_grouping = true;
#endif
    ui::apply_revised_features(settings, expected);
    expect(settings == untouched, "the project rules change nothing for an untouched profile");
}

void mod_overrides() {
    const auto policy = load(wrap(R"(<Feature Id="energy_bars" Offered="Yes" Default="No"/>)"),
        wrap(R"(<Feature Id="fit_radar_to_galaxy" Offered="No"/>
                <Feature Id="cursor_size" Fixed="3"/>
                <Feature Id="energy_bars" Default="yes"/>
                <Feature Id="unit_icon_colours" Fixed="frame_only"/>)"),
        wrap(R"(<Feature Id="unit_icon_colours" Offered="Yes"/>)"));
    expect(policy.warnings.empty(), "a good override has no warnings");
    expect(!policy.rule(Feature::fit_radar_to_galaxy).offered && policy.locked(Feature::fit_radar_to_galaxy)
        && policy.session_value(Feature::fit_radar_to_galaxy) == 0, "Offered=No takes the original behaviour");
    expect(policy.rule(Feature::cursor_size).fixed == 3 && policy.locked(Feature::cursor_size), "Fixed locks the value");
    expect(policy.rule(Feature::energy_bars).default_value == 1 && policy.rule(Feature::energy_bars).default_from_mod,
        "a mod's Default replaces ours");
    expect(!policy.rule(Feature::unit_icon_colours).fixed, "a higher mod's element replaces a lower mod's");
    expect(policy.rule(Feature::space_pauses_galactic) == ui::default_revised_features().rule(Feature::space_pauses_galactic),
        "an entry the mod leaves out keeps our rule");

    ui::PlayerSettings stored;
    stored.gameplay.fit_radar_to_galaxy = true;
    stored.gameplay.cursor_size = 2;
    auto seen = stored;
    ui::apply_revised_features(seen, policy);
    expect(!seen.gameplay.fit_radar_to_galaxy && seen.gameplay.cursor_size == 3 && seen.gameplay.show_energy_bars,
        "readers take the original value, the fixed value and the mod default");
    expect(stored.gameplay.fit_radar_to_galaxy && stored.gameplay.cursor_size == 2, "the stored record is untouched");

    // The page: a locked row ignores clicks and Defaults; a choice equal to the project default outranks the mod's.
    ui::choose_tweak(stored, policy, Feature::cursor_size, 1);
    ui::reset_tweak(stored, policy, Feature::cursor_size);
    expect(stored.gameplay.cursor_size == 2, "a locked row keeps the player's stored choice");
    ui::choose_tweak(stored, policy, Feature::energy_bars, 0);
    expect(!stored.gameplay.show_energy_bars && ui::shown_tweak(stored, policy, Feature::energy_bars) == 0,
        "the player's choice outranks the mod's default");
    const auto reloaded = ui::parse_settings(ui::serialize_settings(stored)).settings;
    expect(reloaded.chosen_tweaks == stored.chosen_tweaks && ui::shown_tweak(reloaded, policy, Feature::energy_bars) == 0,
        "the choice survives the settings file");
    auto committed = ui::PlayerSettings{};
    ui::commit_tweak(committed, stored, Feature::energy_bars);
    expect(ui::shown_tweak(committed, policy, Feature::energy_bars) == 0, "Apply commits the choice");
    ui::reset_tweak(stored, policy, Feature::energy_bars);
    expect(ui::shown_tweak(stored, policy, Feature::energy_bars) == 1, "Defaults returns to the mod's default");
}

void layered_defaults_and_retail_values() {
    const auto policy = load({}, wrap(R"(<Feature Id="selection_hotkeys" Default="No"/>
        <Feature Id="galactic_build_tray" Default="off"/><Feature Id="hover_owner_names" Offered="No"/>
        <Feature Id="pending_battle_retreat" Offered="No"/><Feature Id="untagged_story_events_mp" Fixed="Yes"/>)"));
    ui::PlayerSettings seen;
    ui::apply_revised_features(seen, policy);
    expect(!seen.selection_hotkeys && seen.gameplay.galactic_build_tray == 0, "a mod's Default outranks the other layer defaults");
    expect(seen.gameplay.hover_owner_names == -1 && !seen.gameplay.pending_retreat_button, "withdrawn entries behave as the original");
    expect(policy.session_value(Feature::pending_battle_retreat) == 0 && policy.session_value(Feature::untagged_story_events_mp) == 1,
        "a new room takes the withdrawn and the fixed value");
    ui::PlayerSettings chose;
    chose.selection_hotkeys_authored = true;
    chose.gameplay.galactic_build_tray = 1;
    ui::apply_revised_features(chose, policy);
    expect(chose.selection_hotkeys && chose.gameplay.galactic_build_tray == 1, "explicit choices still win over a mod's Default");
    const auto locked = load({}, wrap(R"(<Feature Id="galactic_build_tray" Fixed="replace_bar"/>)"));
    ui::apply_revised_features(chose, locked);
    expect(chose.gameplay.galactic_build_tray == 2, "a mod can fix the tray to take the bar's place");
    const auto plain = ui::default_revised_features();
    ui::PlayerSettings layer;
    layer.selection_hotkeys = false; // an untouched value the selection layer switched off
    ui::apply_revised_features(layer, plain);
    expect(!layer.selection_hotkeys && layer.gameplay.galactic_build_tray == -1, "our defaults leave the older layer defaults alone");
    expect(plain.session_value(Feature::pending_battle_retreat) == 1 && plain.session_value(Feature::untagged_story_events_mp) == 0,
        "our room opens with retreat on and untagged story events off");
}

void bad_input() {
    const auto policy = load({}, wrap(R"(<Feature Id="no_such_thing" Fixed="Yes"/>
        <Feature Id="cursor_size" Fixed="9" Default="2" Colour="red"/>
        <Feature Id="energy_bars" Offered="maybe"/><Other/>)"));
    expect(policy.warnings.size() == 5, "each unknown id, element, attribute and value warns once: " + std::to_string(policy.warnings.size()));
    expect(!policy.rule(Feature::cursor_size).fixed && policy.rule(Feature::cursor_size).default_value == 2,
        "a bad value is skipped and the rest of the element applies");
    expect(policy.rule(Feature::energy_bars) == ui::default_revised_features().rule(Feature::energy_bars), "a bad Offered keeps ours");
    const auto broken = load(wrap(R"(<Feature Id="energy_bars" Default="Yes"/>)"), "<Revised_Features><Feature");
    expect(broken.warnings.size() == 1 && broken.rule(Feature::energy_bars).default_value == 1, "a broken mod file is skipped");
    expect(load({}, {}).rules == ui::default_revised_features().rules, "no file at all is the project rules");
    // The console switch is gone (owner 12-28): an older Revised layer's or mod's entry changes nothing and warns about nothing.
    const auto retired = load(wrap(R"(<Feature Id="developer_console" Offered="Yes" Default="Yes"/>)"),
        wrap(R"(<Feature Id="developer_console" Offered="No"/><Feature Id="energy_bars" Default="Yes"/>)"));
    expect(retired.warnings.empty() && retired.rule(Feature::energy_bars).default_value == 1,
        "the retired console entry is skipped quietly and the rest of the file applies");
}
} // namespace

int main(int argc, char** argv) {
    expect(argc == 2, "usage: ui_revised_features_tests <RevisedFeatures.xml>");
    if (argc == 2) shipped_file_states_the_project_rules(argv[1]);
    mod_overrides();
    layered_defaults_and_retail_values();
    bad_input();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " revised feature check(s) failed\n";
        return 1;
    }
    std::cout << "ui revised features passed\n";
    return 0;
}
