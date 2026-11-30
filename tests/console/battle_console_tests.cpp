// DC-6 viewer attachment (#9035, #8991): the console session over a battle the way the game viewer hosts it. A host that
// forwards cheats, names and the mode commands to a BattleConsole (as viewer_host_console.hpp does) offers the battle
// commands in a single-player skirmish, reports cheats as permitted, and queues each command on the local player's order
// scheduler (the path orders take); without the agreed permission nothing is offered or queued.
#include "eawr/presentation/console/battle.hpp"
#include "eawr/presentation/console/session.hpp"
#include "eawr/presentation/ui/command_sink.hpp"

#include <algorithm>
#include <iostream>
#include <string>
#include <variant>
#include <vector>

using namespace eawr::presentation::console;
namespace tactical = eawr::sim::tactical;
namespace ui = eawr::presentation::ui;
using eawr::sim::math::Fixed;

namespace {

int failures = 0;
void check(const bool condition, const std::string& message) {
    if (!condition) { std::cerr << "FAIL: " << message << '\n'; ++failures; }
}

// The local player's scheduler as the sequence source (the viewer's LiveSessionView::ConsoleSequences).
struct SchedulerSequences final : SequenceSource {
    ui::CommandScheduler* scheduler{};
    tactical::PlayerId player{};
    std::uint64_t next(tactical::PlayerId) override { return scheduler->reserve_sequence(); }
    bool issues_for(const tactical::PlayerId issuer) const override { return issuer == player; }
};

// A skirmish battle as the map mode lends it.
struct Link final : BattleLink {
    ui::CommandScheduler scheduler{1};
    SchedulerSequences sequences;
    bool running{true};
    bool permitted{true}; // the agreed setup's debug flag: on in a single-player skirmish
    bool used{};
    std::vector<std::uint32_t> speeds;

    bool facts(BattleFacts& out) override {
        if (!running) return false;
        sequences.scheduler = &scheduler;
        sequences.player = 1;
        out.me = 1;
        out.players = {{1, "FACTION_A", true}, {2, "FACTION_B", true}};
        out.types = {{1, "TYPE_A", true}};
        out.units = {{10, "TYPE_A"}, {20, "TYPE_A"}};
        out.selection = {10};
        out.cursor = eawr::sim::math::Vec3{Fixed::from_raw(100 * Fixed::scale), Fixed::from_raw(200 * Fixed::scale), Fixed{}};
        out.tick = scheduler.open_tick();
        out.permitted = permitted;
        out.sequences = &sequences;
        return true;
    }
    bool submit(std::vector<tactical::PlayerCommand> commands) override { return static_cast<bool>(scheduler.issue_debug(std::move(commands))); }
    bool set_speed(const std::uint32_t rate) override { speeds.push_back(rate); return true; }
    bool cheats_used() const override { return used; }
};

struct NoNames final : NameIndex {
    std::vector<Name> names(ArgumentType) const override { return {}; }
};

// The viewer's ConsoleBridge, reduced to what the battle part needs; text is the key itself.
struct Host final : ConsoleHost {
    explicit Host(Link& link) : battle(link) {}
    BattleConsole battle;
    NoNames none;
    bool mp{};
    Context context() const override { return Context::skirmish; }
    const NameIndex& names() const override { return battle.active() ? battle.names() : none; }
    std::string text(const std::string_view key) const override { return std::string(key); }
    std::optional<bool> set_perf_overlay(std::optional<bool>) override { return std::nullopt; }
    std::string version() const override { return "test"; }
    bool game_active() const override { return true; }
    CheatStatus cheats() const override { return battle.cheats(); }
    bool multiplayer() const override { return mp; }
    bool host_cheats() const override { return mp && cheats().permitted; }
    const std::vector<Command>& mode_commands() const override { return battle.commands(); }
    ModeOutcome run_mode_command(const std::string_view line) override {
        return battle.run(line, *this);
    }
};

bool offers(const Session& session, const Host& host, const std::string& word) {
    const auto found = session.completion("", host);
    return std::any_of(found.matches.begin(), found.matches.end(), [&](const Name& name) { return name.name == word; });
}

std::string last_line(const Session& session) {
    return session.output().lines().empty() ? std::string{} : session.output().lines().back().text;
}

} // namespace

int main() {
    // Single-player skirmish: the battle commands are offered and cheats are permitted (on main the viewer offered neither).
    {
        Link link;
        Host host(link);
        Session session;
        check(host.cheats().permitted && !host.cheats().used, "a single-player skirmish permits cheats from the start");
        for (const char* word : {"money", "spawn", "kill", "reveal", "speed"})
            check(offers(session, host, word), std::string("the completion row offers ") + word);
        {
            // The row the overlay draws (its first eight): the battle verbs lead it.
            const auto row = session.completion("", host);
            check(row.matches.size() >= 5 && row.matches[0].name == "money" && row.matches[4].name == "speed",
                "an empty line leads with the battle commands");
            const auto alias = session.completion("ca", host);
            check(!alias.matches.empty() && alias.matches.front().name == "cash", "aliases still complete");
        }
        check(offers(session, host, "help") && offers(session, host, "cheats"), "the core commands stay offered");
        session.execute("cheats", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_CHEATS_PERMITTED", "cheats says permitted");
        session.execute("help", host);
        const auto& lines = session.output().lines();
        check(std::any_of(lines.begin(), lines.end(), [](const auto& line) { return line.text.rfind("  money (cash)", 0) == 0; }),
            "help lists the battle commands");
        // Argument completion reaches the battle's names.
        const auto types = session.completion("spawn TY", host);
        check(types.matches.size() == 1 && types.matches.front().name == "TYPE_A", "spawn completes the spawnable types");

        // money: one credit grant for the local player, queued on the order scheduler.
        session.execute("money 5000", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED money 5000 FACTION_A", "money says what it sent: " + last_line(session));
        auto taken = link.scheduler.take(0);
        check(taken.size() == 1 && taken.front().debug && taken.front().key.player_id == 1
            && std::holds_alternative<tactical::CreditGrantPayload>(taken.front().payload)
            && std::get<tactical::CreditGrantPayload>(taken.front().payload).amount == Fixed::from_raw(5000 * Fixed::scale),
            "money queues one debug credit grant of the local player");
        const auto money_sequence = taken.empty() ? 0U : taken.front().key.sequence;

        // An order between console lines keeps the issue order of the one scheduler.
        ui::TacticalIntent stop;
        stop.units = {10};
        check(static_cast<bool>(link.scheduler.issue(stop)), "an order still issues");

        // spawn: three creations at the cursor, after the order, sequences ascending.
        session.execute("spawn TYPE_A 3", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED spawn 3 TYPE_A FACTION_A", "spawn says what it sent: " + last_line(session));
        taken = link.scheduler.take(1);
        check(taken.size() == 4, "the order and three creations are taken");
        bool ascending = true;
        for (std::size_t at = 1; at < taken.size(); ++at) ascending = ascending && taken[at - 1].key.sequence < taken[at].key.sequence;
        check(ascending && !taken.empty() && taken.front().key.sequence > money_sequence, "one ascending sequence per issuer");
        check(std::all_of(taken.begin() + (taken.empty() ? 0 : 1), taken.end(), [](const auto& command) {
            return command.debug && std::holds_alternative<tactical::ScriptCreateObjectPayload>(command.payload);
        }), "the creations are debug commands");

        // kill sel and reveal.
        session.execute("kill", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED kill 10", "kill takes the selection: " + last_line(session));
        session.execute("reveal", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED reveal FACTION_A", "reveal names the faction: " + last_line(session));
        check(link.scheduler.take(2).size() == 2, "kill and reveal are queued");

        // money for another faction: its key is not the local player's, so the path refuses it and queues nothing.
        session.execute("money 100 p2", host);
        check(session.output().lines().back().level == Level::error && link.scheduler.pending() == 0,
            "money for another faction is refused here");

        // speed is local.
        session.execute("speed 2", host);
        check(link.speeds == std::vector<std::uint32_t>{60} && last_line(session) == "TEXT_EAWR_CONSOLE_SPEED_SET 2x", "speed 2 asks for 60");

        // The marker follows the battle.
        link.used = true;
        session.execute("cheats", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_CHEATS_USED", "cheats says used once the battle is marked");
    }
    // The scheduler takes only reserved sequences of its own player, ascending.
    {
        ui::CommandScheduler scheduler(1);
        tactical::PlayerCommand command{{0, 1, 0}, {}, tactical::RevealAllPayload{1}};
        command.debug = true;
        check(!scheduler.issue_debug({command}), "an unreserved sequence is refused");
        command.key.sequence = scheduler.reserve_sequence();
        auto foreign = command;
        foreign.key.player_id = 2;
        check(!scheduler.issue_debug({foreign}), "another player's command is refused");
        auto plain = command;
        plain.debug = false;
        check(!scheduler.issue_debug({plain}), "only debug commands take this path");
        check(static_cast<bool>(scheduler.issue_debug({command})), "a reserved debug command queues");
        check(!scheduler.issue_debug({command}), "a sequence queues once");
    }
    // A battle without the permission (multiplayer, host did not allow cheats): nothing offered, nothing queued.
    {
        Link link;
        link.permitted = false;
        Host host(link);
        host.mp = true;
        Session session;
        check(!host.cheats().permitted, "the agreed setup's flag is the permission");
        check(!offers(session, host, "money"), "the battle commands are not offered");
        session.execute("money 5000", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_ERROR_MULTIPLAYER" && link.scheduler.pending() == 0, "money is refused");
        // Single player with the flag off (a replayed setup): offered but refused by the battle.
        host.mp = false;
        session.execute("money 5000", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_ERROR_CONTEXT" && link.scheduler.pending() == 0, "money needs the permission");
        // Multiplayer where the host allowed cheats: the same flag opens the console.
        link.permitted = true;
        host.mp = true;
        check(offers(session, host, "money"), "a host that allowed cheats offers them");
    }
    // No battle taking commands (loading, results, a replay): no battle commands, cheats not permitted.
    {
        Link link;
        link.running = false;
        Host host(link);
        Session session;
        check(!host.cheats().permitted && host.mode_commands().empty() && !offers(session, host, "money"), "no battle, no battle commands");
    }
    if (failures == 0) std::cout << "console battle attachment: ok\n";
    return failures == 0 ? 0 : 1;
}
