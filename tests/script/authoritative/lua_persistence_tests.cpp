#include "lua_persistence_support.hpp"
// Save, load and state-hash tests of the authoritative script scheduler
// (#248, docs/lua-persistence.md): save -> load -> continue equals the
// uninterrupted run (commands, diagnostics, removals, state hashes) at every
// save point and worker count, re-saving a loaded state gives the same bytes,
// and corrupted, mismatched or over-quota saves fail without changing the
// scheduler.
//
//   lua_persistence_tests roundtrip | workers | corruption [trace] [seed rounds] | rejects
//   lua_persistence_tests dump [tick file]

#include "eawr/core/sha256.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/authoritative/clock_rng.hpp"
#include "eawr/sim/world.hpp"
#include "harness.hpp"
#include "persist_scenario.hpp"
#include "scenario.hpp"

#include <algorithm>
#include <array>
#include <span>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Allocation probe: while armed, records the largest single allocation and the
// total allocated, so a test can show that a forged count drove no allocation.
namespace alloc_probe {
std::atomic<bool> armed{false};
std::atomic<std::size_t> largest{0};
std::atomic<std::size_t> total{0};
} // namespace alloc_probe

void* operator new(std::size_t size) {
    if (alloc_probe::armed.load(std::memory_order_relaxed)) {
        alloc_probe::total.fetch_add(size, std::memory_order_relaxed);
        std::size_t largest = alloc_probe::largest.load(std::memory_order_relaxed);
        while (size > largest && !alloc_probe::largest.compare_exchange_weak(largest, size, std::memory_order_relaxed)) {
        }
    }
    if (void* memory = std::malloc(size == 0 ? 1 : size)) return memory;
    throw std::bad_alloc();
}

// GCC reads free() of an operator-new pointer as a mismatch; this operator new
// is malloc.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace lua_persistence_test_support {


constexpr int total_ticks = 30;
// `corruption trace` names each attempt before it runs.
bool trace_attempts = false;
// State hash of the persistence scenario after the last tick, the same on every
// target (docs/lua-persistence.md): a change means the encoding or the script
// semantics changed. Policy v4 moved it without a semantic change: the saved bytes hold the policy identity, the
// manifest digest, every instance's memory baseline (the new globals count toward the logical memory the save
// records), the protected-name list and the saved globals (print, gcinfo and loadstring are plain C functions
// now, newproxy is gone). No script of this scenario calls any of those names.
// L-28: ThreadValue.Get moved it again in the same way: one more built-in member in every instance's memory baseline and saved globals.
constexpr std::string_view golden_final_hash = "65c18f4406df15de5f2cda64e26f2abc00b406369ee64df8620387b7984696a2";

auth::SessionConfig persistence_config() {
    auth::SessionConfig config = default_config();
    config.seed = 0x5A7E;
    return config;
}

Session persistence_session(auth::SessionConfig config) {
    Session session = make_session(
        {{"Persist.lua", persist_main}, {"Library/Kit.lua", persist_kit}, {"Exit.lua", persist_exit}}, std::move(config));
    expect(session.scheduler
               ->register_binding("Test_Self", [](auth::BindingContext& context, const auth::ValueList&) {
                   return eawr::core::Result<auth::ValueList>::success(
                       {auth::Value::number(integer(static_cast<std::int64_t>(context.instance())))});
               })
               .has_value(),
           "register Test_Self");
    return session;
}

// `variant` (#8946): 0 the usual binding list; 1 an extra binding registered before Test_Self (its number moves); 2 an extra one after.
Session persistence_session_with(int variant) {
    Session session = make_session(
        {{"Persist.lua", persist_main}, {"Library/Kit.lua", persist_kit}, {"Exit.lua", persist_exit}}, persistence_config());
    const auto extra = [&] {
        expect(session.scheduler
                   ->register_binding("Test_Extra", [](auth::BindingContext&, const auth::ValueList&) {
                       return eawr::core::Result<auth::ValueList>::success({});
                   })
                   .has_value(),
               "register Test_Extra");
    };
    if (variant == 1) extra();
    expect(session.scheduler
               ->register_binding("Test_Self", [](auth::BindingContext& context, const auth::ValueList&) {
                   return eawr::core::Result<auth::ValueList>::success(
                       {auth::Value::number(integer(static_cast<std::int64_t>(context.instance())))});
               })
               .has_value(),
           "register Test_Self");
    if (variant == 2) extra();
    return session;
}

// Host actions at the barrier after tick `tick` (0: before the first tick).
void barrier_actions(Session& session, int tick) {
    auto create = [&](std::uint64_t id, const char* module) {
        auto created = session.scheduler->create_instance(id, module);
        expect(created.has_value(), "create instance " + std::to_string(id) + ": " +
                                        (created ? std::string() : created.error().code + " " + created.error().message));
    };
    if (tick == 0) {
        create(5, "Persist.lua");
        create(9, "Persist.lua");
        create(12, "Exit.lua");
    }
    if (tick == 4) create(20, "Persist.lua");
    for (const std::uint64_t id : {std::uint64_t{5}, std::uint64_t{9}, std::uint64_t{20}}) {
        if ((static_cast<std::uint64_t>(tick) + id) % 3 != 0) continue;
        const auto key_tick = static_cast<std::uint64_t>(tick + 2);
        auth::ValueList arguments{auth::Value{auth::Handle{7, id + static_cast<std::uint64_t>(tick)}}, auth::Value::number(integer(tick))};
        expect(session.scheduler->submit_event(dispatch_event({key_tick, 30, id, static_cast<std::uint64_t>(tick) * 100 + id}, id,
                                                              "attacked", std::move(arguments)))
                   .has_value(),
               "submit event");
    }
}

std::string state_hash(Session& session) {
    auto hash = session.scheduler->state_hash();
    expect(hash.has_value(), "state hash: " + (hash ? std::string() : hash.error().code + " " + hash.error().message));
    return hash ? hash.value() : std::string();
}

// Output of one tick: its commands, diagnostics and removals.
std::string service_tick(Session& session, const eawr::sim::PartitionExecutor& executor) {
    const std::size_t commands = session.commands.size();
    const std::size_t diagnostics = session.diagnostics.size();
    const std::size_t removed = session.removed.size();
    step(session, executor);
    std::string out;
    for (std::size_t index = commands; index < session.commands.size(); ++index) out += "C " + session.commands[index] + "\n";
    for (std::size_t index = diagnostics; index < session.diagnostics.size(); ++index) out += "D " + session.diagnostics[index] + "\n";
    for (std::size_t index = removed; index < session.removed.size(); ++index) out += "R " + std::to_string(session.removed[index]) + "\n";
    return out;
}

struct Run {
    std::vector<std::string> ticks;  // output of tick t at index t - 1
    std::vector<std::string> hashes; // state hash at barrier t at index t
};

// Runs barriers first..last on `session` (already at barrier first - 1).
void continue_run(Session& session, const eawr::sim::PartitionExecutor& executor, int first, Run& run) {
    for (int tick = first; tick <= total_ticks; ++tick) {
        run.ticks.push_back(service_tick(session, executor));
        barrier_actions(session, tick);
        run.hashes.push_back(state_hash(session));
    }
}

Run reference_run(const eawr::sim::PartitionExecutor& executor) {
    Session session = persistence_session();
    Run run;
    barrier_actions(session, 0);
    run.hashes.push_back(state_hash(session));
    continue_run(session, executor, 1, run);
    return run;
}

// A session at barrier `tick`, and its save.
std::string save_at(int tick, const eawr::sim::PartitionExecutor& executor, Session* keep = nullptr) {
    Session session = persistence_session();
    barrier_actions(session, 0);
    for (int index = 1; index <= tick; ++index) {
        static_cast<void>(service_tick(session, executor));
        barrier_actions(session, index);
    }
    auto bytes = session.scheduler->save();
    expect(bytes.has_value(), "save at " + std::to_string(tick) + ": " + (bytes ? std::string() : bytes.error().message));
    std::string result = bytes ? bytes.value() : std::string();
    if (keep != nullptr) *keep = std::move(session);
    return result;
}

Session loaded(const std::string& bytes) {
    Session session = persistence_session();
    auto result = session.scheduler->load(bytes);
    expect(result.has_value(), "load: " + (result ? std::string() : result.error().code + " " + result.error().message));
    return session;
}

void compare_continuation(const Run& reference, const Run& continued, int saved, const std::string& label) {
    for (int tick = saved + 1; tick <= total_ticks; ++tick) {
        const std::size_t offset = static_cast<std::size_t>(tick - saved - 1);
        if (continued.ticks[offset] != reference.ticks[static_cast<std::size_t>(tick - 1)]) {
            expect(false, label + ": output of tick " + std::to_string(tick) + " differs\n--- reference\n" +
                              reference.ticks[static_cast<std::size_t>(tick - 1)] + "--- continued\n" + continued.ticks[offset]);
            return;
        }
        if (continued.hashes[offset] != reference.hashes[static_cast<std::size_t>(tick)]) {
            expect(false, label + ": state hash at tick " + std::to_string(tick) + " differs");
            return;
        }
    }
}

// ---- roundtrip ----

void pinned_manifest_identity() {
    auth::ModuleManifest modules;
    expect(modules.add("B.lua", "return 2").has_value(), "identity: add second module");
    expect(modules.add("./A.lua", std::string("return 1\0tail", 13)).has_value(), "identity: add binary module");
    const auto pinned_modules = modules;
    // The unchanged manifest algorithm is the oracle for the cached save identity.
    const auto recomputed = modules.digest();
    auto original = auth::ScriptScheduler::create(persistence_config(), modules);
    expect(original.has_value(), "identity: create scheduler");
    if (!original) return;
    const auto saved = original.value().save();
    expect(saved.has_value(), "identity: save scheduler");
    if (!saved) return;
    // The save contains the u32-length-framed digest, including embedded zero bytes.
    const std::string framed = std::string("\x40\0\0\0", 4) + recomputed;
    expect(saved.value().find(framed) != std::string::npos,
        "identity: cached digest equals the independently recomputed manifest digest");
    expect(modules.add("C.lua", "return 3").has_value(), "identity: extend caller's manifest");
    expect(modules.digest() != recomputed, "identity: caller's extended manifest has another digest");
    const auto pinned_save = original.value().save();
    expect(pinned_save && pinned_save.value() == saved.value(), "identity: caller edits do not change pinned save bytes");
    auto restored = auth::ScriptScheduler::create(persistence_config(), pinned_modules);
    expect(restored && restored.value().load(saved.value()).has_value(), "identity: same modules accept the save");
    if (restored) {
        const auto repeated = restored.value().save();
        expect(repeated && repeated.value() == saved.value(), "identity: load and re-save retain exact bytes");
    }
    auto changed = auth::ScriptScheduler::create(persistence_config(), std::move(modules));
    expect(changed.has_value(), "identity: create scheduler with changed modules");
    if (changed) {
        const auto refused = changed.value().load(saved.value());
        expect(!refused && refused.error().message.find("other modules") != std::string::npos,
            "identity: changed modules reject the cached save identity");
    }
}

void framed_sha_equivalence() {
    using namespace eawr::core;
    const auto view = [](std::string_view text) {
        return std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    };
    std::uint64_t random = 0x8218a6aU;
    for (const std::size_t size : {0U, 1U, 31U, 42U, 43U, 44U, 63U, 64U, 65U, 127U, 128U, 129U, 4097U}) {
        std::string bytes(size, '\0');
        for (char& byte : bytes) {
            random ^= random << 13U; random ^= random >> 7U; random ^= random << 17U;
            byte = static_cast<char>(random & 0xffU);
        }
        std::string old_frame(auth::state_hash_identity);
        old_frame.push_back('\0'); old_frame += bytes;
        for (const auto backend : {Sha256Backend::scalar, Sha256Backend::x86_sha, Sha256Backend::automatic}) {
            Sha256Hasher streamed(backend);
            streamed.update(view(auth::state_hash_identity));
            const std::array<std::uint8_t, 1> separator{0};
            streamed.update(separator);
            streamed.update(view(bytes));
            const auto old_digest = sha256_hex(view(old_frame), backend);
            expect(streamed.hex_digest() == old_digest, "streamed framing equals original concatenation on every SHA path");
            Sha256Hasher fragmented(backend);
            std::uint64_t split = size + 1;
            for (std::size_t offset = 0; offset < old_frame.size();) {
                split = split * 6364136223846793005ULL + 1;
                const auto length = std::min<std::size_t>(1 + static_cast<std::size_t>(split % 97), old_frame.size() - offset);
                fragmented.update(view(old_frame).subspan(offset, length)); offset += length;
            }
            expect(fragmented.hex_digest() == old_digest, "random split framing matches the original hash");
            if (size == 0) expect(old_digest == "5ab4ab363568d14c3c480d766224c19176a78d2a3be09fed58a251d5108f6a79",
                "empty-save framing matches independent SHA-256 known answer");
        }
    }
}

void run_roundtrip() {
    framed_sha_equivalence();
    std::string query_reference;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const std::map<std::string, std::string> modules{{"Query.lua",
            "Root_Executed()\nRoots = (Roots or 0) + 1\ncount = 0\nfunction Query() count = count + 1; Test_Report(count, GetCurrentTime.Frame()) end\n"},
            {"Timer.lua", "Register_Event('Fired', function() Test_Report('fired', GetCurrentTime.Frame()) end)\nfunction Start() Test_Timer(1, 'Fired') end\n"}};
        auto config = default_config(); config.query_clock = true;
        auto root_executions = std::make_shared<unsigned>(0);
        const auto fresh = [&] {
            auto session = make_session(modules, config);
            expect(session.scheduler->register_binding("Root_Executed", [root_executions](auth::BindingContext&, const auth::ValueList&) {
                ++*root_executions; return eawr::core::Result<auth::ValueList>::success({});
            }).has_value(), "root execution observer");
            return session;
        };
        auto query = fresh();
        expect(query.scheduler->create_instance(1, "Query.lua").has_value(), "persistent query instance");
        const auto invoke = [&](Session& session, std::uint64_t frame) {
            auth::ScriptEvent event; event.kind = auth::ScriptEvent::Kind::call;
            event.key = {session.scheduler->completed_tick() + 1, 16, 1, 0}; event.target = 1; event.name = "Query";
            expect(session.scheduler->submit_event(event).has_value(), "persistent query event");
            auth::ServiceOptions options; options.time_tick = frame;
            auto report = session.scheduler->service(executor, options);
            expect(report && report.value().commands.size() == 1, "persistent query result");
            return report && !report.value().commands.empty() ? auth::test::text(report.value().commands.front()) : std::string{};
        };
        expect(invoke(query, 9000) == "1#0 report 1 9000", "sparse query before save");
        const auto bytes = query.scheduler->save().value();
        auto resumed = fresh();
        expect(resumed.scheduler->load(bytes).has_value() && resumed.scheduler->save().value() == bytes,
            "query load reconstructs Lua without root execution and re-saves exact bytes");
        // Host inspection interns its key under the sandbox's logical memory
        // accounting. Give both trajectories the same inspection inputs.
        const auto original_roots = query.scheduler->read_global(1, "Roots");
        const auto restored_roots = resumed.scheduler->read_global(1, "Roots");
        expect(*root_executions == 1 && std::get<LuaNumber>(original_roots.value()->data) == LuaNumber(1)
            && std::get<LuaNumber>(restored_roots.value()->data) == LuaNumber(1),
            "load executes neither a root callback nor its initializer");
        const auto with_clock_bound = [&](std::uint64_t bound) {
            std::string patched = bytes, marker(8, '\0');
            for (unsigned byte = 0; byte < 8; ++byte) marker[byte] = static_cast<char>((std::uint64_t{9000} >> (8U * byte)) & 255U);
            // This fixture's first integer 9000 is the upstream clock header,
            // before the same value in its instance. Lua numbers use b64 words.
            const auto offset = patched.find(marker);
            expect(offset != std::string::npos, "query clock header located");
            if (offset != std::string::npos) for (unsigned byte = 0; byte < 8; ++byte)
                patched[offset + byte] = static_cast<char>((bound >> (8U * byte)) & 255U);
            return patched;
        };
        const auto before_bad_load = resumed.scheduler->state_hash().value();
        expect(!resumed.scheduler->load(with_clock_bound(8999)) && resumed.scheduler->state_hash().value() == before_bad_load,
            "instance time above the saved query bound refuses transactionally");
        expect(!resumed.scheduler->load(with_clock_bound(auth::max_script_tick)) && resumed.scheduler->state_hash().value() == before_bad_load,
            "out-of-format saved query bound refuses transactionally");
        auth::ServiceOptions backwards; backwards.time_tick = 8999;
        const auto before_backwards = resumed.scheduler->state_hash().value();
        expect(!resumed.scheduler->service(executor, backwards) && resumed.scheduler->state_hash().value() == before_backwards,
            "loaded query clock retains its monotonic bound");
        expect(query.scheduler->state_hash().value() == resumed.scheduler->state_hash().value(),
            "matching host inspections preserve equal state before query continuation");
        const auto uninterrupted = invoke(query, 27000); const auto continued = invoke(resumed, 27000);
        expect(uninterrupted == "1#1 report 2 27000" && continued == "1#1 report 2 27000",
            "sparse query continuation preserves state and independent mode time");
        const auto digest = query.scheduler->state_hash().value();
        expect(resumed.scheduler->state_hash().value() == digest, "query continuation hash equals uninterrupted run");
        if (query_reference.empty()) query_reference = digest;
        else expect(query_reference == digest, "query persistence equals on 1/2/4/8 workers");
        auto normal = make_session(modules);
        expect(!normal.scheduler->load(bytes), "normal profile rejects query save identity");
        auto galactic_config = default_config(); galactic_config.galactic_clock = true;
        auto galactic = make_session(modules, galactic_config);
        expect(!galactic.scheduler->load(bytes), "galactic profile rejects query save identity");
        expect(!query.scheduler->load(normal.scheduler->save().value()), "query profile rejects normal save identity");
        auto timer = fresh();
        expect(timer.scheduler->create_instance(1, "Timer.lua").has_value(), "query timer instance");
        auth::ScriptEvent start; start.kind = auth::ScriptEvent::Kind::call;
        start.key = {1, 16, 1, 0}; start.target = 1; start.name = "Start";
        expect(timer.scheduler->submit_event(start).has_value(), "start query timer");
        auth::ServiceOptions time; time.time_tick = 0;
        expect(timer.scheduler->service(executor, time).has_value(), "query timer starts at upstream zero");
        const auto timer_bytes = timer.scheduler->save().value();
        auto timer_resumed = fresh();
        expect(timer_resumed.scheduler->load(timer_bytes).has_value() && timer_resumed.scheduler->save().value() == timer_bytes,
            "pending upstream-time timer survives exact save/load");
        time.time_tick = 90000;
        const auto fire = timer.scheduler->service(executor, time); const auto restored_fire = timer_resumed.scheduler->service(executor, time);
        expect(fire && restored_fire && fire.value().commands.size() == 1 && restored_fire.value().commands.size() == 1
            && auth::test::text(fire.value().commands.front()) == "1#0 report fired 90000"
            && auth::test::text(restored_fire.value().commands.front()) == "1#0 report fired 90000",
            "one-second timer fires after sparse upstream jump rather than thirty invocations");
        expect(timer.scheduler->state_hash().value() == timer_resumed.scheduler->state_hash().value(), "timer continuation matches uninterrupted state");
    }
    pinned_manifest_identity();
    const eawr::sim::InlineExecutor inline_executor;
    const Run reference = reference_run(inline_executor);
    std::size_t lines = 0;
    for (const std::string& tick : reference.ticks) lines += static_cast<std::size_t>(std::count(tick.begin(), tick.end(), '\n'));
    expect(lines > 300, "the scenario produces output");
    std::cout << "reference: " << lines << " lines, final state hash " << reference.hashes.back() << '\n';
    for (const std::string_view needle : {"guarded attempt to yield across", "EAWR-SCRIPT-0211", "R 12", "short done", "timer once",
                                          "doomed alive 5", "signal 5"}) {
        bool found = false;
        for (const std::string& tick : reference.ticks) found = found || tick.find(needle) != std::string::npos;
        expect(found, "reference output contains '" + std::string(needle) + "'");
    }
    if (!golden_final_hash.empty()) expect(reference.hashes.back() == golden_final_hash, "golden final state hash");
    // Hashes of distinct barriers differ; a rerun reproduces them.
    expect(reference.hashes[3] != reference.hashes[4], "state hash changes with the state");
    const Run again = reference_run(inline_executor);
    expect(again.hashes == reference.hashes && again.ticks == reference.ticks, "reference run is reproducible");

    for (const int saved : {0, 1, 2, 3, 4, 5, 7, 9, 10, 13, 21, 29}) {
        const std::string label = "save at " + std::to_string(saved);
        const std::string bytes = save_at(saved, inline_executor);
        Session session = loaded(bytes);
        expect(state_hash(session) == reference.hashes[static_cast<std::size_t>(saved)], label + ": loaded state hash");
        auto resaved = session.scheduler->save();
        expect(resaved.has_value() && resaved.value() == bytes, label + ": re-saving a loaded state gives the same bytes");
        std::string old_frame(auth::state_hash_identity);
        old_frame.push_back('\0'); old_frame += bytes;
        const auto old_digest = eawr::core::sha256_hex(std::span(
            reinterpret_cast<const std::uint8_t*>(old_frame.data()), old_frame.size()));
        expect(state_hash(session) == old_digest, label + ": streamed hash equals the prior framing bytes");
        expect(session.scheduler->completed_tick() == static_cast<std::uint64_t>(saved), label + ": completed tick");
        Run continued;
        continue_run(session, inline_executor, saved + 1, continued);
        compare_continuation(reference, continued, saved, label);
        if (saved == 2) {
            expect(!continued.ticks.empty() && continued.ticks.front().find("report again") != std::string::npos,
                   "a true-returned coroutine restarts after loading its live slot");
        }
    }
    // Loading over a running session replaces its state.
    {
        Session session = persistence_session();
        barrier_actions(session, 0);
        for (int tick = 1; tick <= 6; ++tick) {
            static_cast<void>(service_tick(session, inline_executor));
            barrier_actions(session, tick);
        }
        expect(session.scheduler->load(save_at(13, inline_executor)).has_value(), "load over a running session");
        Run continued;
        continue_run(session, inline_executor, 14, continued);
        compare_continuation(reference, continued, 13, "load over a running session");
    }
}

// ---- workers ----

void run_workers() {
    const eawr::sim::InlineExecutor inline_executor;
    const Run reference = reference_run(inline_executor);
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const std::string label = std::to_string(workers) + " workers";
        const Run run = reference_run(executor);
        expect(run.hashes == reference.hashes && run.ticks == reference.ticks, label + ": uninterrupted run");
        for (const int saved : {2, 10, 17}) {
            const std::string bytes = save_at(saved, executor);
            expect(bytes == save_at(saved, inline_executor), label + ": save bytes at " + std::to_string(saved));
            Session session = loaded(bytes);
            Run continued;
            continue_run(session, executor, saved + 1, continued);
            compare_continuation(reference, continued, saved, label + ", save at " + std::to_string(saved));
        }
    }
    // The #247 load scenario: 24 instances, saved halfway and continued on four workers.
    const auto make = [] {
        return make_session({{"Library/Library.lua", auth::test::scenario_library}, {"Ai.lua", auth::test::scenario_ai}});
    };
    const auto drive = [](Session& session, const eawr::sim::PartitionExecutor& executor, int first, int last,
                          std::vector<std::string>& hashes) {
        for (int tick = first; tick <= last; ++tick) {
            for (std::uint64_t id = 3; id <= 72; id += 3) {
                if (tick % 7 != static_cast<int>(id % 7)) continue;
                auth::ValueList arguments{auth::Value{auth::Handle{7, id % 24}}, auth::Value::number(integer(tick))};
                expect(session.scheduler
                           ->submit_event(dispatch_event({static_cast<std::uint64_t>(tick), 30, id, static_cast<std::uint64_t>(tick) * 100 + id},
                                                         id, "attacked", arguments))
                           .has_value(),
                       "scenario submit");
            }
            step(session, executor);
            hashes.push_back(state_hash(session));
        }
    };
    Session full = make();
    for (std::uint64_t id = 3; id <= 72; id += 3) expect(full.scheduler->create_instance(id, "Ai.lua").has_value(), "scenario create");
    std::vector<std::string> full_hashes;
    drive(full, inline_executor, 1, 90, full_hashes);
    Session first = make();
    for (std::uint64_t id = 3; id <= 72; id += 3) expect(first.scheduler->create_instance(id, "Ai.lua").has_value(), "scenario create");
    std::vector<std::string> hashes;
    drive(first, inline_executor, 1, 45, hashes);
    auto bytes = first.scheduler->save();
    expect(bytes.has_value(), "scenario save");
    // Separate sandboxes can be captured in parallel; the public save bytes
    // and state hash still match the serial writer, including suspended threads.
    struct SaveExecutor final : eawr::sim::PartitionExecutor {
        const eawr::sim::PartitionExecutor& delegate;
        mutable std::size_t save_phases{};
        mutable std::size_t save_partitions{};
        mutable std::size_t sync_phases{};
        explicit SaveExecutor(const eawr::sim::PartitionExecutor& source) : delegate(source) {}
        std::size_t worker_count() const noexcept override { return delegate.worker_count(); }
        eawr::core::Result<void> execute(std::size_t count,
            const std::function<void(std::size_t)>& partition) const override {
            return delegate.execute(count, partition);
        }
        eawr::core::Result<void> execute_phase(std::string_view name, std::size_t count,
            const std::function<void(std::size_t)>& partition) const override {
            if (name == "script-save") { ++save_phases; save_partitions += count; }
            if (name == "script-sync-graphs") {
                ++sync_phases;
                expect(count == eawr::sim::tick_partition_count, "sync graph partitions are fixed");
            }
            return delegate.execute_phase(name, count, partition);
        }
    };
    const auto serial_hash = first.scheduler->state_hash();
    const auto serial_sync = first.scheduler->sync_hash();
    const auto restore_scenario = [&] {
        Session session = make();
        expect(session.scheduler->load(bytes.value()).has_value(), "restore matching sync scenario");
        return session;
    };
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        const SaveExecutor capture(pool);
        const auto parallel_bytes = first.scheduler->save(capture);
        const auto parallel_hash = first.scheduler->state_hash(capture);
        expect(bytes && parallel_bytes && bytes.value() == parallel_bytes.value(),
            "24-instance parallel save: byte-identical on " + std::to_string(workers) + " workers");
        expect(serial_hash && parallel_hash && serial_hash.value() == parallel_hash.value(),
            "24-instance parallel save: hash-identical on " + std::to_string(workers) + " workers");
        expect(capture.save_phases == (workers == 1 ? 0U : 2U)
            && capture.save_partitions == (workers == 1 ? 0U : 2U * eawr::sim::tick_partition_count),
            "24-instance parallel save: one partitioned phase per capture");
        Session restored = restore_scenario();
        const auto sync = restored.scheduler->sync_hash(capture);
        expect(serial_sync && sync && sync.value() == serial_sync.value(),
            "cold parallel sync equals serial bytes on " + std::to_string(workers) + " workers");
        expect(restored.scheduler->sync_graph_encodes() == 24,
            "joined sync captured every dirty sandbox before returning");
        const auto warm = restored.scheduler->sync_hash(capture);
        expect(warm && sync && warm.value() == sync.value() && restored.scheduler->sync_graph_encodes() == 24,
            "warm parallel sync reuses every clean graph");
        expect(capture.sync_phases == (workers == 1 ? 0U : 1U), "clean sync dispatches no phase");
        const auto oracle = restored.scheduler->sync_hash(capture, true);
        expect(oracle && sync && oracle.value() == sync.value() && restored.scheduler->sync_graph_encodes() == 48,
            "parallel full graph oracle agrees with cached digest");
        expect(capture.sync_phases == (workers == 1 ? 0U : 2U), "oracle partitions independent graphs");
        Session serial = restore_scenario();
        step(serial, inline_executor);
        step(restored, pool);
        const auto next = restored.scheduler->sync_hash(capture);
        const auto serial_next = serial.scheduler->sync_hash();
        expect(next && serial_next && next.value() == serial_next.value(),
            "Lua mutation immediately after joined capture remains identical");
        expect(restored.scheduler->save().value() == serial.scheduler->save().value(),
            "save immediately after joined sync retains canonical bytes");
    }
    struct ReverseExecutor final : eawr::sim::PartitionExecutor {
        std::size_t worker_count() const noexcept override { return 8; }
        eawr::core::Result<void> execute(std::size_t count,
            const std::function<void(std::size_t)>& partition) const override {
            while (count != 0) partition(--count);
            return eawr::core::Result<void>::success();
        }
    };
    Session reverse = restore_scenario();
    const auto reverse_sync = reverse.scheduler->sync_hash(ReverseExecutor{});
    expect(reverse_sync && serial_sync && reverse_sync.value() == serial_sync.value(),
        "reverse partition order retains sync digest");
    struct RefusingExecutor final : eawr::sim::PartitionExecutor {
        std::size_t worker_count() const noexcept override { return 8; }
        eawr::core::Result<void> execute(std::size_t count,
            const std::function<void(std::size_t)>& partition) const override {
            if (count != 0) partition(count - 1);
            eawr::core::Diagnostic reason;
            reason.code = auth::codes::invalid_request;
            reason.message = "capture executor failed";
            return eawr::core::Result<void>::failure(std::move(reason));
        }
    };
    const auto refused = first.scheduler->save(RefusingExecutor{});
    expect(!refused && refused.error().message == "capture executor failed",
        "parallel save propagates executor refusal");
    Session cold = restore_scenario();
    const auto refused_sync = cold.scheduler->sync_hash(RefusingExecutor{});
    expect(!refused_sync && refused_sync.error().message == "capture executor failed"
        && cold.scheduler->sync_graph_encodes() == 0, "sync executor refusal publishes no graph caches");
    expect(cold.scheduler->sync_hash().value() == serial_sync.value(), "sync retry after refused phase is identical");
    const auto unchanged = first.scheduler->save();
    expect(bytes && unchanged && bytes.value() == unchanged.value(),
        "executor refusal leaves the scheduler unchanged");
    Session second = make();
    expect(bytes.has_value() && second.scheduler->load(bytes.value()).has_value(), "scenario load");
    const eawr::platform::ThreadWorkerAdapter executor(4);
    drive(second, executor, 46, 90, hashes);
    expect(hashes == full_hashes, "scenario: save at 45, continue on 4 workers");
    second.commands.insert(second.commands.begin(), first.commands.begin(), first.commands.end());
    expect(second.commands == full.commands, "scenario: commands");
    std::cout << "scenario save: " << (bytes ? bytes.value().size() : 0) << " bytes for 24 instances\n";
}

// ---- corruption ----

std::uint64_t mix(std::uint64_t& state) {
    std::uint64_t value = (state += 0x9E3779B97F4A7C15ULL);
    value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ULL;
    value = (value ^ (value >> 27)) * 0x94D049BB133111EBULL;
    return value ^ (value >> 31);
}

void run_corruption(std::uint64_t seed, int rounds) {
    const eawr::sim::InlineExecutor inline_executor;
    const Run reference = reference_run(inline_executor);
    const std::string source = save_at(11, inline_executor);
    const std::string pristine = save_at(7, inline_executor);
    Session target = loaded(pristine);
    const std::string target_hash = state_hash(target);
    expect(target_hash == reference.hashes[7], "target at barrier 7");

    std::size_t rejected = 0;
    std::size_t accepted = 0;
    const auto attempt = [&](const std::string& bytes, const std::string& label) {
        if (trace_attempts) std::cerr << label << std::endl;
        auto result = target.scheduler->load(bytes);
        if (!result) {
            ++rejected;
            expect(result.error().code == auth::codes::load_rejected, label + ": rejection code " + result.error().code);
            if (state_hash(target) != target_hash) {
                expect(false, label + ": a rejected load changed the scheduler");
                target = loaded(pristine);
            }
            return;
        }
        // A mutation can decode to another valid state: it must stay usable.
        ++accepted;
        auto saved = target.scheduler->save();
        if (saved) {
            Session reloaded = persistence_session();
            auto reload = reloaded.scheduler->load(saved.value());
            expect(reload.has_value(), label + ": accepted state re-loads: " + (reload ? std::string() : reload.error().message));
        }
        for (int tick = 0; tick < 3; ++tick) {
            if (!target.scheduler->service(inline_executor)) break;
        }
        expect(target.scheduler->load(pristine).has_value(), label + ": reset");
    };
    for (std::size_t size = 0; size < source.size(); size += size < 512 ? 1 : 61) {
        attempt(source.substr(0, size), "truncated to " + std::to_string(size));
    }
    attempt(source + '\0', "trailing byte");
    std::uint64_t random = seed;
    for (int round = 0; round < rounds; ++round) {
        std::string bytes = source;
        std::string label = "mutation round " + std::to_string(round) + ":";
        const int flips = 1 + static_cast<int>(mix(random) % 3);
        for (int flip = 0; flip < flips; ++flip) {
            const std::size_t position = static_cast<std::size_t>(mix(random) % bytes.size());
            bytes[position] = static_cast<char>(bytes[position] ^ static_cast<char>(1 + mix(random) % 255));
            label += " byte " + std::to_string(position);
        }
        attempt(bytes, label);
    }
    std::cout << "corruption: " << rejected << " rejected, " << accepted << " accepted as other valid states\n";
    expect(rejected > static_cast<std::size_t>(rounds) / 2, "corrupted saves are rejected");
    // After every rejection the target still continues exactly like the reference.
    expect(state_hash(target) == target_hash, "target unchanged after the corruption rounds");
    Run continued;
    continue_run(target, inline_executor, 8, continued);
    compare_continuation(reference, continued, 7, "target after corruption rounds");
}

// ---- rejects ----

// Replaces the only occurrence of a little-endian u32 in a save.
bool patch_u32(std::string& bytes, std::uint32_t from, std::uint32_t to) {
    char needle[4];
    char replacement[4];
    for (int index = 0; index < 4; ++index) {
        needle[index] = static_cast<char>((from >> (8 * index)) & 0xFF);
        replacement[index] = static_cast<char>((to >> (8 * index)) & 0xFF);
    }
    const std::string_view pattern(needle, 4);
    const std::size_t found = bytes.find(pattern);
    if (found == std::string::npos || bytes.find(pattern, found + 1) != std::string::npos) return false;
    bytes.replace(found, 4, replacement, 4);
    return true;
}

void expect_rejected(Session& session, const std::string& bytes, std::string_view reason, const std::string& label) {
    const std::string before = state_hash(session);
    auto result = session.scheduler->load(bytes);
    expect(!result && result.error().code == auth::codes::load_rejected &&
               result.error().message.find(reason) != std::string::npos,
           label + ": " + (result ? std::string("accepted") : result.error().message));
    expect(state_hash(session) == before, label + ": scheduler unchanged");
}

// #8946: a save of another binding list loads by binding name when the host allows it.
void run_binding_upgrade() {
    const eawr::sim::InlineExecutor inline_executor;
    const Run reference = reference_run(inline_executor);
    constexpr int saved_tick = 8;
    Session original;
    const std::string bytes = save_at(saved_tick, inline_executor, &original);
    const std::string original_hash = state_hash(original);
    for (const int variant : {1, 2}) {
        const std::string label = "variant " + std::to_string(variant) + ": ";
        {
            Session other = persistence_session_with(variant);
            expect_rejected(other, bytes, "other bindings", label + "refused unless the host allows an upgrade");
        }
        Session upgraded = persistence_session_with(variant);
        upgraded.scheduler->allow_binding_upgrade();
        auto result = upgraded.scheduler->load(bytes);
        expect(result.has_value(), label + "load: " + (result ? std::string() : result.error().message));
        if (!result) continue;
        const auto& upgrade = upgraded.scheduler->binding_upgrade();
        expect(upgrade.has_value(), label + "the load records its upgrade");
        if (!upgrade) continue;
        expect(upgrade->saved_names.size() + 1 == upgrade->running_names.size() && upgrade->remap.size() == upgrade->saved_names.size()
                   && upgrade->inverse.size() == upgrade->running_names.size(), label + "list sizes");
        bool moved = false;
        for (std::size_t index = 0; index < upgrade->remap.size(); ++index) {
            expect(upgrade->running_names.at(upgrade->remap[index]) == upgrade->saved_names[index], label + "a binding keeps its name");
            expect(upgrade->inverse.at(upgrade->remap[index]) == index, label + "the inverse maps back");
            moved = moved || upgrade->remap[index] != index;
        }
        expect(moved == (variant == 1), label + "numbers move only when the new binding came first");
        expect(std::count(upgrade->inverse.begin(), upgrade->inverse.end(), std::numeric_limits<std::uint32_t>::max()) == 1,
               label + "exactly the new binding has no saved number");
        // The restored state saved the way the older build saved it is the loaded save, byte for byte.
        const auto older = upgraded.scheduler->save_before_binding_upgrade();
        expect(older.has_value() && older.value() == bytes, label + "saved as the older build equals the loaded bytes");
        // Its digest in that view is the original's; in the running view it is another one.
        const std::string running_hash = state_hash(upgraded);
        upgraded.scheduler->set_pre_upgrade_view(true);
        expect(state_hash(upgraded) == original_hash, label + "pre-upgrade view digest equals the original's");
        upgraded.scheduler->set_pre_upgrade_view(false);
        expect(running_hash != original_hash && state_hash(upgraded) == running_hash, label + "running view digest differs and is stable");
        // The same script output as the session that made the save.
        Run continued;
        continue_run(upgraded, inline_executor, saved_tick + 1, continued);
        for (int tick = saved_tick + 1; tick <= total_ticks; ++tick)
            expect(continued.ticks[static_cast<std::size_t>(tick - saved_tick - 1)] == reference.ticks[static_cast<std::size_t>(tick - 1)],
                   label + "output of tick " + std::to_string(tick));
        // A new save carries the running list, so it needs no upgrade to load here.
        const auto resaved = upgraded.scheduler->save();
        expect(resaved.has_value() && resaved.value() != bytes, label + "a new save holds the running list");
        Session again = persistence_session_with(variant);
        expect(resaved && again.scheduler->load(resaved.value()).has_value() && !again.scheduler->binding_upgrade(),
               label + "and loads without an upgrade");
    }
    // A binding the save used and the session lacks is refused, even when upgrades are allowed; the scheduler stays as it was.
    {
        Session maker = persistence_session_with(2);
        barrier_actions(maker, 0);
        for (int tick = 1; tick <= saved_tick; ++tick) {
            static_cast<void>(service_tick(maker, inline_executor));
            barrier_actions(maker, tick);
        }
        const auto wider = maker.scheduler->save();
        expect(wider.has_value(), "save with the extra binding");
        Session narrower = persistence_session();
        narrower.scheduler->allow_binding_upgrade();
        if (wider) expect_rejected(narrower, wider.value(), "'Test_Extra' that this session does not have", "removed binding");
    }
}

void run_rejects() {
    const eawr::sim::InlineExecutor inline_executor;
    const std::string bytes = save_at(8, inline_executor);
    run_inflated_counts(bytes);
    run_value_depth(inline_executor);
    {
        const auto with_added_text = [](const std::string_view added) {
            Session other = make_session({{"Persist.lua", std::string(persist_main) + std::string(added)},
                                          {"Library/Kit.lua", persist_kit},
                                          {"Exit.lua", persist_exit}},
                                         persistence_config());
            static_cast<void>(other.scheduler->register_binding("Test_Self", [](auth::BindingContext&, const auth::ValueList&) {
                return eawr::core::Result<auth::ValueList>::success({});
            }));
            return other;
        };
        Session edited = with_added_text("\nEditedModule = true\n");
        expect_rejected(edited, bytes, "other modules", "edited module");
        // CS-05: a module is the program it compiles to, so another comment is the same module.
        Session commented = with_added_text("\n-- edited\n");
        expect(commented.scheduler->load(bytes).has_value(), "a module with another comment loads the save");
    }
    {
        auth::SessionConfig config = persistence_config();
        config.seed += 1;
        Session other = persistence_session(config);
        expect_rejected(other, bytes, "other settings", "other seed");
    }
    {
        Session other = make_session({{"Persist.lua", persist_main}, {"Library/Kit.lua", persist_kit}, {"Exit.lua", persist_exit}},
                                     persistence_config());
        expect_rejected(other, bytes, "other bindings", "missing binding");
    }
    {
        Session other = persistence_session();
        expect_rejected(other, bytes.substr(0, bytes.size() - 1), "", "truncated");
        expect_rejected(other, bytes + "x", "trailing", "trailing bytes");
        expect_rejected(other, "", "", "empty");
    }
    // Quotas: a save whose content exceeds the session quotas fails even when
    // its header matches (the header is patched to the tighter session).
    const auto quota_save = [&](auth::Quotas quotas) {
        auth::SessionConfig config = persistence_config();
        config.quotas = quotas;
        Session session = persistence_session(config);
        barrier_actions(session, 0);
        for (int tick = 1; tick <= 8; ++tick) {
            static_cast<void>(service_tick(session, inline_executor));
            barrier_actions(session, tick);
        }
        auto saved = session.scheduler->save();
        expect(saved.has_value(), "quota save");
        return saved ? saved.value() : std::string();
    };
    {
        auth::Quotas quotas;
        quotas.thread_slots = 0x00C0FFEE;
        std::string patched = quota_save(quotas);
        expect(patch_u32(patched, 0x00C0FFEE, 3), "patch thread slot quota");
        quotas.thread_slots = 3;
        auth::SessionConfig config = persistence_config();
        config.quotas = quotas;
        Session other = persistence_session(config);
        expect_rejected(other, patched, "thread slot quota", "thread slot quota");
    }
    {
        auth::Quotas quotas;
        quotas.registrations = 0x00BEEF01;
        std::string patched = quota_save(quotas);
        expect(patch_u32(patched, 0x00BEEF01, 1), "patch registration quota");
        quotas.registrations = 1;
        auth::SessionConfig config = persistence_config();
        config.quotas = quotas;
        Session other = persistence_session(config);
        expect_rejected(other, patched, "quota exceeded", "registration quota");
    }
    {
        auth::Quotas quotas;
        quotas.identities = 0x00FACE01;
        std::string patched = quota_save(quotas);
        expect(patch_u32(patched, 0x00FACE01, 4), "patch identity quota");
        quotas.identities = 4;
        auth::SessionConfig config = persistence_config();
        config.quotas = quotas;
        Session other = persistence_session(config);
        expect_rejected(other, patched, "identity count or quota", "identity quota");
    }
    // A host exception in a binding fails only its instance (#6703): the service reports it and the session still saves.
    {
        Session session = script_session("function Main() Test_Throw() end\nCreate_Thread(\"Main\")");
        static_cast<void>(session.scheduler->register_binding("Test_Throw", [](auth::BindingContext&, const auth::ValueList& arguments) {
            static_cast<void>(std::get<std::string>(arguments.at(0).data));
            return eawr::core::Result<auth::ValueList>::success({});
        }));
        expect(session.scheduler->create_instance(1, "Main.lua").has_value(), "create throwing instance");
        expect(session.scheduler->service(inline_executor).has_value(), "a host exception fails the instance, not the service");
        expect(session.scheduler->save().has_value(), "the session still saves after an instance failed");
    }
    // A session whose partition phase fails is aborted and refuses to save.
    {
        struct FailingExecutor final : eawr::sim::PartitionExecutor {
            std::size_t worker_count() const noexcept override { return 1; }
            eawr::core::Result<void> execute(std::size_t, const std::function<void(std::size_t)>&) const override {
                eawr::core::Diagnostic reason; reason.code = auth::codes::invalid_request; reason.message = "phase failed";
                return eawr::core::Result<void>::failure(std::move(reason));
            }
            eawr::core::Result<void> execute_phase(std::string_view, std::size_t count,
                const std::function<void(std::size_t)>& partition) const override { return execute(count, partition); }
        };
        Session session = script_session("function Main() end\nCreate_Thread(\"Main\")");
        expect(session.scheduler->create_instance(1, "Main.lua").has_value(), "create instance for the failing phase");
        expect(!session.scheduler->service(FailingExecutor{}).has_value(), "a failed partition phase aborts the session");
        auto saved = session.scheduler->save();
        expect(!saved && saved.error().code == auth::codes::session_abort, "an aborted session does not save");
    }
    // The combined authoritative hash is domain separated from both inputs.
    const std::string world(64, 'a');
    const std::string script(64, 'b');
    const std::string combined = auth::authoritative_state_sha256(7, world, script);
    expect(combined.size() == 64 && combined != auth::authoritative_state_sha256(8, world, script) &&
               combined != auth::authoritative_state_sha256(7, script, world),
           "authoritative state hash");
}

} // namespace

using namespace lua_persistence_test_support;

int main(int argc, char** argv) {
    const std::string_view mode = argc > 1 ? argv[1] : "";
    if (mode == "roundtrip") {
        run_roundtrip();
    } else if (mode == "workers") {
        run_workers();
    } else if (mode == "corruption") {
        // corruption [trace] [seed rounds]: CTest runs the default 3,000 rounds.
        std::vector<std::string_view> options(argv + 2, argv + argc);
        trace_attempts = !options.empty() && options.front() == "trace";
        if (trace_attempts) options.erase(options.begin());
        const std::uint64_t seed = options.size() == 2 ? std::stoull(std::string(options[0])) : 248;
        const int rounds = options.size() == 2 ? std::stoi(std::string(options[1])) : 3000;
        run_corruption(seed, rounds);
    } else if (mode == "rejects") {
        run_rejects();
    } else if (mode == "bindings") {
        run_binding_upgrade();
    } else if (mode == "dump") {
        // The reference run's output, for reading the scenario.
        const eawr::sim::InlineExecutor inline_executor;
        const Run reference = reference_run(inline_executor);
        for (std::size_t tick = 0; tick < reference.ticks.size(); ++tick) {
            std::cout << "-- tick " << tick + 1 << ' ' << reference.hashes[tick + 1] << '\n' << reference.ticks[tick];
        }
        // `dump <tick> <file>` also writes the save at that barrier.
        if (argc > 3) {
            const std::string bytes = save_at(std::stoi(argv[2]), inline_executor);
            std::ofstream(argv[3], std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }
    } else {
        std::cerr << "usage: lua_persistence_tests roundtrip | workers | corruption | rejects | bindings | dump\n";
        return 2;
    }
    if (failures != 0) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "passed\n";
    return 0;
}
