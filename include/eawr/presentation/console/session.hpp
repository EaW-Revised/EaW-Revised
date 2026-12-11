#pragma once

// DC-2 (#8371): one console session, engine free. It runs the local commands (help list clear history fps version
// cheats) against what the active mode lends it through ConsoleHost, keeps the history and the scrollback, and
// completes the word being typed. The Godot overlay is a thin view over this class; the headless tests drive it
// directly. Every effect is presentation only: nothing here reaches the simulation, a replay or a hash.

#include "eawr/presentation/console/core.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::console {

struct CheatStatus {
    bool permitted{}; // the agreed setup allows debug commands (DC-3 and DC-4 report this)
    bool used{};      // this game is marked as cheated
};

// What the running mode lends the console. Registered while the mode is active (FrontEndMode, MapMode,
// GalacticMode, a land battle); the overlay never talks to the simulation directly.
class ConsoleHost {
public:
    virtual ~ConsoleHost() = default;
    [[nodiscard]] virtual Context context() const = 0;
    // Fleet and unit names must come from the local player's fog-filtered view only.
    [[nodiscard]] virtual const NameIndex& names() const = 0;
    // The localised text of a TEXT_EAWR_* key; the key itself when nothing knows it.
    [[nodiscard]] virtual std::string text(std::string_view key) const = 0;
    // fps: `shown` empty toggles. Returns the new state, or empty when this mode has no performance overlay.
    virtual std::optional<bool> set_perf_overlay(std::optional<bool> shown) = 0;
    [[nodiscard]] virtual std::string version() const = 0;
    // False on the menus: there is no game to be marked.
    [[nodiscard]] virtual bool game_active() const = 0;
    [[nodiscard]] virtual CheatStatus cheats() const { return {}; }
    [[nodiscard]] virtual bool multiplayer() const { return false; }
    [[nodiscard]] virtual bool host_cheats() const { return false; }
    [[nodiscard]] virtual unsigned humans() const { return 1; }
    // DC-6 (#9035): the commands the running mode adds to the core set (a battle's `money spawn kill reveal speed`); empty
    // when the mode adds none. They complete, list and show in `help` like the core commands, filtered by `permitted`.
    [[nodiscard]] virtual const std::vector<Command>& mode_commands() const;
    // Runs one line whose first word names a mode command the session has already found permitted here. Returns the
    // output line; `refused` shows it as an error.
    struct ModeOutcome { bool refused{}; std::string text; };
    virtual ModeOutcome run_mode_command(std::string_view line) { static_cast<void>(line); return {true, {}}; }
    // Every command line and output line, for godot.log (the viewer prefixes "[console]").
    virtual void log(std::string_view line) { static_cast<void>(line); }
    // #9969: lines the mode has for the console since the last call that no typed line caused (a battle's later refusal of a command
    // that was only queued when it was typed). The overlay asks once a frame.
    [[nodiscard]] virtual std::vector<std::string> take_notices() { return {}; }
};

// A word being typed: where it starts in the line and what could complete it.
struct Completion {
    std::size_t word_start{};
    std::vector<Name> matches; // best first; Name::name is the text a Tab inserts
};

class Session final {
public:
    Session() = default;

    [[nodiscard]] History& history() { return history_; }
    [[nodiscard]] const History& history() const { return history_; }
    [[nodiscard]] Output& output() { return output_; }
    [[nodiscard]] const Output& output() const { return output_; }
    // Prior runs' lines (the history file), oldest first.
    void restore_history(const std::vector<std::string>& lines);
    // The first open's hint line; later opens add nothing.
    void welcome(ConsoleHost& host);
    // Echoes and runs one line. A blank line does nothing.
    void execute(std::string_view line, ConsoleHost& host);
    // #9969: appends the mode's pending notices as error lines; true when any were added.
    bool poll(ConsoleHost& host);
    // The candidates for the word at the end of `line`.
    [[nodiscard]] Completion completion(std::string_view line, const ConsoleHost& host) const;
    // Tab: the line with its last word replaced by the next candidate (the same line when there is none). Pressing
    // Tab again on the line it returned cycles; any other line starts over.
    [[nodiscard]] std::string complete(std::string_view line, const ConsoleHost& host, bool backwards = false);
    void reset_completion();

private:
    void emit(ConsoleHost& host, Level level, std::string_view text);

    History history_;
    Output output_;
    bool welcomed_{};
    std::string tab_result_;
    std::string tab_prefix_;
    std::vector<std::string> tab_values_;
    std::size_t tab_index_{};
};

// The console history file: one command per line, newest last, at most `limit` lines.
[[nodiscard]] std::string serialize_history(const History& history, std::size_t limit = 200);
[[nodiscard]] std::vector<std::string> parse_history(std::string_view text, std::size_t limit = 200);

} // namespace eawr::presentation::console
