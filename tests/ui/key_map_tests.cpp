// #9031 PR 1: the engine-free key map model (docs/ui/keyboard-map.md). The command table generated from
// docs/ui/keyboard-map-table.json, the AB-10 cross-check, physical chords, effective keys, chord status with
// reservations derived from the table (KM-B3, KM-T6) and Restore's scope (KM-M2).

#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/presentation/ui/ability_buttons.hpp"
#include "eawr/presentation/ui/settings.hpp"
#include "eawr/presentation/ui/unit_cards.hpp"
#include "ui_test_support.hpp"

#include <iostream>
#include <map>
#include <set>
#include <string>
#include <string_view>

namespace {
using namespace eawr;
namespace ui = presentation::ui;

void expect(const bool condition, const std::string& message) { test::ui::expect(condition, message.c_str()); }

std::string chord_text(const std::optional<ui::KeyChord>& chord) { return chord ? ui::format_key_chord(*chord) : "<none>"; }

void test_table_shape() {
    const auto rows = ui::key_map_commands();
    expect(rows.size() == 153, "KM-S1: 153 FoC entries");
    std::map<std::string_view, int> consumers;
    int with_row = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        const std::string name(row.command);
        expect(row.index == i, "index is the position: " + name);
        expect(row.has_row() == (i <= 122), "KM-T3/KM-T4: rows 0..122 have an editor row, 123..152 none: " + name);
        if (row.has_row()) {
            ++with_row;
            const int page = i <= 23 ? 1 : i <= 45 ? 2 : i <= 66 ? 3 : i <= 89 ? 4 : 5;
            expect(row.page == page, "KM-T2: page order: " + name);
            expect(ui::find_key_command_by_gadget(row.gadget) == &row, "gadget lookup: " + name);
        }
        expect(ui::find_key_command(row.command) == &row, "command lookup: " + name);
        // The generator checks each tag against the JSON's evidence_tags; here: every row keeps its evidence.
        expect(!row.evidence.empty() && row.evidence.find("registry") != std::string_view::npos, "evidence kept: " + name);
        expect(row.ab10.empty() == (row.consumer != "AB-10"), "an AB-10 ability exactly on AB-10 rows: " + name);
        ++consumers[row.consumer];
    }
    expect(with_row == 123, "KM-T3: 123 key rows");
    expect(consumers["AB-10"] == 72 && consumers["G-1"] == 40 && consumers["OR-01"] == 6 && consumers[""] == 24 && consumers["MPC-01 chat"] == 1
        && consumers["ST-K3 camera"] == 4 && consumers["select all"] == 1 && consumers["tactical overview"] == 1
        && consumers["interface toggle"] == 1 && consumers["player list"] == 1 && consumers["HCB-12a"] == 1
        && consumers["tether camera"] == 1,
        "consumer counts as the table (KM-T5, KM-T6)");
    expect(ui::find_key_command_by_gadget("IDC_EDIT_IP") == nullptr && ui::find_key_command_by_gadget("") == nullptr
        && ui::find_key_command("SELECT_OWN_ALL") == nullptr, "KM-T3/KM-B4: the address box and project keys are not table rows");
    const auto* like = ui::find_key_command("SELECT_LIKE");
    expect(like != nullptr && like->index == 11 && !like->has_consumer()
        && ui::format_key_chord(ui::default_chord(*like)) == "Ctrl+Q", "KM-T6: SELECT_LIKE Ctrl+Q, no consumer in this build");
}

// The static check: every AB-10 row is a table row, and every AB-10 table row is an AB-10 row.
void test_ab10_rows_are_table_rows() {
    std::map<std::string, std::string_view> table_ab10; // default chord -> AB-10 ability
    for (const auto& row : ui::key_map_commands()) {
        if (row.consumer != "AB-10") continue;
        const auto chord = ui::default_chord(row);
        table_ab10[ui::format_key_chord(chord)] = row.ab10;
        expect(row.key.size() == 1, "AB-10 rows use one-character keys: " + std::string(row.command));
        const auto hotkey = ui::ability_hotkey(ui::PlayerSettings{}, chord);
        expect(hotkey && *hotkey == ui::ability_index(row.ab10),
            "table row " + std::string(row.command) + " is the AB-10 row of " + std::string(row.ab10));
    }
    int hits = 0;
    for (char key = 0x21; key < 0x7F; ++key) {
        for (int modifier = 0; modifier <= 3; ++modifier) {
            const ui::Modifiers held{modifier == 1, modifier == 2, modifier == 3};
            const ui::KeyChord chord{held.ctrl, held.shift, held.alt, std::string_view(&key, 1)};
            const auto hotkey = ui::ability_hotkey(ui::PlayerSettings{}, chord);
            if (!hotkey) continue;
            ++hits;
            const auto text = ui::format_key_chord(chord);
            const auto found = table_ab10.find(text);
            expect(found != table_ab10.end() && ui::ability_index(found->second) == *hotkey,
                "AB-10 chord " + text + " (" + std::string(ui::ability_name(*hotkey)) + ") is a table row");
        }
    }
    expect(hits == 72 && table_ab10.size() == 72, "AB-10: 72 rows on both sides");
}

void test_chords() {
    std::set<std::string> defaults;
    for (const auto& row : ui::key_map_commands()) {
        const auto chord = ui::default_chord(row);
        const auto text = ui::format_key_chord(chord);
        expect(ui::parse_key_chord(text) == chord, "default chord round trip: " + text);
        expect(defaults.insert(text).second, "no two retail defaults share a chord: " + text);
    }
    expect(chord_text(ui::parse_key_chord("Shift+Ctrl+A")) == "Ctrl+Shift+A", "modifiers format in Ctrl, Shift, Alt order");
    expect(chord_text(ui::parse_key_chord("Alt+[")) == "Alt+[" && chord_text(ui::parse_key_chord("NumMinus")) == "NumMinus"
        && chord_text(ui::parse_key_chord("QuoteLeft")) == "QuoteLeft", "punctuation and named keys");
    for (const auto* bad : {"", "Ctrl+", "Ctrl+Ctrl+A", "Meta+A", "a", " A", "A ", "Mouse 4", "Ctrl+Mouse 4", "+", "Ctrl++", "Tab Tab"})
        expect(!ui::parse_key_chord(bad), std::string("not a key chord: '") + bad + "'");
}

void test_effective_key() {
    ui::PlayerSettings settings;
    expect(chord_text(ui::effective_key(settings, "GUARD")) == "G" && chord_text(ui::effective_key(settings, "WEAKEN")) == "Alt+["
        && chord_text(ui::effective_key(settings, "GROUP_0_ADD_SELECTION")) == "Alt+0", "table defaults");
    expect(!ui::effective_key(settings, "SELECT_OWN_ALL") && !ui::effective_key(settings, "NOPE"), "unknown commands");
    settings.camera_wasd = true;
    expect(chord_text(ui::effective_key(settings, "WAYPOINT")) == "U" && chord_text(ui::effective_key(settings, "ATTACK")) == "X"
        && chord_text(ui::effective_key(settings, "STOP")) == "V" && chord_text(ui::effective_key(settings, "PREV_UNIT")) == "H"
        && chord_text(ui::effective_key(settings, "SPREAD_OUT")) == "Ctrl+Z", "ST-K3: the preset moves only the bare W/A/S/D rows");
    settings.keys["ATTACK"] = "J";
    expect(chord_text(ui::effective_key(settings, "ATTACK")) == "J", "an override beats the preset");
    settings.keys["GUARD"] = "Ctrl+Shift+G";
    settings.keys["MOVE"] = "junk";
    expect(chord_text(ui::effective_key(settings, "GUARD")) == "G" && chord_text(ui::effective_key(settings, "MOVE")) == "M",
        "an unusable override falls back to the default");
    // The keys the pages show (ST-K2) are the table's: a row with a consumer shows its default, one without shows nothing
    // until it holds an override (KM-B3).
    for (const auto& row : ui::key_map_commands()) {
        const auto shown = ui::effective_key_text(ui::PlayerSettings{}, row.command);
        if (row.has_consumer())
            expect(shown == ui::format_key_chord(ui::default_chord(row)), "the page shows the table default: " + std::string(row.command));
        else expect(shown.empty(), "a row without a consumer shows no key: " + std::string(row.command));
    }
    ui::PlayerSettings imported;
    imported.keys["SELECT_LIKE"] = "Ctrl+Y";
    imported.keys["GUARD"] = "none";
    expect(ui::effective_key_text(imported, "SELECT_LIKE") == "Ctrl+Y" && ui::effective_key_text(imported, "GUARD").empty(),
        "an override on a row without a consumer shows; an unbound row shows nothing");
}

// #9031 PR 3: which rows may be edited (KM-B3, KM-B1).
void test_row_availability() {
    int editable = 0;
    for (const auto& row : ui::key_map_commands()) {
        const bool expected = row.has_row() && row.has_consumer() && row.consumer != "ST-K3 camera";
        expect(ui::key_row_editable(row) == expected, "editable rows are the ones with a consumer that reads the map: " + std::string(row.command));
        expect(ui::key_row_reason(row).empty() == ui::key_row_editable(row), "a refused row says why: " + std::string(row.command));
        if (ui::key_row_editable(row)) ++editable;
    }
    // 72 AB-10 + 18 G-1 select/assign...: every consumer row except the four camera scroll rows and the group rows
    // without an editor row (123..152).
    expect(editable == 72 + 10 + 6 + 1 + 1 + 1 + 1 + 1 + 1 + 1,
        "KM-B3: AB-10 rows, the ten group-select rows, the six order rows, select all, overview, the interface toggle, chat, "
        "the player list, beacon and the tether camera (#9832)");
    expect(ui::key_row_reason(*ui::find_key_command("SCROLL_UP")) == ui::key_row_reason_camera
        && ui::key_row_reason(*ui::find_key_command("TOGGLE_INTERFACE")).empty()
        && ui::key_row_reason(*ui::find_key_command("SELECT_LIKE")) == ui::key_row_reason_unused,
        "the camera rows and an unbuilt command each say their own reason; the interface toggle's row is editable");
}

// KM-I6: a shared chord is a warning, not a refusal; KM-S5: the lowest index fires.
void test_shared_chords_and_lowest_index() {
    ui::PlayerSettings settings;
    expect(ui::shared_chord_holder(settings, "GUARD").empty(), "no shared chord by default");
    expect(ui::set_command_key(settings, "MOVE", "G") && settings.keys.at("MOVE") == "G", "KM-I6: a chord another row holds is allowed");
    expect(ui::shared_chord_holder(settings, "MOVE") == "GUARD" && ui::shared_chord_holder(settings, "GUARD") == "MOVE",
        "KM-I6: both rows name the other");
    ui::PlayerSettings alone;
    alone.keys["SELECT_LIKE"] = "G"; // a row without a consumer shares nothing (KM-B3)
    expect(ui::shared_chord_holder(alone, "SELECT_LIKE").empty() && ui::shared_chord_holder(alone, "GUARD").empty(),
        "KM-B3: a row without a consumer neither warns nor is warned");
    const auto battle = ui::battle_key(settings, ui::KeyChord{false, false, false, "G"});
    expect(battle && battle->action == ui::BattleKeyAction::guard, "KM-S5: GUARD (14) fires before MOVE (17) on a shared chord");
    // Two ability rows: the lower index answers.
    expect(ui::set_command_key(settings, "SPREAD_OUT", "Ctrl+D"), "an ability row may share an ability row's chord");
    const ui::KeyChord deploy_chord{true, false, false, "D"};
    const auto* row = ui::ability_hotkey_row(settings, deploy_chord);
    expect(row != nullptr && row->command == "DEPLOY" && *ui::ability_hotkey(settings, deploy_chord) == ui::ability_index("DEPLOY"),
        "KM-S5: DEPLOY (24) answers before SPREAD_OUT (25)");
    // A battle command and an ability row: the caller compares their indices (STOP 16 against DEPLOY 24).
    expect(ui::set_command_key(settings, "STOP", "Ctrl+D"), "a battle command may share an ability row's chord");
    const auto stop = ui::battle_key(settings, deploy_chord);
    expect(stop && stop->action == ui::BattleKeyAction::stop && stop->command->index < ui::ability_hotkey_row(settings, deploy_chord)->index,
        "KM-S5: the lower index of the two answers: STOP (16) before DEPLOY (24)");
    // A rebound row frees its old chord and takes the new one.
    ui::PlayerSettings moved;
    expect(ui::set_command_key(moved, "DEPLOY", "Ctrl+Y"), "rebind DEPLOY");
    expect(ui::retail_holder_of(moved, ui::KeyChord{true, false, false, "Y"}) == "DEPLOY"
        && ui::retail_holder_of(moved, ui::KeyChord{true, false, false, "D"}).empty()
        && ui::retail_holder_of(moved, ui::KeyChord{false, false, false, "G"}) == "GUARD"
        && ui::retail_holder_of(moved, ui::KeyChord{false, false, false, "F"}).empty(),
        "SH-01 vs a rebound row: the holder is the row's effective chord, rows without a consumer hold nothing");
}

void test_reserved_by_default() {
    const auto reserved = [](const char* text) { return ui::key_chord_reserved_by_default(*ui::parse_key_chord(text)); };
    for (const auto* held : {"Ctrl+A", "G", "K", "Ctrl+D", "Shift+O", "Alt+[", "Insert", "Up", "1", "Ctrl+1", "W", "D", "U", "H"})
        expect(reserved(held), std::string("reserved: ") + held);
    // KM-B3: rows without a consumer (SELECT_LIKE, NEXT_UNIT, RETREAT, DROID_ADVISOR, MAGNEPULSE_SHOT) reserve nothing.
    for (const auto* free : {"Ctrl+Q", "F", "E", "NumMinus", "Ctrl+U", "Q", "Ctrl+Y"})
        expect(!reserved(free), std::string("free: ") + free);
}

void test_chord_status() {
    ui::PlayerSettings settings;
    using Status = ui::KeyChordStatus;
    const auto status = [&](std::string_view command, std::string_view chord) { return ui::chord_status(settings, command, chord); };
    expect(status("NOPE", "J").status == Status::unknown_command, "unknown command");
    for (const auto* bad : {"", "junk", "Ctrl+Shift+J", "Mouse 4"})
        expect(status("GUARD", bad).status == Status::malformed, std::string("malformed: ") + bad);
    expect(status("GUARD", "J").status == Status::ok && status("GUARD", "G").status == Status::ok, "a free chord and the own chord");
    const auto duplicate = status("GUARD", "A");
    expect(duplicate.status == Status::duplicate && duplicate.holder == "ATTACK", "a consumer row's chord is a duplicate");
    expect(status("GUARD", "Ctrl+1").holder == "GROUP_1_ASSIGN", "the group rows without an editor row hold their chords");
    const auto selection = status("GUARD", "Q");
    expect(selection.status == Status::project_key && selection.holder == "SELECT_OWN_SCREEN", "KM-B4: SH-01 keeps Q");
    expect(status("GUARD", "Tab").holder == ui::build_tray_command && status("GUARD", "QuoteLeft").holder == ui::console_command,
        "KM-B4: build tray and console keys");
    // KM-T6: SH-01's Ctrl+Q stays valid while SELECT_LIKE has no consumer; SELECT_LIKE's own default is shown kept by SH-01.
    expect(ui::selection_chord_usable("Ctrl+Q") && ui::selection_chord_status(settings, 0, "Ctrl+Q") == ui::SelectionChordStatus::ok,
        "KM-T6: SH-01 Ctrl+Q valid");
    const auto like = status("SELECT_LIKE", "Ctrl+Q");
    expect(like.status == Status::project_key && like.holder == "SELECT_OWN_ALL", "KM-T6: Ctrl+Q kept by Select own units");
    expect(status("GUARD", "F").status == Status::ok && status("GUARD", "NumMinus").status == Status::ok,
        "KM-B3: rows without a consumer reserve nothing");
    expect(status("SELECT_LIKE", "J").status == Status::ok && status("SELECT_LIKE", "G").status == Status::duplicate,
        "KM-B3: a row without a consumer may hold an override, not another consumer's chord");
    expect(ui::set_selection_key(settings, 0, "Ctrl+Y"), "SH-01 moves off Ctrl+Q");
    expect(status("GUARD", "Ctrl+Q").status == Status::ok, "then Ctrl+Q is free for a consumer row");
    settings.camera_wasd = true;
    expect(status("GUARD", "W").status == Status::camera && status("GUARD", "Shift+W").status == Status::duplicate
        && status("GUARD", "X").holder == "ATTACK", "ST-K3: the preset pans on W/A/S/D and moves ATTACK to X");
}

void test_set_and_restore() {
    ui::PlayerSettings settings;
    expect(ui::set_command_key(settings, "GUARD", "J") && settings.keys.at("GUARD") == "J", "an override is stored");
    expect(!ui::set_command_key(settings, "MOVE", "Q") && !settings.keys.contains("MOVE"), "a refused chord (SH-01 holds Q) changes nothing");
    expect(!ui::set_command_key(settings, "NOPE", "J") && !ui::set_command_key(settings, "MOVE", "Ctrl+Shift+J"),
        "an unknown command and a two-modifier chord are refused");
    expect(ui::set_command_key(settings, "DEPLOY", "Shift+Ctrl+Y") == false, "two modifiers are refused");
    expect(ui::set_command_key(settings, "GUARD", "G") && !settings.keys.contains("GUARD"), "the default again stores nothing");
    settings.camera_wasd = true;
    expect(ui::set_command_key(settings, "ATTACK", "J") && ui::set_command_key(settings, "ATTACK", "X")
        && !settings.keys.contains("ATTACK"), "the preset's key is the default while the preset is on");

    // KM-B2: `none` unbinds without falling back to the default, frees the chord, and survives a save.
    ui::PlayerSettings cleared;
    expect(ui::set_command_key(cleared, "ATTACK", "none") && cleared.keys.at("ATTACK") == "none"
        && !ui::effective_key(cleared, "ATTACK") && ui::find_key_command("ATTACK") != nullptr, "an unbound command answers to nothing");
    expect(ui::chord_status(cleared, "GUARD", "A").status == ui::KeyChordStatus::ok, "an unbound command holds no chord");
    const auto reread = ui::parse_settings(ui::serialize_settings(cleared)).settings;
    expect(reread.keys.at("ATTACK") == "none" && !ui::effective_key(reread, "ATTACK"), "the unbound line survives a save and a load");
    expect(ui::set_command_key(cleared, "ATTACK", "A") && !cleared.keys.contains("ATTACK"), "binding the default again drops the line");

    ui::PlayerSettings draft;
    draft.camera_wasd = true;
    expect(ui::set_command_key(draft, "GUARD", "J") && ui::set_command_key(draft, "DEPLOY", "Ctrl+Y")
        && ui::set_command_key(draft, "GROUP_1_ASSIGN", "Ctrl+F1") && ui::set_command_key(draft, "MOVE", "none") && ui::set_selection_key(draft, 0, "Ctrl+U")
        && ui::set_build_tray_key(draft, "B") && ui::set_console_key(draft, "F7"), "a draft with retail and project keys");
    const auto saved = ui::parse_settings(ui::serialize_settings(draft)).settings;
    expect(saved.keys == draft.keys && chord_text(ui::effective_key(saved, "DEPLOY")) == "Ctrl+Y", "overrides survive a save and a load");
    expect(ui::restore_retail_defaults(draft) == 4, "KM-M2: every retail override is dropped, on all pages");
    expect(draft.keys.size() == 3 && ui::selection_key(draft, 0) == "Ctrl+U" && ui::build_tray_key(draft) == "B"
        && ui::console_key(draft) == "F7" && draft.camera_wasd, "KM-M2: project keys and the camera preset stay");
    expect(ui::restore_retail_defaults(draft) == 0, "Restore twice drops nothing more");
}

} // namespace

int main() {
    test_table_shape();
    test_ab10_rows_are_table_rows();
    test_chords();
    test_effective_key();
    test_reserved_by_default();
    test_chord_status();
    test_row_availability();
    test_shared_chords_and_lowest_index();
    test_set_and_restore();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " key map check(s) failed\n";
        return 1;
    }
    std::cout << "ui key map passed\n";
    return 0;
}
