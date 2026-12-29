#include "../support/runtime_path.hpp"
// The skirmish staging screen's text and start blockers (docs/ui/menu-screens.md MNU-21 and MNU-22,
// docs/behaviour/skirmish-setup.md R-SETUP-01 and R-SETUP-05, WSS-16 to WSS-18, WSS-27): every caption the
// screen sets itself is a text-database key, the screen's source holds no caption literal, the land game
// types stay listed and disabled, and the start blockers pick the retail messages. With
// EAWR_EAW_GAME_ROOT set, every key is read from the installed game's text database.

#include "eawr/data/ui/text_database.hpp"
#include "eawr/platform/campaign_loading_box.hpp"
#include "eawr/presentation/ui/skirmish_setup.hpp"
#include "ui_test_support.hpp"

#include <algorithm>
#include <cmath>
#include <array>
#include <cctype>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace eawr;
namespace ui = presentation::ui;

void expect(const bool condition, const std::string& message) { test::ui::expect(condition, message.c_str()); }

bool is_text_key(const std::string_view key) {
    constexpr std::string_view prefix = "TEXT_";
    if (key.size() <= prefix.size() || key.substr(0, prefix.size()) != prefix) return false;
    return std::all_of(key.begin(), key.end(), [](const char c) {
        return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    });
}

void captions() {
    const auto keys = ui::skirmish_setup_text_keys();
    expect(keys.size() == static_cast<std::size_t>(ui::SetupText::count_), "SSC-01: one key per caption id");
    std::set<std::string_view> seen;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        expect(static_cast<std::size_t>(keys[i].text) == i, "SSC-01: the table is in enum order");
        expect(is_text_key(keys[i].key),
               "SSC-01: " + std::string(keys[i].key) + " is a TEXT_ database key, not literal text");
        expect(ui::skirmish_setup_text_key(keys[i].text) == keys[i].key, "SSC-01: lookup by id agrees with the table");
        seen.insert(keys[i].key);
    }
    expect(!seen.empty(), "SSC-01: keys exist");
    expect(ui::skirmish_setup_text_key(ui::SetupText::count_).empty(), "SSC-01: an id past the end has no key");
    for (std::size_t i = 0; i < static_cast<std::size_t>(ui::SetupNotice::count_); ++i) {
        const auto notice = ui::setup_notice(static_cast<ui::SetupNotice>(i));
        expect(!notice.empty() && !is_text_key(notice), "SSC-02: a notice is project text, kept apart from the keys");
    }
    expect(ui::setup_team_caption("Team", 0) == "Team 1" && ui::setup_team_caption("Team", 7) == "Team 8",
           "SSC-03: the team caption is the database word and the one-based number");
    expect(ui::setup_team_caption("", 1) == "2", "SSC-03: a missing word leaves the number");
}

void game_types() {
    const auto rows = ui::setup_game_types();
    expect(rows.size() == 3U, "SSC-04: the list offers land, space and land control");
    if (rows.size() != 3U) return;
    expect(rows[0].type == ui::SetupGameType::land && rows[1].type == ui::SetupGameType::space
               && rows[2].type == ui::SetupGameType::land_control,
           "SSC-04: the retail order: land, space, land control");
    expect(!rows[0].available && rows[1].available && !rows[2].available,
           "SSC-04: only the space game type is available; the land ones stay listed and disabled");
    expect(ui::setup_default_game_type() == ui::SetupGameType::space, "SSC-04: the list opens on space");
    expect(ui::skirmish_setup_text_key(rows[0].text) == "TEXT_GAME_TYPE_TEAM_LAND"
               && ui::skirmish_setup_text_key(rows[1].text) == "TEXT_GAME_TYPE_TEAM_SPACE"
               && ui::skirmish_setup_text_key(rows[2].text) == "TEXT_GAME_TYPE_CAPTURE_CONTROL_POINTS",
           "SSC-04: the rows' captions are the game-type keys");
}

void preview_factions() {
    using Rows = std::vector<ui::SetupRow>;
    expect(ui::setup_preview_faction(Rows{}, 0).empty(), "WSS-63: an unassigned start has no emblem");
    Rows rows{{7, "Custom_Fleet"}, {1, "Other_Fleet"}, {7, "Custom_Fleet"}, {2, "Third_Fleet"}};
    expect(ui::setup_preview_faction(rows, 7) == "Custom_Fleet",
        "WSS-63: human and AI teammates agree independently of row and team order");
    expect(ui::setup_preview_faction(rows, 1) == "Other_Fleet"
        && ui::setup_preview_faction(rows, 2) == "Third_Fleet"
        && ui::setup_preview_faction(rows, 0).empty(), "WSS-63: starts resolve independently for every team");
    rows.push_back({7, "Conflicting_Fleet"});
    rows.push_back({7, "Custom_Fleet"});
    for (std::size_t i = 0; i < rows.size(); ++i) {
        expect(ui::setup_preview_faction(rows, 7).empty(),
            "WSS-63: a mixed team never takes the first or last matching row's emblem");
        std::rotate(rows.begin(), rows.begin() + 1, rows.end());
    }
    expect(ui::setup_preview_faction(Rows{{0, ""}}, 0).empty(), "WSS-63: no faction leaves no emblem");
}

void preview_positions() {
    // A land map measures from the lower left corner; a space map from its centre. +y is up in both. The map spans
    // the middle nine tenths of the picture.
    const auto near = [](const ui::PreviewFraction at, const float x, const float y) {
        return std::abs(at.x - x) < 1e-5F && std::abs(at.y - y) < 1e-5F;
    };
    expect(near(ui::setup_preview_position(true, 1000.0F, 3000.0F, 4000.0F, 4000.0F), 0.275F, 0.275F),
        "WSS-63: a land start near the upper left stays there");
    expect(near(ui::setup_preview_position(true, 3000.0F, 1000.0F, 4000.0F, 4000.0F), 0.725F, 0.725F),
        "WSS-63: a land start near the lower right stays there");
    expect(near(ui::setup_preview_position(false, -1000.0F, 1000.0F, 4000.0F, 4000.0F), 0.275F, 0.275F),
        "WSS-63: a centred space start keeps its place");
    expect(near(ui::setup_preview_position(true, -5.0F, 9000.0F, 4000.0F, 4000.0F), 0.05F, 0.05F),
        "WSS-63: a position outside the map is clamped to its edge");
}

void blockers() {
    using Rows = std::vector<ui::SetupRow>;
    expect(ui::setup_blocker(Rows{}) == ui::SetupBlocker::too_few_players, "SSC-05: no rows is too few players");
    expect(ui::setup_blocker(Rows{{0, "Rebel"}}) == ui::SetupBlocker::too_few_players,
           "SSC-05: one row is too few players");
    expect(ui::setup_blocker(Rows{{0, "Rebel"}, {0, "Rebel"}}) == ui::SetupBlocker::too_few_teams,
           "SSC-05: two rows on one team are too few teams");
    expect(ui::setup_blocker(Rows{{0, "Rebel"}, {0, "Empire"}}) == ui::SetupBlocker::too_few_teams,
           "SSC-05: a single team is too few teams before its factions are compared");
    expect(ui::setup_blocker(Rows{{0, "Rebel"}, {0, "Empire"}, {1, "Empire"}}) == ui::SetupBlocker::mixed_factions,
           "SSC-05: teammates with different factions");
    expect(ui::setup_blocker(Rows{{0, "Rebel"}, {1, "Rebel"}}) == ui::SetupBlocker::none,
           "SSC-05: opposing teams may use the same faction (WSS-16 to WSS-18)");
    expect(ui::setup_blocker(Rows{{0, "Rebel"}, {0, "Rebel"}, {1, "Empire"}}) == ui::SetupBlocker::none,
           "SSC-05: teammates of one faction start");
    expect(!ui::setup_blocker_text(ui::SetupBlocker::none), "SSC-05: no blocker shows no message");
    expect(ui::setup_blocker_text(ui::SetupBlocker::too_few_players) == ui::SetupText::too_few_players
               && ui::setup_blocker_text(ui::SetupBlocker::too_few_teams) == ui::SetupText::too_few_teams
               && ui::setup_blocker_text(ui::SetupBlocker::mixed_factions) == ui::SetupText::mixed_factions,
           "SSC-05: each blocker has its own caption");
    expect(ui::skirmish_setup_text_key(ui::SetupText::too_few_players) == "TEXT_LAN_HOST_MIN_PLAYERS"
               && ui::skirmish_setup_text_key(ui::SetupText::too_few_teams) == "TEXT_LAN_HOST_NOT_ENOUGH_TEAMS"
               && ui::skirmish_setup_text_key(ui::SetupText::mixed_factions) == "TEXT_LAN_HOST_MISMATCHED_FACTIONS",
           "SSC-05: the blockers show the retail start-check messages");
}

// MNU-22, WSS-25 and WSS-31: the advanced dialog's credits slider and win-condition list.
void advanced_options() {
    const auto choices = ui::setup_win_conditions();
    expect(choices.size() == 2U, "SSC-08: a space battle offers two win conditions (WSS-31)");
    if (choices.size() == 2U) {
        expect(choices[0].name == "SKIRMISH_ALL_ENEMY_UNITS_DESTROYED"
                   && choices[1].name == "SKIRMISH_SPACE_ENEMY_STARBASE_DESTROYED",
               "SSC-08: the choices are the two evidenced space conditions");
    }
    for (const auto& choice : choices) {
        expect(is_text_key(choice.text_key), "SSC-08: " + std::string(choice.name) + " is captioned by a database key");
    }
    expect(ui::setup_win_condition_index("SKIRMISH_SPACE_ENEMY_STARBASE_DESTROYED") == std::optional<std::size_t>{1U},
           "SSC-08: the data's default condition is the starbase choice");
    expect(!ui::setup_win_condition_index("SKIRMISH_ALL_ENEMY_BASE_COMPONENTS_DESTROYED"),
           "SSC-08: a land condition is not a space choice");
    expect(!ui::setup_win_condition_index(""), "SSC-08: an empty condition names no choice");

    const ui::SetupCreditsRange stock{2000, 8000};
    expect(ui::setup_credits_clamp(stock, 6000) == 6000, "SSC-09: an in-range authored value stays");
    expect(ui::setup_credits_clamp(stock, 0) == 2000 && ui::setup_credits_clamp(stock, 8500) == 8000,
           "SSC-09: a value outside the bounds clamps into them");
    expect(ui::setup_credits_clamp(stock, 2001) == 2001 && ui::setup_credits_clamp(stock, 7001) == 7001,
           "SSC-09: off-grid authored values do not round");
    const ui::SetupCreditsRange modded{2500, 7000};
    expect(ui::setup_credits_clamp(modded, 2500) == 2500 && ui::setup_credits_clamp(modded, 3600) == 3600,
           "SSC-09: modded bounds preserve an in-range authored value");
    expect(ui::setup_credits_clamp(modded, 6900) == 6900 && ui::setup_credits_clamp(modded, 7500) == 7000,
           "SSC-09: only values outside modded bounds clamp");
    expect(ui::setup_credits_clamp({5000, 1000}, 3000) == 5000, "SSC-09: an inverted range gives its minimum");
    expect(ui::setup_credits_button_step(stock) == 1000.0,
           "WSS-25: stock arrows span the data's seven positions");
    expect(ui::setup_credits_button_step(modded) == 1125.0,
           "WSS-25: modded arrow positions derive from the authored range");
    const std::array<std::int64_t, 5> expected{2500, 4500, 5500, 6500, 7500};
    for (std::size_t index = 0; index < expected.size(); ++index) {
        const auto position = static_cast<double>(modded.minimum) + static_cast<double>(index)
            * ui::setup_credits_button_step(modded);
        expect(ui::setup_credits_edit(modded, position) == expected[index],
               "WSS-25: modded choices use a minimum-relative ceil bucket, retaining endpoint overshoot");
    }
    expect(ui::setup_credits_edit(modded, 2500.49) == 2500
        && ui::setup_credits_edit(modded, 2500.5) == 3500,
           "WSS-25: track movement rounds its offset before selecting the upper bucket");
    expect(ui::setup_credits_edit(stock, 6000) == 6000,
           "WSS-25: the vanilla default is unchanged by editing its position");
}

// A quoted string with a letter in it, after `from` on the line.
bool has_literal_after(const std::string& line, const std::size_t from) {
    for (auto open = line.find('"', from); open != std::string::npos;) {
        const auto close = line.find('"', open + 1U);
        if (close == std::string::npos) return false;
        const auto body = line.substr(open + 1U, close - open - 1U);
        if (std::any_of(body.begin(), body.end(), [](const char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; }))
            return true;
        open = line.find('"', close + 1U);
    }
    return false;
}

// #6816: a start the battle load refused is never silent. One case per refusal class the start path names: the
// scoring script, the content manifest, the AI provider, the map, the mod chain and the script sandbox.
void start_refusals() {
    struct Case final {
        const char* name;
        std::string reason;
        std::string code;
        std::string line;
    };
    const std::vector<Case> cases{
        {"scoring script", "authoritative scoring: EAWR-SCRIPT-0211 [error]: GameScoring.lua:12: attempt to call a nil value\nstack traceback:\n\t[C]: in ?",
            "EAWR-SCRIPT-0211", "authoritative scoring: EAWR-SCRIPT-0211 [error]: GameScoring.lua:12: attempt to call a nil value"},
        {"script manifest", "authoritative scoring: EAWR-LUA-0301 [error]: GameScoring requires Foo, which is not in the session manifest",
            "EAWR-LUA-0301", "authoritative scoring: EAWR-LUA-0301 [error]: GameScoring requires Foo, which is not in the session manifest"},
        {"content", "live session content: EAWR-UNIT-0102 [error]: unit table is empty", "EAWR-UNIT-0102",
            "live session content: EAWR-UNIT-0102 [error]: unit table is empty"},
        {"AI provider", "live session AI scripts: EAWR-AI-0007 [error]: no script for Empire", "EAWR-AI-0007",
            "live session AI scripts: EAWR-AI-0007 [error]: no script for Empire"},
        {"map", "EAWR-MAP-0001 [error]: data/art/maps/missing.ted is not found", "EAWR-MAP-0001",
            "EAWR-MAP-0001 [error]: data/art/maps/missing.ted is not found"},
        {"mod chain", "EAWR-VFS-0042 [error]: the mod chain names a missing layer", "EAWR-VFS-0042",
            "EAWR-VFS-0042 [error]: the mod chain names a missing layer"},
        {"script sandbox", "\n\n  EAWR-SANDBOX-0009 [error]: os.execute is not available  \r\nmore", "EAWR-SANDBOX-0009",
            "EAWR-SANDBOX-0009 [error]: os.execute is not available"},
    };
    for (const auto& item : cases) {
        const auto refusal = ui::setup_start_refusal(item.reason);
        const std::string name = std::string("SSC-08 ") + item.name;
        expect(refusal.code == item.code, name + ": the box names the error code (" + refusal.code + ")");
        expect(refusal.first_line == item.line, name + ": the box shows the first line (" + refusal.first_line + ")");
        expect(refusal.lines[0].find(item.code) != std::string::npos, name + ": the heading carries the code");
        expect(refusal.lines[1] == item.line, name + ": the second line is the first line of the error");
        expect(refusal.lines[2].find("log") != std::string::npos, name + ": the box says where the full error is");
        for (const auto& line : refusal.lines) expect(!line.empty() && line.find('\n') == std::string::npos, name + ": each box line is one line");
    }
    const auto plain = ui::setup_start_refusal("This battle could not start. Check the map and factions or the run report.");
    expect(plain.code.empty() && plain.lines[0] == "The battle could not start.",
           "SSC-08: a refusal without a code still shows the message");
    expect(plain.lines[1] == "This battle could not start. Check the map and factions or the run report.",
           "SSC-08: a refusal without a code keeps its text");
    const auto campaign = ui::setup_start_refusal("EAWR-SIM-0501 [error]: no ground capability", "The campaign could not start.");
    expect(campaign.lines[0] == "The campaign could not start. (EAWR-SIM-0501)" && campaign.lines[1] == "EAWR-SIM-0501 [error]: no ground capability",
           "SSC-08: a campaign launch words its own headline and keeps the code and first line");
    // #6611: a save written before a child-state renumbering is refused by the live session's checkpoint load; the
    // player gets the save message and the code, not a silent drop to the menu.
    const auto old_save = ui::setup_start_refusal(
        "populate: live session: EAWR-CKP-0108 (source checkpoint): section child-state: unsupported child state domain (EAWR-SIM-0305)",
        ui::saved_battle_refusal_headline);
    expect(old_save.code == "EAWR-CKP-0108", "SSC-08: a refused saved battle names the checkpoint error code");
    expect(old_save.lines[0] == "This save can't be loaded. (EAWR-CKP-0108)",
           "SSC-08: a refused saved battle names the save and the code");
    expect(old_save.lines[1].find("unsupported child state domain") != std::string::npos,
           "SSC-08: a refused saved battle shows the first line of the error");
    expect(old_save.lines[2].find("log") != std::string::npos, "SSC-08: a refused saved battle says where the full error is");
    const auto no_code = ui::setup_start_refusal("", ui::saved_battle_refusal_headline);
    expect(no_code.lines[0] == std::string(ui::saved_battle_refusal_headline) && !no_code.lines[1].empty(),
           "SSC-08: a refused saved battle without a code still shows the message");
    const auto empty = ui::setup_start_refusal("");
    expect(!empty.lines[1].empty(), "SSC-08: an empty reason is still a message");
    const auto trailing = ui::setup_start_refusal("EAWR-SCRIPT-0211- failed");
    expect(trailing.code == "EAWR-SCRIPT-0211", "SSC-08: a trailing hyphen is not part of the code");
    // A save with an older battle AI record: the cause and both builds come after the stage and code prefixes, and all fit,
    // also with the longest build names a save can state (checkpoint::saved_build_note).
    for (const auto& [saved_build, running_build] : std::array<std::pair<std::string, std::string>, 2>{{
             {"0.3.15+0123456789ab", "0.3.16+3c9abe19127fa0d57b9647a06422c8fc2010f5e4+gcsync2"},
             {std::string(128, 's'), std::string(128, 'r')}}}) {
        const std::string reason = "populate: EAWR-VIEWER-LIVE-SESSION [error]: live session: EAWR-CKP-0110 [error] (source checkpoint): "
            "section tactical-host: the saved battle AI is a different record (eawr-tactical-ai-v11, this build reads eawr-tactical-ai-v16): "
            "it was written by another EAWR version than the one that loads it. The save was made by EAWR " + saved_build
            + "; this is EAWR " + running_build + ".";
        const auto older_ai = ui::setup_start_refusal(reason, ui::saved_battle_refusal_headline);
        expect(older_ai.lines[1] == reason, "SSC-08: the box shows the whole refusal of an older battle AI record, with both builds");
    }
    // #12200: the notice of a failed campaign battle names the cause, and no path of the player's machine.
    const std::vector<std::string> folders{"C:/Users/Jane Doe/Mods/Big"};
    const auto notice = [&](const std::string& text) {
        return ui::setup_start_refusal(eawr::platform::campaign_loading_notice_text(text, folders), "The campaign stopped with an error.");
    };
    const std::string fixed = "Error: Could not find/load map named 'broken.ted' for 5 level base.";
    const std::string cause = "EAWR-VFS-NATIVE-IO [error] data/art/x.alo (source big): cannot read ";
    const auto battle = notice(fixed + "\nCause: " + cause + "'C:/Users/Jane Doe/Mods/Big/Data/Art/x.alo'.\nmore");
    expect(battle.lines[0] == "The campaign stopped with an error. (EAWR-VFS-NATIVE-IO)", "SSC-08: a failed campaign battle names the code");
    expect(battle.lines[1] == fixed + " Cause: " + cause + "'Data/Art/x.alo'.",
           "SSC-08: a failed campaign battle names its cause (" + battle.lines[1] + ")");
    const auto unquoted = notice(fixed + "\nCause: cannot open C:\\Users\\Jane Doe\\a.meg");
    expect(unquoted.lines[1] == fixed + " Cause: cannot open a.meg", "SSC-08: an unquoted path of the cause is shortened");
    const auto map_path = notice("Error: Could not find/load map named C:/Users/Jane Doe/b.ted\nCause: denied");
    expect(map_path.lines[1] == "Error: Could not find/load map named b.ted Cause: denied", "SSC-08: a path before the cause does not hide it");
    const auto no_base = notice("Cannot prepare map 'broken.ted': " + cause + "'D:/Jane/x.alo'");
    expect(no_base.lines[1] == "Cannot prepare map 'broken.ted': " + cause + "'x.alo'",
           "SSC-08: a battle without a known base level shows no path of the player's machine");
    expect(notice("no galaxy").lines[1] == "no galaxy", "SSC-08: another campaign failure keeps its text");
    const auto long_line = ui::setup_start_refusal("EAWR-X-1 " + std::string(2000, 'a') + "\xC3\xA9");
    expect(long_line.first_line.size() <= 803U && long_line.first_line.ends_with("..."),
           "SSC-08: a long first line is cut for the box");
}

// The screen's source sets no caption from a string literal: every call that puts text on a control
// takes a value (a database caption or data). Empty strings, which clear a text, are allowed.
void source_has_no_caption_literal() {
#ifdef EAWR_VIEWER_SOURCE_DIR
    const std::string path = (eawr::testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "apps/viewer/src", EAWR_VIEWER_SOURCE_DIR) / "skirmish_setup_mode.cpp").string();
    std::ifstream stream(path);
    expect(static_cast<bool>(stream), "SSC-06: the setup screen's source is readable");
    if (!stream) return;
    const std::array<std::string, 7> calls{"set_text(", "add_item(", "add_icon_item(", "set_tooltip_text(",
                                            "set_item_text(", "set_item_tooltip(", "label("};
    std::string line;
    int number = 0;
    int checked = 0;
    while (std::getline(stream, line)) {
        ++number;
        for (const auto& call : calls) {
            const auto at = line.find(call);
            if (at == std::string::npos) continue;
            ++checked;
            expect(!has_literal_after(line, at + call.size()),
                   "SSC-06: caption literal at skirmish_setup_mode.cpp:" + std::to_string(number) + ": " + line);
        }
    }
    expect(checked > 20, "SSC-06: the scan saw the screen's caption calls");
#else
    std::cout << "SSC-06 skipped (no EAWR_VIEWER_SOURCE_DIR)\n";
#endif
}

void corpus() {
    auto filesystem = test::ui::foc_corpus("Skirmish setup");
    if (!filesystem) return;
    auto database = data::ui::load_language_text_database(*filesystem, ui::skirmish_setup_language);
    expect(static_cast<bool>(database), "SSC-07: the installed text database loads");
    if (!database) return;
    for (const auto& entry : ui::skirmish_setup_text_keys()) {
        const auto* found = database.value().find(entry.key);
        expect(found != nullptr && !found->value.empty(),
               "SSC-07: the installed database holds " + std::string(entry.key));
    }
    for (const auto& choice : ui::setup_win_conditions()) {
        const auto* found = database.value().find(choice.text_key);
        expect(found != nullptr && !found->value.empty(),
               "SSC-07: the installed database holds " + std::string(choice.text_key));
    }
    const auto* team = database.value().find(ui::skirmish_setup_text_key(ui::SetupText::team_number));
    expect(team != nullptr && ui::setup_team_caption(data::ui::to_utf8(team->value), 0) == "Team 1",
           "SSC-07: the stock team caption reads Team 1, as the retail capture does");
}

} // namespace

int main() {
    captions();
    game_types();
    preview_factions();
    preview_positions();
    blockers();
    start_refusals();
    advanced_options();
    source_has_no_caption_literal();
    corpus();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " skirmish setup contract(s) failed\n";
        return 1;
    }
    std::cout << "skirmish setup contracts passed\n";
    return 0;
}
