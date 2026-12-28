#include <array>
#include <thread>
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>
#include "../support/check.hpp"
#include "eawr/core/gc_ai_stats.hpp"
#include "eawr/core/gc_equation_profile.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/core/gc_tick_trace.hpp"
#include "eawr/core/host_probe.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace gp = eawr::gc_profile;
int main() {
    eawr::testing::Checker checker;
    int& failures = checker.failures;
    const auto expect = [&](bool condition, const char* message) {
        checker.check(condition, message, std::cerr, "");
    };
    expect(gp::enabled.load() == gp::requested(), "environment switch is read once at process startup");
    gp::enabled.store(false);
    const auto before = gp::snapshot();
    expect(gp::timed_ai([&] {
        gp::Scope scope(gp::Phase::perception);
        expect(!gp::in_ai && !gp::current, "off path must not install context or timer");
        return 7;
    }) == 7, "off wrapper preserves result");
    const auto after = gp::snapshot();
    for (std::size_t i = 0; i < before.size(); ++i)
        expect(after[i].calls == before[i].calls && after[i].inclusive_ns == before[i].inclusive_ns,
            "disabled scopes cannot record work");
    gp::enabled.store(true);
    try {
        gp::timed_ai([&]() -> int {
            gp::Scope nested(gp::Phase::snapshot_other, gp::Phase::snapshot_ai);
            expect(gp::in_ai, "enabled AI context classifies publications");
            throw std::runtime_error("unwind");
        });
    } catch (const std::runtime_error&) {}
    expect(!gp::in_ai && !gp::current, "exception restores nested context and scopes");
    gp::enabled.store(false);
    const auto measured = gp::difference(after, gp::snapshot());
    expect(measured[static_cast<std::size_t>(gp::Phase::ai_barrier_wall)].calls == 1
        && measured[static_cast<std::size_t>(gp::Phase::snapshot_ai)].calls == 1,
        "enabled nested scopes count both owner and snapshot");
    {
        // #8542: the goal_allocate parts are real phases with their own names; every name is set and unique (a missing initialiser in
        // gp::names would leave an empty string that still compiles).
        std::set<std::string_view> seen;
        bool all_named = true;
        for (const auto name : gp::names) all_named = all_named && !name.empty() && seen.insert(name).second;
        expect(all_named, "every profile phase has a unique non-empty name");
        const std::array<std::pair<gp::Phase, std::string_view>, 6> alloc_parts{{
            {gp::Phase::goal_alloc_validate, "goal_alloc_validate"}, {gp::Phase::goal_alloc_counts, "goal_alloc_counts"},
            {gp::Phase::goal_alloc_like, "goal_alloc_like"}, {gp::Phase::goal_alloc_equation, "goal_alloc_equation"},
            {gp::Phase::goal_alloc_plans, "goal_alloc_plans"}, {gp::Phase::goal_alloc_commit, "goal_alloc_commit"}}};
        for (const auto& [phase, name] : alloc_parts)
            expect(gp::names[static_cast<std::size_t>(phase)] == name, "goal_alloc part name matches its phase");
        expect(gp::names[static_cast<std::size_t>(gp::Phase::prod_refresh)] == "prod_refresh"
            && gp::names[static_cast<std::size_t>(gp::Phase::prod_shared)] == "prod_shared"
            && static_cast<std::size_t>(gp::Phase::prod_shared) < static_cast<std::size_t>(gp::Phase::ai_adopt),
            "producer refresh phases are named and sit in the serial wall group");
        expect(static_cast<std::size_t>(gp::Phase::goal_alloc_commit) < static_cast<std::size_t>(gp::Phase::ai_adopt)
            && static_cast<std::size_t>(gp::Phase::ai_lane_wait) < static_cast<std::size_t>(gp::Phase::perception),
            "goal_alloc parts sit in the serial wall group, before the per-thread CPU sums");
        gp::enabled.store(true);
        const auto base = gp::snapshot();
        {
            gp::Scope outer(gp::Phase::goal_allocate);
            std::optional<gp::Scope> part;
            part.emplace(gp::Phase::goal_alloc_validate);
            part.emplace(gp::Phase::goal_alloc_commit);
        }
        gp::enabled.store(false);
        const auto parts = gp::difference(base, gp::snapshot());
        expect(parts[static_cast<std::size_t>(gp::Phase::goal_allocate)].calls == 1
            && parts[static_cast<std::size_t>(gp::Phase::goal_alloc_validate)].calls == 1
            && parts[static_cast<std::size_t>(gp::Phase::goal_alloc_commit)].calls == 1
            && parts[static_cast<std::size_t>(gp::Phase::goal_alloc_equation)].calls == 0,
            "an emplaced part ends the previous one and each counts once under the allocation");
        expect(gp::current == nullptr, "the part scopes unwind");
    }
    gp::Snapshot synthetic{};
    const auto put = [&](gp::Phase phase, std::uint64_t ns) {
        synthetic[static_cast<std::size_t>(phase)] = {1, ns, ns};
    };
    put(gp::Phase::ai_barrier_wall, 10000000);
    put(gp::Phase::snapshot_ai, 4000000);
    put(gp::Phase::native_digest, 2000000);
    put(gp::Phase::lua_sync, 1000000);
    put(gp::Phase::scripted_hash_wall, 3000000);
    put(gp::Phase::frame_end_hash_wall, 4000000);
    put(gp::Phase::perception, 1000000000);
    expect(gp::compute_ms(synthetic) == 9.0, "compute excludes publications and never adds worker CPU sums");
    expect(gp::hash_residual_ms(synthetic) == 4.0, "hash residual removes nested digest subtotal");
    std::ostringstream report;
    gp::write_budget(report, {synthetic});
    expect(report.str().find("\"p50_ms\":9") != std::string::npos
        && report.str().find("\"p95_ms\":9") != std::string::npos
        && report.str().find("\"within_subtotal_target\":false") != std::string::npos,
        "budget percentiles and 2/8 comparison use per-frame compute subtotal");
    std::ostringstream empty;
    gp::write_budget(empty, {});
    expect(empty.str().find("\"p50_ms\":null") != std::string::npos, "empty window has no invented percentile");

    // Async AI step 1 counters: thread roles, per-table copy scopes, window/faction/join statistics. All observers: they only count.
    expect(gp::current_role() == gp::Role::game, "an untagged thread is the game thread");
    {
        gp::enabled.store(true);
        const auto roles_before = gp::role_snapshot();
        const auto copies_before = gp::copy_snapshot();
        const auto at = [](const gp::RoleSnapshot& s, gp::Role r) { return s[static_cast<std::size_t>(r)][static_cast<std::size_t>(gp::Phase::shadow_view)].calls; };
        { gp::Scope game_scope(gp::Phase::shadow_view); }
        gp::on_lane = true;
        expect(gp::current_role() == gp::Role::lane, "the lane thread's role");
        { gp::Scope lane_scope(gp::Phase::shadow_view); gp::CopyScope copy(gp::Copy::view_fleets, 10, 8); }
        gp::on_pool_worker = true;
        expect(gp::current_role() == gp::Role::lane_pool, "a pool worker running a partition for the lane");
        { gp::Scope lane_pool_scope(gp::Phase::shadow_view); }
        gp::on_lane = false;
        expect(gp::current_role() == gp::Role::game_pool, "a worker of the game's pool");
        { gp::Scope pool_scope(gp::Phase::shadow_view); }
        gp::on_pool_worker = false;
        const auto roles_after = gp::role_snapshot();
        for (const auto role : {gp::Role::game, gp::Role::lane, gp::Role::lane_pool, gp::Role::game_pool})
            expect(at(roles_after, role) == at(roles_before, role) + 1, "each role counts its own scope once");
        const auto copies_after = gp::copy_snapshot();
        const auto& lane_copy_before = copies_before[static_cast<std::size_t>(gp::Role::lane)][static_cast<std::size_t>(gp::Copy::view_fleets)];
        const auto& lane_copy_after = copies_after[static_cast<std::size_t>(gp::Role::lane)][static_cast<std::size_t>(gp::Copy::view_fleets)];
        expect(lane_copy_after.calls == lane_copy_before.calls + 1 && lane_copy_after.rows == lane_copy_before.rows + 10
            && lane_copy_after.bytes == lane_copy_before.bytes + 80, "a copy scope counts rows and shallow bytes under its role");
        gp::enabled.store(false);
        const auto off_before = gp::copy_snapshot();
        { gp::CopyScope off_copy(gp::Copy::view_actors, 5, 8); }
        const auto off_after = gp::copy_snapshot();
        expect(off_after[0][static_cast<std::size_t>(gp::Copy::view_actors)].calls == off_before[0][static_cast<std::size_t>(gp::Copy::view_actors)].calls,
            "a disabled copy scope records nothing");
    }
    {
        // #8542: per-equation and per-query-kind counters, interned ids, and the trace's name table. Nothing when the profile is off.
        const std::vector<std::string> head_tokens{"VARIABLE_TARGET", "ENEMYFORCE"};
        gp::enabled.store(false);
        const auto names_off = gp::equation_names.size();
        { const gp::EquationScope off_scope("OFF_EQUATION"); const gp::QueryScope off_query(head_tokens); }
        expect(gp::equation_names.size() == names_off, "a disabled equation scope interns nothing");
        gp::enabled.store(true);
        const auto eq_before = gp::equation_snapshot();
        const auto qk_before = gp::query_snapshot();
        const auto outer_id = gp::equation_names.intern("TEST_OUTER_EQUATION");
        const auto inner_id = gp::equation_names.intern("TEST_INNER_EQUATION");
        expect(outer_id != 0 && inner_id != 0 && outer_id != inner_id && gp::equation_names.intern("TEST_OUTER_EQUATION") == outer_id,
            "an equation name interns to one stable id");
        {
            const gp::EquationScope outer("TEST_OUTER_EQUATION");
            { const gp::QueryScope query(head_tokens); }
            { const gp::EquationScope inner("TEST_INNER_EQUATION"); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
        }
        const auto eq_after = gp::equation_snapshot();
        const auto qk_after = gp::query_snapshot();
        const auto query_id = gp::query_names.intern("VARIABLE_TARGET.ENEMYFORCE");
        expect(eq_after[outer_id].calls == eq_before[outer_id].calls + 1 && eq_after[inner_id].calls == eq_before[inner_id].calls + 1,
            "each equation scope counts one call under its own id");
        expect(eq_after[outer_id].inclusive_ns - eq_before[outer_id].inclusive_ns >= eq_after[inner_id].inclusive_ns - eq_before[inner_id].inclusive_ns
            && eq_after[outer_id].exclusive_ns - eq_before[outer_id].exclusive_ns < eq_after[outer_id].inclusive_ns - eq_before[outer_id].inclusive_ns,
            "a nested equation's time leaves the outer equation's exclusive time");
        expect(qk_after[query_id].calls == qk_before[query_id].calls + 1, "a query scope counts under its joined token name");
        // The trace lists each id's name once, in the first row where the id appears.
        const auto path = (std::filesystem::temp_directory_path() / "eawr_gc_equation_trace_test.jsonl").string();
        {
            gp::TickTrace trace{gp::TickTrace::NoEnvironment{}};
            expect(trace.open(path), "the scoped tick trace opens");
            trace.record(1, 1.0, 0.5, 0.5); // the first row sets the baseline for the deltas
            { const gp::EquationScope row_scope("TEST_ROW_EQUATION"); const gp::QueryScope row_query(std::vector<std::string>{"TEST_ROW", "QUERY"}); }
            trace.record(2, 1.0, 0.5, 0.5);
            { const gp::EquationScope again("TEST_ROW_EQUATION"); }
            trace.record(3, 1.0, 0.5, 0.5);
            trace.stop();
        }
        gp::enabled.store(false);
        std::ifstream stream(path, std::ios::binary);
        std::vector<std::string> rows;
        for (std::string row; std::getline(stream, row);) rows.push_back(row);
        stream.close();
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        const auto count_of = [&](const std::string& text, std::string_view needle) {
            std::size_t count = 0;
            for (auto at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++count;
            return count;
        };
        std::string all;
        for (const auto& row : rows) all += row + '\n';
        if (rows.size() != 3) std::cerr << "trace rows: " << rows.size() << std::endl;
        for (const auto& row : rows) std::cerr << "trace row: " << row.substr(0, 400) << std::endl;
        expect(rows.size() == 3 && rows[1].find("\"eq\":{") != std::string::npos && rows[1].find("\"TEST_ROW_EQUATION\"") != std::string::npos
            && rows[1].find("\"qk_names\":{") != std::string::npos && rows[1].find("TEST_ROW.QUERY") != std::string::npos,
            "the row where an equation first runs carries its counters and the name table entry");
        expect(count_of(all, "\"TEST_ROW_EQUATION\"") == 1 && rows.size() == 3 && rows[2].find("\"eq\":{") != std::string::npos,
            "a name is listed once, and a later row carries counters by id only");
    }
    {
        // The script-engine scope counts only the outermost scope on a thread, and nothing while the profile is off.
        gp::enabled.store(true);
        const auto before = gp::lua_totals;
        { const gp::LuaScope outer; { const gp::LuaScope inner; } }
        expect(gp::lua_totals.calls == before.calls + 1, "a nested script-engine scope is one call");
        gp::enabled.store(false);
        const auto off = gp::lua_totals;
        { const gp::LuaScope off_scope; }
        expect(gp::lua_totals.calls == off.calls && gp::lua_totals.ns == off.ns && gp::lua_depth == 0, "a disabled script-engine scope records nothing");
    }
    {
        // Every new entry point records nothing while the profile is off, and the timers built on them stay inert.
        auto& stats = gp::AiStats::instance();
        stats.reset();
        gp::enabled.store(false);
        const std::array<std::uint64_t, gp::ai_service_slots> none_off{};
        stats.faction(2, none_off, 1000000, none_off, 500000, 1);
        stats.chain(2, 1000000, 500000, 2);
        stats.window_phase(gp::WindowPhase::serve, 1000000);
        stats.join(true, 1000000, 2000000, 14);
        stats.window_end(5000000, 0, 1000000, 1);
        { const gp::ChainTimer off_chain(2, true, 3); const gp::WindowPhaseTimer off_phase(gp::WindowPhase::commit); }
        { gp::FactionTimer off_faction(2); off_faction.service_begin(); { const gp::LuaScope s; } off_faction.service_end(1); }
        std::string off_text;
        for (const auto& line : stats.describe()) off_text += line + '\n';
        expect(off_text.find("counters off") != std::string::npos && off_text.find("ai-faction") == std::string::npos,
            "a disabled profile records no faction, chain, phase, join or window");
        stats.reset();
    }
    {
        // The timers record into the stats while the profile is on: a faction's script delta, a chain, a tail chain, a phase.
        auto& stats = gp::AiStats::instance();
        stats.reset();
        gp::enabled.store(true);
        stats.window_begin();
        { gp::FactionTimer faction(4); faction.service_begin(); { const gp::LuaScope script; } faction.service_end(2); }
        { const gp::ChainTimer chain(4, true, 3); { const gp::LuaScope script; } }
        { const gp::ChainTimer other_service(4, false, 3); }   // not the AI's scheduler: nothing
        { const gp::ChainTimer empty(4, true, 0); }            // no instance: nothing
        { const gp::ChainTimer tail(0, true, 1); }             // the unowned tail chain is a window phase
        { const gp::WindowPhaseTimer commit(gp::WindowPhase::commit); }
        stats.window_end(1000000, 0);
        gp::enabled.store(false);
        std::string text;
        for (const auto& line : stats.describe()) text += line + '\n';
        expect(text.find("ai-faction 4: 1 windows") != std::string::npos && text.find("over 3 instance services/window") != std::string::npos
            && text.find("2 lifecycle script calls") == std::string::npos && text.find("1 lifecycle script calls/window") != std::string::npos,
            "the timers record a faction's lifecycle script call and its three-instance chain, and nothing for a foreign or empty chain");
        expect(text.find("ai-faction 0") == std::string::npos, "the tail chain is not a faction");
        stats.reset();
    }
    {
        // Several windows: percentiles over windows, the makespan summed over windows, lateness in game ticks and K.
        auto& stats = gp::AiStats::instance();
        stats.reset();
        gp::enabled.store(true);
        const std::array<std::uint64_t, gp::ai_service_slots> none{};
        const std::uint64_t bodies[] = {2000000, 4000000, 6000000, 8000000};
        for (const auto body : bodies) {
            stats.window_begin();
            stats.faction(1, none, body / 2, none, 0, 0);
            stats.faction(2, none, body / 4, none, 0, 0);
            stats.faction(3, none, body / 4, none, 0, 0);
            stats.window_end(body, 0);
        }
        stats.join(false, 0, 14000000, 14);     // 1 ms per game tick
        stats.join(true, 3000000, 14000000, 14);
        stats.join(true, 7000000, 14000000, 14);
        gp::enabled.store(false);
        std::string text;
        for (const auto& line : stats.describe()) text += line + '\n';
        expect(text.find("4 windows") != std::string::npos && text.find("body ms p50 4.000 p99 8.000 max 8.000") != std::string::npos,
            "body percentiles are nearest rank over several windows");
        expect(text.find("ai-faction 1: 4 windows; chain ms/window p50 2.000 p99 4.000 max 4.000") != std::string::npos,
            "a faction's chain percentiles are over its windows");
        expect(text.find("4 threads 2.000x 8 threads 2.000x, unlimited 2.000x") != std::string::npos,
            "the parallel bound sums the makespans of every window (the biggest of three is half of each window)");
        expect(text.find("3 joins, 2 late (66.667%)") != std::string::npos && text.find("K=15 (the lane has 14 game ticks of 1.000 ms each)") != std::string::npos
            && text.find("late waits in game ticks p50 3.000 p99 7.000 max 7.000") != std::string::npos,
            "the lateness is also reported in game ticks of the window (K)");
        stats.reset();
    }
    {
        // The process memory is readable where the host can say (Windows, Linux).
#if defined(_WIN32) || defined(__linux__)
        const auto memory = eawr::core::host::process_memory_bytes();
        expect(memory.resident_bytes > 0 && memory.private_bytes > 0, "the process memory counters read on Windows and Linux");
#endif
    }
    {
        auto& stats = gp::AiStats::instance();
        stats.reset();
        gp::enabled.store(true);
        stats.window_begin();
        const std::array<std::uint64_t, gp::ai_service_slots> none{};
        stats.faction(2, {1000000, 2000000, 0, 0, 0, 0}, 4000000, {500000, 1500000, 0, 0, 0, 0}, 2000000, 3);
        stats.faction(2, {0, 1000000, 0, 0, 0, 0}, 1000000, none, 0, 0); // a second virtual tick of the same window sums into one window row
        stats.faction(5, {0, 0, 0, 3000000, 0, 0}, 3000000, none, 0, 0);
        stats.chain(2, 3000000, 1000000, 4); // faction 2's script chain: 3 ms, 1 ms of it in the script engine, 4 instance services
        stats.chain(0, 500000, 0, 1);        // the unowned tail chain is a window phase, not a faction
        stats.window_phase(gp::WindowPhase::begin, 500000);
        stats.window_phase(gp::WindowPhase::serve, 7000000);
        stats.window_phase(gp::WindowPhase::merge, 250000);
        stats.window_phase(gp::WindowPhase::merge, 250000); // merges of the window's virtual ticks sum
        stats.window_phase(gp::WindowPhase::commit, 1500000);
        stats.window_end(9000000, 0, 4000000, 7);
        stats.join(true, 2500000, 9000000);
        stats.join(false, 0, 12000000);
        stats.engine(3, 4096);
        stats.engine_created(1000000, 2000000, 4, 100, 8192, 4096);
        gp::enabled.store(false);
        std::string text;
        for (const auto& line : stats.describe()) text += line + '\n';
        expect(text.find("ai-faction 2: 1 windows; chain ms/window p50 8.000") != std::string::npos, "a faction's window time sums its virtual ticks");
        expect(text.find("ai-faction 5: 1 windows; chain ms/window p50 3.000") != std::string::npos, "every faction has its own row");
        expect(text.find("1 windows (0 on the lane, 1 inline)") != std::string::npos && text.find("body ms p50 9.000") != std::string::npos, "the window body is counted once");
        expect(text.find("factions sum/largest per window 1.375") != std::string::npos, "the parallel gain bound is sum over largest");
        expect(text.find("join: 2 calls, 1 waited, wait ms sum 2.500 max 2.500") != std::string::npos, "the join counts calls, waits and wait time");
        expect(text.find("lua 3 states, 4096 GC bytes") != std::string::npos && text.find("4 library modules 100 source bytes") != std::string::npos, "the engine's size is reported");
        expect(text.find("grew the working set by 8192 bytes, private bytes by 4096") != std::string::npos, "the engine's resident growth is reported");
        expect(text.find("ai-engine-per-faction: 2 factions") != std::string::npos &&
            text.find("= 100 bytes lower bound") != std::string::npos, "an engine per faction repeats the module source copy once per extra faction");
        expect(text.find("ai-faction 2: 1 windows; chain ms/window p50 8.000 p99 8.000 max 8.000 (services p50 5.000, script chain p50 3.000 over 4 instance services/window)") != std::string::npos,
            "a faction's chain is its lifecycle services plus its script chain");
        expect(text.find("script engine ms/window p50 3.000") != std::string::npos && text.find("(37.500% of its time, 3 lifecycle script calls/window)") != std::string::npos,
            "a faction's script engine time (services and chain) and share are reported");
        expect(text.find("ai-faction 5: 1 windows; chain ms/window p50 3.000 p99 3.000 max 3.000 (services p50 3.000, script chain p50 0.000 over 0 instance services/window); share of all factions 27.273%") != std::string::npos,
            "a faction's share of all factions' time is reported");
        expect(text.find("ai-largest: the biggest faction chain (services + script chain) is 72.727% of the window's chain time") != std::string::npos
            && text.find("88.889% of the window body") != std::string::npos, "the largest faction's share is reported for the 60% kill point");
        expect(text.find("all script engine time on the lane thread 4.000 ms in 7 calls = 44.444% of the window bodies") != std::string::npos,
            "the window's whole script engine time is reported, owners' chains or not");
        expect(text.find("4 threads 1.375x 8 threads 1.375x, unlimited 1.375x") != std::string::npos, "the parallel bound is the sum over the list-scheduled makespan");
        expect(text.find("begin 0.500/0.500 serve 7.000/7.000 merge 0.500/0.500 tail 0.500/0.500 commit 1.500/1.500") != std::string::npos, "window phases are reported per window");
        expect(text.find("ai-lateness: 2 joins, 1 late (50.000%)") != std::string::npos && text.find("over the late ones p50 2.500") != std::string::npos
            && text.find("lane had before the join p50 9.000") != std::string::npos, "the join's lateness and the time the lane had are reported");
        stats.reset();
    }
    {
        // The per-step bound: factions that fork at every AI step against once per window.
        auto& stats = gp::AiStats::instance();
        stats.reset();
        gp::enabled.store(true);
        const std::array<std::uint64_t, gp::ai_service_slots> none{};
        stats.window_begin();
        // Step one: faction 2 works 4 ms and faction 5 1 ms; step two the reverse.
        stats.faction(2, none, 4000000, none, 0, 0); stats.faction(5, none, 1000000, none, 0, 0);
        stats.step_end();
        stats.faction(2, none, 1000000, none, 0, 0); stats.faction(5, none, 4000000, none, 0, 0);
        stats.step_end();
        stats.window_end(12000000, 0);
        stats.join(true, 2500000, 9000000, 14);
        stats.join(false, 0, 12000000, 14);
        gp::enabled.store(false);
        std::string text;
        for (const auto& line : stats.describe()) text += line + '\n';
        // Per window: 5 ms each, so a per-window fork pays 5 ms (serial 2 ms: 12 - 10); per step it pays 4 + 4 ms.
        expect(text.find("ai-step-bound: forking the factions at every AI step (2.000 steps per window p50)") != std::string::npos
            && text.find("serial share of the body (body minus all chain time) p50 16.667%") != std::string::npos, "the step bound counts steps and the serial share");
        expect(text.find("4 threads: body gain per window fork p50 1.714x (all windows 1.714x) vs per step fork p50 1.200x (all 1.200x)") != std::string::npos
            && text.find("8 threads: body gain per window fork p50 1.714x") != std::string::npos && text.find("unlimited: body gain per window fork p50 1.714x") != std::string::npos,
            "the body gain is body over serial plus the makespans, per window and per step");
        expect(text.find("per step keeps p50 40.000% p10 40.000% of the window fork's saved time (all windows 40.000%)") != std::string::npos,
            "the per-step fork keeps the share of the window fork's saved time");
        expect(text.find("ai-busy: factions with chain time per window p50 2.000 min 2.000; factions with at least 10% of the window's chain time p50 2.000 min 2.000 max 2.000") != std::string::npos,
            "the busy factions are counted per window");
        expect(text.find("join wait share of the windows' wall time (wait / (sim-thread time the lane had + wait)) 10.638%") != std::string::npos,
            "the join wait share is the wait over the lane's wall time plus the wait");
        // A window that started again forgets the steps of a failed attempt.
        gp::enabled.store(true);
        stats.reset();
        stats.window_begin();
        stats.faction(2, none, 4000000, none, 0, 0); stats.step_end();
        stats.window_begin();
        stats.faction(2, none, 2000000, none, 0, 0); stats.faction(5, none, 2000000, none, 0, 0); stats.step_end();
        stats.window_end(4000000, 1);
        gp::enabled.store(false);
        text.clear();
        for (const auto& line : stats.describe()) text += line + '\n';
        expect(text.find("(1.000 steps per window p50)") != std::string::npos && text.find("4 threads: body gain per window fork p50 2.000x (all windows 2.000x) vs per step fork p50 2.000x") != std::string::npos,
            "a retried attempt starts its steps again");
        stats.reset();
    }
    {
        // Warm-up windows are left out of every statistic (a run from a fresh campaign reports its late game).
        auto& stats = gp::AiStats::instance();
        stats.reset();
        stats.set_skip_windows(1);
        gp::enabled.store(true);
        const std::array<std::uint64_t, gp::ai_service_slots> none{};
        stats.window_begin();
        stats.faction(2, none, 9000000, none, 0, 0); stats.step_end();
        stats.window_end(9000000, 0);
        stats.join(true, 7000000, 9000000, 14);
        stats.window_begin();
        stats.faction(2, none, 1000000, none, 0, 0); stats.step_end();
        stats.window_end(2000000, 0);
        stats.join(false, 0, 3000000, 14);
        gp::enabled.store(false);
        std::string text;
        for (const auto& line : stats.describe()) text += line + '\n';
        expect(text.find("ai-window: 1 windows") != std::string::npos && text.find("body ms p50 2.000") != std::string::npos
            && text.find("join: 1 calls, 0 waited") != std::string::npos, "the first window and join are not counted");
        stats.reset();
    }
    {
        // The tail chain (owner 0) is timed with no instance (the census and final publication run for the managed handles); an owner's
        // empty chain records nothing.
        auto& stats = gp::AiStats::instance();
        stats.reset();
        gp::enabled.store(true);
        stats.window_begin();
        {
            const gp::ChainTimer tail(0, true, 0);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        { const gp::ChainTimer idle_owner(5, true, 0); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        { const gp::ChainTimer other_service(0, false, 0); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        const std::array<std::uint64_t, gp::ai_service_slots> none{};
        stats.faction(2, none, 1000000, none, 0, 0);
        stats.window_end(9000000, 0);
        gp::enabled.store(false);
        std::string text;
        for (const auto& line : stats.describe()) text += line + '\n';
        expect(text.find(" tail 0.000/0.000") == std::string::npos && text.find(" tail ") != std::string::npos,
            "a tail chain with no instance still reports its census and publication time");
        expect(text.find("ai-faction 5:") == std::string::npos, "an owner's chain with no instance records nothing");
        stats.reset();
    }
    {
        // #8749 item 2: a retried attempt is not a second window: with one warm-up window skipped, its retry is skipped too and the next
        // window is the first one counted.
        auto& stats = gp::AiStats::instance();
        stats.reset();
        stats.set_skip_windows(1);
        gp::enabled.store(true);
        const std::array<std::uint64_t, gp::ai_service_slots> none{};
        stats.window_begin(); stats.faction(2, none, 9000000, none, 0, 0); stats.window_end(9000000, 0); // window 1, first try
        stats.window_begin(); stats.faction(2, none, 9000000, none, 0, 0); stats.window_end(9000000, 1); // window 1, its retry
        stats.window_begin(); stats.faction(2, none, 1000000, none, 0, 0); stats.window_end(2000000, 0); // window 2: the first counted
        gp::enabled.store(false);
        std::string text;
        for (const auto& line : stats.describe()) text += line + '\n';
        expect(text.find("ai-window: 1 windows") != std::string::npos, "a retried warm-up window uses one skip, not two");
        stats.reset();
    }
    {
        // #8749 item 3: a join of a window started with the profile off (no start clock) is left out of the wait share whole.
        auto& stats = gp::AiStats::instance();
        stats.reset();
        gp::enabled.store(true);
        stats.join(true, 5000000, 0, 14);          // no start clock: not counted
        stats.join(true, 3000000, 12000000, 14);   // counted
        gp::enabled.store(false);
        std::string text;
        for (const auto& line : stats.describe()) text += line + '\n';
        expect(text.find("join: 1 calls, 1 waited") != std::string::npos, "a join with no start clock is not counted");
        expect(text.find("20.000%") != std::string::npos, "the wait share is wait / (available + wait) of the counted windows only (3 / 15)");
        stats.reset();
    }
    {
        // An inline window has no join: the warm-up skip follows the windows, not a separate join count.
        auto& stats = gp::AiStats::instance();
        stats.reset();
        stats.set_skip_windows(1);
        gp::enabled.store(true);
        const std::array<std::uint64_t, gp::ai_service_slots> none{};
        stats.window_begin(); stats.faction(2, none, 9000000, none, 0, 0); stats.window_end(9000000, 0); // window 1: warm-up, falls back inline, no join
        stats.window_begin(); stats.faction(2, none, 1000000, none, 0, 0); stats.window_end(2000000, 0);
        stats.join(true, 4000000, 6000000, 14); // window 2's join must be counted
        gp::enabled.store(false);
        std::string text;
        for (const auto& line : stats.describe()) text += line + '\n';
        expect(text.find("join: 1 calls, 1 waited") != std::string::npos, "the join of the first counted window is not skipped after an inline warm-up window");
        stats.reset();
    }
    {
        // A live session's report: the counter lines in a file.
        auto& stats = gp::AiStats::instance();
        stats.reset();
        gp::enabled.store(true);
        stats.window_begin();
        const std::array<std::uint64_t, gp::ai_service_slots> none{};
        stats.faction(2, none, 1000000, none, 0, 0); stats.step_end();
        stats.window_end(1000000, 0);
        gp::enabled.store(false);
        const auto path = (std::filesystem::temp_directory_path() / "eawr_gc_profile_report_test.txt").string();
        expect(gp::write_ai_stats_report(path), "the AI counter report is written");
        std::ifstream stream(path, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        stream.close();
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        expect(text.find("ai-engine:") != std::string::npos && text.find("ai-step-bound:") != std::string::npos && text.find("ai-faction 2:") != std::string::npos,
            "the report holds the engine, step bound and faction lines");
        expect(!gp::write_ai_stats_report(std::string{}), "no path, no report");
        stats.reset();
    }
    return failures ? 1 : 0;
}
