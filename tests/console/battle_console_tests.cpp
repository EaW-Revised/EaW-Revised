// DC-6 viewer attachment (#9035, #8991): the console session over a battle the way the game viewer hosts it. A host that
// forwards cheats, names and the mode commands to a BattleConsole (as viewer_host_console.hpp does) offers the battle
// commands in a single-player skirmish, reports cheats as permitted, and queues each command on the local player's order
// scheduler (the path orders take); without the agreed permission nothing is offered or queued.
#include "eawr/presentation/console/battle.hpp"
#include "eawr/presentation/console/session.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/sim/tactical/durability.hpp"

#include <algorithm>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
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
};

// A skirmish battle as the map mode lends it.
struct Link final : BattleLink {
    ui::CommandScheduler scheduler{1};
    SchedulerSequences sequences;
    bool running{true};
    bool space{true};
    bool permitted{true}; // the agreed setup's debug flag: on in a single-player skirmish
    bool multiplayer{};
    bool local_permitted{}; // multiplayer: the host allowed cheats
    std::vector<bool> reveals;
    bool used{};
    bool second_commandable{true};
    std::vector<std::string> late_refusals; // #9969: what the battle refused after the command was queued
    std::vector<std::uint32_t> speeds;
    CollisionDraw collision;
    NavmeshDraw navmesh;
    std::vector<eawr::sim::EntityId> selection{10};
    bool ever_selected{true}; // a unit was selected at some moment of this battle

    bool facts(BattleFacts& out) override {
        if (!running) return false;
        sequences.scheduler = &scheduler;
        sequences.player = 1;
        out.me = 1;
        out.space = space;
        out.players = {{1, "FACTION_A", true}, {2, "FACTION_B", second_commandable}};
        out.types = {{1, "TYPE_A", true}};
        out.units = {{10, "TYPE_A"}, {20, "TYPE_A"}};
        out.selection = selection;
        out.collision = collision;
        out.navmesh = navmesh.shown;
        if (!space) out.navmesh_layers = {"LayerA", "LayerB", "Other"};
        out.cursor = eawr::sim::math::Vec3{Fixed::from_raw(100 * Fixed::scale), Fixed::from_raw(200 * Fixed::scale), Fixed{}};
        out.tick = scheduler.open_tick();
        out.permitted = permitted;
        out.multiplayer = multiplayer;
        out.local_permitted = local_permitted;
        out.sequences = &sequences;
        return true;
    }
    bool submit(std::vector<tactical::PlayerCommand> commands) override { return static_cast<bool>(scheduler.issue_debug(std::move(commands))); }
    bool set_speed(const std::uint32_t rate) override { speeds.push_back(rate); return true; }
    bool set_reveal(const bool shown) override { reveals.push_back(shown); return true; }
    bool set_collision_draw(const CollisionDraw& draw) override { collision = draw; return true; }
    std::optional<std::string> set_navmesh_draw(const NavmeshDraw& draw) override {
        navmesh = draw;
        return !draw.shown || (draw.follow && !ever_selected) ? "" : draw.layer.empty() ? "LayerB / Other" : draw.layer;
    }
    bool cheats_used() const override { return used; }
    std::vector<std::string> take_refusals() override { return std::exchange(late_refusals, {}); }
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
    std::vector<std::string> take_notices() override { return battle.refusals(*this); }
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
    {
        Link link;
        Host host(link);
        Session session;
        BattleFacts facts;
        link.facts(facts);
        facts.movement_rules.keep_formation = true;
        facts.movement_rules.sides = Fixed::from_raw(Fixed::scale / 2);
        const auto printed = execute_battle_line("movement", facts);
        check(!printed.refused && printed.commands.empty() && printed.listing.find("formation on *") != std::string::npos
            && printed.listing.find("sides 0.5 *") != std::string::npos
            && printed.listing.find("groupdodge on *") == std::string::npos, "movement marks only changed rules");
        const auto result = execute_battle_line("movement minturnspeed 0.125", facts);
        check(result.commands.size() == 1 && result.commands.front().debug
            && std::get<tactical::BattleCheatPayload>(result.commands.front().payload).type == Fixed::scale / 8,
            "movement journals raw Q24");
        check(execute_battle_line("movement reset", facts).commands.size() == 1
            && execute_battle_line("movement routebox missing_only", facts).commands.size() == 1, "reset and route box");
        for (auto line : {"movement sides 0.49", "movement sides 1.01", "movement parking 2", "movement scatter 101", "movement hullfactor 10.1",
            "movement minturnspeed 0.04", "movement routebox bogus", "movement reset on", "movement turnfactor -1"})
            check(execute_battle_line(line, facts).refused, "invalid movement command refused");
        check(session.completion("movement si", host).matches.size() == 1
            && session.completion("movement routebox mi", host).matches.size() == 1
            && session.completion("movement parking ", host).matches.size() == 2, "movement offers relevant choices");
        facts.multiplayer = true;
        check(execute_battle_line("movement reset", facts).refused, "guest cannot reset movement");
        facts.movement_host = true;
        check(!execute_battle_line("movement reset", facts).refused, "host can reset movement");
        facts.space = false;
        check(execute_battle_line("movement", facts).refused, "movement requires space");
    }
    // Single-player skirmish: the battle commands are offered and cheats are permitted (on main the viewer offered neither).
    {
        Link link;
        Host host(link);
        Session session;
        check(host.cheats().permitted && !host.cheats().used, "a single-player skirmish permits cheats from the start");
        for (const char* word : {"money", "spawn", "kill", "reveal", "speed", "selected"})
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
        check(std::any_of(lines.begin(), lines.end(), [](const auto& line) { return line.text.rfind("  money (cash, $)", 0) == 0; }),
            "help lists the battle commands");
        // Argument completion reaches the battle's names.
        const auto types = session.completion("spawn TY", host);
        check(types.matches.size() == 1 && types.matches.front().name == "TYPE_A", "spawn completes the spawnable types");

        // money: one credit grant for the local player, queued on the order scheduler.
        session.execute("money 5000", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED money 5000 FACTION_A (p1)", "money says what it sent: " + last_line(session));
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
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED spawn 3 TYPE_A FACTION_A (p1)", "spawn says what it sent: " + last_line(session));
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
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED kill 10 TYPE_A", "kill takes the selection: " + last_line(session));
        session.execute("reveal", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED reveal FACTION_A (p1)", "reveal names the faction: " + last_line(session));
        check(link.scheduler.take(2).size() == 2, "kill and reveal are queued");
        // #9157: `fow off` (also `reveal off`, false, 0) is the undo: the same command with its restore flag, for the same faction.
        session.execute("fow off", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED reveal off FACTION_A (p1)", "reveal off names the faction: " + last_line(session));
        const auto restored = link.scheduler.take(3);
        check(restored.size() == 1 && std::holds_alternative<tactical::RevealAllPayload>(restored.front().payload)
            && std::get<tactical::RevealAllPayload>(restored.front().payload).restore && restored.front().debug, "the restore is a debug reveal-all with its flag set");
        session.execute("reveal false", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED reveal off FACTION_A (p1)" && link.scheduler.take(4).size() == 1, "false restores as well");
        session.execute("reveal 0 p2", host);
        check(last_line(session).rfind("TEXT_EAWR_CONSOLE_QUEUED reveal off ", 0) == 0 && link.scheduler.take(5).size() == 1, "0 restores, the faction after it");
        session.execute("reveal on", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED reveal FACTION_A (p1)" && link.scheduler.take(6).size() == 1, "on reveals again");

        // money for another faction goes out under the local player's own key and names its recipient (owner 12-09).
        session.execute("money 100 p2", host);
        const auto others = link.scheduler.take(7);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_QUEUED money 100 FACTION_B (p2)" && others.size() == 1 && others.front().debug
            && others.front().key.player_id == 1 && std::holds_alternative<tactical::BattleCheatPayload>(others.front().payload)
            && std::get<tactical::BattleCheatPayload>(others.front().payload)
                == tactical::BattleCheatPayload{tactical::BattleCheatKind::grant_credits, 2, static_cast<tactical::TypeId>(100 * Fixed::scale)},
            "money for another faction is one debug grant under the typist's key: " + last_line(session));

        // #10794: in multiplayer the reveal is this screen's alone: it reaches the link and nothing is queued for the battle.
        link.multiplayer = link.local_permitted = true;
        session.execute("reveal", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_REVEAL_LOCAL_ON", "multiplayer reveal is local: " + last_line(session));
        session.execute("fow off me", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_REVEAL_LOCAL_OFF" && link.reveals == std::vector<bool>({true, false}),
            "off restores this screen: " + last_line(session));
        session.execute("reveal p2", host);
        check(link.reveals.size() == 2 && link.scheduler.take(link.scheduler.open_tick()).empty(), "another faction's fog is not lifted and nothing is queued");
        // A land battle queues no cheats in multiplayer, but the screen-only reveal still follows the host's switch.
        link.permitted = false;
        session.execute("reveal", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_REVEAL_LOCAL_ON" && link.reveals.size() == 3, "land reveal: " + last_line(session));
        // Without the host's permission: refused as before.
        link.local_permitted = false;
        session.execute("reveal", host);
        check(link.reveals.size() == 3 && link.scheduler.take(link.scheduler.open_tick()).empty(), "no permission, no reveal");
        link.permitted = true;
        link.multiplayer = false;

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
    // #9969: a refusal says why. A faction that takes no orders and a faction word the battle does not know each get their own
    // reason, never a bare "invalid argument".
    {
        Link link;
        Host host(link);
        Session session;
        for (const char* line : {"cash 500 5", "cash 500 Hostile", "cash 500 Neutral"}) {
            session.execute(line, host);
            check(last_line(session) == "TEXT_EAWR_CONSOLE_ERROR_FACTION: p1 FACTION_A (human, team 0), p2 FACTION_B (human, team 0)" && link.scheduler.pending() == 0,
                std::string(line) + " names the factions the battle has: " + last_line(session));
        }
        link.second_commandable = false;
        session.execute("cash 500 FACTION_B", host);
        check(last_line(session) == "TEXT_EAWR_CONSOLE_ERROR_FACTION_PASSIVE: FACTION_B (p2)" && link.scheduler.pending() == 0,
            "money for a faction that takes no orders says so: " + last_line(session));
        link.second_commandable = true;
        // The line says Sent when it queued; the battle's later refusal shows as its own line with the reason.
        session.execute("cash 50", host);
        check(last_line(session).rfind("TEXT_EAWR_CONSOLE_QUEUED", 0) == 0 && link.scheduler.pending() == 1, "a queued command says it was sent");
        check(!session.poll(host), "nothing to report while the battle has not refused anything");
        link.late_refusals = {"cheats are not permitted in this game"};
        check(session.poll(host), "a late refusal is reported");
        check(last_line(session) == "TEXT_EAWR_CONSOLE_NOT_APPLIED cheats are not permitted in this game", "the late refusal says why: " + last_line(session));
        check(!session.poll(host), "a refusal is reported once");
    }
    // Money to ANY player and the balance listing (owner 12-09): teammates and enemies, human and AI, positive and negative, one order
    // under the typist's own key; every list labels a slot `pN Name (human|AI, team N)`.
    {
        struct Sequences final : SequenceSource { std::uint64_t next(tactical::PlayerId) override { return ++count; } std::uint64_t count{}; };
        Sequences sequences;
        BattleFacts facts;
        facts.me = 1;
        facts.permitted = true;
        facts.sequences = &sequences;
        facts.players = {{1, "Empire", true, "", 1, false, 1000}, {2, "Rebel", true, "", 2, true, 2500}, {3, "Empire", true, "", 1, false, 40},
            {4, "Neutral", false, "", 0, false, -1}};
        const auto grant = [](const BattleResult& result) {
            return result.commands.size() == 1 && result.commands.front().debug && result.commands.front().key.player_id == 1
                    && std::holds_alternative<tactical::BattleCheatPayload>(result.commands.front().payload)
                ? std::get<tactical::BattleCheatPayload>(result.commands.front().payload) : tactical::BattleCheatPayload{tactical::BattleCheatKind::remove_type, 99, 99};
        };
        const auto amount = [](const std::int64_t whole) { return static_cast<tactical::TypeId>(whole * Fixed::scale); };
        using Kind = tactical::BattleCheatKind;
        check(grant(execute_battle_line("money 5000 p2", facts)) == tactical::BattleCheatPayload{Kind::grant_credits, 2, amount(5000)}, "money reaches an AI enemy by pN");
        check(grant(execute_battle_line("cash 70 3", facts)) == tactical::BattleCheatPayload{Kind::grant_credits, 3, amount(70)}, "money reaches a teammate by slot number");
        check(grant(execute_battle_line("$ 9 rebel", facts)) == tactical::BattleCheatPayload{Kind::grant_credits, 2, amount(9)}, "money reaches a slot by an unambiguous faction name");
        check(grant(execute_battle_line("money -300 p2", facts)) == tactical::BattleCheatPayload{Kind::grant_credits, 2, amount(-300)}, "a negative amount takes credits away");
        check(grant(execute_battle_line("money -5", facts)) == tactical::BattleCheatPayload{Kind::grant_credits, 1, amount(-5)}, "a negative amount for yourself is the same grant");
        const auto own = execute_battle_line("money 5 me", facts);
        check(own.commands.size() == 1 && std::holds_alternative<tactical::CreditGrantPayload>(own.commands.front().payload)
            && own.commands.front().key.player_id == 1, "a positive grant to yourself stays the plain credit grant");
        check(execute_battle_line("money 0 p2", facts).refused && execute_battle_line("money 1000000001 p2", facts).refused
            && execute_battle_line("money -1000000001 p2", facts).refused, "zero and an amount beyond the cap are refused");
        check(execute_battle_line("money 1000000000 p2", facts).commands.size() == 1 && execute_battle_line("money -1000000000 p2", facts).commands.size() == 1,
            "the cap itself is allowed either way");
        const auto passive = execute_battle_line("money 5 p4", facts);
        check(passive.refused && passive.key == "TEXT_EAWR_CONSOLE_ERROR_FACTION_PASSIVE" && passive.text == "Neutral (p4)", "a slot that takes no orders is the one refusal: " + passive.text);
        const auto ambiguous = execute_battle_line("money 5 empire", facts);
        check(ambiguous.refused && ambiguous.text == "p1 Empire (human, team 1), p3 Empire (human, team 1)", "two slots of one faction stay ambiguous, listed by slot: " + ambiguous.text);
        const auto unknown = execute_battle_line("money 5 p9", facts);
        check(unknown.refused, "a slot the battle does not have is refused");
        auto land = facts;
        land.space = false;
        check(grant(execute_battle_line("cash -5 p2", land)) == tactical::BattleCheatPayload{Kind::grant_credits, 2, amount(-5)}
            && execute_battle_line("$ 5", land).commands.size() == 1, "land uses the same targeted and own credit orders");
        for (const char* line : {"money 0", "money 1000000001", "money 5 p4", "complete p4", "complete p9"})
            check(execute_battle_line(line, land).refused, std::string(line) + " is invalid on land");
        land.permitted = false;
        for (const char* line : {"money 5", "$ 5 p2", "bal", "credits p2", "complete", "fow", "endbattle p1", "endgame p2", "spawn TYPE", "kill 10"})
            check(execute_battle_line(line, land).refused, std::string(line) + " needs land debug permission");
        // The other player-targeting commands accept any slot too (the inventory in docs/console-guide.md).
        for (const char* line : {"spawn TYPE 1 p2", "reveal p2", "victory p3", "endbattle p2"}) {
            auto typed = facts;
            typed.types = {{1, "TYPE", true}};
            typed.cursor = eawr::sim::math::Vec3{};
            const auto result = execute_battle_line(line, typed);
            check(!result.refused && result.commands.size() == 1, std::string(line) + " takes another slot: " + result.key + " " + result.text);
        }
        for (const char* line : {"spawn TYPE 1 p4", "victory p4", "endbattle p4"}) {
            auto typed = facts;
            typed.types = {{1, "TYPE", true}};
            typed.cursor = eawr::sim::math::Vec3{};
            const auto result = execute_battle_line(line, typed);
            check(result.refused && result.key == "TEXT_EAWR_CONSOLE_ERROR_FACTION_PASSIVE", std::string(line) + " says a passive slot takes no orders: " + result.key);
        }
        // balance: every player, never a passive slot unless asked, nothing sent.
        const auto all = execute_battle_line("balance", facts);
        check(!all.refused && all.commands.empty() && all.listing == "p1 Empire (human, team 1): 1000 credits\np2 Rebel (AI, team 2): 2500 credits\np3 Empire (human, team 1): 40 credits",
            "balance lists every player: " + all.listing);
        check(execute_battle_line("bal p2", facts).listing == "p2 Rebel (AI, team 2): 2500 credits" && execute_battle_line("credits 3", facts).listing == "p3 Empire (human, team 1): 40 credits",
            "balance takes one player, and both aliases");
        check(execute_battle_line("balance p4", facts).listing == "p4 Neutral (passive): ? credits", "a slot asked for by name is listed even without a ledger");
        auto locked = facts;
        locked.permitted = false;
        check(execute_battle_line("balance", locked).refused, "balance shows other players' money only where cheats are permitted");
        const auto names = BattleNames(facts).names(ArgumentType::faction);
        const auto label = [&](const std::uint64_t slot) {
            for (const auto& name : names) if (name.id == slot && name.name != "me") return name.display;
            return std::string{};
        };
        check(label(2) == "p2 Rebel (AI, team 2)" && label(3) == "p3 Empire (human, team 1)", "the suggestions carry slot, team and human or AI: " + label(2));
    }
    // Typed land commands go through the overlay, battle attachment and local scheduler.
    {
        Link link;
        link.space = false;
        Host host(link);
        Session session;
        const auto decide = [&](const char* line, tactical::PlayerId winner) {
            session.execute(line, host);
            const auto orders = link.scheduler.take(link.scheduler.open_tick());
            check(orders.size() == 1 && orders.front().debug && orders.front().units.empty()
                && orders.front().key.player_id == 1 && std::holds_alternative<tactical::BattleCheatPayload>(orders.front().payload)
                && std::get<tactical::BattleCheatPayload>(orders.front().payload)
                    == tactical::BattleCheatPayload{tactical::BattleCheatKind::end_battle, winner, 0},
                std::string(line) + " schedules the winner under the local key");
        };
        decide("endbattle p1", 1);
        decide("endbattle p2", 2);
        decide("endgame p2", 2);
        decide("endbattle", 1);
        session.execute("endbattle p9", host);
        check(last_line(session).find("TEXT_EAWR_CONSOLE_ERROR_FACTION") != std::string::npos
            && link.scheduler.take(link.scheduler.open_tick()).empty(), "an absent land winner queues nothing");
        link.second_commandable = false;
        session.execute("endbattle p2", host);
        check(last_line(session).find("TEXT_EAWR_CONSOLE_ERROR_FACTION_PASSIVE") != std::string::npos
            && link.scheduler.take(link.scheduler.open_tick()).empty(), "a passive land winner queues nothing");
        link.running = false;
        session.execute("endbattle p1", host);
        check(!host.cheats().permitted && host.mode_commands().empty() && link.scheduler.take(link.scheduler.open_tick()).empty(),
            "loading and results do not take a land decision");
    }
    // #12420: `collision` and `navmesh` switch what this screen draws. They queue nothing.
    {
        Link link;
        Host host(link);
        Session session;
        const auto draws = [&](const char* line, const CollisionDraw& wanted, const std::string& said) {
            session.execute(line, host);
            check(link.collision == wanted && last_line(session) == said, std::string(line) + ": " + last_line(session));
        };
        check(!link.collision.any(), "a battle starts with no collision shapes drawn");
        draws("collision", {true, true, true}, "TEXT_EAWR_CONSOLE_COLLISION_ON hull, route, parking");
        draws("collision parking", {true, true, false}, "TEXT_EAWR_CONSOLE_COLLISION_ON hull, route");
        draws("collision hull off", {false, true, false}, "TEXT_EAWR_CONSOLE_COLLISION_ON route");
        draws("collision on parking", {false, true, true}, "TEXT_EAWR_CONSOLE_COLLISION_ON route, parking");
        draws("collision", {false, false, false}, "TEXT_EAWR_CONSOLE_COLLISION_OFF");
        draws("collision on", {true, true, true}, "TEXT_EAWR_CONSOLE_COLLISION_ON hull, route, parking");
        draws("collision off", {false, false, false}, "TEXT_EAWR_CONSOLE_COLLISION_OFF");
        for (const char* line : {"collision box", "collision hull route", "collision on off", "collision hull on on"})
            draws(line, {false, false, false}, std::string_view(line) == "collision hull on on" ? "TEXT_EAWR_CONSOLE_ERROR_ARGUMENT"
                : "TEXT_EAWR_CONSOLE_ERROR_ARGUMENT: hull, route, parking");
        session.execute("navmesh", host);
        check(!link.navmesh.shown && last_line(session) == "TEXT_EAWR_CONSOLE_ERROR_CONTEXT", "space has no navmesh: " + last_line(session));

        link.space = false;
        const auto nav = [&](const char* line, const NavmeshDraw& wanted, const std::string& said) {
            session.execute(line, host);
            check(link.navmesh == wanted && last_line(session) == said, std::string(line) + ": " + last_line(session));
        };
        const NavmeshDraw follow{.shown = true, .follow = true, .unit = 0, .layer = "", .radius = {}};
        const auto unit = [](const eawr::sim::EntityId id) { return NavmeshDraw{.shown = true, .follow = false, .unit = id, .layer = "", .radius = {}}; };
        const auto layer = [](const char* name, const Fixed radius = {}) {
            return NavmeshDraw{.shown = true, .follow = false, .unit = 0, .layer = name, .radius = radius};
        };
        // The plain command is a switch that follows the last selected unit; `on` and `off` are the same switch.
        nav("navmesh", follow, "TEXT_EAWR_CONSOLE_NAVMESH_FOLLOW LayerB / Other");
        nav("navmesh", {}, "TEXT_EAWR_CONSOLE_NAVMESH_OFF");
        nav("navmesh on", follow, "TEXT_EAWR_CONSOLE_NAVMESH_FOLLOW LayerB / Other");
        nav("navmesh off", {}, "TEXT_EAWR_CONSOLE_NAVMESH_OFF");
        // The other forms stay on what they name; the plain command switches them off too.
        nav("navmesh layerb 12.5", layer("LayerB", Fixed::from_raw(25 * Fixed::scale / 2)), "TEXT_EAWR_CONSOLE_NAVMESH_ON LayerB");
        nav("navmesh oth", layer("Other"), "TEXT_EAWR_CONSOLE_NAVMESH_ON Other");
        nav("navmesh", {}, "TEXT_EAWR_CONSOLE_NAVMESH_OFF");
        nav("navmesh sel", unit(10), "TEXT_EAWR_CONSOLE_NAVMESH_ON 10, LayerB / Other");
        link.selection = {10, 20};
        nav("navmesh sel", unit(20), "TEXT_EAWR_CONSOLE_NAVMESH_ON 20, LayerB / Other");
        const auto kept = link.navmesh;
        nav("navmesh layer", kept, "TEXT_EAWR_CONSOLE_ERROR_ARGUMENT: LayerA, LayerB, Other");
        for (const char* line : {"navmesh other -1", "navmesh other 1001", "navmesh sel 5", "navmesh on 5", "navmesh off 5", "navmesh other 1 2"})
            nav(line, kept, "TEXT_EAWR_CONSOLE_ERROR_ARGUMENT");
        link.selection.clear();
        nav("navmesh sel", kept, "TEXT_EAWR_CONSOLE_ERROR_NO_SELECTION");
        nav("navmesh on", follow, "TEXT_EAWR_CONSOLE_NAVMESH_FOLLOW LayerB / Other");
        nav("navmesh off", {}, "TEXT_EAWR_CONSOLE_NAVMESH_OFF");
        // Never a class of its own choosing (#12767): with no unit selected yet it says so.
        link.ever_selected = false;
        nav("navmesh", follow, "TEXT_EAWR_CONSOLE_NAVMESH_SELECT");
        nav("navmesh", {}, "TEXT_EAWR_CONSOLE_NAVMESH_OFF");
        check(link.scheduler.pending() == 0, "the debug draws queue nothing for the battle");
        link.permitted = false;
        nav("navmesh on", {}, "TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
        draws("collision on", {false, false, false}, "TEXT_EAWR_CONSOLE_ERROR_CONTEXT");
    }
    // No battle taking commands (loading, results, a replay): no battle commands, cheats not permitted.
    {
        Link link;
        link.running = false;
        Host host(link);
        Session session;
        check(!host.cheats().permitted && host.mode_commands().empty() && !offers(session, host, "money"), "no battle, no battle commands");
    }
    // Display names: the faction rows read `N Name`, the unit types show the mod's name beside the id, and the echoes name both.
    {
        struct Sequences final : SequenceSource { std::uint64_t next(tactical::PlayerId) override { return count++; } std::uint64_t count{}; };
        Sequences sequences;
        BattleFacts facts;
        facts.me = 1;
        facts.unnamed_label = "Unused slot";
        facts.players = {{1, "Empire", true, "Galactic Empire"}, {2, "Rebel", true, "Rebel Alliance"}, {7, "Underworld", false, "Underworld"},
            {8, "", false, ""}};
        facts.types = {{1, "TYPE_A", true, true, "Star Destroyer"}, {2, "TYPE_B", true, true, "Star Dreadnought"}, {3, "TYPE_C", true, true, "Corvette"}};
        facts.units = {{10, "TYPE_A", "Star Destroyer", 1, 80}, {11, "TYPE_A", "Star Destroyer", 1, 100}, {12, "TYPE_C", "", 2, -1}};
        facts.selection = {10, 11, 12};
        facts.cursor = eawr::sim::math::Vec3{Fixed::from_raw(100 * Fixed::scale), Fixed::from_raw(200 * Fixed::scale), Fixed{}};
        facts.permitted = true;
        facts.sequences = &sequences;
        const BattleNames names(facts);
        const auto factions = names.names(ArgumentType::faction);
        const auto row = [&](const std::uint64_t slot) {
            for (const auto& name : factions) if (name.id == slot && name.name != "me") return name.display;
            return std::string{};
        };
        check(row(1) == "p1 Galactic Empire (human, team 0)" && row(2) == "p2 Rebel Alliance (human, team 0)" && row(7) == "p7 Underworld (passive)",
            "each slot's suggestion row reads `pN Name (who, team)`: " + row(1));
        check(row(8) == "p8 Unused slot (passive)", "a slot with no faction carries the host's label, never a bare number: " + row(8));
        // The slot number, pN, the whole name and a unique prefix (any case) all resolve; an ambiguous one is refused with matches.
        for (const char* spelling : {"7", "p7", "Underworld", "under", "UNDER"}) {
            const auto result = execute_battle_line(std::string("reveal ") + spelling, facts);
            check(!result.refused && result.commands.size() == 1, std::string("reveal takes ") + spelling);
        }
        check(execute_battle_line("reveal me", facts).commands.size() == 1, "me still names the local player");
        auto crowded = facts;
        crowded.players.push_back({9, "Underworld2", true, "Underworld Remnant"});
        const auto ambiguous = execute_battle_line("reveal under", crowded);
        check(ambiguous.refused && ambiguous.text.find("Underworld Remnant") != std::string::npos, "an ambiguous prefix is refused with its matches: " + ambiguous.text);
        // Two slots of one faction (a 2v2 with two Empires): the whole name is ambiguous and lists both slots; the slot number picks one.
        auto twin = facts;
        twin.players[0].display = "Empire";
        twin.players.push_back({3, "Empire", true, "Empire"});
        const auto twins = execute_battle_line("reveal empire", twin);
        check(twins.refused && twins.text.find("1 Empire") != std::string::npos && twins.text.find("3 Empire") != std::string::npos,
            "a whole name two slots share is refused with both slots: " + twins.text);
        check(execute_battle_line("reveal 3", twin).commands.size() == 1, "the slot number still picks one of two same-named slots");
        const auto money = execute_battle_line("money 100 Rebel", facts);
        check(!money.refused && money.commands.size() == 1, "money takes a faction name");
        // Unit types: the id, a unique display prefix (any case) and the id substring work; two names sharing a prefix are refused.
        // Owner 12-22: the original creates nothing for a type without a model (its variant base is missing, say), so no
        // invisible unit joins the battle and no order number is spent.
        auto bare = facts;
        bare.types[2].creatable = bare.types[2].drawable = false;
        const auto unmodelled = execute_battle_line("spawn TYPE_C 2", bare);
        check(unmodelled.refused && unmodelled.commands.empty() && unmodelled.key == "TEXT_EAWR_CONSOLE_SPAWN_NO_MODEL"
                && unmodelled.text == "TYPE_C",
            "a type without a model spawns nothing and says why: " + unmodelled.key);
        check(!execute_battle_line("spawn TYPE_A", bare).refused, "a type with a model still spawns");
        // RCC-031b: a variant whose base is missing but whose own model is there spawns, undrawn in ours.
        auto undrawn = facts;
        undrawn.types[2].drawable = false;
        check(execute_battle_line("spawn TYPE_C 2", undrawn).commands.size() == 2, "a type that cannot be drawn but has a model still spawns");
        const auto by_name = execute_battle_line("spawn corv", facts);
        check(!by_name.refused && by_name.commands.size() == 1
            && std::get<tactical::ScriptCreateObjectPayload>(by_name.commands.front().payload).type == 3, "spawn takes a unique display-name prefix");
        check(!execute_battle_line("spawn TYPE_B", facts).refused, "spawn still takes the type id");
        const auto shared = execute_battle_line("spawn star", facts);
        check(shared.refused && shared.text.find("Star Destroyer") != std::string::npos && shared.text.find("Star Dreadnought") != std::string::npos,
            "a prefix two names share is refused, listing both: " + shared.text);
        const auto types = names.names(ArgumentType::type);
        check(!types.empty() && types.front().name == "TYPE_A" && types.front().display == "Star Destroyer", "the suggestion carries the display name beside the id");
        const auto found = complete("dread", types);
        check(found.size() == 1 && found.front().name == "TYPE_B", "the live completion finds a type by its display name");

        // Unit ids: `id Name (Faction)` in the suggestions, the selection listed, and `kill` naming every unit it takes.
        const auto unit_rows = names.names(ArgumentType::unit);
        check(unit_rows.size() == 3 && unit_rows[0].name == "10" && unit_rows[0].display == "Star Destroyer (Galactic Empire)"
            && unit_rows[2].display == "TYPE_C (Rebel Alliance)", "unit suggestions read `id Name (Faction)`: " + (unit_rows.empty() ? std::string{} : unit_rows[0].display));
        const auto listed = execute_battle_line("selected", facts);
        check(!listed.refused && listed.listing == "10 Star Destroyer (Galactic Empire) 80%\n11 Star Destroyer (Galactic Empire) 100%\n12 TYPE_C (Rebel Alliance)",
            "selected lists id, name, faction and health: " + listed.listing);
        auto none_selected = facts;
        none_selected.selection.clear();
        check(execute_battle_line("selected", none_selected).refused, "selected with nothing selected says so");
        // Bare `kill` is `kill sel`: with nothing selected it says so; an unknown id says what is valid (owner 12-02).
        const auto nothing = execute_battle_line("kill", none_selected);
        check(nothing.refused && nothing.key == "TEXT_EAWR_CONSOLE_ERROR_NO_SELECTION", "bare kill with nothing selected: " + nothing.key);
        const auto unknown = execute_battle_line("kill 99", facts);
        check(unknown.refused && unknown.key == "TEXT_EAWR_CONSOLE_ERROR_TARGET", "kill with an unknown id names the valid targets: " + unknown.key);
        const auto one = execute_battle_line("kill 11", facts);
        check(!one.refused && one.commands.size() == 1 && one.commands.front().units.size() == 1, "kill <id> takes that one unit");
        check(execute_battle_line("kill sel", facts).commands.front().units.size() == 3, "kill sel takes every selected unit");
        const auto all = execute_battle_line("kill", facts);
        check(!all.refused && all.commands.size() == 1 && all.commands.front().units.size() == 3, "kill takes every selected unit in one command");

        // #13483: `heal` names its targets like `kill`, in space and on land, as one journalled order.
        for (const bool space : {true, false}) {
            auto where = facts;
            where.space = space;
            for (const char* line : {"heal", "heal sel", "heal 11"}) {
                const auto healed = execute_battle_line(line, where);
                check(!healed.refused && healed.commands.size() == 1 && healed.commands.front().debug && healed.commands.front().key.player_id == where.me
                        && healed.commands.front().payload == tactical::CommandPayload{tactical::BattleCheatPayload{tactical::BattleCheatKind::heal, 0, 0}}
                        && healed.commands.front().units.size() == (std::string_view(line) == "heal 11" ? 1U : 3U),
                    std::string(line) + " is one heal order for its targets: " + healed.key);
            }
            check(execute_battle_line("heal 99", where).refused, "heal refuses an unknown id");
            where.selection.clear();
            check(execute_battle_line("heal", where).key == "TEXT_EAWR_CONSOLE_ERROR_NO_SELECTION", "bare heal with nothing selected says so");
            where.permitted = false;
            check(execute_battle_line("heal 11", where).refused, "heal needs permission");
        }
        // The echoes through the console: `Name (pN)` and the unit's name.
        struct EchoLink final : BattleLink {
            EchoLink(const BattleFacts& value, Sequences& seq) : lent(value), seq_(seq) {}
            bool facts(BattleFacts& out) override { out = lent; out.sequences = &seq_; return true; }
            bool submit(std::vector<tactical::PlayerCommand>) override { return true; }
            bool set_speed(std::uint32_t) override { return true; }
            bool cheats_used() const override { return false; }
            BattleFacts lent;
            Sequences& seq_;
        } echo_link(facts, sequences);
        struct EchoHost final : ConsoleHost {
            explicit EchoHost(BattleLink& link) : battle(link) {}
            BattleConsole battle;
            Context context() const override { return Context::skirmish; }
            const NameIndex& names() const override { return battle.names(); }
            std::string text(const std::string_view key) const override { return std::string(key); }
            std::optional<bool> set_perf_overlay(std::optional<bool>) override { return std::nullopt; }
            std::string version() const override { return "test"; }
            bool game_active() const override { return true; }
            CheatStatus cheats() const override { return battle.cheats(); }
            bool multiplayer() const override { return false; }
            bool host_cheats() const override { return false; }
            const std::vector<Command>& mode_commands() const override { return battle.commands(); }
            ModeOutcome run_mode_command(const std::string_view line) override { return battle.run(line, *this); }
        } echo_host(echo_link);
        Session echo_session;
        echo_session.execute("spawn corv 2 rebel", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED spawn 2 Corvette (TYPE_C) Rebel Alliance (p2)", "spawn echoes the unit and the faction by name: " + last_line(echo_session));
        echo_link.lent.types[2].drawable = false;
        echo_session.execute("spawn corv 2 rebel", echo_host);
        check(last_line(echo_session).find("TEXT_EAWR_CONSOLE_SPAWN_NOT_DRAWN TYPE_C") != std::string::npos, "a spawn that cannot be drawn says so: " + last_line(echo_session));
        echo_link.lent.types[2].drawable = true;
        echo_session.execute("reveal 8", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED reveal Unused slot (p8)", "an unnamed slot echoes the host's label: " + last_line(echo_session));
        echo_session.execute("kill", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED kill 3 units: 10 Star Destroyer (Galactic Empire), 11 Star Destroyer (Galactic Empire), 12 TYPE_C (Rebel Alliance)",
            "kill names the units it took: " + last_line(echo_session));
        echo_session.execute("kill 12", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED kill 12 TYPE_C (Rebel Alliance)", "kill by id names the unit: " + last_line(echo_session));
        echo_session.execute("heal 12", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED heal 12 TYPE_C (Rebel Alliance)", "heal names the unit: " + last_line(echo_session));
        echo_session.execute("selected", echo_host);
        check(last_line(echo_session).find("12 TYPE_C (Rebel Alliance)") != std::string::npos, "selected prints through the console: " + last_line(echo_session));

        // Retail batch B, the battle verbs that need the session: each is one journalled debug command with no unit list.
        const auto cheat_of = [](const BattleResult& result) {
            return result.commands.size() == 1 && result.commands.front().debug && result.commands.front().units.empty()
                && std::holds_alternative<tactical::BattleCheatPayload>(result.commands.front().payload)
                ? std::get<tactical::BattleCheatPayload>(result.commands.front().payload) : tactical::BattleCheatPayload{tactical::BattleCheatKind::remove_type, 99, 99};
        };
        const auto flip = execute_battle_line("damage", facts);
        check(!flip.refused && cheat_of(flip).kind == tactical::BattleCheatKind::objects_damaged && cheat_of(flip).value == tactical::battle_cheat_flip,
            "damage with no word asks the session to flip its own state");
        check(cheat_of(execute_battle_line("damage", facts)).value == tactical::battle_cheat_flip, "the flip never depends on a state the console read");
        check(cheat_of(execute_battle_line("damage on", facts)).value == 1 && cheat_of(execute_battle_line("damage off", facts)).value == 0, "damage takes on and off");
        check(cheat_of(execute_battle_line("ObjectsDamaged off", facts)).value == 0 && execute_battle_line("objectsdamaged", facts).commands.size() == 1, "ObjectsDamaged is the retail name of damage");
        check(!execute_battle_line("damage maybe", facts).commands.size() && execute_battle_line("damage maybe", facts).refused, "damage refuses a word that is no state");
        const auto hold = execute_battle_line("ceasefire", facts);
        check(!hold.refused && cheat_of(hold).kind == tactical::BattleCheatKind::cease_fire && cheat_of(hold).value == tactical::battle_cheat_flip, "ceasefire with no word asks the session to flip its own state");
        check(cheat_of(execute_battle_line("CeaseFire", facts)).value == tactical::battle_cheat_flip && cheat_of(execute_battle_line("ceasefire on", facts)).value == 1,
            "CeaseFire is the retail name; an explicit word keeps working");
        // #13443, #13444: the typist's own standing switches take the same words and never name a player.
        for (const auto& [word, kind] : {std::pair{"recharge", tactical::BattleCheatKind::instant_recharge},
                 std::pair{"instantbuild", tactical::BattleCheatKind::instant_build}}) {
            const std::string name = word;
            for (const bool space : {true, false}) {
                auto where = facts;
                where.space = space;
                check(cheat_of(execute_battle_line(name, where)) == tactical::BattleCheatPayload{kind, tactical::battle_cheat_flip, 0}
                        && cheat_of(execute_battle_line(name + " on", where)) == tactical::BattleCheatPayload{kind, 1, 0}
                        && cheat_of(execute_battle_line(name + " off", where)) == tactical::BattleCheatPayload{kind, 0, 0}
                        && execute_battle_line(name, where).commands.front().key.player_id == facts.me,
                    name + " flips, sets and clears the typist's own switch");
                check(execute_battle_line(name + " p2", where).refused && execute_battle_line(name + " on p2", where).refused,
                    name + " takes no player");
                where.permitted = false;
                check(execute_battle_line(name, where).refused && execute_battle_line(name, where).commands.empty(), name + " needs permission");
            }
        }
        const auto won = execute_battle_line("victory rebel", facts);
        check(!won.refused && cheat_of(won).kind == tactical::BattleCheatKind::victory && cheat_of(won).value == 2, "victory names the winning faction");
        check(execute_battle_line("Victory 2", facts).commands.size() == 1, "Victory is the retail name");
        check(execute_battle_line("victory", facts).refused, "victory needs a faction");
        check(execute_battle_line("victory 7", facts).refused && execute_battle_line("victory 8", facts).refused, "victory takes a playing faction only");
        const auto ended = execute_battle_line("endbattle", facts);
        check(!ended.refused && cheat_of(ended).kind == tactical::BattleCheatKind::end_battle && cheat_of(ended).value == 1, "endbattle defaults to the local player");
        check(cheat_of(execute_battle_line("endgame p2", facts)).value == 2, "endgame is the retail name and takes the faction");
        const auto removed = execute_battle_line("remove corv", facts);
        check(!removed.refused && cheat_of(removed).kind == tactical::BattleCheatKind::remove_type && cheat_of(removed).type == 3 && cheat_of(removed).value == 0,
            "remove carries the type, not a unit");
        check(execute_battle_line("removeunit TYPE_B", facts).commands.size() == 1, "removeunit is the retail name");
        check(execute_battle_line("remove star", facts).refused && execute_battle_line("remove", facts).refused && execute_battle_line("remove nothing", facts).refused,
            "remove refuses an ambiguous, a missing and an unknown type");
        // #9996: `complete` finishes a player's queues; the player is optional (you) and any playing faction can be named.
        const auto finished = execute_battle_line("complete", facts);
        check(!finished.refused && cheat_of(finished).kind == tactical::BattleCheatKind::complete && cheat_of(finished).value == 1 && cheat_of(finished).type == 0,
            "complete with no word completes the local player's queues");
        check(cheat_of(execute_battle_line("complete rebel", facts)).value == 2 && cheat_of(execute_battle_line("Complete p2", facts)).value == 2
                && cheat_of(execute_battle_line("complete 1", facts)).value == 1 && cheat_of(execute_battle_line("complete me", facts)).value == 1,
            "complete takes a faction by name, p<N>, number or me");
        check(execute_battle_line("complete 7", facts).refused && execute_battle_line("complete 7", facts).key == "TEXT_EAWR_CONSOLE_ERROR_FACTION_PASSIVE"
                && execute_battle_line("complete 9", facts).refused && execute_battle_line("complete p1 p2", facts).refused,
            "complete refuses a faction that takes no orders, an unknown one and a second word");
        auto locked = facts;
        locked.permitted = false;
        check(execute_battle_line("complete", locked).refused && execute_battle_line("complete", locked).key == "TEXT_EAWR_CONSOLE_ERROR_CONTEXT"
                && execute_battle_line("complete", locked).commands.empty(), "complete is refused where the battle does not permit cheats, like the others");
        auto land = facts;
        land.space = false;
        check(cheat_of(execute_battle_line("complete", land)).value == 1
                && cheat_of(execute_battle_line("complete p2", land)) == tactical::BattleCheatPayload{tactical::BattleCheatKind::complete, 2, 0},
            "land complete defaults to self and can name another player");
        check(cheat_of(execute_battle_line("ObjectsDamaged off", land)) == tactical::BattleCheatPayload{tactical::BattleCheatKind::objects_damaged, 0, 0}
                && cheat_of(execute_battle_line("CeaseFire", land)) == tactical::BattleCheatPayload{tactical::BattleCheatKind::cease_fire, tactical::battle_cheat_flip, 0},
            "land switches use the same unitless debug commands and aliases");
        locked.space = false;
        check(execute_battle_line("damage", locked).refused && execute_battle_line("ceasefire on", locked).refused
                && execute_battle_line("ceasefire maybe", land).refused, "land switches need permission and a valid state");
        check(execute_battle_line("spawn corv", land).commands.size() == 1, "land offers a mounted company by display prefix");
        // RCC-016 on land: the same one damage order as in space, for the selection or a named unit.
        for (const char* line : {"kill", "destroy sel", "kill 11"}) {
            const auto killed = execute_battle_line(line, land);
            const auto* damage = killed.commands.size() == 1 ? std::get_if<tactical::DamagePayload>(&killed.commands.front().payload) : nullptr;
            check(!killed.refused && damage && damage->amount == Fixed::from_raw(16 * tactical::max_hull_health * Fixed::scale)
                    && killed.commands.front().debug && killed.commands.front().key.player_id == land.me
                    && killed.commands.front().units.size() == (std::string_view(line) == "kill 11" ? 1U : land.selection.size()),
                std::string(line) + " is one lethal order on land: " + killed.key);
        }
        for (const char* line : {"victory p2", "remove corv", "kill -silent", "kill 11 -silent"}) {
            const auto refused = execute_battle_line(line, land);
            check(refused.refused && refused.key == "TEXT_EAWR_CONSOLE_ERROR_CONTEXT" && refused.commands.empty(), std::string(line) + " is refused in a land battle");
        }
        echo_session.execute("damage off", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED damage off", "damage echoes the new state: " + last_line(echo_session));
        echo_session.execute("ceasefire", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED ceasefire toggled", "ceasefire with no word echoes a toggle: " + last_line(echo_session));
        echo_session.execute("recharge", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED recharge toggled", "recharge with no word echoes a toggle: " + last_line(echo_session));
        echo_session.execute("instantbuild on", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED instantbuild on", "instantbuild echoes the new state: " + last_line(echo_session));
        echo_session.execute("victory rebel", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED victory Rebel Alliance (p2)", "victory names the faction: " + last_line(echo_session));
        echo_session.execute("endgame", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED endbattle Galactic Empire (p1)", "endgame names the faction: " + last_line(echo_session));
        echo_session.execute("complete rebel", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED complete Rebel Alliance (p2)", "complete names the faction: " + last_line(echo_session));
        echo_session.execute("complete", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED complete Galactic Empire (p1)", "complete with no word names you: " + last_line(echo_session));
        echo_session.execute("removeunit corv", echo_host);
        check(last_line(echo_session) == "TEXT_EAWR_CONSOLE_QUEUED remove Corvette (TYPE_C)", "remove names the type: " + last_line(echo_session));
    }
    if (failures == 0) std::cout << "console battle attachment: ok\n";
    return failures == 0 ? 0 : 1;
}
