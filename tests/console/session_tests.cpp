// DC-2 (#8371): the console session, the key router, the Escape gate and the history file, all engine free.
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/console/keys.hpp"
#include "eawr/presentation/console/session.hpp"
#include "eawr/presentation/ui/cheat_notice.hpp"
#include "eawr/presentation/ui/input_routing.hpp"
#include "../../apps/viewer/src/console_layout.hpp"

#include <cstdlib>
#include <iostream>
#include <set>
#include <string>

using namespace eawr::presentation::console;
namespace ui = eawr::presentation::ui;

namespace {

void check(const bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

struct Names final : NameIndex {
    std::vector<Name> fleet_rows;
    std::vector<Name> names(const ArgumentType type) const override {
        if (type == ArgumentType::fleet) return fleet_rows;
        if (type == ArgumentType::planet) return {{"Alpha", "Alpha Prime", 1}, {"Alpine", "Alpine Reach", 2}, {"Two Words", "", 3}};
        if (type == ArgumentType::faction) return {{"me", "", 0}, {"p1", "", 1}};
        return {};
    }
};

// Text is the key itself, so the assertions name what the session asked for; the built-in table is checked separately.
struct Host final : ConsoleHost {
    Context where{Context::skirmish};
    bool in_game{true};
    bool mp{false};
    bool cheat_host{false};
    CheatStatus status{};
    std::optional<bool> perf{false};
    bool has_overlay{true};
    mutable std::set<std::string> asked;
    std::vector<std::string> logged;
    Names index;

    Context context() const override { return where; }
    const NameIndex& names() const override { return index; }
    std::string text(const std::string_view key) const override {
        asked.insert(std::string(key));
        return std::string(key);
    }
    std::optional<bool> set_perf_overlay(const std::optional<bool> shown) override {
        if (!has_overlay) return std::nullopt;
        perf = shown.value_or(!perf.value_or(false));
        return perf;
    }
    std::string version() const override { return "EAWR test\nContent: none"; }
    bool game_active() const override { return in_game; }
    CheatStatus cheats() const override { return status; }
    bool multiplayer() const override { return mp; }
    mutable int cheat_questions{};
    bool host_cheats() const override { ++cheat_questions; return cheat_host; }
    void log(const std::string_view line) override { logged.emplace_back(line); }
};

std::string joined(const Session& session) {
    std::string text;
    for (const auto& line : session.output().lines()) text += line.text + "\n";
    return text;
}

bool has(const Session& session, const std::string& needle) { return joined(session).find(needle) != std::string::npos; }

void test_commands() {
    Host host;
    Session session;
    session.execute("help", host);
    check(has(session, "> help") && has(session, "TEXT_EAWR_CONSOLE_HELP_HEADER"), "help echoes the line and lists the commands");
    for (const auto* name : {"  help (?)", "  list (ls)", "  clear (cls)", "  history", "  fps (perf)", "  version (ver)", "  cheats"})
        check(has(session, name), name);
    check(host.logged.size() >= 8 && host.logged.front() == "> help", "every line reaches the log hook");

    session.execute("help fps", host);
    check(has(session, "TEXT_EAWR_CONSOLE_USAGE fps [enabled]") && has(session, "TEXT_EAWR_CONSOLE_FPS"), "help <command> shows the syntax");
    session.execute("help nothing", host);
    check(has(session, "TEXT_EAWR_CONSOLE_ERROR_UNKNOWN: nothing"), "help of an unknown command");

    session.execute("hel", host);
    check(has(session, "TEXT_EAWR_CONSOLE_ERROR_UNKNOWN: hel") && has(session, "TEXT_EAWR_CONSOLE_CLOSEST help"),
          "an unknown word offers the closest command");
    session.execute("\"unterminated", host);
    check(has(session, "TEXT_EAWR_CONSOLE_ERROR_SYNTAX"), "a bad quote is a syntax error");
    session.execute("   ", host);
    check(session.history().lines().size() == 5, "a blank line does nothing and is not remembered");

    session.execute("list commands", host);
    check(has(session, "  fps  TEXT_EAWR_CONSOLE_FPS"), "list commands shows each name and its help text");
    session.execute("ls planets A", host);
    check(has(session, "  Alpha  Alpha Prime") && has(session, "  Alpine  Alpine Reach") && !has(session, "Two Words"), "list filters by prefix");
    session.execute("list fleets", host);
    check(has(session, "0 TEXT_EAWR_CONSOLE_LIST_VISIBLE_FLEETS") && has(session, "TEXT_EAWR_CONSOLE_LIST_NONE"), "an empty kind says so");
    host.index.fleet_rows = {{"11", "Empire", 11}, {"12", "Rebel", 12}, {"30", "Empire", 30}};
    session.execute("clear", host);
    session.execute("list fleets", host);
    check(has(session, "3 TEXT_EAWR_CONSOLE_LIST_VISIBLE_FLEETS") && has(session, "  11  Empire") && has(session, "  30  Empire"),
          "list fleets heads the rows with the number of visible fleets");
    session.execute("clear", host);
    session.execute("list fleets 1", host);
    check(has(session, "3 TEXT_EAWR_CONSOLE_LIST_VISIBLE_FLEETS") && has(session, "  12  Rebel") && !has(session, "  30  Empire"),
          "the header counts every visible fleet, not the prefix matches");
    session.execute("clear", host);
    session.execute("list planets", host);
    check(!has(session, "VISIBLE_FLEETS") && has(session, "  Alpha  Alpha Prime"), "only the fleet list has the header");
    host.index.fleet_rows.clear();
    session.execute("list bogus", host);
    check(has(session, "TEXT_EAWR_CONSOLE_LIST_KINDS commands, factions"), "an unknown kind lists the kinds");

    session.execute("history 2", host);
    check(has(session, "  list bogus") && has(session, "  list planets"), "history shows the recent lines");
    session.execute("history x", host);
    check(has(session, "TEXT_EAWR_CONSOLE_ERROR_ARGUMENT") && has(session, "TEXT_EAWR_CONSOLE_USAGE history [n]"), "a bad argument shows the usage");

    host.perf = false;
    session.execute("fps", host);
    check(host.perf == true && has(session, "TEXT_EAWR_CONSOLE_FPS_ON"), "fps toggles the overlay on");
    session.execute("perf off", host);
    check(host.perf == false && has(session, "TEXT_EAWR_CONSOLE_FPS_OFF"), "fps off");
    host.has_overlay = false;
    session.execute("fps on", host);
    check(has(session, "TEXT_EAWR_CONSOLE_FPS_NONE"), "a screen without an overlay says so");

    session.execute("version", host);
    check(has(session, "EAWR test") && has(session, "Content: none"), "version prints every line");

    session.execute("cheats", host);
    check(has(session, "TEXT_EAWR_CONSOLE_CHEATS_OFF"), "cheats: not permitted");
    host.status = {true, false};
    session.execute("cheats", host);
    check(has(session, "TEXT_EAWR_CONSOLE_CHEATS_PERMITTED"), "cheats: permitted");
    host.status = {true, true};
    session.execute("cheats", host);
    check(has(session, "TEXT_EAWR_CONSOLE_CHEATS_USED"), "cheats: used");
    host.in_game = false;
    host.where = Context::menu;
    session.execute("cheats", host);
    check(has(session, "TEXT_EAWR_CONSOLE_NO_ACTIVE_GAME"), "cheats on a menu: no active game");

    session.execute("clear", host);
    check(session.output().lines().empty(), "clear empties the scrollback");
    check(session.history().lines().back() == "clear", "clear is remembered");
}

void test_multiplayer_gate() {
    Host host;
    host.mp = true;
    Session session;
    session.execute("help", host);
    check(has(session, "TEXT_EAWR_CONSOLE_ERROR_MULTIPLAYER") && !has(session, "HELP_HEADER"), "multiplayer: every command is refused");
    host.cheat_host = true;
    session.execute("help", host);
    check(has(session, "TEXT_EAWR_CONSOLE_HELP_HEADER"), "multiplayer with host cheats: commands run");
    // #9058: the host answers the cheat question from the battle's full facts, so one pass over the commands asks it once.
    host.cheat_questions = 0;
    static_cast<void>(session.completion("", host));
    check(host.cheat_questions == 1, "an empty line's completion asks for the cheat permission once");
    host.cheat_questions = 0;
    static_cast<void>(session.completion("h", host));
    check(host.cheat_questions == 1, "a typed word's completion asks for the cheat permission once");
    host.cheat_questions = 0;
    session.execute("help", host);
    check(host.cheat_questions == 1, "a help line asks for the cheat permission once");
}

void test_welcome_and_history_navigation() {
    Host host;
    Session session;
    session.welcome(host);
    session.welcome(host);
    check(session.output().lines().size() == 1 && session.output().lines().front().text == "TEXT_EAWR_CONSOLE_WELCOME", "welcome once");
    session.execute("version", host);
    session.execute("cheats", host);
    check(session.history().previous() == "cheats" && session.history().previous() == "version", "Up walks back");
    check(session.history().next() == "cheats" && session.history().next() == "", "Down walks forward to an empty line");
    Session fresh;
    fresh.restore_history({"one", "two"});
    check(fresh.history().previous() == "two", "restored history is recallable");
}

void test_completion() {
    Host host;
    Session session;
    auto found = session.completion("he", host);
    check(found.word_start == 0 && found.matches.size() == 1 && found.matches[0].name == "help", "a unique prefix");
    found = session.completion("", host);
    check(found.matches.size() >= 7, "an empty line offers every command");
    check(session.complete("he", host) == "help ", "Tab completes a unique command and adds a space");
    check(session.complete("help ", host) == "help ", "Tab on the finished word keeps it");

    const std::string first = session.complete("h", host);
    const std::string second = session.complete(first, host);
    check(first == "help" && second == "history", "Tab cycles through candidates");
    check(session.complete(second, host, true) == "help", "Shift+Tab goes back");
    check(session.complete("zzz", host) == "zzz", "nothing to complete leaves the line");

    check(session.complete("fps o", host) == "fps off", "boolean arguments complete");
    session.reset_completion();
    check(session.complete("list pl", host) == "list planets ", "list kinds complete");
    session.reset_completion();
    check(session.completion("list planets Al", host).matches.size() == 0, "the prefix word of list takes no candidates");
}

void test_history_file() {
    History history;
    for (int n = 0; n < 250; ++n) history.add("line " + std::to_string(n));
    const std::string text = serialize_history(history, 200);
    const auto lines = parse_history(text, 200);
    check(lines.size() == 200 && lines.front() == "line 50" && lines.back() == "line 249", "the last 200 lines are kept");
    check(parse_history("a\r\n\n\x01" "bad\nb\n", 10) == std::vector<std::string>({"a", "b"}), "blank and control lines are dropped");
    check(parse_history(std::string(600, 'x') + "\nok\n", 10) == std::vector<std::string>({"ok"}), "an overlong line is dropped");
    check(parse_history("a\nb\nc\n", 2) == std::vector<std::string>({"b", "c"}), "the limit keeps the newest");
    check(parse_history("a\nb\nb\r\nb\na\n", 10) == std::vector<std::string>({"a", "b", "a"}), "consecutive repeats in an old file load once");
    check(parse_history("a\nb\nb\nb\n", 2) == std::vector<std::string>({"a", "b"}), "repeats take no place under the limit");
}

KeyPress press(const Key key, const bool pressed = true, const bool echo = false) {
    KeyPress result;
    result.key = key;
    result.pressed = pressed;
    result.echo = echo;
    return result;
}

void test_router() {
    KeyState closed;
    // Closed: only the toggle key is ours; every other key passes untouched.
    for (const Key key : {Key::other, Key::escape, Key::enter, Key::tab, Key::up, Key::down, Key::page_up, Key::page_down, Key::letter_l}) {
        const auto route = route_key(closed, press(key));
        check(route.action == KeyAction::none && !route.consume, "a closed console consumes nothing but its key");
    }
    auto route = route_key(closed, press(Key::toggle));
    check(route.action == KeyAction::open && route.consume, "the key opens the console and is consumed");
    route = route_key(closed, press(Key::toggle, true, true));
    check(route.action == KeyAction::none && route.consume, "a repeat is swallowed without a second open");
    route = route_key(closed, press(Key::toggle, false));
    check(route.action == KeyAction::none && route.consume, "the release is swallowed");

    KeyPress chord = press(Key::toggle);
    chord.ctrl = true;
    check(!route_key(closed, chord).consume, "Ctrl with the console key is not ours");
    chord = press(Key::toggle);
    chord.shift = true;
    check(route_key(closed, chord).action == KeyAction::open, "Shift with the console key still opens it");

    KeyState typing = closed;
    typing.text_focus_elsewhere = true;
    route = route_key(typing, press(Key::toggle));
    check(route.action == KeyAction::none && !route.consume, "another edit box keeps the key so it can type it");

    KeyState open = closed;
    open.open = true;
    route = route_key(open, press(Key::toggle));
    check(route.action == KeyAction::close && route.consume, "the key closes an open console");
    route = route_key(open, press(Key::escape));
    check(route.action == KeyAction::close && route.consume, "Esc closes it and is consumed (no game menu)");
    route = route_key(open, press(Key::escape, true, true));
    check(route.action == KeyAction::none && route.consume, "a repeated Esc does nothing");
    route = route_key(open, press(Key::escape, false));
    check(route.action == KeyAction::none && route.consume, "the Esc release is consumed too");
    check(route_key(open, press(Key::enter)).action == KeyAction::submit && route_key(open, press(Key::enter)).consume, "Enter submits");
    check(route_key(open, press(Key::enter, true, true)).action == KeyAction::none, "a held Enter submits once");
    check(route_key(open, press(Key::tab)).action == KeyAction::complete, "Tab completes");
    KeyPress back = press(Key::tab);
    back.shift = true;
    check(route_key(open, back).action == KeyAction::complete_back, "Shift+Tab goes back");
    check(route_key(open, press(Key::up)).action == KeyAction::history_previous, "Up recalls");
    check(route_key(open, press(Key::down)).action == KeyAction::history_next, "Down recalls forward");
    check(route_key(open, press(Key::page_up)).action == KeyAction::scroll_up, "PageUp scrolls");
    check(route_key(open, press(Key::page_down)).action == KeyAction::scroll_down, "PageDown scrolls");
    KeyPress clear = press(Key::letter_l);
    check(route_key(open, clear).action == KeyAction::none && !route_key(open, clear).consume, "a plain L is typed");
    clear.ctrl = true;
    check(route_key(open, clear).action == KeyAction::clear, "Ctrl+L clears");
    check(!route_key(open, press(Key::other)).consume, "any other key reaches the input line");

    KeyState off = closed;
    off.enabled = false;
    check(!route_key(off, press(Key::toggle)).consume && route_key(off, press(Key::toggle)).action == KeyAction::none,
          "Options > Tweaks off: the key is nobody's");
    off.open = true;
    check(route_key(off, press(Key::other)).action == KeyAction::close, "switching it off closes an open console");

    // UI-I3: with the input line focused the world takes no key, so typed letters never reach camera or hotkeys.
    check(!ui::world_accepts(ui::InputClass::key, ui::InputFocus{false, true}), "text focus blocks world keys");
    check(ui::world_accepts(ui::InputClass::motion, ui::InputFocus{false, true}), "the pointer still reaches the world");
}

void test_escape_gate() {
    EscapeGate gate;
    check(gate.filter(true) && !gate.filter(false), "an unused gate passes the engine state");
    gate.opened();
    check(!gate.filter(true) && !gate.filter(false), "an open console hides Escape from the menus");
    gate.closed(true);
    check(!gate.filter(true), "the press that closed the console is still held: not a new press");
    check(!gate.filter(false), "released");
    check(gate.filter(true), "a fresh press afterwards counts");
    gate.opened();
    gate.closed(false);
    check(gate.filter(true), "closing with the console key leaves Escape alone");
}

void test_text_keys_exist() {
    eawr::data::ui::TextDatabase empty;
    eawr::data::ui::TextLookup lookup(empty);
    Host host;
    Session session;
    session.welcome(host);
    for (const auto* line : {"help", "help fps", "help nope", "nope", "list commands", "list planets", "list fleets", "list bogus", "history", "history x",
                             "fps", "fps on", "version", "cheats", "\"x", "cheats nope"})
        session.execute(line, host);
    host.in_game = false;
    session.execute("cheats", host);
    host.status = {true, false};
    host.in_game = true;
    session.execute("cheats", host);
    host.status = {true, true};
    session.execute("cheats", host);
    host.has_overlay = false;
    session.execute("fps", host);
    host.mp = true;
    session.execute("help", host);
    for (const auto& command : core_commands()) host.asked.insert(command.help_key);
    host.asked.insert("TEXT_EAWR_CONSOLE_KEY");
    for (const auto& key : host.asked) check(lookup.contains(key), (std::string("built-in English text exists: ") + key).c_str());
}

// A refused player reads where the switch is: the button and the row the host's room shows, and that a loaded game cannot change it.
void test_multiplayer_refusal_names_the_switch() {
    eawr::data::ui::TextDatabase empty;
    eawr::data::ui::TextLookup lookup(empty);
    const auto refusal = eawr::data::ui::to_utf8(lookup.text("TEXT_EAWR_CONSOLE_ERROR_MULTIPLAYER"));
    const auto row = eawr::data::ui::to_utf8(lookup.text("TEXT_EAWR_ALLOW_CHEATS"));
    check(refusal.find("unless the host allows cheats") != std::string::npos, "the refusal gives the reason");
    check(refusal.find("Advanced") != std::string::npos && refusal.find(row) != std::string::npos, "the refusal names the button and the switch");
    check(refusal.find("loaded game") != std::string::npos, "the refusal says a loaded game keeps its setting");
}

// DC-7 #8374: what a game tells its players about cheats: the map and battle label, the results lines and the console's answer.
void test_cheat_notice() {
    using ui::CheatNotice;
    check(ui::cheat_notice(true, true, false) == CheatNotice::allowed, "a multiplayer game whose host allowed cheats says so from its start");
    check(ui::cheat_notice(true, true, true) == CheatNotice::used, "and says they were used once one was");
    check(ui::cheat_notice(true, false, false) == CheatNotice::none, "a multiplayer game with the switch off says nothing");
    check(ui::cheat_notice(false, true, false) == CheatNotice::none, "single player says nothing until a cheat is used");
    check(ui::cheat_notice(false, true, true) == CheatNotice::used, "a used cheat is said in single player too");
    check(ui::cheat_label(CheatNotice::none).key.empty() && ui::cheat_battle_result(CheatNotice::none).key.empty()
        && ui::cheat_campaign_result(CheatNotice::none).key.empty(), "a clean game has no label and no result line");
    check(ui::cheat_label(CheatNotice::allowed).fallback == "Cheats allowed", "the label of a game with the switch on");
    check(ui::cheat_label(CheatNotice::used).fallback == "CHEATS", "the label once a cheat was used");
    eawr::data::ui::TextDatabase empty;
    eawr::data::ui::TextLookup lookup(empty);
    for (const auto notice : {CheatNotice::allowed, CheatNotice::used})
        for (const auto text : {ui::cheat_label(notice), ui::cheat_battle_result(notice), ui::cheat_campaign_result(notice)})
            check(eawr::data::ui::to_utf8(lookup.text(text.key)) == text.fallback, "every cheat text is in the built-in table");

    Host host;
    host.mp = true; host.cheat_host = true; host.status = {true, false};
    Session session;
    session.execute("cheats", host);
    check(has(session, "TEXT_EAWR_CONSOLE_CHEATS_HOST_ALLOWED") && !has(session, "TEXT_EAWR_CONSOLE_CHEATS_PERMITTED"),
        "cheats: a multiplayer game with the switch on is marked before any cheat");
    check(eawr::data::ui::to_utf8(lookup.text("TEXT_EAWR_CONSOLE_CHEATS_HOST_ALLOWED")).find("marked as cheated") != std::string::npos,
        "the console says the game is marked");
}

} // namespace

int main() {
    using eawr::presentation::godot_backend::console_width;
    check(console_width(1600.0F, 900.0F) == 800.0F, "console width at 16:9");
    check(console_width(2100.0F, 900.0F) == 800.0F, "console width at 21:9");
    check(console_width(3200.0F, 900.0F) == 800.0F, "console width at 32:9");
    check(console_width(320.0F, 900.0F) == 320.0F, "console width in a narrow window");
    check(console_width(1.0F, 1.0F) < 1.0F, "console width in a tiny window");
    check(console_width(0.0F, 0.0F) == 0.0F, "console width in an empty window");
    using eawr::presentation::godot_backend::console_height_fraction;
    check(console_height_fraction(0.0F) == 0.25F, "height minimum");
    check(console_height_fraction(1.0F) == 0.8F, "height maximum");
    using eawr::presentation::godot_backend::console_height;
    check(console_height(900.0F, 0.5F) == 450.0F, "height at 16:9");
    check(console_height(720.0F, 0.5F) == 360.0F, "height at 21:9");
    check(console_height(540.0F, 0.5F) == 270.0F, "height at 32:9");
    check(console_height(1.0F, 0.5F) == 0.5F, "height in a tiny window");
    check(console_height(900.0F, 1.0F) == 720.0F, "height clamps before mapping to pixels");
    test_commands();
    test_multiplayer_gate();
    test_welcome_and_history_navigation();
    test_completion();
    test_history_file();
    test_router();
    test_escape_gate();
    test_text_keys_exist();
    test_multiplayer_refusal_names_the_switch();
    test_cheat_notice();
    return 0;
}
