// #9031: "Import from game" (docs/ui/keyboard-map.md KM-I1..KM-I8) over a text stand-in for the retail settings: the
// virtual-key mapping, the profile, what is imported, kept, skipped or stored unused, and the result line. The player's
// own retail settings are never read: the one registry case writes and reads a throwaway key of its own.

#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/presentation/ui/retail_import.hpp"
#include "ui_test_support.hpp"

#include <bit>
#include <iostream>
#include <map>
#include <string>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
using namespace eawr;
namespace ui = presentation::ui;

void expect(const bool condition, const std::string& message) { test::ui::expect(condition, message.c_str()); }

// A retail profile as FoC stores an untouched one (KM-S1), with `changed` values replaced; an empty text removes a value.
std::string profile_text(const std::map<std::string, std::string>& changed = {}, const std::string& profile = "0") {
    std::map<std::string, std::string> values;
    values["KeySettingsCount"] = std::to_string(ui::key_map_commands().size());
    for (const ui::KeyMapCommand& row : ui::key_map_commands()) {
        values["KeySettingKeycode" + std::to_string(row.index)] = std::to_string(row.virtual_key);
        values["KeySettingModifier" + std::to_string(row.index)] = std::to_string(row.modifier);
    }
    for (const auto& [name, value] : changed) {
        if (value.empty()) values.erase(name);
        else values[name] = value;
    }
    std::string text = "[Profiles]\nCurrentProfile=" + profile + "\n[Profiles\\Profile" + profile + "\\Player]\n";
    for (const auto& [name, value] : values) text += name + "=" + value + "\n";
    return text;
}

// Entry `index` rebound to a virtual key with a modifier (0 none, 1 Shift, 2 Ctrl, 3 Alt).
void rebind(std::map<std::string, std::string>& changed, const int index, const int virtual_key, const int modifier = 0) {
    changed["KeySettingKeycode" + std::to_string(index)] = std::to_string(virtual_key);
    changed["KeySettingModifier" + std::to_string(index)] = std::to_string(modifier);
}

int index_of(const std::string_view command) { return static_cast<int>(ui::find_key_command(command)->index); }

std::string stored(const ui::PlayerSettings& settings, const std::string& command) {
    const auto found = settings.keys.find(command);
    return found != settings.keys.end() ? found->second : std::string{};
}

const ui::RetailKeyEntry* entry_of(const ui::RetailKeyImport& result, const std::string_view command) {
    for (const ui::RetailKeyEntry& entry : result.entries)
        if (entry.command == command) return &entry;
    return nullptr;
}

void test_virtual_keys() {
    const auto us = ui::text_retail_source({});
    // Every default of the table converts to the key the table names, through the US layout.
    for (const ui::KeyMapCommand& row : ui::key_map_commands()) {
        expect(ui::retail_key_name(*us, row.virtual_key) == row.key, "KM-I4: default of " + std::string(row.command));
    }
    expect(ui::retail_key_name(*us, 0x6D) == "NumMinus" && ui::retail_key_name(*us, 0x70) == "F1"
        && ui::retail_key_name(*us, 0x87) == "F24" && ui::retail_key_name(*us, 0xC0) == "QuoteLeft", "numpad, function keys");
    for (const std::uint32_t none : {0U, 0x04U, 0x10U, 0x11U, 0x12U, 0x14U, 0x5BU, 0x90U, 0xE2U, 0x1234U})
        expect(ui::retail_key_name(*us, none).empty(), "no key-map name for virtual key " + std::to_string(none));
    // AZERTY puts the letter A on the physical Q position and Q on A; the keys every layout keeps do not move.
    const auto azerty = ui::text_retail_source("[layout]\n65=16\n81=30\n38=16\n");
    expect(ui::retail_key_name(*azerty, 'A') == "Q" && ui::retail_key_name(*azerty, 'Q') == "A",
        "KM-I4: a character key follows the player's layout to its physical position");
    expect(ui::retail_key_name(*azerty, 0x26) == "Up", "an arrow is the same key on every layout");
}

void test_profile() {
    ui::PlayerSettings draft;
    std::map<std::string, std::string> changed;
    rebind(changed, index_of("GUARD"), 'J');
    // KM-I1: the current profile, Profile0 when CurrentProfile is not there.
    const auto second = ui::text_retail_source(profile_text(changed, "1"));
    const auto located = ui::locate_retail_player(*second);
    expect(located.state == ui::RetailState::found && located.key == "Profiles\\Profile1\\Player" && located.entries == 153,
        "KM-I1: CurrentProfile names the profile");
    const auto fallback = ui::text_retail_source("[Profiles\\Profile0\\Player]\nKeySettingsCount=999\n");
    const auto first = ui::locate_retail_player(*fallback);
    expect(first.key == "Profiles\\Profile0\\Player" && first.entries == 153, "KM-I1/KM-S5: Profile0, the count capped");

    const auto empty = ui::import_retail_keys(*ui::text_retail_source({}), draft);
    expect(empty.state == ui::RetailState::absent && empty.entries.empty() && draft.keys.empty(), "KM-I8: nothing to import");
    expect(ui::retail_import_summary(empty) == "No Forces of Corruption key settings found on this PC.", "KM-I8: absent text");

    const auto damaged = ui::import_retail_keys(*ui::text_retail_source(profile_text({{"KeySettingsCount", "many"}})), draft);
    expect(damaged.state == ui::RetailState::damaged && draft.keys.empty(), "KM-I8: a damaged count changes nothing");
    expect(ui::retail_import_summary(damaged) == "The key settings could not be read; nothing changed.", "KM-I8: error text");

    struct Elsewhere final : ui::RetailSource {
        bool supported() const noexcept override { return false; }
        ui::RetailRead dword(std::string_view, std::string_view, std::uint32_t&) const override { return ui::RetailRead::absent; }
        std::uint32_t scan_code(std::uint32_t) const override { return 0; }
    };
    const auto unsupported = ui::import_retail_keys(Elsewhere{}, draft);
    expect(unsupported.state == ui::RetailState::unsupported && ui::retail_import_summary(unsupported) == "Windows only.",
        "KM-I8: no registry");
}

void test_only_changes_are_imported() {
    ui::PlayerSettings draft;
    draft.keys["STOP"] = "J"; // the player's own override of a key retail left alone stays
    const auto untouched = ui::import_retail_keys(*ui::text_retail_source(profile_text()), draft);
    expect(untouched.state == ui::RetailState::found && untouched.entries.empty() && draft.keys.size() == 1,
        "KM-I3: an untouched retail profile imports nothing");
    expect(ui::retail_import_summary(untouched) == "No changed keys or settings in Forces of Corruption; nothing to import.", "text");

    std::map<std::string, std::string> changed;
    rebind(changed, index_of("GUARD"), 'J', 1);
    rebind(changed, index_of("GROUP_1_ASSIGN"), 0x70);
    changed["KeySettingKeycode" + std::to_string(index_of("MOVE"))] = "";            // absent keycode: unbound
    changed["KeySettingModifier" + std::to_string(index_of("SELECT_ALL"))] = "";     // absent modifier: none (A)
    rebind(changed, index_of("ATTACK"), 0);                                          // a stored 0 never matches a press
    const auto result = ui::import_retail_keys(*ui::text_retail_source(profile_text(changed)), draft);
    expect(stored(draft, "GUARD") == "Shift+J" && stored(draft, "GROUP_1_ASSIGN") == "F1", "KM-I3: changed keys");
    expect(stored(draft, "MOVE") == "none" && stored(draft, "ATTACK") == "none", "KM-I4: unbound as retail reads it");
    expect(stored(draft, "SELECT_ALL") == "A" && stored(draft, "STOP") == "J", "an absent modifier is none; others stay");
    expect(result.count(ui::RetailOutcome::imported) == 5 && result.entries.size() == 5, "five imported");
    expect(ui::retail_import_summary(result) == "Imported 5 keys from Forces of Corruption. Accept keeps them.", "KM-I7 text");

    // KM-S5: indices past the stored count keep their default.
    ui::PlayerSettings short_draft;
    changed.clear();
    rebind(changed, index_of("GUARD"), 'J');
    changed["KeySettingsCount"] = std::to_string(index_of("GUARD"));
    const auto short_count = ui::import_retail_keys(*ui::text_retail_source(profile_text(changed)), short_draft);
    expect(short_count.entries.empty() && short_draft.keys.empty(), "KM-S5: past the count is not read");
}

void test_skipped_kept_and_unused() {
    ui::PlayerSettings draft;
    std::map<std::string, std::string> changed;
    rebind(changed, index_of("GUARD"), 'J', 7);             // unknown modifier
    rebind(changed, index_of("MOVE"), 0x04);                // a mouse button has no key name
    changed["KeySettingKeycode" + std::to_string(index_of("STOP"))] = "text"; // not a DWORD
    rebind(changed, index_of("ATTACK"), 'Q', 2);            // Ctrl+Q: Select own units keeps it
    rebind(changed, index_of("RETREAT"), 0x77);             // F8: nothing reads it yet
    rebind(changed, index_of("SCROLL_UP"), 'J');            // a camera scroll key (KM-B6)
    rebind(changed, index_of("WAYPOINT"), 'K');
    rebind(changed, index_of("PLACE_BEACON"), 'K');         // two retail commands on one chord, as retail allows
    const auto result = ui::import_retail_keys(*ui::text_retail_source(profile_text(changed)), draft);
    const auto skip = [&](const char* command, const ui::RetailSkip why) {
        const auto* entry = entry_of(result, command);
        expect(entry != nullptr && entry->outcome == ui::RetailOutcome::skipped && entry->skip == why
            && !draft.keys.contains(command), std::string("KM-I4: skipped ") + command);
    };
    skip("GUARD", ui::RetailSkip::modifier);
    skip("MOVE", ui::RetailSkip::key);
    skip("STOP", ui::RetailSkip::unreadable);
    const auto* kept = entry_of(result, "ATTACK");
    expect(kept != nullptr && kept->outcome == ui::RetailOutcome::kept && kept->holder == ui::selection_commands[0]
        && kept->chord == "Ctrl+Q" && !draft.keys.contains("ATTACK"), "KM-I6: a project key keeps its chord");
    const auto* unused = entry_of(result, "RETREAT");
    expect(unused != nullptr && unused->outcome == ui::RetailOutcome::unused, "KM-I5: unused RETREAT");
    const auto* scroll = entry_of(result, "SCROLL_UP");
    expect(scroll != nullptr && scroll->outcome == ui::RetailOutcome::imported, "KM-B6: a scroll key is imported");
    expect(stored(draft, "RETREAT") == "F8" && stored(draft, "SCROLL_UP") == "J", "KM-B3: unused keys are stored");
    expect(stored(draft, "WAYPOINT") == "K" && stored(draft, "PLACE_BEACON") == "K"
        && ui::shared_chord_holder(draft, "PLACE_BEACON") == "WAYPOINT", "KM-I6: retail's shared chord is taken and marked");
    expect(ui::retail_import_summary(result)
        == "Imported 3 keys from Forces of Corruption. 1 kept by a game setting, 1 not used by this build yet, 3 skipped. "
           "Accept keeps them.", "KM-I7 text");
    // KM-B3: what nothing reads reserves nothing; an imported scroll row holds its stored key and leaves its arrow.
    expect(ui::chord_status(draft, "STOP", "F8").status == ui::KeyChordStatus::ok, "an unused row reserves nothing");
    expect(ui::console_key_usable(draft, "F8"), "nor against the console key");
    expect(ui::chord_status(draft, "STOP", "J").status == ui::KeyChordStatus::duplicate, "a camera row holds its stored key");
    expect(ui::chord_status(draft, "STOP", "Up").status == ui::KeyChordStatus::ok, "and no longer its arrow");

    // The WASD preset keeps its pan keys, and project keys are never touched.
    ui::PlayerSettings wasd;
    wasd.camera_wasd = true;
    wasd.keys["SELECT_OWN_ALL"] = "J";
    changed.clear();
    rebind(changed, index_of("GUARD"), 'W');
    rebind(changed, index_of("STOP"), 'J'); // the player's own Select own units key
    const auto preset = ui::import_retail_keys(*ui::text_retail_source(profile_text(changed)), wasd);
    expect(preset.count(ui::RetailOutcome::kept) == 2 && entry_of(preset, "GUARD")->holder.empty()
        && entry_of(preset, "STOP")->holder == ui::selection_commands[0], "KM-I6: camera keys and project keys");
    expect(wasd.keys.size() == 1 && stored(wasd, "SELECT_OWN_ALL") == "J", "KM-B4: project keys are not the import's");
}

std::string bits(const float value) { return std::to_string(std::bit_cast<std::uint32_t>(value)); }

void test_other_settings() {
    // An untouched profile carries the retail initial values: nothing changes, so this project's own defaults (a quieter
    // master volume, vsync on) stay.
    const std::map<std::string, std::string> untouched{{"VolumeMaster", bits(0.75F)}, {"VolumeSFX", bits(0.75F)},
        {"VsyncEnabled", "0"}, {"Windowed", "0"}, {"ScreenWidth", "800"}, {"ScreenHeight", "600"}, {"Gamma", bits(1.0F)},
        {"ScrollSpeed", bits(1.0F)}, {"TacticalGameSpeed", "2"}, {"AbsoluteScroll", "1"}, {"AbilitiesDefaultToAutofire", "1"},
        {"HeatDistortion", "4294967295"}, {"GraphicsDetail", "2"}, {"ScrollSpeedModifier", bits(2.0F)}, {"ScrollAbsolute", "0"}};
    ui::PlayerSettings draft;
    const auto none = ui::import_retail_options(*ui::text_retail_source(profile_text(untouched)), draft);
    expect(none.total() == 0 && draft == ui::PlayerSettings{},
        "KM-I9: untouched values and the names the Game page does not write change nothing");

    const std::map<std::string, std::string> changed{{"VolumeMaster", bits(1.0F)}, {"VolumeMusic", bits(0.2F)},
        {"Subtitles", "0"}, {"ScreenWidth", "1920"}, {"ScreenHeight", "1080"}, {"Windowed", "1"}, {"WindowWidth", "20"},
        {"VsyncEnabled", "1"}, {"Gamma", bits(1.2F)}, {"HeatDistortion", "0"}, {"TacticalGameSpeed", "4"},
        {"StrategicGameSpeed", "text"}, {"ScrollSpeed", bits(3.0F)}, {"AbsoluteScroll", "0"}, {"RMBScroll", "1"},
        {"TooltipDelayed", "1"}, {"RedGreenFactionColors", "1"}, {"AutoResolve", "1"}};
    const auto result = ui::import_retail_options(*ui::text_retail_source(profile_text(changed)), draft);
    expect(draft.audio.master_percent == 100 && draft.audio.music_percent == 20 && !draft.audio.subtitles
        && draft.audio.sfx_percent == ui::volume_default_percent && result.sound == 3, "sound");
    expect(draft.video.fullscreen_width == 1920 && draft.video.fullscreen_height == 1080 && draft.video.windowed
        && draft.video.window_width == 800 && draft.video.gamma_permille == 1200
        && draft.video.detail[ui::detail_slot_heat] == 0, "video: a size that is no display size is not taken");
    // Vsync is on in both: nothing to count.
    expect(result.video == 4, "video count " + std::to_string(result.video));
    expect(draft.gameplay.tactical_speed == 4 && draft.gameplay.strategic_speed == ui::speed_step_default
        && draft.gameplay.scroll_stop == ui::scroll_stop_count - 1 && !draft.gameplay.absolute_scrolling
        && draft.gameplay.right_button_scroll && draft.gameplay.delay_tooltips && draft.gameplay.simplified_faction_colours
        && draft.gameplay.ask_auto_resolve && result.game == 7, "game: an unreadable value is left alone");
    expect(draft.keys.empty(), "the settings import touches no key");

    ui::RetailKeyImport keys;
    keys.state = ui::RetailState::found;
    expect(ui::retail_import_summary(keys, result)
        == "Imported 0 keys and 14 settings (sound, video, game) from Forces of Corruption. Accept keeps them.", "KM-I7 text");
    ui::PlayerSettings elsewhere;
    expect(ui::import_retail_options(*ui::text_retail_source({}), elsewhere).total() == 0, "no profile, no settings");
}

#ifdef _WIN32
// The registry reader itself, on a throwaway key of this process (never the retail one).
void test_registry_reader() {
    const std::string root = "Software\\EmpireAtWarRevised-Test\\retail-import-" + std::to_string(GetCurrentProcessId());
    const std::wstring wide_root(root.begin(), root.end());
    const auto set = [&](const wchar_t* key, const wchar_t* name, const DWORD type, const void* data, const DWORD size) {
        return RegSetKeyValueW(HKEY_CURRENT_USER, (wide_root + L"\\" + key).c_str(), name, type, data, size) == ERROR_SUCCESS;
    };
    const DWORD one = 1;
    const wchar_t text[] = L"text";
    const bool written = set(L"Profiles", L"CurrentProfile", REG_DWORD, &one, sizeof(one))
        && set(L"Profiles\\Profile1\\Player", L"KeySettingsCount", REG_DWORD, &one, sizeof(one))
        && set(L"Profiles\\Profile1\\Player", L"Name", REG_SZ, text, sizeof(text));
    expect(written, "the scratch key is written");
    const auto source = ui::platform_retail_source(root);
    expect(source->supported(), "Windows has the registry");
    const auto player = ui::locate_retail_player(*source);
    expect(player.state == ui::RetailState::found && player.key == "Profiles\\Profile1\\Player" && player.entries == 1,
        "KM-I1: the reader finds the current profile");
    std::uint32_t value{};
    expect(source->dword(player.key, "Name", value) == ui::RetailRead::failed, "a value that is no DWORD fails");
    expect(source->dword(player.key, "Nothing", value) == ui::RetailRead::absent
        && source->dword("Profiles\\Profile7\\Player", "KeySettingsCount", value) == ui::RetailRead::absent, "absent");
    expect(source->scan_code('A') != 0, "the current layout places the letter A");
    expect(RegDeleteTreeW(HKEY_CURRENT_USER, wide_root.c_str()) == ERROR_SUCCESS, "the scratch key is removed");
    RegDeleteKeyW(HKEY_CURRENT_USER, wide_root.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\EmpireAtWarRevised-Test"); // only when no other run holds a key in it
}
#endif

} // namespace

int main() {
    test_virtual_keys();
    test_profile();
    test_only_changes_are_imported();
    test_skipped_kept_and_unused();
    test_other_settings();
#ifdef _WIN32
    test_registry_reader();
#endif
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " retail import check(s) failed\n";
        return 1;
    }
    std::cout << "ui retail import passed\n";
    return 0;
}
