// GameObject.Build on a build pad (#1702, EXP-E01) and the negative Give_Money the mods pay for it
// with (WGA-100). Every overload and refusal, and the money: Build itself never debits (the AI's
// pad execution has its debit flag false, WBP-09), so one started build costs exactly the
// mod's own adjustment (or the TaskForce reservation, WBP-47/48), never both.

#include "foc_ai_contract_fixtures.hpp"
#include "tactical_ai_internal.hpp"
#include "tactical_ai_world.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace foc_contract {

namespace {

namespace t = eawr::sim::tactical;
namespace m = eawr::sim::math;

m::Fixed q(const std::int64_t value) { return m::Fixed::from_integer(value).value(); }

constexpr t::TypeId pad_type = 20, unit_type = 21, uc_menu = 30, uc_other = 31, mine = 40, mine_other = 41;

// One AI player (1) owning pad 1 and a plain ship 2. Its faction menu offers UC 30 only.
struct BuildRig {
    std::optional<t::TacticalSession> session;
    std::shared_ptr<ai::Host> host;
    std::optional<auth::ScriptScheduler> scripts;
    eawr::platform::ThreadWorkerAdapter executor;
    std::uint64_t sequence{};

    // `strategic`: a campaign battle in which the AI keeps this galactic balance (WGA-53); none: a standalone battle.
    static t::EconomyRules economy(const bool human, const std::optional<m::Fixed> strategic = {}) {
        t::EconomyRules rules;
        rules.players = {{1, q(1000), 20, !human}, {3, q(1000), 20}};
        rules.menus = {{pad_type, 100, {{uc_menu, t::BuildKind::structure, t::BuildQueue::units, q(100), 30, 30, 0, true}}, 0, false}};
        rules.pads.neutral = 3;
        rules.pads.capture = {{pad_type, q(100), q(1), {100, 200}, false, true, true}};
        rules.pads.construction = {{uc_menu, mine, q(100), 1, 1}, {uc_other, mine_other, q(100), 1, 1}};
        rules.pads.influence = {{pad_type, false}, {uc_menu, false}, {mine, false}};
        rules.pad_sales = {{mine}};
        rules.campaign = strategic.has_value();
        rules.players.front().strategic_credits = strategic;
        if (strategic)
            for (auto& account : rules.players) account.credit_cap = q(5000);
        return rules;
    }
    static t::DurabilityTable durability() {
        t::DurabilityTable health;
        for (const t::TypeId type : {pad_type, unit_type, uc_menu, uc_other, mine, mine_other}) {
            t::DurabilityProfile profile; profile.type_id = type; profile.max_hull = q(300);
            health.profiles.push_back(profile);
        }
        return health;
    }
    explicit BuildRig(std::size_t workers = 1, std::optional<m::Fixed> strategic = {}, bool human = false) : executor(workers) {
        t::TacticalSetup start;
        start.players = {{1, 1, 100, 1}, {3, 3, 300, 0}};
        start.units = {{1, pad_type, 1}, {2, unit_type, 1}};
        start.units[1].position.x = q(500);
        auto rules = economy(human, strategic);
        if (strategic) {
            start.campaign.emplace().players = rules.players;
            start.first_free_entity_id = 1000;
        }
        auto made = t::TacticalSession::create(start, {}, durability(), {}, {}, {}, {}, {}, std::move(rules));
        expect(made.has_value(), "EXP-E01: the build-pad fixture starts");
        if (!made) return;
        session.emplace(std::move(made).value());
        host = ai::make_tactical_host();
        host->world = &*session;
        for (const auto& [type, name] : {std::pair{pad_type, "PAD"}, {unit_type, "SHIP"}, {uc_menu, "UC_E"}, {uc_other, "UC_X"},
                {mine, "MINE"}, {mine_other, "MINE_X"}}) {
            foc::AiType row; row.type_id = type; row.name = name; host->setup.content.types.push_back(row);
        }
        for (const auto& type : host->setup.content.types) {
            host->types.emplace(type.type_id, &type); host->types_by_name.emplace(type.name, &type);
        }
        host->setup.players = {{1, "EMPIRE", false, !human, ""}, {3, "NEUTRAL", true, false, ""}};
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        refresh();
    }
    void refresh() {
        host->snapshot = session->snapshot();
        host->view = foc::detail::build_view(*session, *host->snapshot, &executor);
        host->clear_barrier_state();
    }
    void step() {
        expect(session->step(executor).has_value(), "EXP-E01: the world steps");
        refresh();
    }
    // Runs `Check(pad, ship, player)` of a fresh script with the globals this class registers.
    std::optional<auth::ServiceReport> run(const std::string& body) {
        auth::ModuleManifest manifest;
        expect(manifest.add("BUILD.LUA", "function Check(pad, ship, player)\n" + body + "\nend\n").has_value(), "EXP-E01: the script loads");
        auth::SessionConfig config;
        config.tick_duration = auth::TickDuration{1, 30};
        auto made = auth::ScriptScheduler::create(std::move(config), std::move(manifest));
        if (!made) { expect(false, "EXP-E01: the scheduler starts"); return std::nullopt; }
        scripts.emplace(std::move(made).value());
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(*scripts, host, errors);
        foc::tactical_ai_detail::register_methods(*scripts, host, errors);
        foc::tactical_ai_detail::register_battle_object_bindings(*scripts, host, errors);
        if (!errors.empty() || !scripts->create_instance(1, "BUILD.LUA").has_value()) {
            expect(false, "EXP-E01: the bindings register");
            return std::nullopt;
        }
        auth::ScriptEvent event;
        event.key = {scripts->completed_tick() + 1, auth::first_simulation_producer, 1, sequence++};
        event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 1}}, auth::Value{auth::Handle{foc::handle_game_object, 2}},
            auth::Value{auth::Handle{foc::handle_player, 1}}};
        expect(scripts->submit_event(std::move(event)).has_value(), "EXP-E01: the call queues");
        auto report = scripts->service(executor);
        if (!report) { expect(false, "EXP-E01: the script service runs: " + report.error().message); return std::nullopt; }
        if (!foc::tactical_ai_detail::resolve_commands(*host, report.value())) {
            expect(false, "EXP-E01: ordered commands resolve"); return std::nullopt;
        }
        return std::move(report).value();
    }
    // "true", "false", "nil" or "other" for a global of the last script.
    std::string kind(const std::string& name) {
        const auto value = scripts->read_global(1, name);
        if (!value || !value.value()) return "nil";
        const auto& data = value.value()->data;
        if (std::holds_alternative<std::monostate>(data)) return "nil";
        if (const bool* flag = std::get_if<bool>(&data)) return *flag ? "true" : "false";
        return "other";
    }
    // Delivers the report's commands to the world through the real translator, then steps once.
    bool deliver(const auth::ServiceReport& report) {
        for (const auto& command : report.commands) {
            auto order = foc::tactical_ai_detail::translate_order(command);
            if (!order) { expect(false, "EXP-E01: the command translates: " + order.error().message); return false; }
            const t::PlayerCommand sent{{session->completed_tick(), order.value().issuer, command.sequence},
                order.value().units, order.value().payload};
            if (!session->submit(sent).has_value()) { expect(false, "EXP-E01: the order submits"); return false; }
        }
        step();
        return true;
    }
    m::Fixed credits() { return session->ledgers().front().credits; }
};

bool refused(const std::optional<auth::ServiceReport>& report) {
    if (!report) return false;
    if (!report->commands.empty()) return false;
    for (const auto& diagnostic : report->diagnostics)
        if (diagnostic.code == auth::codes::script_error) return true;
    return false;
}

void overloads_and_money() {
    // The type by name, in any case: the command is the AI's pad build, no debit follows.
    BuildRig by_name;
    if (!by_name.session) return;
    auto report = by_name.run("result = pad.Build('uc_e')");
    expect(report && report->diagnostics.empty() && by_name.kind("result") == "true" && report->commands.size() == 1
        && report->commands.front().verb == foc::verb_pad_build, "EXP-E01: Build(type name) answers true and starts the pad build");
    if (report && report->commands.size() == 1) {
        const auto order = foc::tactical_ai_detail::translate_order(report->commands.front());
        const auto* payload = order ? std::get_if<t::PadBuildPayload>(&order.value().payload) : nullptr;
        expect(payload && payload->type == uc_menu && order.value().issuer == 1 && order.value().units == std::vector<eawr::sim::EntityId>{1},
            "EXP-E01: the order is the receiver owner's pad build of the named type");
        const auto before = by_name.credits();
        expect(by_name.deliver(*report) && by_name.session->pads().at(1).under_construction != 0,
            "EXP-E01: the existing pad path starts the under-construction child");
        expect(by_name.credits() == before && before == q(1000),
            "EXP-E01/WBP-09: Build itself debits nothing (the AI's pad execution has its debit flag false)");
        // A second Build on the occupied pad is an error and nil.
        auto occupied = by_name.run("result = pad.Build('UC_E')");
        expect(refused(occupied) && by_name.kind("result") == "nil", "EXP-E01: an occupied pad reports an error and answers nil");
        // The mod's own adjustment is then the only charge: -40 (WGA-100), clamped to the balance.
        auto pay = by_name.run("player.Give_Money(-40)");
        expect(pay && pay->diagnostics.empty() && pay->commands.size() == 1 && pay->commands.front().verb == foc::verb_script_debit,
            "WGA-100, #10169: a negative Give_Money is a script debit command (not the AI's reservation debit), not a Lua error");
        expect(pay && by_name.deliver(*pay) && by_name.credits() == q(960), "WGA-100: the debit leaves exactly the adjustment charged once");
        auto drain = by_name.run("player.Give_Money(-5000)");
        expect(drain && drain->diagnostics.empty() && by_name.deliver(*drain) && by_name.credits() == q(0),
            "WGA-100: a debit has no affordability test and floors the balance at zero");
        auto empty = by_name.run("player.Give_Money(-5)");
        expect(empty && empty->diagnostics.empty() && empty->commands.empty(), "WGA-100: a debit of an empty wallet changes nothing");
        auto gift = by_name.run("player.Give_Money(25)");
        expect(gift && gift->diagnostics.empty() && gift->commands.size() == 1 && gift->commands.front().verb == foc::verb_credit_grant,
            "WGA-100: positive Give_Money keeps the credit grant");
        auto zero = by_name.run("player.Give_Money(0)");
        expect(zero && zero->diagnostics.empty() && zero->commands.empty(), "WGA-100: a zero amount is accepted and does nothing");
    }

    // The type by handle, with the optional Boolean.
    BuildRig by_handle;
    if (!by_handle.session) return;
    auto handle_report = by_handle.run("result = pad.Build(Find_Object_Type('UC_E'))");
    expect(handle_report && by_handle.kind("result") == "true" && handle_report->commands.size() == 1,
        "EXP-E01: Build(type handle) answers true");
    for (const auto& [body, expected, commands, label] : {
             std::tuple<const char*, const char*, std::size_t, const char*>{"result = pad.Build('UC_E', true)", "true", 1U, "the checked form accepts a menu type on a free pad"},
             {"result = pad.Build('UC_X', true)", "false", 0U, "the checked form refuses a type outside the owner's menu with false, not an error"},
             {"result = pad.Build('UC_E', false)", "true", 1U, "the unchecked form starts a menu type"}}) {
        BuildRig rig;
        if (!rig.session) return;
        auto run = rig.run(body);
        expect(run && run->diagnostics.empty() && rig.kind("result") == expected && run->commands.size() == commands,
            std::string("EXP-E01: ") + label);
    }
}

// True means the start happens: a start the pad order would reject is an error and nil, never a silent no-start.
void answers_match_the_simulation() {
    for (const char* body : {"result = pad.Build('UC_X', false)", "result = pad.Build('UC_X')"}) {
        BuildRig rig;
        if (!rig.session) return;
        auto run = rig.run(body);
        expect(refused(run) && rig.kind("result") == "nil" && run->commands.empty(),
            "EXP-E01: a type the simulation would reject (not on the owner's menu) is an error and nil even unchecked");
        expect(rig.deliver(*run) && rig.session->pads().at(1).under_construction == 0, "EXP-E01: nothing started");
    }
    // Both calls answer from the completed view; the ordered merge admits one start.
    for (const auto workers : {1U, 8U}) {
    BuildRig twice(workers);
    if (!twice.session) return;
    auto both = twice.run("first = pad.Build('UC_E')\nsecond = pad.Build('UC_E')");
    expect(both && both->commands.size() == 1 && twice.kind("first") == "true" && twice.kind("second") == "true"
        && both->diagnostics.empty(), "EXP-E01: both calls answer true and one same-turn start is admitted");
    expect(both && twice.deliver(*both) && twice.session->pads().at(1).under_construction != 0, "EXP-E01: the one start happens");
    // A new turn starts clean: the same pad is occupied by the real child, not by the stale reservation.
    auto later = twice.run("result = pad.Build('UC_E')");
    expect(refused(later) && twice.kind("result") == "nil", "EXP-E01: the next turn sees the started child");
    }
}

// #12263 (EX-60): the owner may be a human. The start is the AI's: at once, and it charges nothing; the player's own order
// keeps its price, and no seat can send the unpaid form.
void human_owned_pad() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        BuildRig rig(workers, {}, true);
        if (!rig.session) return;
        auto run = rig.run("result = pad.Build('UC_E')");
        expect(run && run->diagnostics.empty() && rig.kind("result") == "true" && run->commands.size() == 1,
            "EX-60: Build on a human player's pad answers true and stages one start");
        if (!run || run->commands.size() != 1) return;
        const auto order = foc::tactical_ai_detail::translate_order(run->commands.front());
        const auto* payload = order ? std::get_if<t::PadBuildPayload>(&order.value().payload) : nullptr;
        expect(payload && payload->type == uc_menu && order.value().issuer == 1
            && !t::human_wire_payload(order.value().payload) && t::human_wire_payload(t::PadBuildPayload{uc_menu}),
            "EX-60: the start is the owner's, in the form no player input can carry");
        expect(order && t::engine_effect(order.value().payload) && !t::engine_effect(t::PadBuildPayload{uc_menu}),
            "EX-60, WGS-P07: a campaign battle keeps the script's start for a human faction, and drops the AI's own");
        expect(rig.deliver(*run) && rig.session->pads().at(1).under_construction != 0 && rig.credits() == q(1000),
            "EX-60: the construction starts with the order and charges nothing");
        for (unsigned frame = 0; frame < 40; ++frame) rig.step();
        expect(rig.session->pads().at(1).constructed != 0, "EX-60: the structure completes");
        const auto record = rig.session->record();
        auto invalid = record;
        for (auto& command : invalid.commands) if (std::holds_alternative<t::PadBuildPayload>(command.payload)) command.debug = true;
        expect(!t::write_replay(invalid), "EX-60: a debug order cannot carry a free start");
        const auto written = t::write_replay(record);
        const auto parsed = written ? t::parse_replay(written.value())
            : eawr::core::Result<t::TacticalReplay>::failure(written.error());
        expect(parsed && parsed.value() == record, "EX-60: the script's start round-trips in the recording");
        if (!parsed) return;
        // The recorded start, without the script, gives the same battle.
        auto again = t::TacticalSession::from_replay(parsed.value(), {}, BuildRig::durability(), {}, {}, {}, {}, {}, BuildRig::economy(true));
        expect(again.has_value(), "EX-60: the recording starts a second battle");
        if (!again) return;
        while (again.value().completed_tick() < rig.session->completed_tick())
            if (!again.value().step(rig.executor)) { expect(false, "EX-60: the replayed battle steps"); return; }
        expect(again.value().state_sha256() == rig.session->state_sha256() && again.value().pads().at(1).constructed != 0
            && again.value().ledgers().front().credits == q(1000), "EX-60: the replayed start gives the same state, free of charge");
    }
    BuildRig ordered(1, {}, true);
    if (!ordered.session) return;
    expect(ordered.session->submit({{0, 1, 0}, {1}, t::PadBuildPayload{uc_menu}}).has_value(), "WBP-09: the player's order submits");
    ordered.step();
    expect(ordered.session->pads().at(1).under_construction != 0 && ordered.credits() == q(900),
        "WBP-10: the player's own order still pays the price");
}

void same_turn_debits_floor_at_zero() {
    BuildRig rig;
    if (!rig.session) return;
    auto run = rig.run("player.Give_Money(-800)\nplayer.Give_Money(-800)\nplayer.Give_Money(-800)");
    expect(run && run->diagnostics.empty() && run->commands.size() == 2,
        "WGA-100: the second debit clamps to what the first left, the third finds an empty wallet");
    expect(run && rig.deliver(*run) && rig.credits() == q(0),
        "WGA-100: two same-turn debits floor the balance at zero and the simulation accepts both");
    // A grant earlier in the turn counts: balance 0, +100 then -500 leaves 0, not 100.
    auto grant_then_debit = rig.run("player.Give_Money(100)\nplayer.Give_Money(-500)");
    expect(grant_then_debit && grant_then_debit->diagnostics.empty() && grant_then_debit->commands.size() == 2,
        "WGA-100: the debit clamps to the balance including the grant queued before it");
    expect(grant_then_debit && rig.deliver(*grant_then_debit) && rig.credits() == q(0),
        "WGA-100: grant then debit in one turn floors at zero");
}

void parallel_wallet_and_turn_grant() {
    for (const auto workers : {1U, 8U}) {
        BuildRig rig(workers);
        if (!rig.session) return;
        auth::ModuleManifest manifest;
        expect(manifest.add("WALLET.LUA", "function Spend(p) p.Give_Money(-800) end\n").has_value(), "wallet script loads");
        auth::SessionConfig config;
        config.tick_duration = auth::TickDuration{1, 30};
        auto made = auth::ScriptScheduler::create(std::move(config), std::move(manifest));
        if (!made) { expect(false, "wallet scheduler starts"); continue; }
        auto scripts = std::move(made).value();
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_methods(scripts, rig.host, errors);
        for (std::uint64_t id = 1; id <= 3; ++id) {
            expect(scripts.create_instance(id, "WALLET.LUA").has_value(), "wallet instance starts");
            auth::ScriptEvent event;
            event.key = {1, auth::first_simulation_producer, id, id};
            event.target = id; event.kind = auth::ScriptEvent::Kind::call; event.name = "Spend";
            event.arguments = {auth::Value{auth::Handle{foc::handle_player, 1}}};
            expect(scripts.submit_event(std::move(event)).has_value(), "wallet call queues");
        }
        auto report = scripts.service(rig.executor);
        expect(report.has_value(), "wallet service succeeds");
        if (!report) continue;
        expect(report.value().commands.size() == 3, "every call stages a debit request");
        for (const auto& command : report.value().commands) {
            expect(command.verb == foc::tactical_ai_detail::pending_debit
                && eawr::script::numeric::to_fixed(std::get<eawr::script::numeric::LuaNumber>(command.arguments[2].data)).value() == q(-800),
                "each partition stages the full requested debit");
        }
        // A grant from object turn routes to the world but does not fund this barrier's shadow.
        auto turn = report.value().commands.front();
        turn.issuer = 0; turn.verb = std::string(foc::tactical_ai_detail::turn_grant);
        turn.arguments[2] = foc::detail::number(eawr::script::numeric::LuaNumber(500));
        report.value().commands.insert(report.value().commands.begin(), std::move(turn));
        expect(foc::tactical_ai_detail::resolve_commands(*rig.host, report.value()).has_value(), "wallet merge succeeds");
        expect(report.value().commands.size() == 3, "turn grant and two clamped debits survive");
        if (report.value().commands.size() == 3) {
            const auto second = std::get<eawr::script::numeric::LuaNumber>(report.value().commands[2].arguments[2].data);
            expect(eawr::script::numeric::to_fixed(second).value() == q(200), "turn grant does not increase barrier balance");
        }
        // An object turn's commands never pass the barrier resolver, so look at what the call itself stages.
        auth::ScriptEvent turn_call;
        turn_call.key = {scripts.completed_tick() + 1, auth::first_simulation_producer, 1, 4};
        turn_call.target = 1; turn_call.kind = auth::ScriptEvent::Kind::call; turn_call.name = "Spend";
        turn_call.arguments = {auth::Value{auth::Handle{foc::handle_player, 1}}};
        expect(scripts.submit_event(std::move(turn_call)).has_value(), "wallet turn call queues");
        rig.host->in_object_turn = true;
        auto staged = scripts.service(rig.executor);
        rig.host->in_object_turn = false;
        expect(staged && staged.value().diagnostics.empty() && staged.value().commands.size() == 1
            && staged.value().commands.front().verb == foc::tactical_ai_detail::pending_debit,
            "SOS-T1: an object-turn debit stages without a script error");
    }
}

void refusals() {
    for (const auto& [body, label] : {
             std::pair<const char*, const char*>{"result = pad.Build()", "no type"},
             {"result = pad.Build('UC_E', true, 1)", "three arguments"},
             {"result = pad.Build('NO_SUCH_TYPE')", "an unknown type name"},
             {"result = pad.Build(5)", "a number for the type"},
             {"result = pad.Build('UC_E', 'yes')", "a non-Boolean flag"},
             {"result = pad.Build('MINE')", "a type without under-construction behavior"},
             {"result = ship.Build('UC_E')", "a receiver without build behavior"}}) {
        BuildRig rig;
        if (!rig.session) return;
        auto run = rig.run(body);
        expect(refused(run) && rig.kind("result") == "nil", std::string("EXP-E01: ") + label + " reports an error and answers nil");
    }
}

bool script_fault(const std::optional<auth::ServiceReport>& report) {
    return report && report->commands.empty() && !report->diagnostics.empty() && !report->removed_instances.empty();
}
bool noted(const std::optional<auth::ServiceReport>& report) {
    return report && report->commands.empty() && report->removed_instances.empty() && report->diagnostics.size() == 1
        && report->diagnostics.front().code == auth::codes::unsupported_api;
}

// WLAI-42: the AI's sale plan takes the pad's contents and sells them.
void sale() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        BuildRig rig(workers);
        if (!rig.session) return;
        auto empty = rig.run("structure = pad.Get_Build_Pad_Contents()\nif structure ~= nil then structure.Sell() end");
        expect(empty && empty->commands.empty() && empty->diagnostics.empty(), "WLAI-42: an empty pad sells nothing");
        auto build = rig.run("pad.Build('UC_E')");
        expect(build && rig.deliver(*build), "WLAI-42: the structure starts");
        expect(noted(rig.run("pad.Get_Build_Pad_Contents().Sell()")), "WBP-30: an unfinished structure has no sale");
        for (int frame = 0; frame < 40 && rig.session->pads().at(1).constructed == 0; ++frame) rig.step();
        const auto built = rig.session->pads().at(1).constructed;
        expect(built != 0, "WLAI-42: the structure is finished");
        const auto before = rig.credits();
        auto sold = rig.run("result = pad.Get_Build_Pad_Contents().Sell()\nafter = true");
        expect(sold && sold->diagnostics.empty() && sold->commands.size() == 1 && sold->commands.front().verb == foc::verb_pad_sell
            && rig.kind("result") == "nil" && rig.kind("after") == "true", "WLAI-42: Sell orders one sale and the script goes on");
        expect(sold && rig.deliver(*sold) && rig.credits() == m::Fixed::from_raw(before.raw() + q(50).raw()),
            "WBP-31: the owner gets half the structure's price");
        expect(rig.session->pads().at(1).constructed == 0 && !rig.session->unit_state(built)
            && rig.session->unit_state(1).has_value(), "WBP-32: the structure is gone and its pad stays free");
        const auto hash = rig.session->state_sha256();
        if (workers == 1) baseline = hash;
        else expect(hash == baseline, "WBP-32: the sale is the same on 1, 2, 4 and 8 workers");
        auto again = rig.run("pad.Build('UC_E')");
        expect(again && rig.deliver(*again) && rig.session->pads().at(1).under_construction != 0, "WBP-32: the pad takes a new structure at once");
    }
    BuildRig rig;
    if (!rig.session) return;
    expect(noted(rig.run("ship.Sell()")), "WBP-30: an object without a tactical sale is noted and stays");
}

// WGA-54: the land funding plan's release from the saved galactic balance.
void campaign_credit_release() {
    BuildRig rig(1, q(300));
    if (!rig.session) return;
    rig.host->setup.domain = t::BattleDomain::land;
    auto some = rig.run("player.Release_Credits_For_Tactical(120)");
    expect(some && some->diagnostics.empty() && some->commands.size() == 1 && rig.deliver(*some) && rig.credits() == q(1120),
        "WGA-54: the asked amount joins the battle account");
    auto more = rig.run("player.Release_Credits_For_Tactical(500)");
    expect(more && rig.deliver(*more) && rig.credits() == q(1300), "WGA-54: a release stops at the saved balance");
    BuildRig all(1, q(300));
    if (!all.session) return;
    all.host->setup.domain = t::BattleDomain::land;
    auto rest = all.run("player.Release_Credits_For_Tactical(-1)");
    expect(rest && all.deliver(*rest) && all.credits() == q(1300), "WGA-54: a negative amount releases all of it");
    expect(noted(all.run("player.Release_Credits_For_Tactical()")), "WGA-54: a call without an amount is accepted and noted");
    expect(script_fault(all.run("player.Release_Credits_For_Tactical(1, 2)")), "WGA-54: two arguments are a script error");
    expect(script_fault(all.run("player.Release_Credits_For_Tactical('all')")), "WGA-54: an amount that is no number is a script error");
    all.host->setup.domain = t::BattleDomain::space;
    expect(script_fault(all.run("player.Release_Credits_For_Tactical(1)")), "WGA-54: a space battle is a script error");
    BuildRig skirmish;
    if (!skirmish.session) return;
    skirmish.host->setup.domain = t::BattleDomain::land;
    expect(script_fault(skirmish.run("player.Release_Credits_For_Tactical(1)")), "WGA-54: an AI without a galactic AI is a script error");
}

} // namespace

void object_build_contracts() {
    overloads_and_money();
    refusals();
    answers_match_the_simulation();
    human_owned_pad();
    same_turn_debits_floor_at_zero();
    parallel_wallet_and_turn_grant();
    sale();
    campaign_credit_release();
    std::cout << "Object Build contracts: " << failures << " failures\n";
}

} // namespace foc_contract
