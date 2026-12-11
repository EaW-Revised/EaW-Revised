// #10014: the debug ID viewer's gate and text format. The viewer shows an id only once `debug_ids on` was typed in the console
// (#10137: off by default) and only where the console could run a command on it: the developer console switched on, the agreed
// setup permitting debug commands (single human, or a multiplayer room that allows cheats), a live session, and an object the
// local player can see.
#include "eawr/presentation/console/battle.hpp"
#include "eawr/presentation/console/debug_ids.hpp"
#include "eawr/presentation/console/galaxy.hpp"
#include "eawr/presentation/console/session.hpp"
#include "eawr/presentation/ui/key_map.hpp"

#include <iostream>
#include <optional>
#include <string>
#include <vector>

using namespace eawr::presentation::console;

namespace {
int failures = 0;
void check(const bool condition, const std::string& message) {
    if (!condition) { std::cerr << "FAIL: " << message << '\n'; ++failures; }
}
void equal(const std::string& got, const std::string& want, const std::string& message) {
    if (got != want) { std::cerr << "FAIL: " << message << ": got '" << got << "', want '" << want << "'\n"; ++failures; }
}

// A battle as the map mode lends it to the console: the switch lives with the battle and starts off.
struct Link final : BattleLink {
    bool permitted{true};
    bool shown{};
    bool facts(BattleFacts& out) override {
        out.permitted = permitted;
        out.debug_ids = shown;
        return true;
    }
    bool submit(std::vector<eawr::sim::tactical::PlayerCommand>) override { return false; }
    bool set_speed(std::uint32_t) override { return false; }
    bool cheats_used() const override { return false; }
    bool set_debug_ids(const bool value) override { shown = value; return true; }
    // What the viewer draws for a hovered, visible unit of a live battle with the developer console on.
    [[nodiscard]] bool id_shown() const { return debug_id_shown({shown, true, permitted, true, true}); }
};

struct Host final : ConsoleHost {
    explicit Host(Link& link) : battle(link) {}
    BattleConsole battle;
    Context context() const override { return Context::skirmish; }
    const NameIndex& names() const override { return battle.names(); }
    std::string text(const std::string_view key) const override { return std::string(key); }
    std::optional<bool> set_perf_overlay(std::optional<bool>) override { return std::nullopt; }
    std::string version() const override { return "test"; }
    bool game_active() const override { return true; }
    CheatStatus cheats() const override { return battle.cheats(); }
    const std::vector<Command>& mode_commands() const override { return battle.commands(); }
    ModeOutcome run_mode_command(const std::string_view line) override { return battle.run(line, *this); }
};

std::string last_line(const Session& session) {
    return session.output().lines().empty() ? std::string{} : session.output().lines().back().text;
}

// #10137 (owner 12-10): the viewer is off by default and switched in the console only.
void console_switch() {
    Link link;
    Host host(link);
    Session session;
    check(!link.id_shown(), "default: off, nothing shows");
    session.execute("debug_ids on", host);
    check(link.id_shown(), "debug_ids on: ids show");
    equal(last_line(session), "TEXT_EAWR_CONSOLE_DEBUG_IDS_ON", "the console says it is on");
    session.execute("debug_ids off", host);
    check(!link.id_shown(), "debug_ids off: nothing");
    equal(last_line(session), "TEXT_EAWR_CONSOLE_DEBUG_IDS_OFF", "the console says it is off");
    session.execute("debug_ids", host);
    check(link.id_shown(), "no word flips it on");
    session.execute("debug_ids", host);
    check(!link.id_shown(), "no word flips it off");
    session.execute("debug_ids maybe", host);
    check(!link.shown, "a word that is no state changes nothing");

    link.permitted = false;
    session.execute("debug_ids on", host);
    check(!link.shown && !link.id_shown(), "where debug commands are not permitted the switch stays off");
    equal(last_line(session), "TEXT_EAWR_CONSOLE_ERROR_CONTEXT", "and the command is refused");

    // The galaxy's own switch: the same command, the same refusal.
    GalaxyFacts galaxy;
    galaxy.permitted = true;
    check(execute_galaxy_line("debug_ids on", galaxy).debug_ids == true, "galaxy: on");
    check(execute_galaxy_line("debug_ids", galaxy).debug_ids == true, "galaxy: no word flips an off switch on");
    galaxy.debug_ids = true;
    check(execute_galaxy_line("debug_ids", galaxy).debug_ids == false, "galaxy: no word flips an on switch off");
    check(execute_galaxy_line("debug_ids off", galaxy).debug_ids == false, "galaxy: off");
    galaxy.permitted = false;
    const auto refused = execute_galaxy_line("debug_ids on", galaxy);
    check(refused.refused && !refused.debug_ids && refused.key == "TEXT_EAWR_CONSOLE_ERROR_CONTEXT",
        "galaxy: refused where debug commands are not permitted");
}
} // namespace

int main() {
    console_switch();

    const DebugIdContext allowed{true, true, true, true, true};

    // The gate: every missing condition shows nothing.
    check(debug_id_shown(allowed), "all conditions: shown");
    DebugIdContext untoggled = allowed; untoggled.toggled = false;
    check(!debug_id_shown(untoggled), "debug_ids not switched on: nothing");
    equal(debug_id_line(untoggled, 4012, "Fleet", "Rebel"), "", "line with the switch off is empty");
    DebugIdContext off = allowed; off.console_enabled = false;
    check(!debug_id_shown(off), "console switched off: nothing");
    DebugIdContext refused = allowed; refused.permitted = false;
    check(!debug_id_shown(refused), "console not permitted (multiplayer without cheats): nothing");
    DebugIdContext replay = allowed; replay.live = false;
    check(!debug_id_shown(replay), "replay or loading: nothing");
    DebugIdContext unseen = allowed; unseen.visible = false;
    check(!debug_id_shown(unseen), "an object the player cannot see: nothing");
    check(!debug_id_shown({}), "default context: nothing");
    equal(debug_id_line(off, 4012, "Fleet", "Rebel"), "", "line with the console off is empty");
    equal(debug_id_line(refused, 4012, "Fleet", "Rebel"), "", "line without permission is empty");
    equal(debug_id_line(unseen, 4012, "Fleet", "Rebel"), "", "line for an unseen object is empty");
    const std::vector<DebugIdEntry> two{{1, "Fleet", "A"}, {2, "Fleet", "A"}};
    equal(debug_id_lines(refused, two), "", "lines without permission are empty");
    equal(debug_id_lines(allowed, {}), "", "no entries, no text");

    // The text format `#<id> <name> (<faction>)`; an empty part leaves out its words.
    equal(debug_id_text(4012, "Fleet", "Rebel Alliance"), "#4012 Fleet (Rebel Alliance)", "full format");
    equal(debug_id_text(77, "Coruscant", "Empire"), "#77 Coruscant (Empire)", "planet format");
    equal(debug_id_text(4012, "", ""), "#4012", "id only");
    equal(debug_id_text(4012, "Fleet", ""), "#4012 Fleet", "no faction");
    equal(debug_id_text(4012, "", "Empire"), "#4012 (Empire)", "no name");
    equal(debug_id_line(allowed, 9, "Planet", "Empire"), "#9 Planet (Empire)", "shown line");
    equal(debug_id_clipboard_text(4012), "4012", "clipboard is the bare id the console takes");
    equal(debug_id_clipboard_text(18446744073709551615ULL), "18446744073709551615", "the largest id is not truncated");

    // Several fleets under one icon: one line each, capped.
    equal(debug_id_lines(allowed, two), "#1 Fleet (A)\n#2 Fleet (A)", "two lines");
    std::vector<DebugIdEntry> many;
    for (std::uint64_t id = 1; id <= 9; ++id) many.push_back({id, "Fleet", "A"});
    const auto capped = debug_id_lines(allowed, many);
    equal(capped.substr(capped.rfind('\n') + 1), "+3 more", "nine entries: six lines and a remainder");
    equal(debug_id_lines(allowed, many, 9).find("more") == std::string::npos ? "ok" : "more", "ok", "a larger cap shows all");

    // The copy chord is the key press Ctrl+Shift+C and nothing else: never a mouse click (a battle ctrl+click on an own unit is retail select-all-of-the-type).
    const DebugIdKeyPress chord{true, false, true, true, false, false, true};
    check(debug_id_copy_chord(chord), "Ctrl+Shift+C pressed copies");
    auto without = [&](auto change) { auto key = chord; change(key); return debug_id_copy_chord(key); };
    check(!without([](auto& key) { key.pressed = false; }), "a release does not copy");
    check(!without([](auto& key) { key.echo = true; }), "an auto-repeat does not copy again");
    check(!without([](auto& key) { key.ctrl = false; }), "Shift+C alone is the stealth ability, not the chord");
    check(!without([](auto& key) { key.shift = false; }), "Ctrl+C alone is an ability, not the chord");
    check(!without([](auto& key) { key.alt = true; }), "an extra modifier is another chord");
    check(!without([](auto& key) { key.meta = true; }), "an extra modifier is another chord");
    check(!without([](auto& key) { key.key_c = false; }), "another key is not the chord");
    // No retail default chord (the key map table) is Ctrl+Shift+C or has two modifiers, so the chord never also runs a command.
    const eawr::presentation::ui::KeyChord copy_chord{true, true, false, "C"};
    check(!eawr::presentation::ui::key_chord_reserved_by_default(copy_chord), "Ctrl+Shift+C is not a default key-map chord");
    for (const auto& row : eawr::presentation::ui::key_map_table)
        check(eawr::presentation::ui::default_chord(row).modifier_count() <= 1, "every default chord has at most one modifier");
    return failures == 0 ? 0 : 1;
}
