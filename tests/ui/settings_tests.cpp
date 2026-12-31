// #2927: the player settings record (docs/ui/ui-settings.md): FoC's defaults, the text form's
// round trip, tolerance of damaged files, clamping, and the table of what each retail
// control does today. The screen and the GPU case are the viewer's (test_options_screen.py).

#include "eawr/presentation/render_thread_request.hpp"
#include "eawr/presentation/ui/settings.hpp"
#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/presentation/ui/selection_config.hpp"
#include "eawr/presentation/ui/text_file.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/presentation/ui/ability_buttons.hpp"
#include "eawr/presentation/ui/performance_deviations.hpp"
#include "ui_test_support.hpp"
#include "../../apps/viewer/src/battle_selection_settings.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace eawr;
namespace ui = presentation::ui;

struct TestActiveSettings {
    static inline std::optional<ui::PlayerSettings> value;
    static const ui::PlayerSettings* get() { return value ? &*value : nullptr; }
    static const ui::PlayerSettings* stored() { return get(); }
    static void set(ui::PlayerSettings settings) { value = std::move(settings); }
};

void expect(const bool condition, const std::string& message) { test::ui::expect(condition, message.c_str()); }

void test_default_sfx_catalog_unchanged() {
    auto filesystem = test::ui::foc_corpus("SH-03 default SFX");
    if (!filesystem) return;
    data::LoadOptions options;
    options.parse_unregistered_xml = false;
    auto loaded = data::load_catalog(*filesystem, data::Profile::foc, options);
    expect(static_cast<bool>(loaded), "SH-03 default installed catalog loads headlessly");
    if (!loaded) return;
    const auto& catalog = loaded.value().catalog;
    expect(std::none_of(catalog.registry_roots().begin(), catalog.registry_roots().end(),
        [](const auto& root) { return root.registry_path == "data/xml/sfxeventfilesadditions.xml"; }),
        "SH-03 default game has no layer additions");
    const auto signature = [](const data::XmlNode& node) {
        std::string result;
        for (const auto& field : node.children)
            result += std::to_string(field.name.size()) + ":" + field.name
                + std::to_string(field.raw_text.size()) + ":" + field.raw_text;
        return result;
    };
    const auto name_of = [](const data::XmlNode& node) {
        for (const auto& attribute : node.attributes)
            if (core::to_lower(attribute.name) == "name") return core::to_lower(attribute.value);
        return std::string{};
    };
    // Independently reproduce main's winning-primary-registry registration order,
    // including repeats. Compare its complete event fields against the new catalog.
    std::vector<std::pair<std::string, std::string>> primary_events;
    auto registry = data::load_document(*filesystem, "data/xml/sfxeventfiles.xml");
    expect(static_cast<bool>(registry), "SH-03 winning primary registry reads");
    if (!registry) return;
    for (const auto& file : registry.value().root.children) {
        if (core::to_lower(file.name) != "file") continue;
        std::string path = file.raw_text;
        const auto first = path.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) continue;
        path = path.substr(first, path.find_last_not_of(" \t\r\n") - first + 1);
        std::replace(path.begin(), path.end(), '\\', '/');
        if (!core::to_lower(path).starts_with("data/")) path = "data/xml/" + path;
        auto document = data::load_document(*filesystem, path);
        if (!document) continue;
        for (const auto& event : document.value().root.children)
            primary_events.emplace_back(name_of(event), signature(event));
    }
    std::vector<const data::Definition*> definitions;
    for (const auto& definition : catalog.definitions())
        if (definition.category == data::Category::sfx && definition.active) definitions.push_back(&definition);
    std::stable_sort(definitions.begin(), definitions.end(), [](const auto* a, const auto* b) {
        return std::pair(a->registry_order, a->definition_order) < std::pair(b->registry_order, b->definition_order);
    });
    std::vector<std::pair<std::string, std::string>> catalog_events;
    for (const auto* definition : definitions)
        catalog_events.emplace_back(core::to_lower(definition->id), signature(definition->root));
    expect(primary_events == catalog_events, "SH-03 default SFX order, repeats, names and every event field match main");
    std::map<std::string, std::string> unique_events;
    for (const auto& entry : catalog_events) unique_events.insert_or_assign(entry.first, entry.second);
    std::string bytes;
    for (const auto& [name, fields] : unique_events) bytes += name + "\n" + fields + "\n";
    const auto digest = core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
    std::cout << "SH-03 main-primary definitions=" << primary_events.size() << " head definitions=" << catalog_events.size()
        << " registered events=" << unique_events.size() << " fields_sha256=" << digest << "\n";
}

void test_selection_layer_config() {
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-selection-config-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    {
        std::ofstream stream(root / "XML" / "SelectionControls.xml");
        stream << R"xml(<Selection_Controls>
<Selection_Advisor_Enabled>
 Yes
</Selection_Advisor_Enabled>
<Selection_Action Name=" SELECT_OWN_ALL "><Default_Key>
 Ctrl+Y
</Default_Key>
<Include_Heroes> No </Include_Heroes>
<Faction_SFXEvent>
 ReBeL, SyntheticCue
</Faction_SFXEvent></Selection_Action>
</Selection_Controls>)xml";
    }
    const auto builtin = root / "builtin";
    std::filesystem::create_directories(builtin / "XML");
    {
        std::ofstream stream(builtin / "XML" / "SelectionControls.xml");
        stream << R"xml(<Selection_Controls><Selection_Action Name="SELECT_OWN_ALL">
<Default_Faction_SFXEvent>Empire, EmpireCue</Default_Faction_SFXEvent>
<Default_Faction_SFXEvent>Rebel, RebelCue</Default_Faction_SFXEvent>
<Advisor_SFXEvent>RHD_Choose_Reinforcements, RebelCue</Advisor_SFXEvent>
<Advisor_SFXEvent>EHD_Choose_Reinforcements, EmpireCue</Advisor_SFXEvent>
</Selection_Action><Selection_Action Name="GIFT_UNITS">
<Default_Faction_SFXEvent>Empire, EmpireGift</Default_Faction_SFXEvent>
<Advisor_SFXEvent>RHD_Choose_Reinforcements, RebelGift</Advisor_SFXEvent>
<Advisor_SFXEvent>custom_voice, CustomGift</Advisor_SFXEvent>
</Selection_Action></Selection_Controls>)xml";
    }
    const auto stock = root / "stock";
    std::filesystem::create_directories(stock / "XML");
    {
        std::ofstream stream(stock / "XML" / "SelectionControls.xml");
        stream << R"xml(<Selection_Controls><Selection_Action Name="SELECT_OWN_ALL">
<Faction_SFXEvent>Empire, OldEmpireCue</Faction_SFXEvent>
</Selection_Action></Selection_Controls>)xml";
    }
    {
        const std::array layers{vfs::MountSpec{"mod", root, "data", {}},
            vfs::MountSpec{"builtin:revised", builtin, "data", {}},
            vfs::MountSpec{"base", stock, "data", {}}};
        auto layered = vfs::Vfs::mount(layers);
        expect(static_cast<bool>(layered), "selection layers mount");
        if (layered) {
            const auto config = ui::load_selection_config(layered.value());
            const auto& action = config.actions[0];
            expect(!action.include_heroes && config.actions[1].include_heroes,
                "Include_Heroes is read per action and defaults to Yes");
            data::EffectiveObject faction;
            faction.object_id = "Empire";
            data::EffectiveValue advisor;
            advisor.value.name = "Reinforcements_Selection_SFXEvent";
            advisor.value.raw_text = "RHD_Choose_Reinforcements";
            faction.values.push_back(std::move(advisor));
            const auto rebel_advisor = ui::selection_faction_advisors(faction);
            const std::vector<std::string> empire_advisor{"EHD_Choose_Reinforcements"};
            const std::vector<std::string> none;
            expect(ui::selection_advisor_event(action, "Empire", rebel_advisor) == "RebelCue",
                "Empire record with Rebel advisor selects Rebel cue");
            expect(ui::selection_advisor_event(action, "Empire", empire_advisor) == "EmpireCue",
                "FoC advisor mapping preserves Empire cue");
            expect(ui::selection_advisor_event(action, "Rebel", rebel_advisor) == "SyntheticCue",
                "upper faction override wins over advisor mapping");
            expect(ui::selection_advisor_event(action, "Empire", none) == "EmpireCue",
                "unmapped advisor falls back to faction default");
            const std::vector<std::string> custom_advisor{"custom_voice", "RHD_Choose_Reinforcements"};
            expect(ui::selection_advisor_event(config.gift, "Empire", rebel_advisor) == "RebelGift",
                "gift uses the same advisor mapping as bulk selection");
            expect(ui::selection_advisor_event(config.gift, "Empire", custom_advisor) == "CustomGift",
                "mod advisor maps to its authored gift cue");
            expect(ui::selection_advisor_event(config.gift, "Empire", none) == "EmpireGift",
                "gift retains the authored faction fallback");
            expect(config.gift.default_key.empty(), "gift mapping adds no selection keyboard binding");
            expect(ui::selection_advisor_event(action, "Empire", custom_advisor) == "EmpireCue",
                "an unmapped primary advisor does not borrow a later unrelated voice");
            expect(ui::selection_advisor_event(action, "Unknown", none).empty(), "unknown faction stays silent");
        }
    }
    {
        const auto empty_revised = root / "empty-revised";
        const auto advisor_mod = root / "advisor-mod";
        std::filesystem::create_directories(empty_revised / "XML");
        std::filesystem::create_directories(advisor_mod / "XML");
        {
            std::ofstream stream(advisor_mod / "XML" / "SelectionControls.xml");
            stream << R"xml(<Selection_Controls><Selection_Action Name="SELECT_OWN_ALL">
<Advisor_SFXEvent>RHD_Choose_Reinforcements, RebelCue</Advisor_SFXEvent>
</Selection_Action></Selection_Controls>)xml";
        }
        const std::array layers{vfs::MountSpec{"mod", advisor_mod, "data", {}},
            vfs::MountSpec{"builtin:revised", empty_revised, "data", {}},
            vfs::MountSpec{"base", stock, "data", {}}};
        auto layered = vfs::Vfs::mount(layers);
        expect(static_cast<bool>(layered), "selection layers mount with incomplete Revised");
        if (layered) {
            const std::vector<std::string> advisors{"RHD_Choose_Reinforcements"};
            expect(ui::selection_advisor_event(ui::load_selection_config(layered.value()).actions[0], "Empire", advisors) == "RebelCue",
                "missing Revised config still blocks lower faction override");
        }
    }
    {
        const std::array stock_only{vfs::MountSpec{"base", stock, "data", {}}};
        auto stock_files = vfs::Vfs::mount(stock_only);
        expect(static_cast<bool>(stock_files), "stock selection config mounts without Revised");
        if (stock_files) {
            const std::vector<std::string> advisors{"RHD_Choose_Reinforcements"};
            expect(ui::selection_advisor_event(ui::load_selection_config(stock_files.value()).actions[0], "Empire", advisors) == "OldEmpireCue",
                "faction override remains effective without Revised");
        }
    }
    const std::array mounts{vfs::MountSpec{"mod", root, "data", {}}};
    auto filesystem = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "SH-03 config fixture mounts");
    if (filesystem) {
        ui::PlayerSettings settings;
        ui::PlayerSettings fallback;
        TestActiveSettings::value.reset();
        presentation::godot_backend::prepare_battle_selection_settings<TestActiveSettings>(fallback, filesystem.value());
        expect(!TestActiveSettings::get(), "evidence preparation leaves active settings absent");
        expect(ui::selection_action(fallback, 'Y', false, true, false) == 0,
            "evidence preparation resolves configured selection hotkey");
        const auto settings_file = root / "player-settings.cfg";
        for (const int cap : {0, 144}) {
            {
                std::ofstream stream(settings_file);
                stream << "eawr-settings 1\nvideo.vsync=0\nvideo.frame_rate_limit=" << cap << "\n";
            }
            const auto text = ui::read_text_file(settings_file);
            expect(text.has_value(), "player settings fixture is readable");
            if (!text) continue;
            auto player = ui::parse_settings(*text).settings;
            expect(!player.video.vsync && player.video.frame_rate_limit == cap, "saved pacing fixture loads");
            TestActiveSettings::set(player);
            presentation::godot_backend::prepare_battle_selection_settings<TestActiveSettings>(fallback, filesystem.value());
            expect(TestActiveSettings::get()->video == player.video, "player video settings survive preparation");
        }
        {
            std::ofstream stream(settings_file);
            stream << "damaged\n";
        }
        const auto damaged_text = ui::read_text_file(settings_file);
        expect(damaged_text.has_value() && ui::parse_settings(*damaged_text).defaulted, "damaged file defaults");
        TestActiveSettings::set(damaged_text ? ui::parse_settings(*damaged_text).settings : ui::PlayerSettings{});
        const auto defaults_video = TestActiveSettings::get()->video;
        presentation::godot_backend::prepare_battle_selection_settings<TestActiveSettings>(fallback, filesystem.value());
        expect(TestActiveSettings::get()->video == defaults_video, "damaged settings defaults survive preparation");
        std::filesystem::remove(settings_file);
        expect(!ui::read_text_file(settings_file), "missing file uses defaults");
        TestActiveSettings::set(ui::PlayerSettings{});
        presentation::godot_backend::prepare_battle_selection_settings<TestActiveSettings>(fallback, filesystem.value());
        expect(TestActiveSettings::get()->video == defaults_video, "missing settings defaults survive preparation");
        TestActiveSettings::value.reset();
        ui::apply_selection_config(settings, filesystem.value());
        expect(settings.selection_hotkeys && ui::selection_key(settings, 0) == "Ctrl+Y"
            && ui::selection_key(settings, 1) == "Q", "SH-03 partial action XML keeps optional defaults");
        expect(settings.selection_config.actions[0].faction_events.at("rebel") == "SyntheticCue"
            && settings.selection_config.actions[1].faction_events.empty(), "SH-03 faction mapping is optional");
        const auto untouched = ui::serialize_settings(settings);
        expect(untouched.find("keyboard.selection_hotkeys=") == std::string::npos,
            "SH-03 an unrelated Options save must not freeze an XML default");
        auto reloaded = ui::parse_settings(untouched).settings;
        ui::apply_selection_config(reloaded, filesystem.value());
        expect(reloaded.selection_hotkeys && !reloaded.selection_hotkeys_authored,
            "SH-03 a new layer enable default survives an untouched settings save");
        vfs::Vfs no_layer;
        auto removed_layer = ui::parse_settings(ui::serialize_settings(reloaded)).settings;
        ui::apply_selection_config(removed_layer, no_layer);
        expect(removed_layer.selection_hotkeys && !removed_layer.selection_hotkeys_authored,
            "SH-03 removing the layer restores the project default after an unrelated save");
        auto saved = ui::parse_settings("eawr-settings 1\nmigrate.selection_hotkeys_default_on=1\nkeyboard.selection_hotkeys=0\nkey.SELECT_OWN_ALL=Ctrl+U\n").settings;
        ui::apply_selection_config(saved, filesystem.value());
        expect(!saved.selection_hotkeys && ui::selection_key(saved, 0) == "Ctrl+U", "SH-03 player overrides XML enable and key");
        saved.keys.clear();
        expect(ui::selection_key(saved, 0) == "Ctrl+Y", "SH-03 reset restores XML default");
    }
    {
        std::ofstream stream(root / "XML" / "SelectionControls.xml");
        stream << "<Selection_Controls><Selection_Advisor_Enabled>No</Selection_Advisor_Enabled></Selection_Controls>";
    }
    const std::array off_mounts{vfs::MountSpec{"mod", root, "data", {}}};
    auto off_files = vfs::Vfs::mount(off_mounts);
    expect(static_cast<bool>(off_files), "explicit XML opt-out mounts");
    if (off_files) {
        ui::PlayerSettings untouched;
        ui::apply_selection_config(untouched, off_files.value());
        expect(untouched.selection_hotkeys && untouched.selection_hotkeys_authored,
            "an unstamped profile migrates an old installed XML No to ON");
        auto migrated = ui::parse_settings(ui::serialize_settings(untouched)).settings;
        ui::apply_selection_config(migrated, off_files.value());
        expect(migrated.selection_hotkeys, "migrated XML No stays ON after saving the stamp and restarting");
        auto stamped = ui::parse_settings("eawr-settings 1\nmigrate.selection_hotkeys_default_on=1\n").settings;
        ui::apply_selection_config(stamped, off_files.value());
        expect(!stamped.selection_hotkeys && !stamped.selection_hotkeys_authored,
            "a stamped profile still admits a new XML opt-out");
    }
    testing::remove_temp_directory(root);
    vfs::Vfs absent;
    const auto defaults = ui::load_selection_config(absent);
    expect(defaults.enabled && defaults.actions[0].default_key == "Ctrl+Q"
        && defaults.actions[1].default_key == "Q", "SH-03 absent config preserves merged defaults");
}

void test_revised_settings() {
    const auto old = ui::parse_settings("eawr-settings 1\n").settings;
    expect(old.revised_layer_enabled && !old.revised_layer_path, "Revised defaults on without an override");
    auto edited = old;
    edited.revised_layer_enabled = false;
    edited.revised_layer_path = "C:/example/Revised";
    const auto restored = ui::parse_settings(ui::serialize_settings(edited)).settings;
    expect(!restored.revised_layer_enabled && restored.revised_layer_path == edited.revised_layer_path, "Revised settings round trip");
}

void test_selection_hotkeys() {
    ui::PlayerSettings settings;
    expect(settings.selection_hotkeys && ui::selection_action(settings, 'Q', false, false, false) == 1, "SH-01 defaults on");
    settings.selection_hotkeys = true;
    settings.selection_hotkeys_authored = true;
    expect(!ui::selection_action(settings, 'Q', false, false, false, false, true)
        && !ui::selection_action(settings, 'Q', false, true, false, false, true), "SH-01 free-camera chords remain camera-owned");
    expect(ui::selection_action(settings, 'Q', false, false, false) == 1, "Q selects screen");
    expect(ui::selection_action(settings, 'Q', false, true, false) == 0, "Ctrl+Q selects all");
    expect(!ui::selection_action(settings, 'Q', true, false, false)
        && !ui::selection_action(settings, 'Q', false, false, true)
        && !ui::selection_action(settings, 'Q', false, false, false, true), "exact modifiers protect existing keys");
    // #5131: any letter, bare or with Ctrl, may be captured unless another command already owns it.
    for (char letter = 'A'; letter <= 'Z'; ++letter) {
        for (const bool ctrl : {false, true}) {
            const auto chord = ui::selection_chord_for(letter, ctrl);
            expect(chord == (ctrl ? "Ctrl+" : "") + std::string(1, letter), "chord text of a physical letter");
            // Every chord the ability map holds is refused.
            const ui::KeyChord held{ctrl, false, false, std::string_view(&letter, 1)};
            if (ui::ability_hotkey(ui::PlayerSettings{}, held)) expect(!ui::selection_chord_usable(chord), "ability chords reserved");
            if (!ui::selection_chord_usable(chord)) continue;
            expect(!ui::ability_hotkey(ui::PlayerSettings{}, held), "usable chords do not shadow abilities");
            // #9031: bare letters of rows with a consumer and the camera preset stay reserved; rows without a
            // consumer (RETREAT E, ...) reserve nothing (KM-B3).
            expect(ctrl || std::string_view("GMTKWASDFUXVH").find(letter) == std::string_view::npos,
                "usable bare chords do not shadow commands or the camera preset");
        }
    }
    expect(ui::selection_chord_for('1', false).empty() && ui::selection_chord_for('q', false).empty(), "only A-Z is a chord");
    expect(!ui::selection_chord_usable("Ctrl+A") && !ui::selection_chord_usable("G") && !ui::selection_chord_usable("Ctrl+D")
        && !ui::selection_chord_usable("Shift+Q") && !ui::selection_chord_usable("1") && !ui::selection_chord_usable("")
        && !ui::selection_chord_usable("Ctrl+") && !ui::selection_chord_usable("Ctrl+Ctrl+Q"), "reserved and malformed chords");
    expect(ui::selection_chord_usable("Q") && ui::selection_chord_usable("Ctrl+Q") && ui::selection_chord_usable("J")
        && ui::selection_chord_usable("Ctrl+W"), "free chords beyond the old list");
    expect(ui::selection_chord_status(settings, 0, "Ctrl+A") == ui::SelectionChordStatus::reserved
        && ui::selection_chord_status(settings, 0, "Q") == ui::SelectionChordStatus::duplicate
        && ui::selection_chord_status(settings, 0, "Shift+Q") == ui::SelectionChordStatus::malformed
        && ui::selection_chord_status(settings, 0, "Ctrl+W") == ui::SelectionChordStatus::ok, "capture status");
    expect(!ui::set_selection_key(settings, 0, "G") && !ui::set_selection_key(settings, 0, "Ctrl+E")
        && !ui::set_selection_key(settings, 0, "Shift+Q"), "reserved chords rejected");
    {
        // #9031 KM-B3: E (RETREAT) has no consumer in this build, so it reserves nothing.
        auto freed = settings;
        expect(ui::selection_chord_usable("E") && !ui::selection_chord_usable("F") && !ui::selection_chord_usable("B")
            && ui::set_selection_key(freed, 0, "E"), "rows without a consumer reserve nothing");
    }
    expect(!ui::set_selection_key(settings, 0, "Q"), "duplicate binding rejected");
    expect(ui::selection_key(settings, 0) == "Ctrl+Q", "failed edit preserves binding");
    expect(ui::set_selection_key(settings, 0, "Ctrl+Y"), "all binding editable");
    expect(ui::set_selection_key(settings, 1, "Ctrl+U"), "screen binding editable");
    {
        // A chord the old four-item list did not offer survives the settings file too.
        auto captured = settings;
        expect(ui::set_selection_key(captured, 0, "Ctrl+W") && ui::set_selection_key(captured, 1, "J"), "free letters bind");
        captured = ui::parse_settings(ui::serialize_settings(captured)).settings;
        expect(ui::selection_key(captured, 0) == "Ctrl+W" && ui::selection_key(captured, 1) == "J"
            && ui::selection_action(captured, 'W', false, true, false) == 0
            && ui::selection_action(captured, 'J', false, false, false) == 1, "captured chords round-trip and fire");
        captured.keys["SELECT_OWN_ALL"] = "G"; // a hand-edited reserved chord falls back to the default
        expect(ui::selection_key(captured, 0) == captured.selection_config.actions[0].default_key, "reserved stored chord ignored");
    }
    settings = ui::parse_settings(ui::serialize_settings(settings)).settings;
    expect(settings.selection_hotkeys && ui::selection_action(settings, 'Y', false, true, false) == 0
        && ui::selection_action(settings, 'U', false, true, false) == 1
        && !ui::selection_action(settings, 'Q', false, false, false), "bindings persist and old keys stop firing");
    settings.keys["SELECT_OWN_ALL"] = "Ctrl+U";
    expect(!ui::selection_action(settings, 'U', false, true, false), "hand-edited duplicates fail closed");
}

void test_selection_mouse_bindings() {
    ui::PlayerSettings settings;
    for (const int button : {3, 4, 5, 6, 12}) {
        for (const bool ctrl : {false, true}) for (const bool shift : {false, true}) for (const bool alt : {false, true}) {
            const auto chord = ui::selection_mouse_chord_for(button, shift, ctrl, alt);
            if (button == 3) {
                expect(ui::selection_chord_status(settings, 0, chord) == ui::SelectionChordStatus::camera,
                    "middle mouse conflicts with camera for every modifier combination");
                expect(!ui::set_selection_key(settings, 0, chord), "camera binding stays reserved");
                continue;
            }
            expect(ui::set_selection_key(settings, 0, chord), "mouse chord captures");
            const auto reloaded = ui::parse_settings(ui::serialize_settings(settings)).settings;
            expect(ui::selection_key(reloaded, 0) == chord, "mouse chord survives save/load");
            expect(ui::selection_mouse_action(reloaded, button, shift, ctrl, alt) == 0, "mouse chord dispatches");
            expect(!ui::selection_mouse_action(reloaded, button, !shift, ctrl, alt)
                && !ui::selection_mouse_action(reloaded, button, shift, !ctrl, alt)
                && !ui::selection_mouse_action(reloaded, button, shift, ctrl, !alt), "mouse modifiers match exactly");
            expect(!ui::selection_mouse_action(reloaded, button, shift, ctrl, alt, true)
                && !ui::selection_mouse_action(reloaded, button, shift, ctrl, alt, false, true), "meta and free camera suppress mouse bindings");
            expect(ui::selection_chord_status(reloaded, 1, chord) == ui::SelectionChordStatus::duplicate,
                "mouse duplicate conflicts like a key");
        }
    }
    for (const int button : {1, 2})
        expect(ui::selection_chord_status(settings, 0, ui::selection_mouse_chord_for(button, true, true, true))
            == ui::SelectionChordStatus::mouse_reserved, "selection and order buttons reserved");
    for (const auto chord : {"Mouse 0", "Mouse 04", "Mouse -4", "Mouse +4", "Mouse 4junk", "Alt+Ctrl+Mouse 4", "Meta+Mouse 4"})
        expect(!ui::selection_chord_usable(chord), "malformed mouse chords rejected");
    settings.selection_hotkeys = false;
    expect(!ui::selection_mouse_action(settings, 12, true, true, true), "disabled feature suppresses mouse");
    settings.keys.clear();
    expect(ui::selection_key(settings, 0) == "Ctrl+Q" && ui::selection_key(settings, 1) == "Q", "reset retains original defaults");
}

void test_selection_hotkeys_migration() {
    expect(ui::PlayerSettings{}.selection_hotkeys, "new install enables selection hotkeys");
    const auto legacy = ui::parse_settings("eawr-settings 1\nkeyboard.selection_hotkeys=0\nkey.SELECT_OWN_ALL=Mouse 4\n");
    expect(legacy.settings.selection_hotkeys && !legacy.settings.selection_hotkeys_authored,
        "unstamped OFF is discarded once");
    expect(legacy.notes.empty() && ui::selection_key(legacy.settings, 0) == "Mouse 4",
        "valid legacy settings migrate without parse diagnostics and preserve bindings");
    const auto text = ui::serialize_settings(legacy.settings);
    expect(text.find("migrate.selection_hotkeys_default_on=1\n") != std::string::npos,
        "every save writes the selection default stamp");
    expect(text.find("keyboard.selection_hotkeys=0") == std::string::npos, "legacy OFF override is dropped");
    auto current = ui::parse_settings(text).settings;
    expect(current.selection_hotkeys && !current.selection_hotkeys_migration_pending, "saved migration stays ON");
    current.selection_hotkeys = false;
    current.selection_hotkeys_authored = true;
    auto off = ui::parse_settings(ui::serialize_settings(current)).settings;
    ui::apply_selection_config(off, vfs::Vfs{});
    expect(!off.selection_hotkeys && off.selection_hotkeys_authored, "new authored OFF survives saving and XML loading");
    const auto stamped = ui::parse_settings("eawr-settings 1\nkeyboard.selection_hotkeys=0\nmigrate.selection_hotkeys_default_on=1\n");
    expect(!stamped.settings.selection_hotkeys && stamped.settings.selection_hotkeys_authored,
        "stamp after value also preserves explicit OFF");
}

void test_performance_deviations() {
    std::set<std::string_view> ids, keys;
    std::ostringstream table;
    table << "\n| Rule | Setting key | Name | Scope | Default | Retail behaviour | Our behaviour |\n"
             "|---|---|---|---|---|---|---|\n";
    for (const ui::PerformanceDeviation& row : ui::performance_deviations) {
        expect(!row.rule_id.empty() && ids.insert(row.rule_id).second, "performance rules have unique nonempty IDs");
        expect(row.setting_key.empty() || keys.insert(row.setting_key).second, "performance setting keys are unique");
        expect(!row.default_value.empty(), "performance defaults are explicit");
        expect(row.scope == ui::PerformanceDeviationScope::presentation || row.scope == ui::PerformanceDeviationScope::simulation,
               "performance scope is explicit");
        for (const auto cell : {row.rule_id, row.setting_key, row.name, row.default_value, row.retail_behaviour, row.our_behaviour}) {
            expect(cell.find_first_of("|\r\n") == std::string_view::npos, "registry cells stay single-line table values");
        }
        table << "| " << row.rule_id << " | " << row.setting_key << " | " << row.name << " | "
              << (row.scope == ui::PerformanceDeviationScope::presentation ? "presentation" : "simulation") << " | "
              << row.default_value << " | " << row.retail_behaviour << " | " << row.our_behaviour << " |\n";
    }
    // CTest's build directory is inside its source tree. Avoid cached __FILE__ paths from another build slot.
    std::filesystem::path root = std::filesystem::current_path();
    const auto relative = std::filesystem::path("docs") / "behaviour" / "performance-deviations.md";
    while (!std::filesystem::is_regular_file(root / relative) && root != root.parent_path()) root = root.parent_path();
    std::ifstream stream(root / relative);
    expect(stream.is_open(), "performance registry documentation is present in the test source tree");
    std::ostringstream contents; contents << stream.rdbuf();
    const std::string document = contents.str();
    constexpr std::string_view begin = "<!-- performance-deviations:begin -->", end = "<!-- performance-deviations:end -->";
    const auto first = document.find(begin), last = document.find(end);
    expect(first != std::string::npos && last != std::string::npos && last > first,
           "performance documentation has a checked registry table");
    if (first != std::string::npos && last != std::string::npos && last > first) {
        expect(document.substr(first + begin.size(), last - first - begin.size()) == table.str(),
               "performance docs exactly match registry IDs, setting keys, defaults and descriptions");
    }
}

bool has_note(const ui::SettingsLoad& load, const std::string& part) {
    return std::any_of(load.notes.begin(), load.notes.end(),
                       [&](const std::string& note) { return note.find(part) != std::string::npos; });
}


void test_online_settings() {
    ui::NetworkSettings network;
    const auto fresh = ui::parse_settings("").settings.network;
    expect(fresh == network && fresh.online_host == "eaw.ernst.work" && fresh.online_port == 27020
        && fresh.online_trust == "system" && fresh.online_pin.empty() && fresh.online_ca_file.empty()
        && !fresh.online_relay_only && fresh.online_turn_provider == "auto",
        "ST-N2: fresh settings load the public service with operating-system trust");
    expect(!ui::validate_online_settings(network, true), "public default is configured and valid");
    expect(ui::serialize_settings(ui::PlayerSettings{}).find("network.online_unconfigured=") == std::string::npos,
        "ST-N2: configured service defaults carry no unconfigured marker");
    const auto migrated = ui::parse_settings("eawr-settings 1\nnetwork.online_host=\nnetwork.online_trust=pin\n"
        "network.online_port=0\nnetwork.online_pin=old\nnetwork.online_ca_file=old.pem\n"
        "network.online_relay_only=1\nnetwork.online_turn_provider=own\nnetwork.port=5678\nnetwork.allow_upnp=0\n");
    expect(migrated.settings.network.online_host == network.online_host
        && migrated.settings.network.online_trust == "system" && migrated.settings.network.online_port == 27020
        && migrated.settings.network.online_pin.empty() && migrated.settings.network.online_ca_file.empty()
        && !migrated.settings.network.online_relay_only && migrated.settings.network.online_turn_provider == "auto",
        "ST-N2: former empty-host defaults migrate all online fields");
    expect(migrated.settings.network.port == 5678 && !migrated.settings.network.allow_upnp,
        "ST-N2: empty-host migration leaves LAN choices alone");
    expect(ui::parse_settings("eawr-settings 1\nnetwork.online_trust=pin\n").settings.network == network,
        "ST-N2: an older file without online service fields gets the service defaults");
    const auto custom = ui::parse_settings("eawr-settings 1\nnetwork.online_host=community.example\n"
        "network.online_port=12345\nnetwork.online_trust=ca-file\nnetwork.online_ca_file=community.pem\n"
        "network.online_relay_only=1\nnetwork.online_turn_provider=own\nnetwork.online_unconfigured=1\n");
    expect(custom.settings.network.online_host == "community.example" && custom.settings.network.online_port == 12345
        && custom.settings.network.online_trust == "ca-file" && custom.settings.network.online_ca_file == "community.pem"
        && custom.settings.network.online_relay_only && custom.settings.network.online_turn_provider == "own",
        "ST-N2: a player host and its service settings survive, even beside a stale opt-out marker");
    ui::PlayerSettings off;
    off.network.online_host.clear(); // Clearing the Network page's host field.
    const auto off_text = ui::serialize_settings(off);
    expect(off_text.find("network.online_unconfigured=1\n") != std::string::npos
        && ui::parse_settings(off_text).settings == off
        && ui::parse_settings(ui::serialize_settings(ui::parse_settings(off_text).settings)).settings == off,
        "ST-N2: explicitly unconfigured survives repeated save/load");
    expect(ui::parse_settings("eawr-settings 1\nnetwork.online_host=\nnetwork.online_unconfigured=0\n").settings.network == network,
        "ST-N2: a false opt-out marker still migrates an empty host");
    network.online_host.clear();
    expect(!ui::validate_online_settings(network), "empty project service can be saved");
    expect(ui::validate_online_settings(network, true)->code == "EAWR-NET-1745", "Online requires a configured service");
    network.online_host = "service.example"; network.online_trust = "pin"; network.online_pin = std::string(64, 'a');
    expect(!ui::validate_online_settings(network, true), "explicit service pin validates");
    ui::PlayerSettings stored; stored.network = network; stored.network.online_relay_only = true; stored.network.online_turn_provider = "own";
    expect(ui::parse_settings(ui::serialize_settings(stored)).settings == stored, "service and relay-only choice round trip");
    network.online_host = "https://secret.example:123";
    auto error = ui::validate_online_settings(network, true);
    expect(error && error->code == "EAWR-NET-1746" && error->message.find("secret") == std::string::npos, "host validation is curated and private");
    for (const char* invalid : {"service:27020", ":::1", "-bad.example", "bad..example"}) {
        network = stored.network; network.online_host = invalid;
        expect(ui::validate_online_settings(network)->code == "EAWR-NET-1746", "malformed host syntax is refused before network I/O");
    }
    network = stored.network; network.online_host = "::1";
    expect(!ui::validate_online_settings(network, true), "raw IPv6 service address validates");
    network = stored.network; network.online_port = 0;
    expect(ui::validate_online_settings(network)->code == "EAWR-NET-1747", "zero service port is refused, not clamped");
    network = stored.network; network.online_pin = "secret-pin";
    expect(ui::validate_online_settings(network)->code == "EAWR-NET-1749", "invalid pin cannot silently select another trust mode");
    network = stored.network; network.online_trust = "ca-file"; network.online_ca_file = "certificates/community.pem";
    expect(!ui::validate_online_settings(network, true), "explicit CA file is accepted");
    network.online_ca_file.clear();
    expect(ui::validate_online_settings(network)->code == "EAWR-NET-1750", "CA mode needs its trust file");
    network = stored.network; network.online_trust = "system";
    expect(!ui::validate_online_settings(network, true), "system trust accepts a DNS host");
    for (const char* literal : {"127.0.0.1", "::1"}) {
        network.online_host = literal;
        expect(ui::validate_online_settings(network, true)->code == "EAWR-NET-1754", "system trust refuses IP literals with a curated setting message");
    }
    network.online_host = "service.example"; stored.network = network;
    expect(ui::parse_settings(ui::serialize_settings(stored)).settings == stored, "system trust choice round trips");
    const auto malformed = ui::parse_settings("eawr-settings 1\nnetwork.online_host=secret.example\nnetwork.online_port=bad\nnetwork.online_pin=private\n");
    expect(has_note(malformed, "EAWR-NET-1747") && !has_note(malformed, "secret.example"), "damaged service remains invalid with a private typed note");
    stored.network.online_host = "service.example\nnetwork.allow_upnp=0";
    expect(ui::parse_settings(ui::serialize_settings(stored)).settings.network.allow_upnp, "service text cannot inject settings lines");
}

void test_fit_radar_settings() {
    // DEV-9: the radar fits the galaxy by default (the original's fixed frame is the opt-out).
    expect(ui::PlayerSettings{}.gameplay.fit_radar_to_galaxy, "radar fit defaults on");
    expect(ui::parse_settings("eawr-settings 1\n").settings.gameplay.fit_radar_to_galaxy,
           "an absent radar setting is the default (on)");
    for (const bool enabled : {false, true}) {
        ui::PlayerSettings value;
        value.gameplay.fit_radar_to_galaxy = enabled;
        const auto text = ui::serialize_settings(value);
        expect(ui::parse_settings(text).settings == value, "radar fit round trips");
        expect(ui::parse_settings(text).settings.gameplay.fit_radar_to_galaxy == enabled,
               "a stored radar value, off included, wins in a file this build wrote");
    }
    // A fresh profile and a file without the stamp (written before the default turned on, when every save stored the old default).
    expect(ui::parse_settings("eawr-settings 1\ngameplay.fit_radar_to_galaxy=1\n").settings.gameplay.fit_radar_to_galaxy,
           "a stored on stays on");
    const auto legacy = ui::parse_settings("eawr-settings 1\ngameplay.fit_radar_to_galaxy=0\n");
    expect(legacy.settings.gameplay.fit_radar_to_galaxy, "an old file's stored off is reset once to the new default");
    expect(!legacy.notes.empty(), "the reset says so");
    // The stamp makes an explicit off stick; the next save of the legacy profile writes it.
    expect(!ui::parse_settings("eawr-settings 1\ngameplay.fit_radar_to_galaxy=0\nmigrate.fit_radar_default_on=1\n")
                .settings.gameplay.fit_radar_to_galaxy, "an explicit off in a stamped file wins");
    expect(ui::serialize_settings(legacy.settings).find("migrate.fit_radar_default_on=1") != std::string::npos,
           "saving writes the stamp");
    expect(ui::parse_settings("eawr-settings 1\ngameplay.fit_radar_to_galaxy=invalid\n").settings.gameplay.fit_radar_to_galaxy,
           "an invalid radar setting keeps the default (on)");
}

void test_galactic_build_tray_settings() {
    // GBT-13: untouched follows the layer default, an explicit choice wins, both are saved as what they are.
    const ui::PlayerSettings fresh;
    expect(fresh.gameplay.galactic_build_tray == -1 && ui::galactic_build_tray_enabled(fresh.gameplay, true),
           "a fresh profile follows the layer default, which is on");
    expect(!ui::galactic_build_tray_enabled(fresh.gameplay, false), "a layer may ship the tray off");
    ui::GameplaySettings choice;
    choice.galactic_build_tray = 0;
    expect(!ui::galactic_build_tray_enabled(choice, true), "an explicit off beats a layer default of on");
    choice.galactic_build_tray = 1;
    expect(ui::galactic_build_tray_enabled(choice, false), "an explicit on beats a layer default of off");
    expect(ui::parse_settings("eawr-settings 1\n").settings.gameplay.galactic_build_tray == -1,
           "an absent value stays untouched");
    for (const int saved : {-1, 0, 1, 2}) {
        ui::PlayerSettings value;
        value.gameplay.galactic_build_tray = saved;
        const auto text = ui::serialize_settings(value);
        expect(text.find("gameplay.galactic_build_tray=" + std::to_string(saved) + "\n") != std::string::npos,
               "the value is saved as written");
        expect(ui::parse_settings(text).settings == value, "the value round trips");
    }
    expect(ui::parse_settings("eawr-settings 1\ngameplay.galactic_build_tray=7\n").settings.gameplay.galactic_build_tray != 7,
           "an out-of-range value is clamped");
    const auto stored = [](const std::string& lines) {
        return ui::parse_settings("eawr-settings 1\n" + lines).settings.gameplay.galactic_build_tray;
    };
    expect(stored("gameplay.galactic_build_tray=1\n") == 2, "the old check box's on becomes Replace bar");
    expect(stored("gameplay.galactic_build_tray=0\n") == 0, "the old check box's off stays Off");
    expect(stored("gameplay.galactic_build_tray=-1\n") == -1, "an untouched value stays untouched");
    for (const int kept : {0, 1, 2}) {
        const auto line = "gameplay.galactic_build_tray=" + std::to_string(kept) + "\n";
        expect(stored(line + "migrate.build_tray_choices=1\n") == kept, "a choice of the new row is kept");
        expect(stored("migrate.build_tray_choices=1\n" + line) == kept, "wherever the stamp stands");
    }
    const auto moved = ui::parse_settings("eawr-settings 1\ngameplay.galactic_build_tray=1\n").settings;
    expect(ui::parse_settings(ui::serialize_settings(moved)).settings.gameplay.galactic_build_tray == 2,
           "the move happens once: the saved file is stamped");
    ui::PlayerSettings with_default;
    with_default.galactic_build_tray_layer_default = false;
    expect(ui::serialize_settings(with_default) == ui::serialize_settings(ui::PlayerSettings{}),
           "the layer default is provenance and is never saved");
}

void test_space_pauses_settings() {
    expect(ui::PlayerSettings{}.gameplay.space_pauses_galactic, "Space pauses by default (DEV-13)");
    expect(ui::parse_settings("eawr-settings 1\n").settings.gameplay.space_pauses_galactic,
           "an absent setting enables Space pause");
    for (const bool enabled : {false, true}) {
        ui::PlayerSettings value;
        value.gameplay.space_pauses_galactic = enabled;
        expect(ui::parse_settings(ui::serialize_settings(value)).settings == value, "Space-pauses round trips");
        expect(ui::parse_settings(ui::serialize_settings(value)).settings.gameplay.space_pauses_galactic == enabled,
               "Space-pauses keeps its value");
    }
    expect(ui::parse_settings("eawr-settings 1\ngameplay.space_pauses_galactic=invalid\n").settings.gameplay.space_pauses_galactic,
           "an invalid setting keeps the pause default");
    expect(ui::parse_settings("eawr-settings 1\ngameplay.space_pauses_galactic=1\n").settings.gameplay.space_pauses_galactic,
           "the stored value is read");
}

void test_pending_retreat_settings() {
    // DEV-43: one default for the solo tweak and the multiplayer room rule (campaign::pending_retreat_default_on).
    expect(ui::PlayerSettings{}.gameplay.pending_retreat_button == eawr::campaign::pending_retreat_default_on,
           "the Retreat button tweak starts at the project's one default");
    expect(ui::parse_settings("eawr-settings 1\n").settings.gameplay.pending_retreat_button == eawr::campaign::pending_retreat_default_on,
           "an absent key keeps the default");
    for (const bool enabled : {false, true}) {
        ui::PlayerSettings value;
        value.gameplay.pending_retreat_button = enabled;
        const auto text = ui::serialize_settings(value);
        expect(text.find(std::string("gameplay.pending_retreat_button=") + (enabled ? "1" : "0") + "\n") != std::string::npos,
               "the choice is saved as written");
        const auto loaded = ui::parse_settings(text).settings;
        expect(loaded == value && loaded.gameplay.pending_retreat_button == enabled, "both values round trip");
    }
    expect(ui::parse_settings("eawr-settings 1\ngameplay.pending_retreat_button=1\n").settings.gameplay.pending_retreat_button,
           "an explicit on is read");
    expect(!ui::parse_settings("eawr-settings 1\ngameplay.pending_retreat_button=0\n").settings.gameplay.pending_retreat_button,
           "an explicit off is read");
    expect(ui::parse_settings("eawr-settings 1\ngameplay.pending_retreat_button=invalid\n").settings.gameplay.pending_retreat_button
               == eawr::campaign::pending_retreat_default_on,
           "an invalid value keeps the default");
}

void test_animated_loading_background_settings() {
    expect(ui::PlayerSettings{}.gameplay.animated_loading_background, "loading animation defaults on");
    expect(ui::parse_settings("eawr-settings 1\n").settings.gameplay.animated_loading_background,
           "a missing key enables loading animation");
    for (const bool enabled : {false, true}) {
        ui::PlayerSettings value;
        value.gameplay.animated_loading_background = enabled;
        expect(ui::parse_settings(ui::serialize_settings(value)).settings == value, "loading animation preference round trips");
    }
}

void test_tweaks_saved_choices() {
    const auto missing = ui::parse_settings("eawr-settings 1\n").settings;
    expect(missing.selection_hotkeys && !missing.selection_hotkeys_authored
        && missing.gameplay.hover_owner_names == 1 && missing.gameplay.animated_loading_background
        && missing.gameplay.space_pauses_galactic && !missing.gameplay.show_energy_bars, "missing tweak keys receive the new defaults");
    auto energy_enabled = missing;
    energy_enabled.gameplay.show_energy_bars = true;
    expect(ui::parse_settings(ui::serialize_settings(energy_enabled)).settings.gameplay.show_energy_bars,
        "energy bar choice survives saving");
    const auto saved = ui::parse_settings("eawr-settings 1\nmigrate.selection_hotkeys_default_on=1\nkeyboard.selection_hotkeys=0\n"
        "gameplay.hover_owner_names=0\ngameplay.animated_loading_background=0\n"
        "gameplay.space_pauses_galactic=0\nkey.STOP=X\n").settings;
    expect(!saved.selection_hotkeys && saved.selection_hotkeys_authored
        && saved.gameplay.hover_owner_names == 0 && !saved.gameplay.animated_loading_background
        && !saved.gameplay.space_pauses_galactic, "all four explicit OFF choices survive loading");
    expect(ui::parse_settings(ui::serialize_settings(saved)).settings == saved,
        "explicit OFF choices and custom bindings survive an unrelated save");
    auto selection = saved;
    ui::apply_selection_config(selection, vfs::Vfs{});
    expect(!selection.selection_hotkeys, "authored selection OFF wins over the new XML fallback");
    const auto legacy = ui::parse_settings("eawr-settings 1\ngameplay.hover_owner_names=-1\n").settings;
    expect(!ui::hover_owner_names_enabled(legacy.gameplay, false)
        && ui::hover_owner_names_enabled(legacy.gameplay, true), "stored legacy owner-name auto remains mode-dependent");
    expect(!missing.camera_wasd && ui::selection_key(missing, 0) == "Ctrl+Q"
        && ui::selection_key(missing, 1) == "Q" && missing.keys.empty(), "binding defaults and WASD stay unchanged");
}

void test_reinforcement_area_settings() {
    const ui::GameplaySettings defaults;
    expect(defaults.reinforcement_areas_only_while_placing, "placement-only is the fresh default");
    for (const bool only_placing : {false, true}) {
        ui::PlayerSettings value;
        value.gameplay.reinforcement_areas_only_while_placing = only_placing;
        expect(ui::parse_settings(ui::serialize_settings(value)).settings == value, "reinforcement preference round trips");
        for (const bool data_drag : {false, true}) {
            for (const bool pane : {false, true}) {
                for (const bool placing : {false, true}) {
                    const bool expected = placing || (pane && !only_placing && !data_drag);
                    expect(ui::reinforcement_areas_visible(value.gameplay, data_drag, pane, placing) == expected,
                           "placement preference preserves data rule and all panel/placement transitions");
                }
            }
        }
    }
    expect(ui::parse_settings("eawr-settings 1\n").settings.gameplay.reinforcement_areas_only_while_placing,
           "old settings files get the new default");
    expect(ui::parse_settings("eawr-settings 1\ngameplay.reinforcement_areas_only_while_placing=0\n")
               .settings.gameplay.reinforcement_areas_only_while_placing == false, "retail preference loads");
}

void test_performance_thread_settings() {
    const ui::PlayerSettings defaults;
    expect(defaults.video.particle_threads == 0 && defaults.video.simulation_threads == 0,
           "thread settings default to automatic");
    for (const int threads : {0, 1, 2, 4, 6, 8}) {
        ui::PlayerSettings value; value.video.particle_threads = threads;
        expect(ui::parse_settings(ui::serialize_settings(value)).settings.video.particle_threads == threads,
               "particle thread settings round trip");
    }
    for (const int threads : {0, 2, 4, 6, 8, 12, 16}) {
        ui::PlayerSettings value; value.video.simulation_threads = threads;
        expect(ui::parse_settings(ui::serialize_settings(value)).settings.video.simulation_threads == threads,
               "simulation thread settings round trip");
    }
    ui::PlayerSettings invalid; invalid.video.particle_threads = 64; invalid.video.simulation_threads = 7;
    const auto repaired = ui::parse_settings(ui::serialize_settings(invalid)).settings;
    expect(repaired.video.particle_threads == 0 && repaired.video.simulation_threads == 0,
           "unsupported choices fall back to automatic");
    expect(!ui::resolve_thread_override(std::nullopt, 0), "automatic preserves existing rule");
    expect(ui::resolve_thread_override(std::nullopt, 4) == 4, "saved count overrides automatic");
    expect(ui::resolve_thread_override(std::size_t{8}, 4) == 8, "launch or profile overrides saved count");
    expect(ui::saved_thread_count(0, 7) == 7, "galactic session: a saved Automatic takes the automatic worker count");
    expect(ui::saved_thread_count(4, 7) == 4, "galactic session: a saved count reaches the session unchanged");

    expect(defaults.video.depth_prepass, "depth pre-pass defaults on");
    ui::PlayerSettings depth; depth.video.depth_prepass = false;
    expect(!ui::parse_settings(ui::serialize_settings(depth)).settings.video.depth_prepass, "depth pre-pass round trips");
    expect(!defaults.video.system_memory_textures, "main memory for textures defaults off");
    ui::PlayerSettings memory; memory.video.system_memory_textures = true;
    expect(ui::parse_settings(ui::serialize_settings(memory)).settings.video.system_memory_textures,
           "main memory for textures round trips");

    const auto extremes = ui::parse_settings("eawr-settings 1\nvideo.particle_threads=65\nvideo.simulation_threads=-1\n").settings;
    expect(extremes.video.particle_threads == 0 && extremes.video.simulation_threads == 0,
           "out-of-range settings clamp and resolve to offered values");

    const auto old = ui::parse_settings("eawr-settings 1\n").settings;
    expect(old.video.depth_prepass, "old settings preserve the enabled depth pre-pass default");
    expect(!old.video.system_memory_textures, "old settings leave textures out of main memory");
    expect(old.video.particle_threads == 0 && old.video.simulation_threads == 0,
           "old settings retain automatic thread rules");
}

void test_render_thread_request_is_tolerated() {
    namespace rt = eawr::presentation::render_thread_request;
    const std::vector<std::string> none, engine_safe{"--render-thread", "safe", "--path", "p"},
        engine_separate{"--render-thread", "separate"}, alias{"--safe-render-thread"};
    expect(!rt::find_safe_request(none, none).any, "no request: no line");
    expect(!rt::find_safe_request(engine_separate, none).any, "Separate asks for nothing to ignore");
    expect(rt::find_safe_request(engine_safe, none).engine_flag, "the engine flag is the one that turns the engine to the main thread");
    expect(rt::find_safe_request(none, alias).any && !rt::find_safe_request(none, alias).engine_flag,
           "the alias after -- is logged but changes nothing");
    expect(rt::safe_request_line(rt::find_safe_request(engine_safe, none)).starts_with("EAWR-RENDER-0010 "),
           "the line starts with the registered code");
}

void test_render_thread_settings() {
    // The Safe render thread is removed: an old saved key is ignored and never written again.
    const auto old = ui::parse_settings("eawr-settings 1\nvideo.render_thread=1\nvideo.vsync=0\n");
    expect(!old.settings.video.vsync, "other keys of a file with the old render_thread key still load");
    expect(ui::serialize_settings(old.settings).find("render_thread") == std::string::npos,
           "the removed render_thread key is not serialized");
}

void test_defaults() {
    const ui::PlayerSettings defaults;
    // ST-A1: the owner-requested quieter master keeps the retail channel balance.
    expect(defaults.audio.master_percent == 37 && defaults.audio.sfx_percent == 75
               && defaults.audio.speech_percent == 75 && defaults.audio.music_percent == 75
               && defaults.audio.subtitles,
           "ST-A1: master defaults to 37 percent, channels 75 percent, subtitles on");
    // ST-V1: retail video defaults, with the owner-requested ST-V5 vsync-on default.
    expect(defaults.video.fullscreen_width == 800 && defaults.video.fullscreen_height == 600
               && defaults.video.window_width == 800 && defaults.video.window_height == 600
               && !defaults.video.windowed && defaults.video.vsync && defaults.video.hardware_cursor
               && defaults.video.gamma_permille == 1000 && defaults.video.detail_level == 2,
           "ST-V1: the video defaults");
    expect(std::all_of(defaults.video.detail.begin(), defaults.video.detail.end(),
                       [](const int value) { return value == ui::detail_automatic; }),
           "ST-V4: every advanced detail value follows the basic level");
    expect(defaults.video.render_profile == ui::RenderProfileSetting::automatic,
           "ST-P1: the render profile is the run's own choice");
    // ST-G1: both game speeds at the middle step, scroll speed 1.0 at stop 3, absolute scrolling on,
    // ability autofire on, everything else off.
    const ui::GameplaySettings& play = defaults.gameplay;
    expect(play.tactical_speed == 2 && play.strategic_speed == 2 && play.scroll_stop == 3
               && play.scroll_speed() == 1.0 && play.absolute_scrolling && play.abilities_autofire
               && !play.delay_tooltips && !play.right_button_scroll && !play.both_buttons_rotate
               && !play.alternate_mouse && !play.simplified_faction_colours && !play.ask_auto_resolve,
           "ST-G1: the gameplay defaults");
    // ST-N1: the Defaults button's values.
    const ui::NetworkSettings& net = defaults.network;
    expect(net.port == 1234 && net.uses_default_port() && net.allow_nat && net.allow_firewall && net.allow_upnp
               && net.quickmatch_default == 1 && net.connection_speed == 0,
           "ST-N1: the network defaults");
    expect(defaults.keys.empty(), "ST-K1: no key overrides");
    expect(ui::volume_gain(75) == 0.75 && ui::volume_gain(0) == 0.0 && ui::volume_gain(100) == 1.0
               && ui::volume_gain(-5) == 0.0 && ui::volume_gain(500) == 1.0,
           "a percent slider is a 0..1 gain, bounded");
    expect(ui::GameplaySettings{.scroll_stop = 0}.scroll_speed() == 0.0
               && ui::GameplaySettings{.scroll_stop = 9}.scroll_speed() == 3.0,
           "ST-G2: scroll speed spans 0..3 over ten stops");
}

void test_camera_keys() {
    ui::PlayerSettings settings;
    expect(!settings.camera_wasd, "ST-K3: retail arrows are the fresh default");
    for (const bool wasd : {false, true}) {
        settings.camera_wasd = wasd;
        settings.video.vsync = false;
        settings.audio.master_percent = 81;
        settings.keys["GUARD"] = "Ctrl+G";
        const auto loaded = ui::parse_settings(ui::serialize_settings(settings));
        expect(loaded.notes.empty() && loaded.settings == settings,
               "ST-K3: camera preset round trips with all stored profile choices");
    }
    const auto old = ui::parse_settings("eawr-settings 1\nvideo.vsync=0\naudio.master=81\n");
    expect(!old.settings.camera_wasd && !old.settings.video.vsync && old.settings.audio.master_percent == 81,
           "ST-K3: missing preset adds only its default");
    {
        ui::PlayerSettings preset;
        preset.camera_wasd = true;
        expect(ui::effective_key_text(preset, "ATTACK") == "X" && ui::effective_key_text(preset, "STOP") == "V"
            && ui::effective_key_text(preset, "WAYPOINT") == "U", "ST-K3: keyboard help uses moved keys");
    }
    ui::PlayerSettings preset;
    preset.camera_wasd = true;
    for (const auto& move : ui::camera_key_moves) {
        const std::string retail(1, move.retail);
        const std::string moved(1, move.wasd);
        expect(!ui::camera_pan(ui::PlayerSettings{}, *ui::parse_key_chord(retail))
            && ui::camera_pan(preset, *ui::parse_key_chord(retail)) && !ui::camera_pan(preset, *ui::parse_key_chord(moved)),
            "ST-K3: a bare physical chord belongs to exactly one camera or command action");
    }
    expect(!ui::camera_pan(preset, *ui::parse_key_chord("Q")) && !ui::camera_pan(preset, *ui::parse_key_chord("Z")),
           "ST-K3: layout letters are not additional physical pan positions");
}

// #4978: a diagnostic run's pacing wins over every settings cap; without one nothing changes.
void test_diagnostic_frame_pacing() {
    const auto rate = [] { return 144.0; };
    ui::VideoSettings video;
    video.vsync = true;
    video.frame_rate_limit = 120;
    for (const bool menu : {false, true}) {
        for (const bool focused : {false, true}) {
            ui::FramePacingOverride pacing;
            expect(ui::resolved_frame_rate_cap(video, pacing, rate, menu, focused) == ui::frame_rate_cap(video, 144, menu, focused),
                   "no diagnostic pacing keeps the settings cap");
            pacing.max_fps = 0;
            expect(ui::resolved_frame_rate_cap(video, pacing, rate, menu, focused) == 0,
                   "a diagnostic cap of 0 lifts the settings, VSync, menu and unfocused caps");
            pacing.max_fps = 200;
            expect(ui::resolved_frame_rate_cap(video, pacing, rate, menu, focused) == 200, "a diagnostic cap is used as given");
        }
    }
    ui::FramePacingOverride no_vsync;
    no_vsync.vsync = false;
    video.frame_rate_limit = 0;
    int asked = 0;
    const auto counted = [&asked] { ++asked; return 144.0; };
    expect(!ui::effective_vsync(video, no_vsync) && ui::effective_vsync(video, {}), "diagnostic VSync replaces the stored one");
    expect(ui::resolved_frame_rate_cap(video, no_vsync, counted, false, true) == 0 && asked == 0,
           "VSync off by diagnostic removes the VSync limiter and needs no refresh rate");
    expect(ui::resolved_frame_rate_cap(video, no_vsync, counted, true, true) == 60, "diagnostic VSync alone keeps the menu cap");
    expect(ui::resolved_frame_rate_cap(video, {}, counted, false, true) == 144 && asked == 1, "stored VSync asks for the refresh rate");
}

void test_frame_pacing() {
    for (const int limit : {-1, 0, 1, 30, 60, 117, 120, 144, 240}) {
        for (const bool vsync : {false, true}) {
            ui::VideoSettings mode;
            mode.vsync = vsync;
            mode.frame_rate_limit = limit;
            const bool query = ui::frame_rate_uses_refresh(mode);
            expect(query == (vsync || limit < 0), "fixed and uncapped modes with vsync off skip the monitor query");
            for (const double hz : {-1.0, 29.9, 30.0, 59.94, 119.88, 143.98, 165.0, 1001.0}) {
                for (const bool focused : {false, true}) {
                    for (const bool menu : {false, true}) {
                        expect(ui::frame_rate_cap(mode, query ? hz : -1.0, menu, focused)
                            == ui::frame_rate_cap(mode, hz, menu, focused), "monitor query elision preserves the cap");
                    }
                }
            }
        }
    }
    ui::VideoSettings video;
    video.vsync = false;
    expect(video.frame_rate_limit == 120, "ST-P2: fresh render cap is 120 FPS");
    expect(ui::frame_rate_cap(video, 144, false, true) == 120, "battle uses selected cap");
    expect(ui::frame_rate_cap(video, 144, true, true) == 60, "demo and menu use 60 FPS");
    expect(ui::frame_rate_cap(video, 144, false, false) == 30, "unfocused battle uses 30 FPS");
    video.frame_rate_limit = 30;
    expect(ui::frame_rate_cap(video, 144, true, true) == 30, "lower selected cap wins in menus");
    video.frame_rate_limit = 0;
    expect(ui::frame_rate_cap(video, 144, false, true) == 0, "Off allows uncapped focused battle");
    expect(ui::frame_rate_cap(video, 144, true, false) == 30, "Off still limits background menus");
    video.vsync = true;
    expect(ui::frame_rate_cap(video, 144, false, true) == 144, "vsync limits an otherwise uncapped battle");
    video.frame_rate_limit = 120;
    expect(ui::frame_rate_cap(video, 60, false, true) == 60, "vsync and explicit limit combine lower wins");
    // Fractional modes: the derived limiter is rounded up, never below the real refresh (59.94 / 119.88 / 143.98 Hz).
    video.vsync = true;
    video.frame_rate_limit = -1;
    expect(ui::frame_rate_cap(video, 59.94, false, true) == 60, "vsync, refresh selection at 59.94 Hz is 60, not 59");
    expect(ui::frame_rate_cap(video, 119.88, false, true) == 120, "vsync, refresh selection at 119.88 Hz is 120, not 119");
    expect(ui::frame_rate_cap(video, 143.98, false, true) == 144, "vsync, refresh selection at 143.98 Hz is 144, not 143");
    video.frame_rate_limit = 120;
    expect(ui::frame_rate_cap(video, 119.88, false, true) == 120, "vsync, cap 120 at 119.88 Hz is not lowered to 119");
    expect(ui::frame_rate_cap(video, 143.98, false, true) == 120, "a cap clearly below the refresh stays the player's cap");
    video.frame_rate_limit = 144;
    expect(ui::frame_rate_cap(video, 143.98, false, true) == 144, "vsync, cap 144 at 143.98 Hz is 144");
    video.frame_rate_limit = 60;
    expect(ui::frame_rate_cap(video, 59.94, false, true) == 60, "vsync, cap 60 at 59.94 Hz is 60");
    video.frame_rate_limit = 0;
    expect(ui::frame_rate_cap(video, 119.88, false, true) == 120, "vsync with Off limits to the rounded-up refresh");
    expect(ui::frame_rate_cap(video, 119.88, true, true) == 60, "menus still use 60 under vsync");
    expect(ui::frame_rate_cap(video, 119.88, false, false) == 30, "unfocused still uses 30 under vsync");
    video.frame_rate_limit = 120;
    expect(ui::frame_rate_cap(video, -1, false, true) == 120, "vsync with an unknown refresh keeps an explicit cap");
    video.frame_rate_limit = 0;
    expect(ui::frame_rate_cap(video, -1, false, true) == 60, "vsync, Off and an unknown refresh keep the 60 FPS limiter");
    expect(ui::frame_rate_cap(video, 29.9, false, true) == 60 && ui::frame_rate_cap(video, 1001.0, false, true) == 60,
           "an out-of-range refresh is unknown");
    video.frame_rate_limit = -1;
    expect(ui::frame_rate_cap(video, -1, false, true) == 60, "vsync, refresh selection and an unknown refresh use 60 FPS");
    // Integer modes and the 3% band edges under vsync.
    for (const int hz : {75, 120, 165, 240}) {
        video.frame_rate_limit = -1;
        expect(ui::frame_rate_cap(video, hz, false, true) == hz, "vsync, refresh selection at an integer mode");
        video.frame_rate_limit = 0;
        expect(ui::frame_rate_cap(video, hz, false, true) == hz, "vsync with Off at an integer mode");
    }
    video.frame_rate_limit = 116;
    expect(ui::frame_rate_cap(video, 119.88, false, true) == 116, "vsync, cap 116 at 119.88 Hz is below the 3% band and stays");
    video.frame_rate_limit = 117;
    expect(ui::frame_rate_cap(video, 119.88, false, true) == 120, "vsync, cap 117 at 119.88 Hz is inside the band and rounds up");
    video.frame_rate_limit = 58;
    expect(ui::frame_rate_cap(video, 59.94, false, true) == 58, "vsync, cap 58 at 59.94 Hz stays");
    video.frame_rate_limit = 59;
    expect(ui::frame_rate_cap(video, 59.94, false, true) == 60, "vsync, cap 59 at 59.94 Hz rounds up");
    video.vsync = false;
    video.frame_rate_limit = -1;
    expect(ui::frame_rate_cap(video, 119.88, false, true) == 120, "vsync off, refresh selection at 119.88 Hz is 120");
    expect(ui::frame_rate_cap(video, 165, false, true) == 165, "refresh selection follows the current display");
    expect(ui::frame_rate_cap(video, -1, false, true) == 60, "unknown refresh safely uses 60 FPS");
    video.frame_rate_limit = 1;
    expect(ui::frame_rate_cap(video, 144, false, true) == 30, "render floor allows the 30 Hz tick clock");
    for (int fps : {0, -1, 30, 60, 90, 120, 144, 165, 240, 360}) {
        ui::PlayerSettings stored;
        stored.video.frame_rate_limit = fps;
        const auto loaded = ui::parse_settings(ui::serialize_settings(stored));
        expect(loaded.notes.empty() && loaded.settings.video.frame_rate_limit == fps,
               "stored FPS choices survive loading without default replacement");
    }
    const auto old = ui::parse_settings("eawr-settings 1\nvideo.vsync=0\naudio.master=81\n");
    expect(!old.settings.video.vsync && old.settings.audio.master_percent == 81
           && old.settings.video.frame_rate_limit == 120, "missing FPS field adds the default and keeps stored settings");
}

void test_round_trip() {
    ui::PlayerSettings changed;
    changed.audio = {10, 20, 30, 40, false};
    changed.video.fullscreen_width = 1920;
    changed.video.fullscreen_height = 1080;
    changed.video.window_width = 1280;
    changed.video.window_height = 720;
    changed.video.windowed = true;
    changed.video.vsync = true;
    changed.video.detail_level = 3;
    changed.video.texture_mip_drop = 2;
    changed.video.gamma_permille = 1250;
    changed.video.widescreen = true;
    changed.video.hardware_cursor = false;
    changed.video.detail[4] = 2;
    changed.video.render_profile = ui::RenderProfileSetting::retail;
    changed.gameplay.tactical_speed = 4;
    changed.gameplay.strategic_speed = 0;
    changed.gameplay.scroll_stop = 9;
    changed.gameplay.absolute_scrolling = false;
    changed.gameplay.abilities_autofire = false;
    changed.gameplay.delay_tooltips = true;
    changed.gameplay.gc_battle_colours = 1;
    changed.gameplay.unit_icon_colours = 1;
    changed.gameplay.cursor_size = 3;
    changed.gameplay.battle_audio_voices = 3;
    changed.network.port = 4000;
    changed.network.allow_upnp = false;
    changed.network.quickmatch_default = 2;
    changed.network.lobby_locale = 3;
    changed.keys["STOP"] = "X";

    const ui::SettingsLoad loaded = ui::parse_settings(ui::serialize_settings(changed));
    expect(!loaded.defaulted && loaded.notes.empty(), "a written file loads clean");
    expect(loaded.settings == changed, "the record round-trips exactly");
    expect(ui::serialize_settings(loaded.settings) == ui::serialize_settings(changed),
           "the text form is stable across a load");
    expect(ui::battle_audio_voice_pool(1) == 32 && ui::battle_audio_voice_pool(2) == 64 && ui::battle_audio_voice_pool(3) == 128
               && ui::battle_audio_voice_pool(4) == 256 && ui::battle_audio_voice_pool(0) == ui::battle_audio_default_voices
               && ui::battle_audio_voice_pool(-1) == ui::battle_audio_default_voices && ui::battle_audio_voice_pool(9) == ui::battle_audio_default_voices,
           "the battle sound channel choices map to 32/64/128/256 and the default");
    for (const auto& [old_value, expected] : {std::pair{5, 3}, std::pair{6, 4}}) {
        const auto loaded_old = ui::parse_settings("eawr-settings 1\ngameplay.battle_audio_voices=" + std::to_string(old_value) + "\n");
        expect(loaded_old.settings.gameplay.battle_audio_voices == expected
                   && ui::battle_audio_voice_pool(old_value) == ui::battle_audio_voice_pool(expected),
               "legacy scaled sound settings migrate to the same plain channel count");
        expect(ui::parse_settings(ui::serialize_settings(loaded_old.settings)).settings.gameplay.battle_audio_voices == expected,
               "the migrated channel count survives saving and reloading");
    }
    expect(ui::battle_audio_choice_index(0) == 2 && ui::battle_audio_choice_index(5) == 2
               && ui::battle_audio_choice_index(6) == 3 && ui::battle_audio_choice_value(2) == 3,
           "the four visible sound choices represent the stored counts");
    expect(ui::PlayerSettings{}.gameplay.battle_audio_voices == 0, "the sound channels default to 128");
    expect(ui::PlayerSettings{}.gameplay.unit_icon_colours == 0, "#9033: unit icons in battle default to the retail tint");
    expect(ui::PlayerSettings{}.gameplay.cursor_size == 1, "CU-15: the pointer size defaults to level 1, the art's own pixels");
    expect(ui::parse_settings("eawr-settings 1\n").settings.gameplay.cursor_size == 1, "CU-15: a file without the key reads as level 1");
    expect(ui::parse_settings("eawr-settings 1\ngameplay.cursor_size=2\n").settings.gameplay.cursor_size == 2, "CU-15: level 2 loads");
    expect(ui::parse_settings("eawr-settings 1\ngameplay.cursor_size=9\n").settings.gameplay.cursor_size == 3, "CU-15: a level above 3 reads as 3");
    expect(ui::parse_settings("eawr-settings 1\ngameplay.cursor_size=0\n").settings.gameplay.cursor_size == 1, "CU-15: a level below 1 reads as 1");
    expect(ui::parse_settings(ui::serialize_settings(ui::PlayerSettings{})).settings == ui::PlayerSettings{},
           "the defaults round-trip");
}

void test_aa_levels_and_migration() {
    for (const auto level : {ui::RenderProfileSetting::automatic, ui::RenderProfileSetting::retail,
            ui::RenderProfileSetting::low, ui::RenderProfileSetting::medium, ui::RenderProfileSetting::high}) {
        for (int ss = 0; ss < 3; ++ss) {
            ui::PlayerSettings settings;
            settings.video.render_profile = level;
            settings.video.supersampling = ss;
            expect(ui::parse_settings(ui::serialize_settings(settings)).settings.video == settings.video,
                "all AA levels and independent supersampling steps persist together");
        }
    }
    for (const std::string_view old : {"high", "max", "enhanced"}) {
        const auto text = "eawr-settings 1\nvideo.render_profile=" + std::string(old) + "\n";
        const auto migrated = ui::parse_settings(text).settings;
        expect(migrated.video.render_profile == (old == "max" ? ui::RenderProfileSetting::high : ui::RenderProfileSetting::medium)
            && migrated.video.supersampling == 2, "legacy AA migrates to its new AA level plus SS2");
        expect(ui::parse_settings(ui::serialize_settings(migrated)).settings.video == migrated.video,
            "migrated AA and supersampling survive the next save");
        for (const auto& explicit_ss : {text + "video.supersampling=1\n",
                std::string("eawr-settings 1\nvideo.supersampling=1\nvideo.render_profile=") + std::string(old) + "\n"}) {
            expect(ui::parse_settings(explicit_ss).settings.video.supersampling == 1,
                "explicit supersampling wins over migration in either line order");
        }
    }
    const auto retail = ui::parse_settings("eawr-settings 1\nvideo.render_profile=retail\n").settings.video;
    expect(retail.render_profile == ui::RenderProfileSetting::medium && retail.supersampling == 0,
        "legacy retail migrates to Medium with supersampling Off");
    const auto off = ui::parse_settings("eawr-settings 1\nvideo.render_profile=off\n").settings.video;
    expect(off.render_profile == ui::RenderProfileSetting::retail && off.supersampling == 0,
        "explicit Off remains Off with native resolution");
    for (const int value : {5, 6, 255}) {
        ui::PlayerSettings above_high;
        above_high.video.render_profile = static_cast<ui::RenderProfileSetting>(value);
        ui::clamp_settings(above_high);
        expect(above_high.video.render_profile == ui::RenderProfileSetting::high
            && above_high.video.supersampling == 2, "removed levels clamp to High plus SS2");
    }
    for (const auto text : {"eawr-settings 1\nvideo.supersampling=-1\n",
            "eawr-settings 1\nvideo.supersampling=99\n"}) {
        const auto ss = ui::parse_settings(text).settings.video.supersampling;
        expect(ss >= 0 && ss <= 2, "supersampling is clamped to supported steps");
    }
    const auto absent = ui::parse_settings("eawr-settings 1\n").settings.video;
    expect(absent.render_profile == ui::RenderProfileSetting::automatic && absent.supersampling == 0,
        "absent AA follows the Medium player default with supersampling Off");
}

void test_garbage() {
    // ST-S1: nothing a file holds can fail the load; a bad file is the defaults.
    for (const std::string_view text : {std::string_view{}, std::string_view{"\n\n"}, std::string_view{"hello"},
                                        std::string_view{"eawr-settings"}, std::string_view{"eawr-settings x"},
                                        std::string_view{"\xFF\xFE\x01 junk"}}) {
        const ui::SettingsLoad load = ui::parse_settings(text);
        expect(load.defaulted && load.settings == ui::PlayerSettings{} && !load.notes.empty(),
               "ST-S1: a file that is not a settings file loads as the defaults");
    }
    const ui::SettingsLoad other = ui::parse_settings("eawr-settings 99\naudio.master=5\n");
    expect(other.defaulted && other.settings.audio.master_percent == 37 && has_note(other, "version 99"),
           "ST-S2: another version loads as the defaults, with a note");

    const ui::SettingsLoad mixed = ui::parse_settings(
        "eawr-settings 1\r\n"
        "# a comment\r\n"
        "audio.master=abc\r\n"          // not a number: ignored, default kept
        "audio.sfx=12x\r\n"             // trailing text: ignored
        "audio.music=250\r\n"           // out of range: clamped
        "video.windowed=1\r\n"
        "video.fullscreen_width=-4\r\n" // below the minimum: clamped
        "gameplay.tactical_speed=\r\n"  // empty value
        "no equals sign\r\n"
        "nonsense.key=1\r\n"
        "video.detail.99=1\r\n"
        "video.detail.2=77\r\n"         // clamped to the sanity bound
        "video.render_profile=fancy\r\n"
        "key.STOP=X\r\n"
        "key.bad name=Y\r\n"
        "audio.speech=60\r\n");
    expect(!mixed.defaulted, "a damaged body is not a default file");
    expect(mixed.settings.audio.master_percent == 37, "a malformed number keeps the default");
    expect(mixed.settings.audio.sfx_percent == 75, "trailing text is a malformed number");
    expect(mixed.settings.audio.music_percent == 100, "an out-of-range volume is clamped");
    expect(mixed.settings.audio.speech_percent == 60, "valid lines after damage still load");
    expect(mixed.settings.video.windowed, "CRLF line ends load");
    expect(mixed.settings.video.fullscreen_width == ui::display_size_minimum, "a size below the minimum is clamped");
    expect(mixed.settings.gameplay.tactical_speed == 2, "an empty value keeps the default");
    expect(mixed.settings.video.detail[2] == 16, "a detail value is held to the sanity bound");
    expect(mixed.settings.video.render_profile == ui::RenderProfileSetting::automatic,
           "an unknown profile name keeps the default");
    expect(mixed.settings.keys.size() == 1 && mixed.settings.keys.at("STOP") == "X", "only a valid key line loads");
    expect(has_note(mixed, "unknown setting") && has_note(mixed, "bad value") && has_note(mixed, "clamped"),
           "every repair is noted");
}

void test_clamping() {
    ui::PlayerSettings wild;
    wild.audio = {-10, 1000, 101, -1, true};
    wild.video.window_width = 9'999'999;
    wild.video.window_height = 0;
    wild.video.detail_level = 9;
    wild.video.texture_mip_drop = 99;
    wild.video.detail[0] = -50;
    wild.gameplay.tactical_speed = 7;
    wild.gameplay.strategic_speed = -2;
    wild.gameplay.scroll_stop = 99;
    wild.network.port = 70000;
    wild.network.quickmatch_default = 5;
    wild.network.lobby_locale = -9;
    wild.keys["ok"] = "A";
    wild.keys["bad name"] = "A";
    wild.keys["EMPTY"] = "";
    const std::vector<std::string> repaired = ui::clamp_settings(wild);
    expect(repaired.size() >= 10, "every out-of-range field is reported");
    expect(wild.audio.master_percent == 0 && wild.audio.sfx_percent == 100 && wild.audio.speech_percent == 100
               && wild.audio.music_percent == 0,
           "volumes are held to 0..100");
    expect(wild.video.window_width == ui::display_size_maximum && wild.video.window_height == ui::display_size_minimum,
           "sizes are held to the display bounds");
    expect(wild.video.detail_level == 3 && wild.video.detail[0] == -1, "detail values are held");
    expect(wild.video.texture_mip_drop == 4, "GM-04: mip detail is held to the supported drop range");
    expect(wild.gameplay.tactical_speed == 4 && wild.gameplay.scroll_stop == 9,
           "ST-G1: the tactical speed and scroll stops are held to their steps");
    expect(wild.gameplay.strategic_speed == ui::speed_step_default,
           "#9031: an out-of-range galactic speed step goes back to the default (retail leaves the speed unchanged, WGM-119)");
    expect(wild.network.port == 65535 && wild.network.quickmatch_default == 2 && wild.network.lobby_locale == -1,
           "network values are held");
    expect(wild.keys.size() == 1 && wild.keys.count("ok") == 1, "invalid key bindings are dropped");
    expect(ui::clamp_settings(wild).empty(), "a clamped record is stable");
}

void test_option_status() {
    // ST-O1: every audio slider, the resolution list, windowed, vsync, the anti-aliasing slider
    // and the tactical speed are honoured; the rest says why not.
    for (const char* control : {"IDC_SLIDER_MASTER_VOLUME", "IDC_SLIDER_SOUND_EFFECTS_VOLUME", "IDC_SLIDER_DIALOG_VOLUME",
                                "IDC_SLIDER_MUSIC_VOLUME", "IDC_RESOLUTION_LIST", "IDC_WINDOWED_MODE",
                                "IDC_VSYNC_ENABLED", "IDC_ANTI_ALIAS_SLIDER", "IDC_GAME_SPEED_SLIDER",
                                "IDC_ABILITIES_DEFAULT_TO_AUTOFIRE"}) {
        const ui::OptionStatus* status = ui::find_option_status(control);
        expect(status != nullptr && status->honoured && status->reason.empty(),
               std::string("ST-O1: ") + control + " is honoured");
    }
    std::set<std::string_view> seen;
    for (const ui::OptionStatus& status : ui::option_statuses()) {
        expect(seen.insert(status.control).second, "one status per control: " + std::string(status.control));
        expect(status.honoured == status.reason.empty(),
               "a refused control says why and an honoured one does not: " + std::string(status.control));
    }
    const ui::OptionStatus* gamma = ui::find_option_status("IDC_GAMMA_SLIDER");
    expect(gamma != nullptr && !gamma->honoured, "an unbuilt option is refused");
    // #9031 PR 3 (KM-B3, KM-B1): a key row is editable when its command has a consumer that reads the map; the rest say why not.
    const ui::OptionStatus* key = ui::find_option_status("IDC_EDIT_SELECT_ALL");
    expect(key != nullptr && key->honoured && key->reason.empty(), "ST-K1: a key row with a consumer is editable");
    for (const char* editable : {"IDC_EDIT_GUARD", "IDC_EDIT_DEPLOY", "IDC_EDIT_WEAKEN", "IDC_EDIT_TACTICAL_OVERVIEW", "IDC_EDIT_TOGGLE_INTERFACE",
                                 "IDC_EDIT_SCROLL_UP", "IDC_EDIT_SCROLL_RIGHT"}) {
        const ui::OptionStatus* status = ui::find_option_status(editable);
        expect(status != nullptr && status->honoured, std::string("editable row: ") + editable);
    }
    for (const char* refused : {"IDC_EDIT_SELECT_LIKE", "IDC_EDIT_RETREAT", "IDC_EDIT_IP", "IDC_EDIT_NOPE"}) {
        const ui::OptionStatus* status = ui::find_option_status(refused);
        expect(status != nullptr && !status->honoured && !status->reason.empty(), std::string("refused row with a reason: ") + refused);
    }
    expect(ui::find_option_status("IDC_EDIT_SELECT_LIKE")->reason == ui::key_row_reason_unused, "the reason names the cause");
    const ui::OptionStatus* restore = ui::find_option_status("IDC_RESTORE_DEFAULTS");
    expect(restore != nullptr && restore->honoured, "KM-M4: Restore (IDC_RESTORE_DEFAULTS) works");
    expect(ui::find_option_status("IDC_OK") == nullptr && ui::find_option_status("IDC_STATIC") == nullptr,
           "buttons and labels have no status");
    {
        // ST-K2: the page shows the effective key of each command, from the key map (the retired key_facts list is gone).
        const ui::PlayerSettings none;
        expect(ui::effective_key_text(none, "SELECT_ALL") == "Ctrl+A" && ui::effective_key_text(none, "GROUP_7_SELECT") == "7"
                   && ui::effective_key_text(none, "STOP") == "S" && ui::effective_key_text(none, "SPRINT") == "Ctrl+N"
                   && ui::effective_key_text(none, "SELECT_LIKE").empty() && ui::effective_key_text(none, "NOPE").empty(),
               "ST-K2: the keyboard page shows the keys a row with a consumer answers to, blank for one without");
    }
}

void test_camera_mouse_settings() {
    const ui::OptionStatus* simplified = ui::find_option_status("IDC_SIMPLIFIED_FACTION_COLORS");
    expect(simplified && simplified->honoured, "#9031: simplified faction colours are selectable");
    ui::PlayerSettings colours;
    colours.gameplay.simplified_faction_colours = true;
    expect(ui::parse_settings(ui::serialize_settings(colours)).settings.gameplay.simplified_faction_colours,
           "#9031: simplified faction colours persist");
    // #9031: four of the five camera mouse controls are honoured; alternate mouse says why it is not.
    for (const char* control : {"IDC_SCROLL_SPEED_SLIDER", "IDC_ABSOLUTE_SCROLLING", "IDC_RIGHT_BUTTON_SCROLL",
                                "IDC_BOTH_MOUSE_BUTTONS_ROTATE"}) {
        const ui::OptionStatus* status = ui::find_option_status(control);
        expect(status != nullptr && status->honoured && status->reason.empty(), std::string("#9031: honoured: ") + control);
    }
    const ui::OptionStatus* alternate = ui::find_option_status("IDC_ALTERNATE_MOUSE_CONTROLS");
    expect(alternate != nullptr && !alternate->honoured && alternate->reason.find("alternate") != std::string_view::npos,
           "#9031: alternate mouse stays disabled with its own reason");
    // The retail defaults (ST-G1, debug build): absolute on, the others off; scroll 1.0 at the middle stop.
    const ui::GameplaySettings defaults;
    expect(defaults.absolute_scrolling && !defaults.right_button_scroll && !defaults.both_buttons_rotate
               && !defaults.alternate_mouse && defaults.scroll_speed() == 1.0,
           "#9031: the retail defaults of the camera mouse options");
    // Every stop maps to its scale and each choice round-trips through the settings file (the keys are the only save impact).
    for (int stop = 0; stop < ui::scroll_stop_count; ++stop) {
        ui::PlayerSettings changed;
        changed.gameplay.scroll_stop = stop;
        changed.gameplay.absolute_scrolling = stop % 2 == 0;
        changed.gameplay.right_button_scroll = stop % 3 == 0;
        changed.gameplay.both_buttons_rotate = stop % 4 == 0;
        const ui::SettingsLoad loaded = ui::parse_settings(ui::serialize_settings(changed));
        expect(loaded.settings.gameplay.scroll_stop == stop
                   && loaded.settings.gameplay.absolute_scrolling == (stop % 2 == 0)
                   && loaded.settings.gameplay.right_button_scroll == (stop % 3 == 0)
                   && loaded.settings.gameplay.both_buttons_rotate == (stop % 4 == 0),
               "#9031: the camera mouse choices round-trip at stop " + std::to_string(stop));
        expect(std::abs(changed.gameplay.scroll_speed() - stop * ui::scroll_speed_maximum / (ui::scroll_stop_count - 1)) < 1e-12,
               "#9031: stop " + std::to_string(stop) + " maps to its scale");
    }
}

void test_galactic_speed_setting() {
    // #9031: the galactic speed slider is honoured; its five steps and 1x default are the tactical slider's (TM-01).
    const ui::OptionStatus* status = ui::find_option_status("IDC_STRATEGIC_GAME_SPEED_SLIDER");
    expect(status != nullptr && status->honoured && status->reason.empty(), "#9031: the galactic speed slider is honoured");
    expect(ui::GameplaySettings{}.strategic_speed == ui::speed_step_default && ui::speed_step_count == 5,
           "#9031: five galactic steps, the default the middle one");
    for (int step = 0; step < ui::speed_step_count; ++step) {
        ui::PlayerSettings changed;
        changed.gameplay.strategic_speed = step;
        const ui::SettingsLoad loaded = ui::parse_settings(ui::serialize_settings(changed));
        expect(loaded.settings.gameplay.strategic_speed == step, "#9031: every galactic step round-trips: " + std::to_string(step));
    }
    for (const char* stored : {"9", "5", "-1"}) {
        const ui::SettingsLoad loaded =
            ui::parse_settings(std::string("eawr-settings 1\ngameplay.strategic_speed=") + stored + "\naudio.speech=60\n");
        expect(loaded.settings.gameplay.strategic_speed == ui::speed_step_default && loaded.settings.audio.speech_percent == 60,
               std::string("#9031: an out-of-range galactic step loads as the default: ") + stored);
        expect(has_note(loaded, "gameplay.strategic_speed"), std::string("#9031: the ignored step is noted: ") + stored);
    }
}

void test_particle_detail_setting() {
    // #6560: the Advanced page's particle slider and heat check are honoured; the other detail controls stay refused.
    for (const char* control : {"IDC_PARTICLE_DETAIL_SLIDER", "IDC_HEAT_DISTORTIONS"}) {
        const ui::OptionStatus* status = ui::find_option_status(control);
        expect(status != nullptr && status->honoured && status->reason.empty(), std::string("#6560: ") + control + " is honoured");
    }
    for (const char* control : {"IDC_MESH_DETAIL_SLIDER", "IDC_TEXTURE_MIP_DETAIL_SLIDER", "IDC_WATER_DETAIL_SLIDER",
                                "IDC_SHADER_DETAIL_SLIDER", "IDC_SHADOW_DETAIL_SLIDER", "IDC_ENVIRONMENT_DETAIL_SLIDER",
                                "IDC_SOFT_SHADOWS", "IDC_BLOOM", "IDC_DETAIL_LEVEL_SLIDER", "IDC_AUTO_DETECT"}) {
        const ui::OptionStatus* status = ui::find_option_status(control);
        expect(status != nullptr && !status->honoured, std::string("#6560: ") + control + " stays refused");
    }
    expect(ui::detail_slot_particle == 7 && ui::detail_slot_heat == 5, "#6560: the slider is detail slot 7, the heat check slot 5");

    // Automatic is 1.0 whatever the basic level, so the default look is unchanged.
    ui::VideoSettings video;
    expect(video.detail[ui::detail_slot_particle] == ui::detail_automatic && video.detail[ui::detail_slot_heat] == ui::detail_automatic,
           "#6560: both controls default to automatic");
    expect(ui::particle_global_detail(video) == 1.0F && ui::particle_heat_enabled(video), "#6560: automatic = full look");
    for (const int basic : {0, 1, 2, 3}) {
        video.detail_level = basic;
        expect(ui::particle_global_detail(video) == 1.0F && ui::particle_heat_enabled(video),
               "#6560: automatic ignores the basic detail level");
    }
    // Our scale: level 0..3 -> 0.4, 0.6, 0.8, 1.0.
    const float expected[] = {0.4F, 0.6F, 0.8F, 1.0F};
    for (int level = 0; level <= ui::detail_level_maximum; ++level) {
        video.detail[ui::detail_slot_particle] = level;
        expect(ui::particle_global_detail(video) == expected[level], "#6560: level " + std::to_string(level) + " maps to our scale");
    }
    video.detail[ui::detail_slot_heat] = 0;
    expect(!ui::particle_heat_enabled(video), "#6560: heat stored 0 is off");
    video.detail[ui::detail_slot_heat] = 1;
    expect(ui::particle_heat_enabled(video), "#6560: heat stored 1 is on");

    // Settings round-trip through the file, with the other detail slots untouched.
    ui::PlayerSettings saved;
    saved.video.detail[ui::detail_slot_particle] = 0;
    saved.video.detail[ui::detail_slot_heat] = 0;
    const ui::SettingsLoad loaded = ui::parse_settings(ui::serialize_settings(saved));
    expect(loaded.notes.empty() && loaded.settings == saved, "#6560: the two slots round-trip");
    expect(loaded.settings.video.detail[ui::detail_slot_particle] == 0 && loaded.settings.video.detail[ui::detail_slot_heat] == 0
               && loaded.settings.video.detail[8] == ui::detail_automatic,
           "#6560: only slots 5 and 7 changed");
    expect(ui::particle_global_detail(loaded.settings.video) == 0.4F && !ui::particle_heat_enabled(loaded.settings.video),
           "#6560: the loaded record gives 0.4 with heat off");

    // The launch argument wins over the setting; without one the setting decides.
    ui::VideoSettings low;
    low.detail[ui::detail_slot_particle] = 0;
    low.detail[ui::detail_slot_heat] = 0;
    ui::ParticleSettingValues values = ui::resolve_particle_values(low, std::nullopt, std::nullopt);
    expect(values.global == 0.4F && !values.heat, "#6560: no launch argument: the setting decides");
    values = ui::resolve_particle_values(low, 0.9F, std::nullopt);
    expect(values.global == 0.9F && !values.heat, "#6560: --eawr-live-particle-detail wins, heat follows the setting");
    values = ui::resolve_particle_values(low, std::nullopt, true);
    expect(values.global == 0.4F && values.heat, "#6560: --eawr-live-particle-heat wins, detail follows the setting");
    values = ui::resolve_particle_values(low, 1.0F, true);
    expect(values.global == 1.0F && values.heat, "#6560: both launch arguments win");
    values = ui::resolve_particle_values(ui::VideoSettings{}, std::nullopt, std::nullopt);
    expect(values.global == 1.0F && values.heat, "#6560: untouched settings give today's look");
}

void test_resolution_choices() {
    // ST-V2: the common sizes that fit, the screen's own, and the extras, each once, ascending.
    const ui::DisplaySize extras[] = {{1280, 720}, {1366, 700}, {100, 100}, {99999, 99999}};
    const std::vector<ui::DisplaySize> sizes = ui::resolution_choices({1920, 1080}, extras);
    expect(!sizes.empty() && std::is_sorted(sizes.begin(), sizes.end()), "ST-V2: the list is ascending");
    expect(std::adjacent_find(sizes.begin(), sizes.end()) == sizes.end(), "ST-V2: no size twice");
    expect(std::find(sizes.begin(), sizes.end(), ui::DisplaySize{1920, 1080}) != sizes.end()
               && std::find(sizes.begin(), sizes.end(), ui::DisplaySize{1280, 720}) != sizes.end()
               && std::find(sizes.begin(), sizes.end(), ui::DisplaySize{1366, 700}) != sizes.end(),
           "ST-V2: the screen's size and a usable extra are listed");
    expect(std::none_of(sizes.begin(), sizes.end(),
                        [](const ui::DisplaySize& size) { return size.width > 1920 || size.height > 1080
                                                              || size.width < ui::display_size_minimum; }),
           "ST-V2: nothing larger than the screen, nothing below the minimum, unusable extras dropped");
    expect(ui::resolution_choices({0, 0}, {}).empty(), "no screen and no extras is an empty list");
}

void test_window_placement() {
    // The window starts centred on the screen it is on, never pinned to a corner, whole frame inside the usable area.
    const ui::FrameInsets frame{8, 31, 8, 8};  // a typical title bar and borders
    const ui::ScreenArea primary{0, 0, 1920, 1040};  // 1080p minus the taskbar
    const ui::ScreenArea beside{1920, 0, 2560, 1400};
    const ui::ScreenArea left_of{-1600, 120, 1600, 860};  // a monitor left of the primary: negative origin
    const ui::ScreenArea screens[] = {primary, beside, left_of};

    // #8382: the game starts on the monitor it last used, from its OWN saved place; there is no launcher hint.
    // The monitor rectangles are the whole monitors (a saved place names them), not the usable areas above.
    const ui::ScreenArea monitors[] = {{0, 0, 1920, 1080}, {1920, 0, 2560, 1440}, {-1600, 120, 1600, 900}};
    const ui::SavedWindow on_beside{{1920, 0, 2560, 1440}, std::make_pair(2400, 200)};
    const auto beside_start = ui::startup_window_place(on_beside, monitors, 0);
    expect(beside_start.screen == 1 && beside_start.keep == std::make_pair(2400, 200),
           "startup place: the saved monitor and position win over the current monitor");
    const ui::SavedWindow on_left{{-1600, 120, 1600, 900}, std::nullopt};
    const auto left_start = ui::startup_window_place(on_left, monitors, 1);
    expect(left_start.screen == 2 && !left_start.keep,
           "startup place: a full-screen last run reopens on its monitor and is centred");
    const auto on_saved = ui::place_window({1000, 600}, frame, screens, left_start.screen, left_start.keep);
    expect(on_saved.x < 0 && on_saved.x + on_saved.width <= 0,
           "startup place: the game is placed on its saved negative-origin monitor");
    const ui::SavedWindow resized{{1920, 0, 3840, 2160}, std::make_pair(2000, 100)};
    expect(ui::startup_window_place(resized, monitors, 0).screen == 1,
           "startup place: a changed resolution on the same origin still finds the monitor");
    const ui::SavedWindow gone{{5000, 0, 1920, 1080}, std::make_pair(5100, 50)};
    const auto gone_start = ui::startup_window_place(gone, monitors, 1);
    expect(gone_start.screen == 1 && !gone_start.keep,
           "startup place: a disconnected monitor falls back to the current one, centred");
    expect(ui::startup_window_place(std::nullopt, monitors, 1).screen == 1,
           "startup place: no saved place keeps the current monitor");
    expect(ui::startup_window_place(std::nullopt, monitors, 7).screen == 0 && ui::startup_window_place(on_beside, {}, 0).screen == 0,
           "startup place: an out-of-range current monitor or no monitors stays safe");
    const auto kept = ui::place_window({1280, 720}, frame, screens, 1, std::make_pair(100000, 100000));
    expect(kept.x + kept.width + frame.right <= 1920 + 2560 && kept.y + kept.height + frame.bottom <= 1400,
           "startup place: a saved position that no longer fits is pulled back onto the monitor");
    for (const ui::SavedWindow& saved : {on_beside, on_left, resized, gone}) {
        const auto round_trip = ui::parse_saved_window(ui::serialize_saved_window(saved));
        expect(round_trip && *round_trip == saved, "saved window: the text form round-trips");
    }
    for (const std::string_view text : {"", "eawr-window 2\nscreen=0,0,1920,1080\n", "eawr-window 1\n",
                                        "eawr-window 1\nscreen=0,0,1920\n", "eawr-window 1\nscreen=0,0,0,1080\n",
                                        "eawr-window 1\nscreen=a,b,c,d\n", "eawr-window 1\nscreen=0,0,1920,1080\nposition=5\n",
                                        "screen=0,0,1920,1080\n"}) {
        expect(!ui::parse_saved_window(text), "saved window: a damaged or foreign file is no saved place");
    }
    const auto crlf = ui::parse_saved_window("eawr-window 1\r\nscreen=0,0,1920,1080\r\nposition=10,20\r\n");
    expect(crlf && crlf->screen.width == 1920 && crlf->position == std::make_pair(10, 20),
           "saved window: a CRLF file parses");

    // What the game writes at exit: minimized writes nothing; windowed keeps its position; full screen or maximized
    // keeps the earlier windowed position only on the same monitor.
    const ui::ScreenArea second{1920, 0, 2560, 1440};
    const std::optional<ui::SavedWindow> earlier = ui::SavedWindow{second, std::make_pair(2400, 200)};
    expect(!ui::window_to_save(ui::ExitWindowMode::minimized, second, {0, 0}, earlier),
           "exit place: a minimized window writes nothing");
    expect(ui::window_to_save(ui::ExitWindowMode::windowed, second, {2500, 300}, earlier)
               == ui::SavedWindow{second, std::make_pair(2500, 300)},
           "exit place: a windowed window keeps its monitor and position");
    expect(ui::window_to_save(ui::ExitWindowMode::other, second, {1920, 0}, earlier) == earlier,
           "exit place: full screen on the same monitor keeps the earlier windowed position");
    expect(ui::window_to_save(ui::ExitWindowMode::other, ui::ScreenArea{0, 0, 1920, 1080}, {0, 0}, earlier)
               == ui::SavedWindow{{0, 0, 1920, 1080}, std::nullopt},
           "exit place: full screen on another monitor drops the position");
    expect(ui::window_to_save(ui::ExitWindowMode::other, second, {1920, 0}, std::nullopt) == ui::SavedWindow{second, std::nullopt},
           "exit place: full screen with no earlier place keeps the monitor only");

    ui::WindowPlacement place = ui::place_window({1280, 720}, frame, screens, 0, std::nullopt);
    expect(place.width == 1280 && place.height == 720, "window placement: the size follows the window setting");
    expect(place.x == (1920 - (1280 + 16)) / 2 + 8 && place.y == (1040 - (720 + 39)) / 2 + 31,
           "window placement: centred on the screen, frame included");
    expect(place.x > 0 && place.y > 0, "window placement: not pinned to the screen's top-left corner");

    place = ui::place_window({1280, 720}, frame, screens, 1, std::nullopt);
    expect(place.x >= 1920 + 8 && place.x + 1280 + 8 <= 1920 + 2560, "window placement: the second monitor's window sits on it");
    expect(place.x == 1920 + (2560 - 1296) / 2 + 8 && place.y == (1400 - 759) / 2 + 31, "window placement: centred there");

    place = ui::place_window({1000, 600}, frame, screens, 2, std::nullopt);
    expect(place.x == -1600 + (1600 - 1016) / 2 + 8 && place.y == 120 + (860 - 639) / 2 + 31,
           "window placement: a monitor with a negative origin centres on its own coordinates");

    // Bigger than the usable area: shrunk so the frame fits, then filling it exactly.
    place = ui::place_window({3000, 2000}, frame, screens, 0, std::nullopt);
    expect(place.width == 1920 - 16 && place.height == 1040 - 39, "window placement: shrunk to the usable area minus the frame");
    expect(place.x == 8 && place.y == 31, "window placement: and placed at the corner that frame leaves");
    place = ui::place_window({1920, 1040}, frame, screens, 0, std::nullopt);
    expect(place.x >= 8 && place.x + place.width + 8 <= 1920 && place.y >= 31 && place.y + place.height + 8 <= 1040,
           "window placement: a window as big as the screen still has its frame on it");

    // A 4K screen at 150% reports physical pixels: the same rule, nothing to scale.
    const ui::ScreenArea uhd[] = {{0, 0, 3840, 2100}};
    place = ui::place_window({1920, 1080}, {12, 45, 12, 12}, uhd, 0, std::nullopt);
    expect(place.x == (3840 - 1944) / 2 + 12 && place.y == (2100 - 1137) / 2 + 45, "window placement: high-DPI screens centre in physical pixels");

    // No saved settings: the default window size (800x600) is also centred.
    place = ui::place_window({ui::VideoSettings{}.window_width, ui::VideoSettings{}.window_height}, frame, screens, 0, std::nullopt);
    expect(place.width == 800 && place.height == 600 && place.x == (1920 - 816) / 2 + 8 && place.y == (1040 - 639) / 2 + 31,
           "window placement: first start without saved settings is centred too");

    // A screen index past the list uses the last screen; no screens at all leaves the size alone.
    place = ui::place_window({1280, 720}, frame, screens, 9, std::nullopt);
    expect(place.x < 0 && place.x + 1280 <= 0, "window placement: an index past the list uses the last screen");
    place = ui::place_window({1280, 720}, frame, {}, 0, std::nullopt);
    expect(place.width == 1280 && place.height == 720 && place.x == 0 && place.y == 0, "window placement: no screens: size kept, origin");
    const ui::ScreenArea empty[] = {{0, 0, 0, 0}};
    place = ui::place_window({1280, 720}, frame, empty, 0, std::nullopt);
    expect(place.width == 1280 && place.height == 720, "window placement: an empty area is ignored");

    // keep: a window that grew (a new size from the options page) only moves as far as it has to.
    place = ui::place_window({1280, 720}, frame, screens, 0, std::make_pair(100, 200));
    expect(place.x == 100 && place.y == 200, "window placement: a window already fully visible does not move");
    place = ui::place_window({1280, 720}, frame, screens, 0, std::make_pair(1200, 900));
    expect(place.x == 1920 - 8 - 1280 && place.y == 1040 - 8 - 720, "window placement: a window hanging off the bottom right is pulled in");
    place = ui::place_window({1280, 720}, frame, screens, 0, std::make_pair(-300, -50));
    expect(place.x == 8 && place.y == 31, "window placement: a window above or left of the area is pulled in, frame visible");
}

void test_session_values() {
    // The start-up apply and a battle read the saved record through one mapping: each volume
    // slider reaches its own bus and the tactical speed reaches the speed step.
    const ui::SessionValues defaults = ui::session_values(ui::PlayerSettings{});
    expect(defaults.master_gain == 0.37 && defaults.sfx_gain == 0.75 && defaults.speech_gain == 0.75
               && defaults.music_gain == 0.75 && defaults.speed_step == 2,
           "the defaults reach a battle as master 0.37, channels 0.75 and speed step 2");
    const ui::SettingsLoad existing = ui::parse_settings(
        "eawr-settings 1\naudio.master=75\naudio.sfx=80\naudio.speech=65\naudio.music=90\nvideo.vsync=0\n");
    expect(!existing.defaulted && existing.settings.audio.master_percent == 75
               && existing.settings.audio.sfx_percent == 80 && existing.settings.audio.speech_percent == 65
               && existing.settings.audio.music_percent == 90 && !existing.settings.video.vsync,
           "stored sliders and disabled vsync keep their values, including former defaults");
    const ui::SettingsLoad saved = ui::parse_settings(
        "eawr-settings 1\naudio.master=30\naudio.sfx=40\naudio.speech=55\naudio.music=100\n"
        "gameplay.tactical_speed=4\n");
    expect(!saved.defaulted, "the saved fixture is a settings file");
    const ui::SessionValues values = ui::session_values(saved.settings);
    expect(values.master_gain == 0.30 && values.sfx_gain == 0.40 && values.speech_gain == 0.55
               && values.music_gain == 1.0 && values.speed_step == 4,
           "saved volumes and speed reach their own bus and the speed step");
    const ui::SessionValues round_trip = ui::session_values(ui::parse_settings(ui::serialize_settings(saved.settings)).settings);
    expect(round_trip.master_gain == values.master_gain && round_trip.speed_step == values.speed_step,
           "the mapping survives a save and a load");
}

// GBT-07: the build tray key defaults to Tab, is rebindable, survives a save and refuses the galaxy view's own keys.
void test_build_tray_key() {
    ui::PlayerSettings settings;
    expect(ui::build_tray_key(settings) == "Tab", "the build tray key defaults to Tab");
    expect(ui::set_build_tray_key(settings, "B") && ui::build_tray_key(settings) == "B", "the key is rebindable");
    const auto saved = ui::parse_settings(ui::serialize_settings(settings)).settings;
    expect(ui::build_tray_key(saved) == "B", "a rebound key survives a save and a load");
    for (const auto* refused : {"Escape", "Space", "F3", "PageUp", "W", "Q", "", "Ctrl+B", "Tab Tab"})
        expect(!ui::set_build_tray_key(settings, refused) && ui::build_tray_key(settings) == "B",
            std::string("a reserved, selection or malformed key is refused: ") + refused);
    expect(ui::set_build_tray_key(settings, "Tab") && !settings.keys.contains(std::string(ui::build_tray_command)),
        "binding the default again stores nothing");
    settings.keys[std::string(ui::build_tray_command)] = "Escape";
    expect(ui::build_tray_key(settings) == "Tab", "a hand-edited reserved key falls back to Tab");
    settings.keys[std::string(ui::build_tray_command)] = "b";
    expect(ui::build_tray_key(settings) == "Tab" && !ui::set_build_tray_key(settings, "b"),
        "a lowercase hand edit is refused and falls back to Tab, never a binding that does not fire");
    expect(ui::set_build_tray_key(settings, "F6") && ui::build_tray_key(settings) == "F6", "a function key binds");
}

// DC-2 (#8371): the developer console has no switch (owner 12-28); its height and key round trip, and the key refuses what the
// console's own input line types and what the game and the build tray already use.
void test_developer_console_settings() {
    ui::PlayerSettings settings;
    expect(settings.gameplay.developer_console_height_permille == 250, "console height defaults to one quarter");
    settings.gameplay.developer_console_height_permille = 625;
    expect(ui::parse_settings(ui::serialize_settings(settings)).settings.gameplay.developer_console_height_permille == 625, "console height round trips");
    // A file saved while Options > Tweaks still had the switch: on, off or damaged, it loads without a note, the settings around it
    // are kept, and the next save leaves the switch out.
    for (const auto* old : {"0", "1", "bogus"}) {
        const auto loaded = ui::parse_settings(std::string("eawr-settings 1\ngameplay.show_energy_bars=1\ngameplay.developer_console=")
            + old + "\ntweaks.chosen=developer_console,energy_bars\ngameplay.developer_console_height_permille=500\n");
        expect(!loaded.defaulted && loaded.notes.empty(), std::string("an old console switch loads cleanly: ") + old);
        expect(loaded.settings.gameplay.show_energy_bars && loaded.settings.gameplay.developer_console_height_permille == 500
            && loaded.settings.chosen_tweaks == std::set<std::string>{"energy_bars"}, "the settings beside it are kept");
        const auto saved_again = ui::serialize_settings(loaded.settings);
        expect(saved_again.find("developer_console=") == std::string::npos && saved_again.find("tweaks.chosen=energy_bars\n") != std::string::npos,
            "the next save drops the switch");
    }

    expect(ui::console_key(settings) == "QuoteLeft", "the console key is the physical key below Escape by default");
    expect(ui::console_key_usable(settings, "QuoteLeft") && ui::console_key_usable(settings, "F7"), "the default and a free function key bind");
    expect(ui::set_console_key(settings, "F7") && ui::console_key(settings) == "F7", "the key is rebindable");
    const auto saved = ui::parse_settings(ui::serialize_settings(settings)).settings;
    expect(ui::console_key(saved) == "F7", "a rebound key survives a save and a load");
    for (const auto* refused : {"Escape", "Enter", "Tab", "Space", "Up", "PageUp", "W", "Q", "5", "F3", "F4", "F5", "F6", "F9", "Insert", "Delete", "End", "", "Ctrl+F7", "f7", "Tab Tab"})
        expect(!ui::set_console_key(settings, refused) && ui::console_key(settings) == "F7",
               std::string("a key that types, navigates or is the game's is refused: ") + refused);
    expect(ui::set_console_key(settings, "QuoteLeft") && !settings.keys.contains(std::string(ui::console_command)),
           "binding the default again stores nothing");
    settings.keys[std::string(ui::console_command)] = "Escape";
    expect(ui::console_key(settings) == "QuoteLeft", "a hand-edited reserved key falls back to the default");
    settings.keys[std::string(ui::console_command)] = "b";
    expect(ui::console_key(settings) == "QuoteLeft" && !ui::set_console_key(settings, "b"), "a hand-edited letter falls back to the default");
    settings.keys.erase(std::string(ui::console_command));

    // A key another command holds (a rebound camera key) is refused as well.
    settings.keys["IDC_EDIT_ATTACK"] = "F10";
    expect(!ui::console_key_usable(settings, "F10") && !ui::set_console_key(settings, "F10"), "the console refuses a key a stored binding holds");
    settings.keys.erase("IDC_EDIT_ATTACK");

    // The console and the build tray never share a key, in either order of binding.
    expect(ui::set_build_tray_key(settings, "F7"), "the tray takes a free function key");
    expect(!ui::console_key_usable(settings, "F7") && !ui::set_console_key(settings, "F7"), "the console refuses the tray's key");
    expect(ui::set_console_key(settings, "F8") && !ui::set_build_tray_key(settings, "F8"), "the tray refuses the console's key");
    expect(ui::build_tray_key(settings) == "F7" && ui::console_key(settings) == "F8", "both bindings stay as they were");
    ui::PlayerSettings clash;
    clash.keys[std::string(ui::build_tray_command)] = "F7";
    clash.keys[std::string(ui::console_command)] = "F7";
    expect(ui::build_tray_key(clash) == "Tab" && ui::console_key(clash) == "QuoteLeft", "a hand-edited clash gives both their defaults");
}

} // namespace

int main() {
    test_developer_console_settings();
    test_build_tray_key();
    test_default_sfx_catalog_unchanged();
    test_selection_layer_config();
    test_revised_settings();
    test_selection_hotkeys();
    test_selection_mouse_bindings();
    test_selection_hotkeys_migration();
    test_performance_deviations();
    test_online_settings();
    test_performance_thread_settings();
    test_render_thread_settings();
    test_render_thread_request_is_tolerated();
    test_fit_radar_settings();
    test_galactic_build_tray_settings();
    test_space_pauses_settings();
    test_pending_retreat_settings();
    test_animated_loading_background_settings();
    test_reinforcement_area_settings();
    test_defaults();
    test_tweaks_saved_choices();
    expect(ui::hover_owner_names_enabled(ui::GameplaySettings{}, true), "hover names default on in multiplayer");
    expect(ui::hover_owner_names_enabled(ui::GameplaySettings{}, false), "hover names default on in solo");
    ui::PlayerSettings hover_settings;
    hover_settings.gameplay.hover_owner_names = false;
    expect(!ui::parse_settings(ui::serialize_settings(hover_settings)).settings.gameplay.hover_owner_names,
        "hover names disabled choice persists");
    hover_settings.gameplay.hover_owner_names = 1;
    expect(ui::hover_owner_names_enabled(ui::parse_settings(ui::serialize_settings(hover_settings)).settings.gameplay, false),
        "hover names explicit on persists in solo");
    hover_settings.gameplay.hover_owner_names = -1;
    expect(ui::parse_settings(ui::serialize_settings(hover_settings)).settings.gameplay.hover_owner_names == -1,
        "hover names mode default persists");
    test_camera_keys();
    test_frame_pacing();
    test_diagnostic_frame_pacing();
    test_round_trip();
    test_aa_levels_and_migration();
    test_garbage();
    test_clamping();
    test_option_status();
    test_galactic_speed_setting();
    test_camera_mouse_settings();
    test_particle_detail_setting();
    test_resolution_choices();
    test_window_placement();
    test_session_values();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " settings check(s) failed\n";
        return 1;
    }
    std::cout << "ui settings passed\n";
    return 0;
}
