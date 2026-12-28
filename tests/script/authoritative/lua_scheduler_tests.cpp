#include "lua_sandbox_support.hpp"
#include "eawr/core/script_profile.hpp"
#include "../../support/reverse_partition_executor.hpp"

#include <atomic>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <functional>
#include <map>
#include <new>
#include <stdexcept>
#include <type_traits>

namespace lua_sandbox_test_support {

namespace {
struct WalletShadow final : auth::ImmediateEffectState {
    // Work counters of the host-work contracts: every copy of a shadow, and the units a query reports scanning.
    static inline unsigned clones = 0;
    static inline std::uint64_t scan_cost = 0;
    static inline std::uint64_t clone_weight = 1; // what one copy of this shadow costs the instance that makes it
    std::int64_t balance{};
    std::uint64_t next_id{1};
    std::vector<std::uint64_t> objects;
    mutable std::uint64_t pending_work{};
    std::unique_ptr<auth::ImmediateEffectState> clone() const override { ++clones; return std::make_unique<WalletShadow>(*this); }
    std::uint64_t clone_units() const noexcept override { return clone_weight; }
    std::uint64_t take_query_work() noexcept override { return std::exchange(pending_work, std::uint64_t{0}); }
    eawr::core::Result<auth::ValueList> apply(std::string_view action, const auth::ValueList& args) override {
        using Result = eawr::core::Result<auth::ValueList>;
        if (action == "spawn") {
            objects.push_back(next_id++);
            return Result::success({auth::Value{auth::Handle{9, objects.back()}}});
        }
        balance += b64::to_int64_truncate(std::get<LuaNumber>(args.at(0).data).repr);
        if (action == "fail") {
            eawr::core::Diagnostic error; error.code = "test.refused"; error.message = "action refused after a private write";
            return Result::failure(error);
        }
        return Result::success({});
    }
    eawr::core::Result<auth::ValueList> query(std::string_view name, const auth::ValueList&) const override {
        pending_work += scan_cost;
        return eawr::core::Result<auth::ValueList>::success({auth::Value::number(LuaNumber(
            name == "count" ? static_cast<std::int64_t>(objects.size()) : balance))});
    }
};
struct WalletHost final : auth::ImmediateEffectHost {
    WalletShadow state;
    unsigned publications{};
    mutable unsigned captures{};
    bool refuse{};
    bool explode{}; // publication throws a bad allocation after taking the batch (memory exhaustion in the host)
    std::function<void(std::string_view)> observe;
    eawr::core::Result<std::unique_ptr<auth::ImmediateEffectState>> capture() const override {
        if (observe) observe("capture");
        ++captures;
        return eawr::core::Result<std::unique_ptr<auth::ImmediateEffectState>>::success(state.clone());
    }
    eawr::core::Result<void> publish(std::unique_ptr<auth::ImmediateEffectState> shadow) override {
        if (observe) observe("publish");
        if (explode) throw std::bad_alloc();
        if (refuse) {
            eawr::core::Diagnostic error; error.code = "test.publish"; error.message = "publication refused";
            return eawr::core::Result<void>::failure(error);
        }
        state = dynamic_cast<const WalletShadow&>(*shadow);
        ++publications;
        return eawr::core::Result<void>::success();
    }
};

void immediate_contracts() {
    const std::string source = R"LUA(
function Good()
    local before = Read()
    Add(Self())
    Test_Report(before, Read(), Spawn(), Count())
end
function Failed()
    Add(1000) Spawn() Test_Report('discard') error('rollback')
end
function Caught()
    local before = Read()
    local ok = pcall(function() Fail(1000) end)
    Test_Report(ok, before == Read())
end
function Quota() Add(1000) Spawn() while true do end end
function DispatchFailure() Add(1000) Spawn() error('dispatch rollback') end
Register_Event('Bad', DispatchFailure)
)LUA";
    std::vector<std::string> baseline;
    std::string digest;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auth::SessionConfig config = default_config(); config.quotas.instructions_per_service = 10000;
        Session session = make_session({{"Main.lua", source}, {"Root.lua", "Add(7) Seen = Read()"},
            {"BadRoot.lua", "Add(999) Spawn() error('bad root')"}}, config);
        auto host = std::make_shared<WalletHost>();
        expect(static_cast<bool>(session.scheduler->register_binding("Self", [](auth::BindingContext& context, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value::number(LuaNumber(context.instance()))});
        })), "register instance identity");
        expect(static_cast<bool>(session.scheduler->set_immediate_effect_host(host, 4)), "register bounded immediate host");
        for (const auto& action : {"Add", "Fail", "Spawn"}) {
            const std::string verb = action == std::string_view("Add") ? "add" : action == std::string_view("Fail") ? "fail" : "spawn";
            expect(static_cast<bool>(session.scheduler->register_binding(action, [verb](auth::BindingContext& context, const auth::ValueList& args) {
                return context.apply_immediate(verb, args);
            })), "register immediate action");
        }
        for (const auto& name : {"Read", "Count"}) {
            const std::string query = name == std::string_view("Read") ? "credits" : "count";
            expect(static_cast<bool>(session.scheduler->register_binding(name, [query](auth::BindingContext& context, const auth::ValueList& args) {
                return context.query_immediate(query, args);
            })), "register immediate query");
        }
        expect(!session.scheduler->create_instance(8, "BadRoot.lua") && host->state.balance == 0 && host->state.next_id == 1,
            "failed root discards cash and identity allocation");
        expect(static_cast<bool>(session.scheduler->create_instance(9, "Root.lua")) && host->state.balance == 7, "successful root publishes immediately");
        expect(std::get<LuaNumber>(session.scheduler->read_global(9, "Seen").value()->data) == LuaNumber(7), "root reads its write");
        expect(static_cast<bool>(session.scheduler->remove_instance(9)), "remove root probe");
        for (const std::uint64_t id : {3U, 2U, 1U}) expect(static_cast<bool>(session.scheduler->create_instance(id, "Main.lua")), "reverse instance creation");
        const auto post = [&](std::uint64_t id, std::uint64_t sequence, std::string name) {
            auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, id, sequence};
            event.target = id; event.kind = auth::ScriptEvent::Kind::call; event.name = std::move(name);
            expect(static_cast<bool>(session.scheduler->submit_event(std::move(event))), "post native contract event");
        };
        post(1, 0, "Good"); post(1, 1, "Failed"); post(1, 2, "Caught");
        auth::ScriptEvent dispatched = dispatch_event({1, auth::first_simulation_producer, 1, 3}, 1, "Bad", {});
        expect(static_cast<bool>(session.scheduler->submit_event(std::move(dispatched))), "post failed registered handler");
        post(2, 0, "Good"); post(2, 1, "Quota"); post(3, 0, "Good");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto result = session.scheduler->service(executor);
        expect(static_cast<bool>(result), "immediate service completes despite Lua error and quota fault");
        if (!result) continue;
        std::vector<std::string> commands;
        for (const auto& command : result.value().commands) commands.push_back(text(command));
        expect(host->state.balance == 11 && host->state.objects == std::vector<std::uint64_t>{1, 2} && host->state.next_id == 3,
            "failed handler and whole faulted instance discard all cash, objects and identities");
        expect(commands == std::vector<std::string>{"1#0 report 7 8 handle(9,1) 1", "1#1 report false true", "3#0 report 8 11 handle(9,2) 2"},
            "same-call reads and later canonical instance see successful writes only: " + joined(commands));
        expect(host->publications == 2, "one root publication and one whole-service publication");
        expect(result.value().diagnostics.size() == 3 && result.value().removed_instances == std::vector<std::uint64_t>{2}, "rollback diagnostics and quota removal");
        const auto hash = session.scheduler->state_digest();
        if (baseline.empty()) { baseline = commands; digest = hash; }
        else expect(commands == baseline && hash == digest, "immediate equality on one/two/four/eight workers");
        expect(!session.scheduler->set_immediate_effect_host(host, 1), "native bound rejects existing oversized set");
        host->refuse = true;
        auth::ScriptEvent event; event.key = {2, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Good";
        expect(static_cast<bool>(session.scheduler->submit_event(event)), "post refused publish");
        const auto refused = session.scheduler->service(executor);
        expect(static_cast<bool>(refused) && host->state.balance == 11 && host->state.next_id == 3
            && refused.value().removed_instances == std::vector<std::uint64_t>{1, 3} && refused.value().commands.empty()
            && refused.value().diagnostics.size() == 2 && refused.value().diagnostics.front().code == auth::codes::script_error
            && refused.value().diagnostics.front().message.find("could not be published") != std::string::npos,
            "a refused publication retires its whole chain (the contributor and the instance serviced beside it), each with a diagnostic, and leaks nothing");
        host->refuse = false;
        expect(static_cast<bool>(session.scheduler->create_instance(3, "Main.lua")), "recreate the retired chain member");
        auth::ScriptEvent next; next.key = {3, auth::first_simulation_producer, 3, 0};
        next.target = 3; next.kind = auth::ScriptEvent::Kind::call; next.name = "Good";
        expect(static_cast<bool>(session.scheduler->submit_event(next)), "post after the refusal");
        expect(static_cast<bool>(session.scheduler->service(executor)) && host->state.balance == 14,
            "the session goes on after the refusal and a fresh instance works");
    }
    // A refused publication retires the whole chain: an instance that ran after a contributor saw its dropped effects, and
    // one that ran before it is in the same batch's chain. Whichever side the reader is on, both are retired and nothing
    // of either is published.
    for (const bool reader_first : {false, true}) {
        Session session = script_session("function Contribute() Add(1) end function Peek() Test_Report(Read()) end");
        auto host = std::make_shared<WalletHost>();
        expect(static_cast<bool>(session.scheduler->register_binding("Add", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.apply_immediate("add", args);
        })), "register chain action");
        expect(static_cast<bool>(session.scheduler->register_binding("Read", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.query_immediate("credits", args);
        })), "register chain query");
        expect(static_cast<bool>(session.scheduler->set_immediate_effect_host(host, 4)), "chain host");
        for (const std::uint64_t id : {1U, 3U}) expect(static_cast<bool>(session.scheduler->create_instance(id, "Main.lua")), "chain instance");
        const std::uint64_t writer = reader_first ? 3 : 1, reader = reader_first ? 1 : 3;
        const auto post = [&](std::uint64_t id, std::string name) {
            auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, id, 0};
            event.target = id; event.kind = auth::ScriptEvent::Kind::call; event.name = std::move(name);
            expect(static_cast<bool>(session.scheduler->submit_event(std::move(event))), "post chain event");
        };
        post(writer, "Contribute"); post(reader, "Peek");
        host->refuse = true;
        const eawr::sim::InlineExecutor executor;
        const auto refused = session.scheduler->service(executor);
        const auto reader_note = refused ? std::find_if(refused.value().diagnostics.begin(), refused.value().diagnostics.end(),
            [&](const auto& row) { return row.instance == reader; }) : decltype(refused.value().diagnostics.end()){};
        expect(static_cast<bool>(refused) && refused.value().removed_instances == std::vector<std::uint64_t>{1, 3}
            && refused.value().commands.empty() && host->state.balance == 0 && refused.value().diagnostics.size() == 2
            && reader_note != refused.value().diagnostics.end()
            && reader_note->message.find("chain is retired") != std::string::npos,
            std::string("a refused publication retires every instance of its chain, ") + (reader_first ? "the reader first" : "the reader after the writer"));
    }
    // An exception out of the host's publication (memory exhaustion while it changes the world) is the one terminal path: the
    // world may be half published, so the service fails with the session-abort code instead of carrying on.
    {
        Session session = script_session("function Contribute() Add(1) end");
        auto host = std::make_shared<WalletHost>();
        expect(static_cast<bool>(session.scheduler->register_binding("Add", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.apply_immediate("add", args);
        })), "register publication action");
        expect(static_cast<bool>(session.scheduler->set_immediate_effect_host(host, 4)), "publication host");
        expect(static_cast<bool>(session.scheduler->create_instance(1, "Main.lua")), "publication instance");
        auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Contribute";
        expect(static_cast<bool>(session.scheduler->submit_event(std::move(event))), "post publication event");
        host->explode = true;
        const eawr::sim::InlineExecutor executor;
        const auto exploded = session.scheduler->service(executor);
        expect(!exploded && exploded.error().code == auth::codes::session_abort,
            "an exception out of the host's publication ends the service with the session-abort code");
    }
    {
        Session session = script_session("function Main() Add(5) coroutine.yield(true) Add(999) error('resume rollback') end Create_Thread('Main')");
        auto host = std::make_shared<WalletHost>();
        expect(static_cast<bool>(session.scheduler->register_binding("Add", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.apply_immediate("add", args);
        })), "register coroutine action");
        expect(static_cast<bool>(session.scheduler->set_immediate_effect_host(host, 1)), "coroutine native host");
        const eawr::sim::InlineExecutor executor;
        expect(static_cast<bool>(session.scheduler->create_instance(1, "Main.lua")), "create native coroutine");
        expect(static_cast<bool>(session.scheduler->service(executor)) && host->state.balance == 5, "successful yield publishes writes");
        const auto saved = session.scheduler->save();
        expect(static_cast<bool>(saved), "save native coroutine at barrier");
        expect(static_cast<bool>(session.scheduler->service(executor)) && host->state.balance == 5, "failed resume discards only current resume");
        expect(host->publications == 1, "rolled-back service needs no native publication");
        expect(saved && static_cast<bool>(session.scheduler->load(saved.value())), "load retains runtime immediate host");
        expect(static_cast<bool>(session.scheduler->service(executor)) && host->state.balance == 5, "restored coroutine has the same native rollback");
    }
    // S9a: chains. Instances of one owner run in ID order over a shadow of their own, the chains run in ascending
    // owner order, and every chain publishes before the next one captures. The worker count and the order the
    // partitions run in never show: the inline run, 1/2/4/8 workers and a highest-first executor agree.
    struct ChainRun {
        std::vector<std::string> commands;
        std::vector<std::uint64_t> selections;
        std::vector<std::string> scope_events;
        bool succeeded{};
        unsigned publications{}, captures{};
        std::int64_t balance{};
        bool operator==(const ChainRun&) const = default;
    };
    const auto run_chains = [&](const eawr::sim::PartitionExecutor& executor, bool chained, const std::string& chain_source,
                                bool select_frontier = false, bool refuse_publication = false) {
        Session session = make_session({{"Main.lua", chain_source}});
        auto host = std::make_shared<WalletHost>();
        expect(static_cast<bool>(session.scheduler->register_binding("Self", [](auth::BindingContext& context, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value::number(LuaNumber(context.instance()))});
        })), "register chain identity");
        expect(static_cast<bool>(session.scheduler->set_immediate_effect_host(host, 4)), "chain host");
        expect(static_cast<bool>(session.scheduler->register_binding("Add", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.apply_immediate("add", args);
        })), "register chain action");
        expect(static_cast<bool>(session.scheduler->register_binding("Read", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.query_immediate("credits", args);
        })), "register chain query");
        for (const std::uint64_t id : {1U, 2U, 3U}) {
            expect(static_cast<bool>(session.scheduler->create_instance(id, "Main.lua")), "create chain instance");
            auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, id, 0};
            event.target = id; event.kind = auth::ScriptEvent::Kind::call; event.name = "Good";
            expect(static_cast<bool>(session.scheduler->submit_event(std::move(event))), "post chain event");
        }
        auth::ServiceOptions options;
        if (chained) options.chain_of = [](std::uint64_t instance) -> std::uint64_t { return instance == 2 ? 10 : 20; };
        std::vector<std::uint64_t> selections;
        std::vector<std::string> scope_events;
        std::optional<std::uint64_t> active_owner;
        if (select_frontier) options.begin_chain = [&](std::uint64_t owner) {
            expect(!active_owner, "previous player scope is released before selecting another chain");
            active_owner = owner;
            scope_events.push_back("begin:" + std::to_string(owner));
            selections.push_back(owner); host->state.balance = static_cast<std::int64_t>(owner);
            std::shared_ptr<void> scope(new std::uint64_t(owner), [&](void* value) {
                const auto* selected = static_cast<std::uint64_t*>(value);
                expect(active_owner && *active_owner == *selected, "scope restores the selected player");
                scope_events.push_back("end:" + std::to_string(*selected));
                active_owner.reset();
                delete selected;
            });
            return eawr::core::Result<std::shared_ptr<void>>::success(std::move(scope));
        };
        if (select_frontier) host->observe = [&](std::string_view operation) {
            expect(active_owner.has_value(), "capture and publication retain their player scope");
            if (active_owner) scope_events.push_back(std::string(operation) + ":" + std::to_string(*active_owner));
        };
        host->refuse = refuse_publication;
        // Creating an instance captures too; only the service's own captures count.
        const unsigned captured_before = host->captures, published_before = host->publications;
        auto result = session.scheduler->service(executor, options);
        expect(static_cast<bool>(result), "a refused publication fails its instances, never the service");
        expect(!active_owner, "service releases its last scope on success and failure");
        ChainRun run;
        run.succeeded = static_cast<bool>(result);
        run.selections = std::move(selections);
        run.scope_events = std::move(scope_events);
        run.publications = host->publications - published_before; run.captures = host->captures - captured_before;
        run.balance = host->state.balance;
        if (result) for (const auto& command : result.value().commands) run.commands.push_back(text(command));
        return run;
    };
    {
        const std::string chain_source = "function Good() local before = Read() Add(Self()) Test_Report(before, Read()) end";
        const eawr::sim::InlineExecutor inline_executor;
        const auto plain = run_chains(inline_executor, false, chain_source);
        const auto chained = run_chains(inline_executor, true, chain_source);
        expect(plain.commands == std::vector<std::string>{"1#0 report 0 1", "2#0 report 1 3", "3#0 report 3 6"}, "one chain runs in ID order: " + joined(plain.commands));
        // Owner 10 (instance 2) runs first; owner 20 (instances 1 and 3) captures after its publication.
        expect(chained.commands == std::vector<std::string>{"1#0 report 2 3", "2#0 report 0 2", "3#0 report 3 6"}, "chains run per owner in owner order: " + joined(chained.commands));
        expect(plain.balance == 6 && chained.balance == 6, "both orders end with every write");
        expect(plain.publications == 1 && chained.publications == 2, "a chain publishes once, before the next chain captures");
        expect(plain.captures == 1 && chained.captures == 2, "a chain captures once, after the previous chain published");
        for (const std::size_t workers : eawr::platform::determinism_worker_counts()) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            expect(run_chains(executor, false, chain_source) == plain, "the plain chain equals the inline run on every determinism worker count");
            expect(run_chains(executor, true, chain_source) == chained, "the owner chains equal the inline run on every determinism worker count");
        }
        for (const std::size_t reported : {std::size_t{1}, std::size_t{8}}) {
            eawr::test_support::ReverseOrderExecutor reverse(reported);
            expect(run_chains(reverse, true, chain_source) == chained, "running every partition highest-first changes no chain");
            // Every partitioned phase the service ran visited its partitions highest first.
            bool descending = true;
            for (const auto& phase : reverse.phases) descending = descending && phase.descending();
            expect(descending, "the reverse executor visited every phase's partitions highest first");
        }
        // Chains that change nothing publish nothing and share the one capture.
        const std::string readonly_source = "function Good() Test_Report(Read(), Self()) end";
        const auto readonly = run_chains(inline_executor, true, readonly_source);
        expect(readonly.publications == 0 && readonly.captures == 1 && readonly.balance == 0,
            "owner chains that change nothing neither publish nor capture again");
        const auto selected = run_chains(inline_executor, true, readonly_source, true);
        expect(selected.selections == std::vector<std::uint64_t>({10, 20})
            && selected.commands == std::vector<std::string>({"1#0 report 20 1", "2#0 report 10 2", "3#0 report 20 3"})
            && selected.publications == 0 && selected.captures == 2,
            "owner selection precedes capture and refreshes a read-only chain's distinct host frontier");
        expect(selected.scope_events == std::vector<std::string>({"begin:10", "capture:10", "end:10",
            "begin:20", "capture:20", "end:20"}), "read-only scopes end before the next selection and service return");
        const auto scoped_writes = run_chains(inline_executor, true, chain_source, true);
        expect(scoped_writes.scope_events == std::vector<std::string>({"begin:10", "capture:10", "publish:10", "end:10",
            "begin:20", "capture:20", "publish:20", "end:20"}), "each scope includes its canonical publication");
        const auto refused_scope = run_chains(inline_executor, true, chain_source, true, true);
        expect(refused_scope.succeeded && refused_scope.commands.empty() && refused_scope.scope_events == std::vector<std::string>({
            "begin:10", "capture:10", "publish:10", "end:10", "begin:20", "capture:20", "publish:20", "end:20"}),
            "a refused publication releases its player scope, drops its instances' output and the next chain still runs");
        const auto refused_tail = run_chains(inline_executor, false, chain_source, true, true);
        expect(refused_tail.succeeded && refused_tail.commands.empty() && refused_tail.scope_events == std::vector<std::string>({
            "begin:0", "capture:0", "publish:0", "end:0"}), "a refused final publication also releases the unowned tail scope");
        for (const std::size_t workers : eawr::platform::determinism_worker_counts()) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            expect(run_chains(executor, true, readonly_source) == readonly, "the read-only chains equal the inline run on every determinism worker count");
        }
    }
    // A C++ exception out of a binding (here a plain error and a bad allocation) fails that instance with a diagnostic, on
    // the partitioned service and on the ordered immediate one, and the session goes on; the result is the same on every
    // worker count.
    for (const bool immediate : {false, true}) {
        std::vector<std::string> baseline;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            // Each body runs in a thread of its instance: the exception is the service's, not a failed creation.
            Session session = make_session({
                {"Boom.lua", "function main() Test_Report('before') Boom() Test_Report('after') end Create_Thread('main')"},
                {"Fine.lua", "function main() Test_Report('fine') Add(1) end Create_Thread('main')"},
                {"Alloc.lua", "function main() Alloc() end Create_Thread('main')"},
                // A write is staged and then the binding throws in the same instance: the copy-on-write shadow of the
                // failed instance is never adopted, so the write reaches nobody.
                {"Partial.lua", "function main() Add(100) Boom() end Create_Thread('main')"}});
            const std::string label = std::string(immediate ? "immediate" : "partitioned") + " service, " + std::to_string(workers) + " workers: ";
            auto host = std::make_shared<WalletHost>();
            expect(static_cast<bool>(session.scheduler->register_binding("Boom", [](auth::BindingContext&, const auth::ValueList&)
                -> eawr::core::Result<auth::ValueList> { throw std::runtime_error("binding broke"); })), "register throwing binding");
            expect(static_cast<bool>(session.scheduler->register_binding("Alloc", [](auth::BindingContext&, const auth::ValueList&)
                -> eawr::core::Result<auth::ValueList> { throw std::bad_alloc(); })), "register allocating binding");
            expect(static_cast<bool>(session.scheduler->register_binding("Add", [immediate](auth::BindingContext& context, const auth::ValueList& args) {
                return immediate ? context.apply_immediate("add", args) : eawr::core::Result<auth::ValueList>::success({});
            })), "register action");
            if (immediate) expect(static_cast<bool>(session.scheduler->set_immediate_effect_host(host, 4)), "exception host");
            for (const std::uint64_t id : {1U, 2U, 3U, 4U}) {
                const char* module = id == 1 ? "Boom.lua" : id == 2 ? "Fine.lua" : id == 3 ? "Alloc.lua" : "Partial.lua";
                expect(static_cast<bool>(session.scheduler->create_instance(id, module)), label + "create");
            }
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto result = session.scheduler->service(executor);
            expect(static_cast<bool>(result), label + "a binding exception does not fail the service");
            if (!result) continue;
            std::vector<std::string> commands;
            for (const auto& command : result.value().commands) commands.push_back(text(command));
            const auto thrown = std::count_if(result.value().diagnostics.begin(), result.value().diagnostics.end(), [](const auto& diagnostic) {
                return diagnostic.code == auth::codes::script_error && diagnostic.message.find("binding failed on the host") != std::string::npos;
            });
            expect(thrown == 3, label + "each throwing instance has a diagnostic");
            expect(result.value().removed_instances == std::vector<std::uint64_t>{1, 3, 4}
                && commands == std::vector<std::string>{"2#0 report fine"},
                label + "only the throwing instances end and their output is dropped: " + joined(commands));
            expect(!immediate || host->state.balance == 1,
                label + "the other instance's immediate write publishes and the failed instance's earlier write does not");
            expect(static_cast<bool>(session.scheduler->service(executor)), label + "the next service runs");
            if (baseline.empty()) baseline = commands;
            expect(commands == baseline, label + "same result on every worker count");
        }
    }
    {
        Session session = script_session("Immediate()");
        expect(static_cast<bool>(session.scheduler->register_binding("Immediate", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.apply_immediate("add", args);
        })), "register unconfigured native action");
        const auto rejected = session.scheduler->create_instance(1, "Main.lua");
        expect(!rejected && rejected.error().message.find(auth::codes::missing_api) != std::string::npos, "unconfigured profile fails explicitly");
    }
}
// Host-side work is charged and capped like script steps: a script cannot make the host copy, stage or scan without
// bound inside one service. Each loop below ends in a fault diagnostic (never a session failure) within a fixed bound
// counted in deterministic units, and the session serves the next tick.
void host_work_contracts() {
    const auto bind_host_bindings = [](Session& session) {
        expect(static_cast<bool>(session.scheduler->register_binding("Emit", [](auth::BindingContext& context, const auth::ValueList& args) {
            context.issue_command("emit", args);
            return eawr::core::Result<auth::ValueList>::success({});
        })), "register staging binding");
        expect(static_cast<bool>(session.scheduler->register_binding("Sink", [](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({});
        })), "register argument sink");
        expect(static_cast<bool>(session.scheduler->register_binding("Warn", [](auth::BindingContext& context, const auth::ValueList&) {
            context.report(auth::codes::script_warning, "advisory");
            return eawr::core::Result<auth::ValueList>::success({});
        })), "register diagnostic binding");
    };
    // The scripts run in a thread of the instance: the fault is the service's, not a failed creation.
    const auto in_thread = [](const std::string& body) { return "function main() " + body + " end Create_Thread('main')"; };
    const auto faults_with = [&](const std::string& label, const std::string& source, std::string_view code) {
        Session session = script_session(in_thread(source));
        bind_host_bindings(session);
        const auto created = run_script(session);
        expect(created.empty(), label + ": " + created);
        expect(session.removed == std::vector<std::uint64_t>{1}, label + ": the instance is removed");
        expect(any_contains(session.diagnostics, code), label + ": " + std::string(code) + "\n" + joined(session.diagnostics));
        expect(session.commands.empty(), label + ": the faulted service publishes nothing");
        // The session is still usable.
        const eawr::sim::InlineExecutor executor;
        expect(static_cast<bool>(session.scheduler->service(executor)), label + ": the next service runs");
    };
    // A staging loop stops at the per-service cap, long before the instruction budget.
    faults_with("command loop", "while true do Emit(1) end", auth::codes::logical_quota);
    faults_with("post loop", "while true do Test_Signal(1, 0, 'Later') end", auth::codes::logical_quota);
    // A diagnostic is a log line: past its cap it is dropped and the script goes on, but it still costs budget (#9029).
    faults_with("diagnostic loop", "while true do Warn() end", auth::codes::instruction_budget);
    // Bytes copied across the boundary are charged: a 1 MB name copied in a loop pays 1 MB of budget per call.
    faults_with("large name loop", "local name = string.rep('x', 1048576) while true do Emit(name) end", auth::codes::instruction_budget);
    faults_with("table argument loop", "local t = {} for i = 1, 1000 do t[i] = i end while true do Sink(t) end", auth::codes::instruction_budget);
    // The cap is a count: a script under it is untouched.
    {
        Session session = script_session(in_thread("for i = 1, 4000 do Emit(i) end Test_Report('done')"));
        bind_host_bindings(session);
        expect(run_script(session).empty() && session.removed.empty() && session.commands.size() == 4001,
            "4,000 staged commands fit the per-service cap\n" + joined(session.diagnostics));
    }
    // The cap boundary is exact: 4,096 staged commands fit, the 4,097th is the logical-quota fault. Of 1,025 diagnostics
    // the first 1,024 arrive with one line about the rest, and the script keeps its work.
    {
        Session session = script_session(in_thread("for i = 1, 4096 do Emit(i) end"));
        bind_host_bindings(session);
        expect(run_script(session).empty() && session.removed.empty() && session.commands.size() == 4096,
            "exactly 4,096 staged commands fit\n" + joined(session.diagnostics));
    }
    faults_with("4,097 commands", "for i = 1, 4097 do Emit(i) end", auth::codes::logical_quota);
    for (const int count : {1024, 1025, 5000}) {
        Session session = script_session(in_thread("for i = 1, " + std::to_string(count) + " do Warn() end Emit('kept')"));
        bind_host_bindings(session);
        expect(run_script(session).empty() && session.removed.empty() && session.commands.size() == 1
            && session.diagnostics.size() == (count == 1024 ? 1024U : 1025U)
            && any_contains(session.diagnostics, "diagnostics beyond 1024 were dropped this service") == (count != 1024),
            std::to_string(count) + " diagnostics: the script goes on, got " + std::to_string(session.diagnostics.size()) + " lines");
    }
    // A rollback after earlier admitted actions rebuilds the working copy by replaying them, and that rebuild is charged: one
    // call adds 5,000 actions, then every failing call adds one more and rolls back to the 5,000, so a stream of failing calls
    // ends at the budget (a few dozen rebuilds of 5,000 replays) before the 1,024-diagnostic cap.
    {
        Session session = make_session({{"Main.lua", "function Fill() for i = 1, 5000 do Add(1) end end function Bad() Add(1) error('x') end"}});
        auto host = std::make_shared<WalletHost>();
        expect(static_cast<bool>(session.scheduler->register_binding("Add", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.apply_immediate("add", args);
        })), "register rollback action");
        expect(static_cast<bool>(session.scheduler->set_immediate_effect_host(host, 4)), "rollback host");
        expect(static_cast<bool>(session.scheduler->create_instance(1, "Main.lua")), "rollback instance");
        std::uint64_t sequence{};
        const auto call = [&](const char* name) {
            auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, sequence++};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = name;
            expect(static_cast<bool>(session.scheduler->submit_event(std::move(event))), "post rollback call");
        };
        call("Fill");
        for (int index = 0; index < 1500; ++index) call("Bad");
        const eawr::sim::InlineExecutor executor;
        const auto report = session.scheduler->service(executor);
        expect(report && report.value().removed_instances == std::vector<std::uint64_t>{1}
            && std::any_of(report.value().diagnostics.begin(), report.value().diagnostics.end(),
                [](const auto& row) { return row.code == auth::codes::instruction_budget; }),
            "a rollback that replays 5,000 actions is charged: the failing-call stream ends at the budget");
        expect(host->state.balance == 0, "and nothing of the faulted instance publishes");
    }
    // A refused action rebuilds the working copy too, and is priced by the copy it makes (not only by the actions it replays):
    // with a copy that costs 100,000 units a loop of refusals ends within a few dozen of them.
    {
        Session session = script_session(in_thread("Add(1) while true do Count() pcall(Fail, 1) end"));
        auto host = std::make_shared<WalletHost>();
        static std::uint64_t refusals = 0;
        refusals = 0;
        expect(static_cast<bool>(session.scheduler->register_binding("Add", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.apply_immediate("add", args);
        })), "register refusal action");
        expect(static_cast<bool>(session.scheduler->register_binding("Fail", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.apply_immediate("fail", args);
        })), "register refused action");
        expect(static_cast<bool>(session.scheduler->register_binding("Count", [](auth::BindingContext&, const auth::ValueList&) {
            ++refusals;
            return eawr::core::Result<auth::ValueList>::success({});
        })), "register refusal counter");
        expect(static_cast<bool>(session.scheduler->set_immediate_effect_host(host, 4)), "refusal host");
        WalletShadow::clone_weight = 100'000;
        const auto created = run_script(session);
        WalletShadow::clone_weight = 1;
        expect(created.empty() && session.removed == std::vector<std::uint64_t>{1}
            && any_contains(session.diagnostics, auth::codes::instruction_budget) && refusals >= 1 && refusals <= 41,
            "refusals are priced by the copy they make: " + std::to_string(refusals) + " refusals\n" + joined(session.diagnostics));
    }
    // A query's scan is charged: a loop of queries that each report scanning many records ends at the budget.
    {
        Session session = script_session(in_thread("while true do Read() end"));
        auto host = std::make_shared<WalletHost>();
        expect(static_cast<bool>(session.scheduler->register_binding("Read", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.query_immediate("credits", args);
        })), "register scanning query");
        expect(static_cast<bool>(session.scheduler->set_immediate_effect_host(host, 4)), "scan host");
        WalletShadow::scan_cost = 100'000;
        const auto created = run_script(session);
        WalletShadow::scan_cost = 0;
        expect(created.empty() && session.removed == std::vector<std::uint64_t>{1}
            && any_contains(session.diagnostics, auth::codes::instruction_budget),
            "a query loop that scans 100,000 records per call ends at the budget\n" + joined(session.diagnostics));
    }
    // A service of k immediate actions copies the shadow a fixed number of times, not k times.
    std::vector<unsigned> copies;
    for (const int actions : {100, 1000, 4000}) {
        Session session = script_session(in_thread("for i = 1, " + std::to_string(actions) + " do Add(1) end Test_Report(Read())"));
        auto host = std::make_shared<WalletHost>();
        expect(static_cast<bool>(session.scheduler->register_binding("Add", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.apply_immediate("add", args);
        })), "register counting action");
        expect(static_cast<bool>(session.scheduler->register_binding("Read", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.query_immediate("credits", args);
        })), "register counting query");
        expect(static_cast<bool>(session.scheduler->set_immediate_effect_host(host, 4)), "counting host");
        WalletShadow::clones = 0;
        const auto created = run_script(session);
        copies.push_back(WalletShadow::clones);
        expect(created.empty() && session.commands == std::vector<std::string>{"1#0 report " + std::to_string(actions)}
            && host->state.balance == actions, "the actions all land: " + joined(session.diagnostics));
    }
    expect(copies.size() == 3 && copies[0] == copies[1] && copies[1] == copies[2],
        "the shadow is copied a fixed number of times however many actions a service takes: " + std::to_string(copies.at(0)) + ", "
            + std::to_string(copies.at(1)) + ", " + std::to_string(copies.at(2)));
}
} // namespace

// ---- object turns (#3644 A2a, #3702) ----

namespace {

// Runs the partitions of a phase from the last to the first, on the calling thread.
class ReversePartitionExecutor final : public eawr::sim::PartitionExecutor {
public:
    [[nodiscard]] std::size_t worker_count() const noexcept override { return 1; }
    [[nodiscard]] eawr::core::Result<void> execute(
        std::size_t partition_count, const std::function<void(std::size_t)>& partition) const override {
        for (std::size_t index = partition_count; index-- > 0;) partition(index);
        return eawr::core::Result<void>::success();
    }
};

const char* const turn_object_source = R"LUA(
Count = 0
Last = -1
Seed = Test_Random(0)
function Base_Definitions() end
function Barrier() Barrier_Last = Test_Random(0) Test_Report('barrier', Barrier_Last) end
function main()
    while true do
        Count = Count + 1
        Last = Test_Random(0)
        Test_Report('turn', Count, Last)
        coroutine.yield(true)
    end
end
)LUA";

Session make_object_session(const std::vector<std::uint64_t>& ids, const std::map<std::string, std::string>& extra = {},
                            const std::map<std::uint64_t, std::string>& modules = {}, auth::SessionConfig config = default_config()) {
    std::map<std::string, std::string> sources{{"Obj.lua", turn_object_source}};
    sources.insert(extra.begin(), extra.end());
    Session session = make_session(sources, std::move(config));
    std::vector<auth::ObjectScript> objects;
    for (const std::uint64_t id : ids) {
        const auto found = modules.find(id);
        objects.push_back({auth::Handle{1, id}, 1, id, found == modules.end() ? "Obj.lua" : found->second});
    }
    const auto attached = session.scheduler->reconcile_objects(objects);
    expect(attached && attached.value().empty(), "object turn attach");
    return session;
}

void submit_due(Session& session, std::uint64_t id, auth::ScriptEvent::Kind kind, std::uint64_t sequence, std::string name = {}) {
    auth::ScriptEvent event;
    event.key = {session.scheduler->completed_tick() + 1, auth::first_simulation_producer, id, sequence};
    event.target = id;
    event.kind = kind;
    event.name = std::move(name);
    expect(session.scheduler->submit_event(std::move(event)).has_value(), "submit object event");
}

// Pumps `ids` in one turn of the next tick; every report line is appended to `lines`.
auth::ServiceReport turn(Session& session, const eawr::sim::PartitionExecutor& executor, const std::vector<std::uint64_t>& ids,
                         std::uint64_t pump_sequence, std::vector<std::string>* lines = nullptr) {
    for (const std::uint64_t id : ids) submit_due(session, id, auth::ScriptEvent::Kind::pump, pump_sequence);
    auto report = session.scheduler->service_turn(executor, ids);
    expect(report.has_value(), "service_turn: " + (report ? std::string() : report.error().code + " " + report.error().message));
    if (!report) return {};
    if (lines != nullptr) {
        for (const auto& command : report.value().commands) lines->push_back(text(command));
        for (const auto& diagnostic : report.value().diagnostics) lines->push_back("diag " + diagnostic.code);
    }
    return std::move(report).value();
}

std::vector<std::string> only_issuer(const std::vector<std::string>& lines, std::uint64_t issuer) {
    std::vector<std::string> selected;
    const std::string prefix = std::to_string(issuer) + "#";
    for (const std::string& line : lines) if (line.rfind(prefix, 0) == 0) selected.push_back(line);
    return selected;
}

std::int64_t global_number(Session& session, std::uint64_t id, std::string_view name) {
    const auto value = session.scheduler->read_global(id, name);
    if (!value || !value.value() || !std::holds_alternative<LuaNumber>(value.value()->data)) return -1;
    return b64::to_int64_truncate(std::get<LuaNumber>(value.value()->data).repr);
}

// Test_Random(0) returns the draw's word >> 12 as an integer.
std::int64_t unit_word(std::uint64_t tick_key, std::uint64_t id, std::uint64_t draw) {
    return static_cast<std::int64_t>(auth::random_word(default_config().seed, tick_key, id, draw) >> 12);
}

void object_turn_contracts() {
    const eawr::sim::InlineExecutor executor;
    {
        auto config = default_config(); config.galactic_clock = true;
        Session session = make_session({{"Main.lua", "Count=0\nfunction main() while true do Count=Count+1; coroutine.yield(true) end end\nCreate_Thread('main')"}}, config);
        expect(bool(session.scheduler->create_instance(1, "Main.lua")) && bool(session.scheduler->create_instance(2, "Main.lua")),
            "early GC service fixtures start");
        auth::ServiceOptions early; early.early_instance = 1;
        auto first = session.scheduler->service(executor, early);
        expect(first && session.scheduler->completed_tick() == 0 && global_number(session, 1, "Count") == 1
            && global_number(session, 2, "Count") == 0, "early GC service advances only its instance");
        auth::ServiceOptions barrier; barrier.host_paced = [](std::uint64_t id) { return id == 1; };
        auto second = session.scheduler->service(executor, barrier);
        expect(second && session.scheduler->completed_tick() == 1 && global_number(session, 1, "Count") == 1
            && global_number(session, 2, "Count") == 1, "story barrier advances the same tick without pumping scoring twice");
    }
    {
        // SSU-05: a handle is a physical object ID, a direct-creation reference or (MAT-23) a map object that is no unit
        // (from bit 62); nothing between is accepted.
        const std::uint64_t creation = std::uint64_t{1} << 63;
        Session session = make_object_session({3});
        for (const std::uint64_t bad : {creation, std::uint64_t{1} << 37, (std::uint64_t{1} << 61) | 5U}) {
            const auto refused = session.scheduler->reconcile_objects({{auth::Handle{1, bad}, 1, bad, "Obj.lua"}});
            expect(!refused, "SSU-05: an object handle outside the physical IDs and the creation namespace is refused");
        }
        expect(session.scheduler->reconcile_objects({{auth::Handle{1, (std::uint64_t{1} << 62) | 5U}, 1,
            std::uint64_t{1} << 40, "Obj.lua"}}).has_value(), "MAT-23: a map object's handle is accepted");
        Session created = make_object_session({creation | 5U});
        const auto saved = created.scheduler->save();
        Session restored = make_object_session({creation | 5U});
        expect(saved && restored.scheduler->load(saved.value()).has_value(),
            "SSU-05: a creation-namespace handle saves and loads");
    }
    {
        Session session = make_object_session({3});
        const auto saved = session.scheduler->save();
        const auto hash = session.scheduler->state_hash();
        expect(saved && hash, "host-read accounting fixture saves and hashes");
        for (unsigned read = 0; read < 16; ++read) {
            expect(global_number(session, 3, "Count") == 0, "host global read returns the stored value");
            auto missing = session.scheduler->read_global(3, "Never_Authored_By_This_Module");
            expect(missing && missing.value() && std::holds_alternative<std::monostate>(missing.value()->data),
                "host global read preserves absent values");
        }
        expect(saved && session.scheduler->save().value() == saved.value(),
            "host global inspection leaves canonical save bytes and logical quotas unchanged");
        expect(hash && session.scheduler->state_hash().value() == hash.value(),
            "host global inspection leaves the script hash unchanged");
    }
    {
        Session session = make_object_session({3});
        turn(session, executor, {3}, 10);
        submit_due(session, 3, auth::ScriptEvent::Kind::call, 20, "Barrier");
        auth::ServiceOptions options;
        options.defer_instance = [](std::uint64_t id) { return id == 3; };
        for (unsigned held=0;held<4;++held) {
            auto barrier = session.scheduler->service(executor, options);
            expect(barrier && barrier.value().loads.empty()
                && std::holds_alternative<std::monostate>(session.scheduler->read_global(3,"Barrier_Last").value()->data),
                "object owner defers barrier callbacks without double servicing its instance");
        }
        const auto saved=session.scheduler->save();
        Session restored=make_object_session({3});
        expect(saved.has_value(),"deferred callback saves after several barriers");if (!saved) return;
        auto loaded=restored.scheduler->load(saved.value());
        expect(loaded.has_value(),"deferred overdue callback restores after several barriers");
        if (!loaded) { std::cerr<<loaded.error().message<<'\n'; return; }
        expect(restored.scheduler->save().value()==saved.value(),"deferred clock and pending callback bytes restore canonically");
        auto next=session.scheduler->service_turn(executor,{3});
        const eawr::platform::ThreadWorkerAdapter other_workers(4);
        auto back=restored.scheduler->service_turn(other_workers,{3});
        expect(next && back && next.value().commands.size()==1 && back.value().commands.size()==1
            && global_number(session,3,"Count")==1 && global_number(restored,3,"Count")==1
            && global_number(session,3,"Barrier_Last")==global_number(restored,3,"Barrier_Last")
            && session.scheduler->state_hash().value()==restored.scheduler->state_hash().value(),
            "saved deferred callbacks arrive once in the next turn on another worker count without a new pump");
    }
    {
        Session plain=make_session({{"Obj.lua",turn_object_source}});
        expect(bool(plain.scheduler->create_instance(9,"Obj.lua")),"plain deferral guard instance creates");
        const auto before=plain.scheduler->state_hash();
        auth::ServiceOptions options;options.defer_instance=[](std::uint64_t) { return true; };
        auto refused=plain.scheduler->service(executor,options);
        expect(before && !refused && plain.scheduler->state_hash().value()==before.value(),
            "subset deferral refuses an unattached instance without changing saved state");
    }
    constexpr std::uint64_t domain = auth::turn_random_domain;
    {
        // A subset turn equals the full turn restricted to the subset; the rest stay untouched.
        const std::vector<std::uint64_t> all{1, 2, 3, 4, 5, 6}, subset{2, 5};
        Session partial = make_object_session(all);
        Session full = make_object_session(all);
        std::vector<std::string> partial_lines, full_lines;
        turn(partial, executor, all, 10);
        turn(full, executor, all, 10);
        const auto partial_report = turn(partial, executor, subset, 11, &partial_lines);
        turn(full, executor, all, 11, &full_lines);
        expect(partial_report.tick == 1 && partial_report.loads.size() == 2 && partial.scheduler->completed_tick() == 0,
               "subset turn reports its instances and does not advance completed_tick");
        for (const std::uint64_t id : all) {
            const bool serviced = id == 2 || id == 5;
            expect(only_issuer(partial_lines, id).size() == (serviced ? 1U : 0U), "only the subset commands commit");
            if (serviced) {
                expect(only_issuer(partial_lines, id) == only_issuer(full_lines, id), "subset commands equal the full turn restricted");
                expect(global_number(partial, id, "Count") == 2 && global_number(partial, id, "Last") == global_number(full, id, "Last"),
                       "subset instance state equals the full turn");
            } else {
                expect(global_number(partial, id, "Count") == 1 && global_number(full, id, "Count") == 2, "other instances are not serviced");
            }
        }
    }
    {
        // The turn draws in its own key domain, on the instance's one counter, and the barrier continues after it.
        Session session = make_object_session({3});
        expect(global_number(session, 3, "Seed") == unit_word(1, 3, 0), "creation draws from the barrier domain");
        turn(session, executor, {3}, 10);
        expect(global_number(session, 3, "Last") == unit_word(1 | domain, 3, 1), "turn draws from its own domain");
        expect(global_number(session, 3, "Last") != unit_word(1, 3, 1), "turn never reuses the barrier key");
        submit_due(session, 3, auth::ScriptEvent::Kind::call, 20, "Barrier");
        const auto barrier = session.scheduler->service(executor);
        expect(barrier && session.scheduler->completed_tick() == 1, "barrier service advances completed_tick after the turn");
        expect(global_number(session, 3, "Barrier_Last") == unit_word(1, 3, 2), "barrier continues past the turn's draws");
        turn(session, executor, {3}, 10);
        expect(global_number(session, 3, "Last") == unit_word(2 | domain, 3, 0), "next tick's turn starts a fresh stream");
    }
    {
        // Save and restore between the turn and the barrier continues byte-equal.
        const std::vector<std::uint64_t> ids{1, 2, 3};
        Session original = make_object_session(ids);
        Session restored = make_object_session(ids);
        turn(original, executor, ids, 10);
        const auto saved = original.scheduler->save();
        expect(saved.has_value(), "save between turn and barrier");
        if (saved) expect(restored.scheduler->load(saved.value()).has_value(), "load between turn and barrier");
        expect(restored.scheduler->state_hash().value() == original.scheduler->state_hash().value(), "restored hash equals");
        std::vector<std::string> a, b;
        turn(original, executor, ids, 11, &a);
        turn(restored, executor, ids, 11, &b);
        expect(a == b && original.scheduler->state_hash().value() == restored.scheduler->state_hash().value(),
               "a second turn of the same tick continues the stream after restore");
        for (Session* session : {&original, &restored}) {
            submit_due(*session, 2, auth::ScriptEvent::Kind::call, 20, "Barrier");
            step(*session, executor);
        }
        expect(original.commands == restored.commands && original.scheduler->state_hash().value() == restored.scheduler->state_hash().value(),
               "barrier after restore is equal");
        a.clear();
        b.clear();
        turn(original, executor, ids, 10, &a);
        turn(restored, executor, ids, 10, &b);
        expect(a == b && original.scheduler->save().value() == restored.scheduler->save().value(), "later turn is equal after restore");
    }
    {
        // Timers set in the turn and at the barrier of one tick never collide and keep their order.
        const std::string timer_source = R"LUA(
Register_Event('Log', function(tag) Test_Report('log', tag) end)
function Base_Definitions() end
function Barrier() Test_Timer(0.1, 'Log', 'barrier') end
function main()
    Test_Timer(0.1, 'Log', 'turn')
    while true do coroutine.yield(true) end
end
)LUA";
        Session session = make_object_session({7}, {{"Timer.lua", timer_source}}, {{7, "Timer.lua"}});
        turn(session, executor, {7}, 10);
        submit_due(session, 7, auth::ScriptEvent::Kind::call, 20, "Barrier");
        step(session, executor, 6);
        expect(session.commands == std::vector<std::string>{"7#0 report log turn", "7#1 report log barrier"},
               "turn and barrier timers fire in order\n" + joined(session.commands));
    }
    {
        // Events of other instances stay queued; the turn delivers only what is due for its subset.
        Session session = make_object_session({1, 2});
        submit_due(session, 1, auth::ScriptEvent::Kind::pump, 10);
        submit_due(session, 2, auth::ScriptEvent::Kind::pump, 10);
        const auto report = session.scheduler->service_turn(executor, {1});
        expect(report && report.value().commands.size() == 1 && global_number(session, 2, "Count") == 0, "unlisted instance keeps its events");
        const auto later = session.scheduler->service_turn(executor, {2});
        expect(later && later.value().commands.size() == 1 && global_number(session, 2, "Count") == 1, "its events are delivered by its own turn");
        expect(session.scheduler->service(executor).has_value() && session.scheduler->completed_tick() == 1, "barrier follows");
    }
    {
        // Faults drop only that instance's turn output; quota and error cases.
        const std::map<std::string, std::string> extra{
            {"Spin.lua", "function Base_Definitions() end\nfunction main() Test_Report('spin') Test_Timer(0.1, 'Log', 'x') while true do end end\n"},
            {"Err.lua", "function Base_Definitions() end\nfunction main() Test_Report('err') error('turn boom') end\n"},
            {"Spawn.lua", "function T() end\nfunction Base_Definitions() end\n"
                          "function main() Test_Report('spawn') for i = 1, 10 do Create_Thread('T') end coroutine.yield(true) end\n"}};
        const std::map<std::uint64_t, std::string> modules{{2, "Spin.lua"}, {4, "Err.lua"}, {5, "Spawn.lua"}};
        auth::SessionConfig config = default_config();
        config.quotas.thread_slots = 4;
        Session faulty = make_object_session({1, 2, 3, 4, 5}, extra, modules, config);
        Session clean = make_object_session({1, 3}, {}, {}, config);
        std::vector<std::string> faulty_lines, clean_lines;
        const auto report = turn(faulty, executor, {1, 2, 3, 4, 5}, 10, &faulty_lines);
        turn(clean, executor, {1, 3}, 10, &clean_lines);
        std::vector<std::string> survivors = only_issuer(faulty_lines, 1);
        for (const auto& line : only_issuer(faulty_lines, 3)) survivors.push_back(line);
        std::vector<std::string> reference = only_issuer(clean_lines, 1);
        for (const auto& line : only_issuer(clean_lines, 3)) reference.push_back(line);
        expect(survivors == reference && survivors.size() == 2, "healthy instances commit beside faulted ones");
        expect(only_issuer(faulty_lines, 2).empty() && only_issuer(faulty_lines, 4).empty() && only_issuer(faulty_lines, 5).empty(),
               "a faulted instance drops its turn output\n" + joined(faulty_lines));
        expect(report.removed_instances == std::vector<std::uint64_t>{2, 4, 5} && faulty.scheduler->instances() == std::vector<std::uint64_t>{1, 3},
               "faulted instances are removed");
        expect(any_contains(faulty_lines, std::string("diag ") + std::string(auth::codes::instruction_budget)) &&
               any_contains(faulty_lines, std::string("diag ") + std::string(auth::codes::script_error)) &&
               any_contains(faulty_lines, std::string("diag ") + std::string(auth::codes::logical_quota)),
               "budget, error and quota faults are diagnosed\n" + joined(faulty_lines));
        expect(faulty.scheduler->completed_tick() == 0, "a faulting turn does not advance completed_tick");
        const auto barrier = faulty.scheduler->service(executor);
        expect(barrier && barrier.value().commands.empty() && barrier.value().removed_instances.empty() && barrier.value().diagnostics.empty()
               && faulty.scheduler->completed_tick() == 1 && faulty.scheduler->instances() == std::vector<std::uint64_t>{1, 3},
               "the barrier after a faulting turn is unaffected and finds no leftover event");
    }
    {
        // Refusals change nothing.
        Session session = make_object_session({1, 2});
        expect(session.scheduler->create_instance(9, "Obj.lua").has_value(), "plain instance");
        const auto before = session.scheduler->state_hash().value();
        const auto refused = [&](const std::vector<std::uint64_t>& ids) {
            const auto result = session.scheduler->service_turn(executor, ids);
            return !result && result.error().code == auth::codes::invalid_request && session.scheduler->state_hash().value() == before;
        };
        expect(refused({1, 1}) && refused({1, 77}) && refused({9}) && refused({2, 9, 1}), "duplicate, unknown and non-object instances are refused");
        expect(session.scheduler->service_turn(executor, {}).has_value(), "an empty turn is a no-op");
        auth::SessionConfig clock = default_config();
        clock.galactic_clock = true;
        Session galactic = make_session({{"Obj.lua", turn_object_source}}, clock);
        expect(!galactic.scheduler->service_turn(executor, {}), "the GC clock profile has no object turn");
        // An immediate-effect session and the query clock are refused too, even for a valid object list.
        Session immediate = make_object_session({1, 2});
        expect(static_cast<bool>(immediate.scheduler->set_immediate_effect_host(std::make_shared<WalletHost>(), 4)), "immediate host on an object session");
        const auto immediate_before = immediate.scheduler->state_hash().value();
        const auto immediate_turn = immediate.scheduler->service_turn(executor, {1});
        expect(!immediate_turn && immediate_turn.error().code == auth::codes::invalid_request
                   && immediate.scheduler->state_hash().value() == immediate_before,
               "an immediate-effect session has no object turn");
        auth::SessionConfig query = default_config();
        query.query_clock = true;
        Session queried = make_object_session({1}, {}, {}, query);
        const auto query_before = queried.scheduler->state_hash().value();
        const auto query_turn = queried.scheduler->service_turn(executor, {1});
        expect(!query_turn && query_turn.error().code == auth::codes::invalid_request
                   && queried.scheduler->state_hash().value() == query_before,
               "the query clock profile has no object turn");
    }
}

// Many objects over many ticks: commands and digests equal on every executor and request order.
struct TurnOutcome {
    std::vector<std::string> digests, commands;
};

TurnOutcome run_turn_scenario(const eawr::sim::PartitionExecutor& executor, bool reverse_request) {
    std::vector<std::uint64_t> ids;
    for (std::uint64_t index = 1; index <= 12; ++index) ids.push_back(index * 5);
    Session session = make_object_session(ids);
    TurnOutcome outcome;
    for (std::uint64_t tick = 1; tick <= 24; ++tick) {
        std::vector<std::uint64_t> due;
        for (const std::uint64_t id : ids) if (tick == 1 || (tick + id) % 3 != 0) due.push_back(id);
        if (reverse_request) std::reverse(due.begin(), due.end());
        std::vector<std::string> lines;
        turn(session, executor, due, 10, &lines);
        for (const std::uint64_t id : ids) if (tick > 1 && id % 4 == tick % 4) submit_due(session, id, auth::ScriptEvent::Kind::call, 20, "Barrier");
        outcome.commands.insert(outcome.commands.end(), lines.begin(), lines.end());
        step(session, executor);
        outcome.digests.push_back(session.scheduler->state_digest());
        if (tick % 5 == 0) outcome.digests.push_back(session.scheduler->state_hash().value());
    }
    outcome.commands.insert(outcome.commands.end(), session.commands.begin(), session.commands.end());
    expect(session.diagnostics.empty(), "turn scenario diagnostics\n" + joined(session.diagnostics));
    return outcome;
}

void object_turn_workers() {
    const eawr::sim::InlineExecutor inline_executor;
    const TurnOutcome reference = run_turn_scenario(inline_executor, false);
    expect(reference.commands.size() > 150, "turn scenario issues commands");
    for (const std::size_t workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (const bool reverse_request : {false, true}) {
            const TurnOutcome outcome = run_turn_scenario(executor, reverse_request);
            expect(outcome.digests == reference.digests && outcome.commands == reference.commands,
                   std::to_string(workers) + " workers" + (reverse_request ? ", reversed request" : "") + ": object turns equal");
        }
    }
    const ReversePartitionExecutor reverse;
    const TurnOutcome outcome = run_turn_scenario(reverse, true);
    expect(outcome.digests == reference.digests && outcome.commands == reference.commands, "reverse partitions: object turns equal");
}

} // namespace

// ---- scheduler ----

// ---- #9731: serial continuation of a thread at a binding that asks for the serial round ----------------------------------------
//
// `Probe_Serial(x)` is one binding with one body for every run. A call the scheduler may suspend (the host enabled it, a pumped
// thread called it straight from Lua) asks for the serial round; in the round, in any context that cannot be suspended, and with the
// option off, the same body answers inline. Every contract compares a run with the continuation against the same run without it
// (the inline reference): commands, diagnostics, removals, loads, hashes and save bytes must be equal on 1/2/4/8 workers.

struct SerialProbe {
    enum class Mode { answer, fail, fatal, quota, work_then_quota, throw_error };
    Mode mode = Mode::answer;
    std::uint64_t pre_work = 0;       // charged by every call, before the request: the aborted attempt's work
    std::uint64_t work = 0;           // charged by the answering call
    std::size_t result_size = 0;      // an answer of that many bytes, a string
    std::uint32_t quota_count = 0;    // staged_commands of the session: the quota modes stage one more
    std::uint64_t throw_instance = 0; // throw_error: only this instance (0: every instance)
    std::atomic<unsigned> requests{0};
    std::atomic<unsigned> inline_answers{0};
    std::atomic<bool> in_round{false}; // the host's serial scope, set by ServiceOptions::serial_scope
    std::vector<std::uint64_t> round_order; // instance * 100 + thread of each answer given in the host's serial scope
};

void register_probe(Session& session, SerialProbe& probe) {
    using Result = eawr::core::Result<auth::ValueList>;
    expect(session.scheduler->register_binding("Probe_Serial", [&probe](auth::BindingContext& context, const auth::ValueList& arguments) {
        context.charge_host_work(probe.pre_work);
        if (context.serial_continuation_eligible()) {
            ++probe.requests;
            context.request_serial();
            return Result::success({});
        }
        ++probe.inline_answers;
        if (probe.in_round.load()) probe.round_order.push_back(context.instance() * 100 + static_cast<std::uint64_t>(context.thread()));
        context.charge_host_work(probe.work);
        switch (probe.mode) {
        case SerialProbe::Mode::fail: {
            eawr::core::Diagnostic error; error.code = "test.probe"; error.message = "probe refused";
            return Result::failure(error);
        }
        case SerialProbe::Mode::fatal: {
            eawr::core::Diagnostic error; error.code = std::string(auth::fatal_binding_failure); error.message = "probe fatal";
            return Result::failure(error);
        }
        case SerialProbe::Mode::work_then_quota:
            context.charge_host_work(1'000'000);
            [[fallthrough]];
        case SerialProbe::Mode::quota:
            for (std::uint32_t staged = 0; staged <= probe.quota_count; ++staged) context.issue_command("quota", {});
            return Result::success({});
        case SerialProbe::Mode::throw_error:
            if (probe.throw_instance == 0 || context.instance() == probe.throw_instance) throw std::runtime_error("probe exploded");
            break;
        case SerialProbe::Mode::answer:
            break;
        }
        if (probe.result_size != 0) return Result::success({auth::Value::text(std::string(probe.result_size, 'r'))});
        const std::int64_t x = arguments.empty() ? 0 : whole(arguments.front());
        return Result::success({auth::Value::number(integer(x * 2))});
    }).has_value(), "register the serial probe binding");
}

struct SerialSpec {
    std::map<std::string, std::string> modules;
    auth::SessionConfig config = default_config();
    std::vector<std::uint64_t> ids{1};
    int ticks = 2;
    bool host_paced = false;           // pumped by explicit pump events, with a call event before and after
    std::uint64_t serial_first_id = 0; // Lua A's serial-first pass for this instance
};

struct SerialRun {
    std::vector<std::string> commands, diagnostics, hashes;
    std::vector<std::uint64_t> removed;
    std::vector<std::int64_t> loads;
    std::string save, restored_hash;
    std::vector<bool> scopes;
    std::vector<std::uint64_t> round_order;
    unsigned requests{}, inline_answers{};
    std::vector<std::string> globals; // G of each created instance after the last tick, as text
};

SerialRun serial_run(const SerialSpec& spec, bool continuation, unsigned workers, SerialProbe& probe) {
    SerialRun run;
    Session session = make_session(spec.modules, spec.config);
    register_probe(session, probe);
    std::vector<std::uint64_t> created;
    for (const std::uint64_t id : spec.ids) {
        auto made = session.scheduler->create_instance(id, "Main.lua");
        if (made) created.push_back(id); else run.diagnostics.push_back("create " + made.error().code + " " + made.error().message);
    }
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    for (int tick = 1; tick <= spec.ticks; ++tick) {
        if (spec.host_paced) {
            for (const std::uint64_t id : created) {
                for (std::uint64_t sequence = 0; sequence < 3; ++sequence) {
                    auth::ScriptEvent event;
                    event.key = {static_cast<std::uint64_t>(tick), auth::first_simulation_producer, id, sequence};
                    event.target = id;
                    event.kind = sequence == 1 ? auth::ScriptEvent::Kind::pump : auth::ScriptEvent::Kind::call;
                    if (sequence != 1) event.name = sequence == 0 ? "Touch" : "After";
                    expect(session.scheduler->submit_event(std::move(event)).has_value(), "serial probe event accepted");
                }
            }
        }
        auth::ServiceOptions options;
        if (spec.host_paced) options.host_paced = [](std::uint64_t) { return true; };
        if (continuation) options.serial_continuation = [](std::uint64_t) { return true; };
        if (continuation || spec.serial_first_id != 0) {
            options.serial_scope = [&run, &probe](bool entering) { run.scopes.push_back(entering); probe.in_round = entering; };
        }
        if (spec.serial_first_id != 0) options.serial_first = [&spec](std::uint64_t id) { return id == spec.serial_first_id; };
        auto report = session.scheduler->service(executor, options);
        if (!report) { run.diagnostics.push_back("service " + report.error().code + " " + report.error().message); break; }
        for (const auto& command : report.value().commands) run.commands.push_back(text(command));
        for (const auto& diagnostic : report.value().diagnostics)
            run.diagnostics.push_back(diagnostic.code + " " + diagnostic.message + " #" + std::to_string(diagnostic.instance) + "/" + std::to_string(diagnostic.thread));
        for (const auto id : report.value().removed_instances) run.removed.push_back(id);
        for (const auto& load : report.value().loads) run.loads.push_back(load.instructions);
        run.hashes.push_back(session.scheduler->state_hash().value());
    }
    for (const std::uint64_t id : created) {
        const auto global = session.scheduler->read_global(id, "G");
        run.globals.push_back(global && global.value() ? text(*global.value()) : std::string("-"));
    }
    if (auto saved = session.scheduler->save(); saved.has_value()) {
        run.save = saved.value();
        Session restored = make_session(spec.modules, spec.config);
        SerialProbe unused;
        register_probe(restored, unused);
        expect(restored.scheduler->load(run.save).has_value(), "serial probe save loads");
        run.restored_hash = restored.scheduler->state_hash().value();
        expect(run.hashes.empty() || run.restored_hash == run.hashes.back(), "serial probe save round trip keeps the state hash");
    }
    run.round_order = probe.round_order;
    run.requests = probe.requests.load();
    run.inline_answers = probe.inline_answers.load();
    return run;
}

void serial_equal(const SerialRun& reference, const SerialRun& other, const std::string& label) {
    expect(reference.commands == other.commands, label + ": commands\n" + joined(reference.commands) + "--\n" + joined(other.commands));
    expect(reference.diagnostics == other.diagnostics, label + ": diagnostics\n" + joined(reference.diagnostics) + "--\n" + joined(other.diagnostics));
    expect(reference.removed == other.removed, label + ": removed instances");
    expect(reference.loads == other.loads, label + ": loads");
    expect(reference.hashes == other.hashes, label + ": state hashes");
    expect(reference.save == other.save, label + ": save bytes");
    expect(reference.restored_hash == other.restored_hash, label + ": restored hash");
    expect(reference.globals == other.globals, label + ": globals");
}

// The reference (inline, option off) against the continuation on 1/2/4/8 workers; `probe` configures both. Returns the
// reference run; `requests` is the number of suspensions a continuation run made (0 when the call never reaches the request).
SerialRun serial_compare(const SerialSpec& spec, const std::function<void(SerialProbe&)>& configure, const std::string& label,
                         unsigned expected_requests) {
    SerialProbe reference_probe; configure(reference_probe);
    const SerialRun reference = serial_run(spec, false, 1, reference_probe);
    expect(reference.requests == 0, label + ": the reference never suspends");
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        SerialProbe probe; configure(probe);
        const SerialRun run = serial_run(spec, true, workers, probe);
        serial_equal(reference, run, label + " (" + std::to_string(workers) + " workers)");
        expect(run.requests == expected_requests, label + ": " + std::to_string(run.requests) + " requests, expected " + std::to_string(expected_requests));
    }
    return reference;
}

std::string serial_script(const std::string& body) {
    return "function Touch() Touched = (Touched or 0) + 1 end\n"
           "function After() Test_Report('after', Shared, Touched) end\n" + body;
}

void serial_continuation_contracts() {
    const auto none = [](SerialProbe&) {};
    // a1 / a3: an eligible direct plan-thread call suspends and resumes with the value in the same service. The error path of the
    // wrapper must not take the yield for an error: the reference result is 42 and so is the continued one.
    {
        SerialSpec spec; spec.modules = {{"Main.lua", serial_script("function main() local v = Probe_Serial(21) Test_Report(v) G = v end\nCreate_Thread('main')")}};
        const auto reference = serial_compare(spec, none, "a1 direct call", 1);
        expect(reference.commands == std::vector<std::string>{"1#0 report 42"} && reference.globals == std::vector<std::string>{"42"},
               "a1: the thread continues with the call's value\n" + joined(reference.commands));
        expect(reference.diagnostics.empty(), "a1: no error from the yield\n" + joined(reference.diagnostics));
        spec.host_paced = true;
        serial_compare(spec, none, "a1 explicit pump with events around it", 1);
    }
    // The tail of the instance runs after the call, in the original order: slot 1 reads what slot 0 set after its call.
    {
        SerialSpec spec; spec.ticks = 3;
        spec.modules = {{"Main.lua", serial_script(
            "function A() Shared = 1 local v = Probe_Serial(2) Shared = Shared + v Test_Report('A', Shared) end\n"
            "function B() Test_Report('B', Shared) end\n"
            "Create_Thread('A') Create_Thread('B')"
            )}};
        const auto reference = serial_compare(spec, none, "tail order", 1);
        expect(!reference.commands.empty() && reference.commands.front() == "1#0 report A 5", "tail: slot 0 completes first\n" + joined(reference.commands));
        spec.host_paced = true;
        serial_compare(spec, none, "tail order, explicit pump", 1);
    }
    // A second request in the same service is answered inline (one suspension per instance per service); threads created in
    // the tail, a thread that returns true, yields true / false, and the exit all behave as in the inline run.
    {
        SerialSpec spec; spec.ticks = 4;
        spec.modules = {{"Main.lua", serial_script(
            "function A() local a = Probe_Serial(1) local b = Probe_Serial(2) Test_Report('A', a, b) return true end\n"
            "function B() Probe_Serial(3) coroutine.yield(true) Test_Report('B again') coroutine.yield(false) end\n"
            "function C() Probe_Serial(1) Create_Thread('Late') Test_Report('C') end\n"
            "function Late() Test_Report('late') end\n"
            "function D() Probe_Serial(1) error('tail failure') end\n"
            "Create_Thread('A') Create_Thread('B') Create_Thread('C') Create_Thread('D')")}};
        spec.config.retire_on_lua_error = false;
        serial_compare(spec, none, "tail variants", 4);
        spec.host_paced = true;
        serial_compare(spec, none, "tail variants, explicit pump", 4);
        SerialSpec exiting; exiting.modules = {{"Main.lua", serial_script("function A() Probe_Serial(1) Test_Report('exit') _ScriptExit() coroutine.yield(false) end\n"
            "function B() Test_Report('never') end\nCreate_Thread('A') Create_Thread('B')")}};
        const auto reference = serial_compare(exiting, none, "exit after the call", 1);
        expect(reference.removed == std::vector<std::uint64_t>{1}, "exit after the call ends the instance");
    }
    // b1 / b2: a failing and a fatal binding result in the round; later live slots run (b1), the instance is faulted (b2).
    for (const bool preserve : {false, true}) {
        SerialSpec spec; spec.config.preserve_output_on_lua_error = preserve;
        spec.modules = {{"Main.lua", serial_script("function A() Test_Report('before') local v = Probe_Serial(1) Test_Report('after', v) end\n"
            "function B() Test_Report('b') end\nCreate_Thread('A') Create_Thread('B')")}};
        const auto failing = serial_compare(spec, [](SerialProbe& probe) { probe.mode = SerialProbe::Mode::fail; },
                                            std::string("b1 failing binding, preserve ") + (preserve ? "on" : "off"), 1);
        expect(any_contains(failing.diagnostics, "probe refused"), "b1: the binding's message reaches the diagnostic\n" + joined(failing.diagnostics));
        expect(any_contains(failing.commands, "report b"), "b1: the later live slot still runs in the same service");
        const auto fatal = serial_compare(spec, [](SerialProbe& probe) { probe.mode = SerialProbe::Mode::fatal; },
                                          std::string("b2 fatal binding, preserve ") + (preserve ? "on" : "off"), 1);
        expect(fatal.removed == std::vector<std::uint64_t>{1} && !any_contains(fatal.commands, "report b"), "b2: the instance faults and the tail does not run");
    }
    // b3: the staged-commands quota exhausted on each side of the suspension (the pcall'd call never suspends), and the overwrite
    // case: a recorded budget fault replaced by the logical quota, as raise_fault does.
    {
        SerialSpec spec; spec.config.quotas.staged_commands = 3; spec.config.quotas.instructions_per_service = 100000;
        spec.modules = {{"Main.lua", serial_script("function A() Test_Report('x') local v = Probe_Serial(1) Test_Report('y', v) end\n"
            "function P() pcall(Probe_Serial, 1) end\nCreate_Thread(SELECTED)")}};
        for (const char* thread : {"'A'", "'P'"}) {
            for (const auto mode : {SerialProbe::Mode::quota, SerialProbe::Mode::work_then_quota}) {
                auto modules = spec.modules;
                auto& source = modules.at("Main.lua");
                source.replace(source.find("SELECTED"), 8, thread);
                SerialSpec current = spec; current.modules = modules;
                const bool direct = std::string(thread) == "'A'";
                const auto reference = serial_compare(current, [&](SerialProbe& probe) { probe.mode = mode; probe.quota_count = 3; },
                    std::string("b3 quota ") + (direct ? "after" : "before") + (mode == SerialProbe::Mode::quota ? "" : " over a budget fault"),
                    direct ? 1U : 0U);
                expect(any_contains(reference.diagnostics, "logical quota exhausted") && !any_contains(reference.diagnostics, "instruction budget")
                       && reference.removed == std::vector<std::uint64_t>{1}, "b3: the logical quota replaces an earlier fault and faults the instance\n" + joined(reference.diagnostics));
            }
        }
    }
    // b4 / b5: the work of the three charges (the call's arguments A, the binding's own work W, the result R) is counted once:
    // for every budget around them the suspended run ends exactly where the inline run does, with the same load.
    {
        SerialSpec spec; spec.ticks = 1;
        spec.modules = {{"Main.lua", serial_script("function A() local v = Probe_Serial('" + std::string(100, 'x') + "') Test_Report('A', string.len(v)) end\nCreate_Thread('A')")}};
        for (std::int64_t budget = 1; budget <= 900; budget += 4) {
            spec.config.quotas.instructions_per_service = budget;
            const auto configure = [](SerialProbe& probe) { probe.pre_work = 200; probe.work = 300; probe.result_size = 150; };
            SerialProbe reference_probe; configure(reference_probe);
            const SerialRun reference = serial_run(spec, false, 1, reference_probe);
            SerialProbe probe; configure(probe);
            const SerialRun run = serial_run(spec, true, 1, probe);
            serial_equal(reference, run, "b4 budget " + std::to_string(budget));
        }
        // The sweep is not vacuous: with room to spare the call completes and reports the answer's length.
        spec.config.quotas.instructions_per_service = 4'000'000;
        const auto roomy = serial_compare(spec, [](SerialProbe& probe) { probe.pre_work = 200; probe.work = 300; probe.result_size = 150; }, "b4 roomy budget", 1);
        expect(roomy.commands == std::vector<std::string>{"1#0 report A 150"}, "b4: the call answers with its 150 byte result\n" + joined(roomy.commands) + joined(roomy.diagnostics));
        // b5: a memory quota fault while the large result is pushed in the round.
        spec.config.quotas.instructions_per_service = 4'000'000; spec.config.quotas.memory_bytes = std::uint64_t{1} << 20;
        const auto memory = serial_compare(spec, [](SerialProbe& probe) { probe.result_size = 2000000; }, "b5 memory quota", 1);
        expect(any_contains(memory.diagnostics, "memory quota") || any_contains(memory.diagnostics, "logical quota"), "b5: the large result faults the instance\n" + joined(memory.diagnostics));
    }
    // b7: a save after a failure in the round, with a closure of the failed coroutine's local stored in a global, and after a
    // success: equal bytes, equal hashes, and the save loads.
    {
        SerialSpec spec; spec.ticks = 3; spec.config.retire_on_lua_error = false;
        spec.modules = {{"Main.lua", serial_script("function A() local keep = 5 G = function() return keep end Probe_Serial(1) end\nCreate_Thread('A')")}};
        serial_compare(spec, [](SerialProbe& probe) { probe.mode = SerialProbe::Mode::fail; }, "b7 save after a failed round", 1);
        serial_compare(spec, none, "b7 save after a successful round", 1);
    }
    // b8: two instances, the first throws on the host in the round: its diagnostic names the slot, the second instance's round
    // still runs, and the host's serial scope is closed again.
    {
        SerialSpec spec; spec.ids = {1, 2}; spec.ticks = 1;
        spec.modules = {{"Main.lua", serial_script("function A() Probe_Serial(1) Test_Report('A done') end\nCreate_Thread('A')")}};
        const auto reference = serial_compare(spec, [](SerialProbe& probe) { probe.mode = SerialProbe::Mode::throw_error; probe.throw_instance = 1; },
                                              "b8 exception in the round", 2);
        expect(any_contains(reference.diagnostics, "a binding failed on the host: probe exploded") && any_contains(reference.commands, "2#0 report A done"),
               "b8: the exception faults instance 1 only\n" + joined(reference.diagnostics));
        SerialProbe probe; probe.mode = SerialProbe::Mode::throw_error; probe.throw_instance = 1;
        const auto run = serial_run(spec, true, 2, probe);
        expect(run.scopes == std::vector<bool>{true, false}, "b8: the serial scope is closed again after a round that threw");
    }
    // a2: a fault recorded by the argument charge wins over the request: the call raises, nothing suspends, nothing is left
    // pending (no round runs: the serial scope never opens).
    {
        SerialSpec spec; spec.ticks = 2; spec.config.quotas.instructions_per_service = 600;
        spec.modules = {{"Main.lua", serial_script("function A() Probe_Serial('" + std::string(700, 'x') + "') end\nCreate_Thread('A')")}};
        const auto reference = serial_compare(spec, none, "a2 fault precedence", 1);
        expect(reference.removed == std::vector<std::uint64_t>{1} && any_contains(reference.diagnostics, "instruction budget"), "a2: the budget fault retires the instance");
        SerialProbe probe;
        const auto run = serial_run(spec, true, 1, probe);
        expect(run.scopes.empty(), "a2: no continuation is left behind, so no round opens");
    }
    // a4: contexts that cannot be suspended answer inline: no yield, no crash, identical results.
    {
        SerialSpec spec; spec.ticks = 2; spec.config.retire_on_lua_error = false;
        spec.modules = {{"Main.lua", serial_script(
            "Probe_Serial(1)\n" // the main state, while the root chunk runs
            "function A() local ok, v = pcall(Probe_Serial, 1) Test_Report('pcall', ok, v) end\n"
            "function B() local t = setmetatable({}, {__index = function(_, k) return Probe_Serial(k) end}) Test_Report('index', t[3]) end\n"
            "function C() local t = {3, 1, 2} table.sort(t, function(a, b) Probe_Serial(a) return a < b end) Test_Report('sort', t[1]) end\n"
            "function D() local co = coroutine.create(function() Probe_Serial(1) end) coroutine.resume(co) Test_Report('nested') end\n"
            "function Handler() Probe_Serial(1) Test_Report('handler') end\n"
            "function Called() Probe_Serial(1) Test_Report('called') end\n"
            "Register_Event('Evt', Handler)\n"
            "Create_Thread('A') Create_Thread('B') Create_Thread('C') Create_Thread('D')")}};
        for (const bool continuation : {false, true}) {
            SerialProbe probe;
            Session session = make_session(spec.modules, spec.config);
            register_probe(session, probe);
            expect(session.scheduler->create_instance(1, "Main.lua").has_value(), "a4 instance");
            auto dispatched = dispatch_event({1, auth::first_simulation_producer, 1, 0}, 1, "Evt", {});
            auth::ScriptEvent called; called.key = {1, auth::first_simulation_producer, 1, 1}; called.target = 1;
            called.kind = auth::ScriptEvent::Kind::call; called.name = "Called";
            expect(session.scheduler->submit_event(std::move(dispatched)).has_value() && session.scheduler->submit_event(std::move(called)).has_value(), "a4 events");
            auth::ServiceOptions options;
            if (continuation) options.serial_continuation = [](std::uint64_t) { return true; };
            const eawr::sim::InlineExecutor inline_executor;
            auto report = session.scheduler->service(inline_executor, options);
            expect(report.has_value(), "a4 service");
            if (!report) continue;
            std::string commands;
            for (const auto& command : report.value().commands) commands += text(command) + "\n";
            expect(report.value().diagnostics.empty(), "a4: no diagnostic\n" + commands);
            expect(probe.requests.load() == 0 && probe.inline_answers.load() >= 7, "a4: every context answered inline, " + std::to_string(probe.inline_answers.load()) + " answers");
            expect(report.value().commands.size() == 6, "a4: every script ran to its end\n" + commands);
        }
    }
    // a5b: the option on in one tick and off in the next with the same instances: the second tick suspends nothing and equals
    // the run that never had the option; a6: profiles that cannot suspend refuse the option before anything changes.
    {
        const std::map<std::string, std::string> modules{{"Main.lua", serial_script("function main() while true do Probe_Serial(1) Test_Report('tick') coroutine.yield(true) end end\nCreate_Thread('main')")}};
        SerialProbe plain_probe;
        Session plain = make_session(modules); register_probe(plain, plain_probe);
        SerialProbe toggled_probe;
        Session toggled = make_session(modules); register_probe(toggled, toggled_probe);
        expect(plain.scheduler->create_instance(1, "Main.lua").has_value() && toggled.scheduler->create_instance(1, "Main.lua").has_value(), "a5b instances");
        const eawr::sim::InlineExecutor inline_executor;
        for (int tick = 1; tick <= 3; ++tick) {
            auth::ServiceOptions on; on.serial_continuation = [](std::uint64_t) { return true; };
            expect(plain.scheduler->service(inline_executor).has_value(), "a5b plain service");
            expect(toggled.scheduler->service(inline_executor, tick == 1 ? on : auth::ServiceOptions{}).has_value(), "a5b toggled service");
            expect(plain.scheduler->state_hash().value() == toggled.scheduler->state_hash().value(), "a5b: tick " + std::to_string(tick) + " equals the run without the option");
        }
        expect(toggled_probe.requests.load() == 1 && plain_probe.requests.load() == 0, "a5b: only the tick with the option suspends");
    }
    {
        const std::map<std::string, std::string> modules{{"Main.lua", "function main() Probe_Serial(1) end\nCreate_Thread('main')"}};
        for (const int profile : {0, 1, 2}) {
            auto config = default_config();
            if (profile == 0) { config.galactic_clock = true; config.retire_on_lua_error = false; config.label = "story"; }
            if (profile == 1) config.query_clock = true;
            SerialProbe probe;
            Session session = make_session(modules, config); register_probe(session, probe);
            if (profile == 2) expect(session.scheduler->set_immediate_effect_host(std::make_shared<WalletHost>(), 4).has_value(), "a6 immediate host");
            static_cast<void>(session.scheduler->create_instance(1, "Main.lua")); // a profile may not take this root; the refusal comes first either way
            const auto before = session.scheduler->state_digest();
            auth::ServiceOptions options; options.serial_continuation = [](std::uint64_t) { return true; }; options.time_tick = 5;
            const eawr::sim::InlineExecutor inline_executor;
            const auto refused = session.scheduler->service(inline_executor, options);
            expect(!refused && refused.error().code == std::string(auth::codes::invalid_request), "a6: profile " + std::to_string(profile) + " refuses the option");
            expect(session.scheduler->state_digest() == before && probe.requests.load() == 0, "a6: a refused service changes no state or identity");
        }
    }
    // a7: Lua A's serial-first pass, then the partitioned phase, then the round: ascending within the round, the serial-first
    // instance never suspends.
    {
        SerialSpec spec; spec.ids = {1, 2, 3}; spec.ticks = 1; spec.serial_first_id = 2;
        spec.modules = {{"Main.lua", serial_script("function main() Probe_Serial(1) Test_Report('done') end\nCreate_Thread('main')")}};
        SerialProbe probe;
        const auto run = serial_run(spec, true, 4, probe);
        expect(run.round_order == std::vector<std::uint64_t>{200, 100, 300}, "a7: serial-first, then the round in ascending instance order");
        expect(run.scopes == std::vector<bool>{true, false, true, false}, "a7: one serial scope for the serial-first pass, one for the round");
        expect(run.requests == 2, "a7: only the partitioned instances suspend");
    }
}

// #10939: the per-script profile tallies an instance's service turns, its host API calls and the sandbox built-ins by script.
void script_profile_contracts() {
    namespace sp = eawr::core::script_profile;
    const auto path = std::filesystem::temp_directory_path() / "eawr-script-profile-test.json";
    std::error_code ignored_first;
    std::filesystem::remove(path, ignored_first);
    sp::set_report_path(path.string());
    {
        auto session = make_session({{"Profiled.lua", R"(
local t = {a = 1, b = 2, c = 3}
function Run() local n = 0; for k, v in pairs(t) do n = n + v end; Probe_Value(n); Probe_Value(n) end
)"}});
        expect(session.scheduler->register_binding("Probe_Value", [](auth::BindingContext&, const auth::ValueList& words) {
            return eawr::core::Result<auth::ValueList>::success({words.empty() ? auth::Value{} : words.front()});
        }).has_value(), "profile fixture binding");
        expect(session.scheduler->create_instance(1, "Profiled.lua").has_value(), "profile fixture instance");
        auth::ScriptEvent event; event.key = {1, 16, 1, 0}; event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call; event.name = "Run";
        expect(session.scheduler->submit_event(event).has_value(), "profile fixture event");
        const eawr::sim::InlineExecutor executor;
        expect(session.scheduler->service(executor).has_value(), "profile fixture service");
    }
    expect(sp::write_report(), "the profile report is written");
    sp::set_report_path({});
    std::string json;
    {
        std::ifstream in(path, std::ios::binary); // closed before the files are removed (an open file cannot be deleted on Windows)
        json.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    for (char& c : json) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); // module names are normalised to upper case
    expect(json.find("\"script\": \"profiled.lua\"") != std::string::npos, "the report names the script");
    expect(json.find("\"call\": \"probe_value\", \"calls\": 2") != std::string::npos, "the report counts the host API calls of the script");
    expect(json.find("\"call\": \"pairs\", \"calls\": 1") != std::string::npos, "the report counts the pairs built-in");
    expect(json.find("\"loads\": 1") != std::string::npos && json.find("\"turns\": ") != std::string::npos, "the report counts the load and the service turns");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    std::filesystem::remove(path.string() + ".txt", ignored);
}

// ScriptScheduler::ask: the answers of one instance, after the events it has not heard yet, and nothing left behind: the state, the
// save, the native host and every later service equal those of a session that was never asked.
void question_contracts() {
    const std::string source = R"LUA(
Heard = 0 Asked = 0
function Hear() Heard = Heard + 1 Test_Report('heard', Heard) end
function Ask(word) Asked = Asked + 1 Add(5) Test_Report('asked', word) return Heard * 10 + Asked, 'second' end
function Say() return 'asked ' .. Asked .. ', holds ' .. Read() end
function List() return {1} end
function Quiet() end
function Broken() error('no answer') end
function Endless() while true do end end
function Leave() _ScriptExit() return 'gone' end
function Refused() Refuse() return 'still here' end
)LUA";
    const auto make = [&](const std::shared_ptr<WalletHost>& host) {
        auto config = default_config(); config.galactic_clock = true; config.retire_on_lua_error = false;
        config.quotas.instructions_per_service = 10000;
        Session session = make_session({{"Main.lua", source}}, config);
        expect(session.scheduler->set_immediate_effect_host(host, 4).has_value(), "question native host");
        expect(session.scheduler->register_binding("Add", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.apply_immediate("add", args); }).has_value()
            && session.scheduler->register_binding("Read", [](auth::BindingContext& context, const auth::ValueList& args) {
            return context.query_immediate("credits", args); }).has_value()
            && session.scheduler->register_binding("Refuse", [](auth::BindingContext& context, const auth::ValueList&) {
            context.report(auth::codes::invalid_request, "refused"); context.request_exit();
            return eawr::core::Result<auth::ValueList>::success({}); }).has_value(), "question native bindings");
        for (const std::uint64_t id : {1U, 2U}) expect(session.scheduler->create_instance(id, "Main.lua").has_value(), "question instance");
        for (const std::uint64_t id : {1U, 2U}) submit_due(session, id, auth::ScriptEvent::Kind::call, 0, "Hear");
        return session;
    };
    const auto asked_host = std::make_shared<WalletHost>(), quiet_host = std::make_shared<WalletHost>();
    auto asked = make(asked_host), quiet = make(quiet_host);
    const auto publications = asked_host->publications;
    const std::vector<auth::ScriptQuestion> questions{{"Ask", {auth::Value::text("one")}}, {"Say", {}}, {"List", {}}, {"Quiet", {}},
        {"Not_There", {}}, {"Broken", {}}, {"Ask", {auth::Value::text("two")}}, {"Endless", {}}, {"Say", {}}};
    for (int round = 0; round < 2; ++round) {
        const auto answers = asked.scheduler->ask(1, questions);
        expect(answers.has_value(), "the instance answers");
        if (!answers) return;
        const auto& values = answers.value().values;
        const auto number = [&](std::size_t at) {
            const auto* value = values.at(at) ? std::get_if<LuaNumber>(&values.at(at)->data) : nullptr;
            return value ? b64::to_int64_truncate(value->repr) : -1; };
        const auto* said = values.at(1) ? std::get_if<std::string>(&values.at(1)->data) : nullptr;
        expect(values.size() == questions.size() && number(0) == 11, "the event that waits is heard first, and the first result is the answer");
        expect(said && *said == "asked 1, holds 5", "a later question sees the earlier one's writes");
        expect(!values.at(2) && values.at(3) && std::holds_alternative<std::monostate>(values.at(3)->data) && !values.at(4) && !values.at(5),
            "a table, a missing function and a failed call have no value, no result is nil");
        expect(number(6) == 12 && !values.at(7) && !values.at(8), "a failed call ends only itself, a fault ends the rest");
        expect(answers.value().diagnostics.size() == 2, "the failed call and the fault are reported");
        expect(answers.value().outcome == auth::InstanceOutcome::faulted && answers.value().diagnostics.back().code == auth::codes::instruction_budget,
            "the answers say that a fault ended the instance, and which");
        const auto left = asked.scheduler->ask(1, std::vector<auth::ScriptQuestion>{{"Say", {}}, {"Leave", {}}, {"Say", {}}});
        expect(left && left.value().outcome == auth::InstanceOutcome::exited && left.value().exit_called && left.value().diagnostics.empty()
            && left.value().values.at(0), "the answers say that the instance ended by its own exit");
        const auto refused = asked.scheduler->ask(1, std::vector<auth::ScriptQuestion>{{"Refused", {}}, {"Say", {}}});
        expect(refused && refused.value().outcome == auth::InstanceOutcome::exited && !refused.value().exit_called
            && refused.value().diagnostics.size() == 1 && refused.value().values.at(0) && refused.value().values.at(1),
            "an exit that a binding requested is told apart, and the call that met it answers");
        const auto stays = asked.scheduler->ask(1, std::vector<auth::ScriptQuestion>{{"Broken", {}}, {"Say", {}}});
        expect(stays && stays.value().outcome == auth::InstanceOutcome::running && !stays.value().values.at(0) && stays.value().values.at(1),
            "a failed call does not end the instance, nor does an earlier question's end");
        expect(asked.scheduler->state_hash().value() == quiet.scheduler->state_hash().value()
            && asked.scheduler->sync_hash().value() == quiet.scheduler->sync_hash().value()
            && asked.scheduler->save().value() == quiet.scheduler->save().value(), "the questions leave the script state unchanged");
        expect(asked_host->publications == publications && asked_host->state.balance == 0, "nothing a question does is published");
    }
    expect(!asked.scheduler->ask(3, questions), "an instance that is not there has no answer");
    const eawr::sim::InlineExecutor executor;
    const auto texts = [](const std::vector<auth::ScriptCommand>& commands) {
        std::vector<std::string> out;
        for (const auto& command : commands) out.push_back(text(command));
        return out;
    };
    for (int tick = 0; tick < 2; ++tick) {
        const auto a = asked.scheduler->service(executor), b = quiet.scheduler->service(executor);
        expect(a && b && texts(a.value().commands) == texts(b.value().commands) && a.value().commands.size() == (tick ? 0U : 2U),
            "the event that waited is delivered once");
        expect(asked.scheduler->state_hash().value() == quiet.scheduler->state_hash().value(), "later services are equal");
        for (auto* session : {&asked, &quiet}) submit_due(*session, 1, auth::ScriptEvent::Kind::call, 0, "Quiet");
    }
    auto other_clock = make_session({{"Main.lua", source}}, default_config());
    expect(!other_clock.scheduler->ask(1, questions), "only a scheduler on the galactic clock can be asked");
}

void run_scheduler() {
    question_contracts();
    script_profile_contracts();
    serial_continuation_contracts();
    // The same Lua invocation with and without a presentation sink preserves authoritative state.
    for (const bool galactic : {false, true}) {
        auto config = default_config(); config.galactic_clock = galactic;
        if (galactic) { config.retire_on_lua_error = false; config.label = "story"; }
        auto quiet = make_session({{"Main.lua", "function Main() Play_SFX_Event('GUI_Text_Hint_SFX') end"}}, config);
        auto sounding = make_session({{"Main.lua", "function Main() Play_SFX_Event('GUI_Text_Hint_SFX') end"}}, config);
        const auto install = [](Session& session, bool enabled) {
            return session.scheduler->register_binding("Play_SFX_Event", [enabled](auth::BindingContext& context, const auth::ValueList& words) {
                if (enabled) context.issue_presentation("foc.presentation_call", words);
                return eawr::core::Result<auth::ValueList>::success({});
            });
        };
        expect(install(quiet, false).has_value() && install(sounding, true).has_value(), "presentation fixture bindings");
        expect(quiet.scheduler->create_instance(1, "Main.lua").has_value()
            && sounding.scheduler->create_instance(1, "Main.lua").has_value(), "presentation fixture instances");
        auth::ScriptEvent event; event.key = {1, 16, 1, 0}; event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call; event.name = "Main";
        expect(quiet.scheduler->submit_event(event).has_value() && sounding.scheduler->submit_event(event).has_value(), "presentation fixture events");
        const eawr::sim::InlineExecutor executor;
        const auto a = quiet.scheduler->service(executor); const auto b = sounding.scheduler->service(executor);
        expect(a && b && a.value().presentation.empty() && b.value().presentation.size() == 1, "presentation output is isolated");
        expect(quiet.scheduler->state_hash().value() == sounding.scheduler->state_hash().value()
            && quiet.scheduler->sync_hash().value() == sounding.scheduler->sync_hash().value()
            && quiet.scheduler->save().value() == sounding.scheduler->save().value(),
            galactic ? "galactic presentation leaves script hashes unchanged" : "tactical presentation leaves script hashes unchanged");
    }
    immediate_contracts();
    host_work_contracts();
    object_turn_contracts();
    const eawr::sim::InlineExecutor inline_executor;
    {
        const std::map<std::string, std::string> modules{{"Cache.lua", R"(
local hidden = 0
local shared = {value = 0}
function Change() hidden = hidden + 1; shared.value = hidden end
function Read() Test_Report(hidden, shared.value) end
)"}};
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto original = make_session(modules);
            auto restored = make_session(modules);
            expect(original.scheduler->create_instance(1, "Cache.lua").has_value(), "sync-cache instance with closed-over state");
            auth::ServiceOptions options; options.host_paced = [](std::uint64_t) { return true; };
            std::vector<std::string> hashes;
            for (std::uint64_t frame = 1; frame <= 16; ++frame) {
                if (frame % 3 == 1) {
                    auth::ScriptEvent event; event.key = {frame, 16, 1, 0}; event.target = 1;
                    event.kind = auth::ScriptEvent::Kind::call; event.name = "Change";
                    expect(original.scheduler->submit_event(event).has_value(), "sync mutation event accepted");
                    if (frame > 4) expect(restored.scheduler->submit_event(event).has_value(), "resumed sync mutation event accepted");
                }
                const auto encodes = original.scheduler->sync_graph_encodes();
                expect(original.scheduler->service(executor, options).has_value(), "sync original service");
                const auto digest = original.scheduler->sync_hash().value();
                if (frame == 2) expect(original.scheduler->sync_graph_encodes() == encodes, "paced quiet tick does no Lua graph serialization");
                expect(original.scheduler->sync_hash(true).value() == digest, "cached graph equals fresh full graph oracle including hidden upvalues");
                hashes.push_back(digest);
                if (frame == 4) {
                    expect(restored.scheduler->load(original.scheduler->save().value()).has_value(), "mid-window complete Lua restore");
                    expect(restored.scheduler->sync_hash().value() == digest, "Lua restored sync digest ignores local cache history");
                } else if (frame > 4) {
                    expect(restored.scheduler->service(executor, options).has_value(), "sync resumed service");
                    expect(restored.scheduler->sync_hash().value() == digest, "Lua continuation sync is identical after restore");
                    expect(restored.scheduler->state_hash().value() == original.scheduler->state_hash().value(), "full Lua archive oracle remains identical after restore");
                }
            }
            if (reference.empty()) reference = hashes; else expect(reference == hashes, "actual-state sync hashes agree on 1/2/4/8 workers");
        }
    }
    {
        // FH-14: serial-first instances run alone, in ascending ID, before the partitioned phase, inside the host's
        // serial scope; the others run partitioned outside it. State and hashes do not depend on the choice or on workers.
        const std::map<std::string, std::string> modules{{"Count.lua",
            "Count=0\nfunction main() while true do Count=Count+1; Test_Report(Count); coroutine.yield(true) end end\nCreate_Thread('main')"}};
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            for (const bool serial : {false, true}) {
                eawr::platform::ThreadWorkerAdapter executor(workers);
                auto session = make_session(modules);
                for (const std::uint64_t id : {1U, 2U, 3U, 4U})
                    expect(session.scheduler->create_instance(id, "Count.lua").has_value(), "serial-first instance created");
                std::vector<bool> scopes;
                auth::ServiceOptions options;
                if (serial) {
                    options.serial_first = [](std::uint64_t id) { return id == 2 || id == 3; };
                    options.serial_scope = [&scopes](bool entering) { scopes.push_back(entering); };
                }
                std::vector<std::string> hashes;
                for (std::uint64_t frame = 1; frame <= 6; ++frame) {
                    const auto report = session.scheduler->service(executor, options);
                    expect(report.has_value(), "serial-first service runs");
                    hashes.push_back(session.scheduler->state_hash().value());
                }
                expect(!serial || scopes == std::vector<bool>{true, false, true, false, true, false, true, false, true, false, true, false},
                    "FH-14: the host's serial scope opens before and closes after each serial pass");
                if (reference.empty()) reference = hashes;
                else expect(reference == hashes, "FH-14: serial-first state hashes equal partitioned ones on 1/2/4/8 workers");
            }
        }
    }
    {
        auto config = default_config(); config.query_clock = true;
        auto session = make_session({{"Query.lua", "Created_At = GetCurrentTime()\nfunction Query() Test_Report(GetCurrentTime(), GetCurrentTime.Frame()) end\n"},
            {"Late.lua", "Created_At = GetCurrentTime()\n"}}, config);
        expect(session.scheduler->create_instance(1, "Query.lua").has_value(), "query clock instance");
        expect(std::get<LuaNumber>(session.scheduler->read_global(1, "Created_At").value()->data) == LuaNumber(0), "query root before any service sees zero");
        const auto before = session.scheduler->state_hash().value();
        expect(!session.scheduler->service(inline_executor) && session.scheduler->state_hash().value() == before,
            "query clock requires upstream time without advancing scheduler state");
        auth::ScriptEvent event; event.kind = auth::ScriptEvent::Kind::call;
        event.key = {1, 16, 1, 0}; event.target = 1; event.name = "Query";
        expect(session.scheduler->submit_event(event).has_value(), "sparse query event");
        auth::ServiceOptions options; options.time_tick = 9000;
        auto report = session.scheduler->service(inline_executor, options);
        expect(report && report.value().commands.size() == 1
            && text(report.value().commands.front()) == "1#0 report 300 9000"
            && session.scheduler->completed_tick() == 1, "query time advances independently of invocation count");
        expect(session.scheduler->create_instance(2, "Late.lua").has_value(), "late query root");
        expect(std::get<LuaNumber>(session.scheduler->read_global(2, "Created_At").value()->data) == LuaNumber(300), "root chunk reads last supplied query time");
        options.time_tick = 8999;
        const auto monotonic = session.scheduler->state_hash().value();
        expect(!session.scheduler->service(inline_executor, options) && session.scheduler->state_hash().value() == monotonic,
            "backwards query time refuses before changing state");
        options.time_tick = auth::max_script_tick;
        const auto valid = session.scheduler->state_hash().value();
        expect(!session.scheduler->service(inline_executor, options) && session.scheduler->state_hash().value() == valid,
            "query clock rejects out-of-format time before service");
        config.galactic_clock = true;
        expect(!auth::ScriptScheduler::create(config, {}), "clock profiles are mutually exclusive");
        config.galactic_clock = false; config.tick_duration = {1, 60};
        expect(!auth::ScriptScheduler::create(config, {}), "query clock requires logical 1/30 second frames");
    }

    // C-04 and FoC's same-pump rule for threads created during a pump.
    {
        Session session = script_session(
            "function A(...) Test_Report('A', arg.n) coroutine.yield(true) Test_Report('A again', arg.n) coroutine.yield(true) end\n"
            "function B() Test_Report('B') return true end\n"
            "function C() Test_Report('C') error('C fails') end\n"
            "function Spawner() Test_Report('spawn', Create_Thread('Late')) end\n"
            "function Late() Test_Report('late in first pump', GetThreadID()) end\n"
            "Test_Report(Create_Thread('A', 7, 8), Create_Thread('B'), Create_Thread('C'), Create_Thread('Spawner'), GetThreadID())\n");
        expect(run_script(session, 2).empty(), "C-04 create");
        expect(session.commands == std::vector<std::string>{
                   "1#0 report 0 1 2 3 -1", "1#1 report A 1", "1#2 report B", "1#3 report spawn 4",
                   "1#4 report late in first pump 4", "1#5 report A again 1", "1#6 report B"},
               "C-04 thread order\n" + joined(session.commands));
        expect(any_contains(session.diagnostics, "C fails"), "C-04 error diagnostic");
    }

    // L-23 retail rule (keep_slot_after_true_return): the topmost value decides,
    // and a slot that returned true starts again from the top without its parameter.
    {
        Session session = script_session(
            "runs = 0\n"
            "function Restart(...) runs = runs + 1 Test_Report('restart', runs, arg.n) return true end\n"
            "function LastTrue() Test_Report('last true') coroutine.yield(false, true) Test_Report('kept') coroutine.yield(false) end\n"
            "function LastFalse() Test_Report('last false') coroutine.yield(true, false) Test_Report('never') end\n"
            "function NoValue() Test_Report('no value') coroutine.yield() Test_Report('never') end\n"
            "Create_Thread('Restart', 1) Create_Thread('LastTrue') Create_Thread('LastFalse') Create_Thread('NoValue')\n");
        expect(run_script(session, 3).empty(), "L-23 create");
        expect(session.commands == std::vector<std::string>{
                   "1#0 report restart 1 1", "1#1 report last true", "1#2 report last false", "1#3 report no value",
                   "1#4 report restart 2 0", "1#5 report kept", "1#6 report restart 3 0"},
               "L-23 retail pump rule\n" + joined(session.commands));
    }

    // L-03: a search directory without its slash works, repeats go, and the saved session identity is the normalised one's.
    {
        const auto saved = [](std::vector<std::string> directories) {
            auth::SessionConfig config = default_config();
            config.script_directories = std::move(directories);
            Session session = make_session({{"Main.lua", "Test_Report(require('Mod'))\n"}, {"Library/Mod.lua", "return 5\n"}}, std::move(config));
            const std::string created = run_script(session, 1);
            expect(created.empty() && session.commands == std::vector<std::string>{"1#0 report 5"}, "L-03 module found " + created);
            auto bytes = session.scheduler->save();
            expect(bytes.has_value(), "L-03 save");
            return bytes ? std::move(bytes).value() : std::decay_t<decltype(bytes.value())>{};
        };
        expect(saved({"Library", "Library/", "Library"}) == saved({"Library/"}), "L-03 directories are normalised");
    }

    // require sets _REQUIREDNAME while the module runs and restores it.
    {
        Session session = make_session({{"Main.lua", "_REQUIREDNAME = 'outer'\nTest_Report(require('Mod'), _REQUIREDNAME)\n"},
                                        {"Library/Mod.lua", "Test_Report(_REQUIREDNAME)\nreturn 5\n"}});
        expect(run_script(session, 1).empty(), "require create");
        expect(session.commands == std::vector<std::string>{"1#0 report Mod", "1#1 report 5 outer"},
               "_REQUIREDNAME\n" + joined(session.commands));
    }

    // L-16: an uncaught error carries its script, line and traceback, a missing engine API those of the call.
    {
        Session session = make_session({{"Main.lua",
            "require('Deep')\n"
            "function Broken()\n    Outer()\n    return 1\nend\n"
            "function Missing()\n    local value = Test_Missing(1)\n    return value\nend\n"
            "function Caught()\n    pcall(Outer)\n    error({})\nend\n"
            "Create_Thread('Broken') Create_Thread('Missing') Create_Thread('Caught')\n"},
            {"Library/Deep.lua",
            "local function inner()\n    local missing = nil\n    return missing.field\nend\n"
            "function Middle()\n    local value = inner()\n    return value\nend\n"
            "function Outer()\n    Middle()\n    return 1\nend\n"}});
        expect(session.scheduler->register_binding("Test_Missing", [](auth::BindingContext&, const auth::ValueList&) {
            eawr::core::Diagnostic error;
            error.code = std::string(auth::codes::missing_api);
            error.message = "not implemented";
            return eawr::core::Result<auth::ValueList>::failure(error);
        }).has_value(), "L-16 binding");
        expect(session.scheduler->create_instance(1, "Main.lua").has_value(), "L-16 create");
        const eawr::sim::InlineExecutor inline_executor;
        const auto report = session.scheduler->service(inline_executor);
        const auto rows = report ? report.value().diagnostics : std::vector<auth::ScriptDiagnostic>{};
        expect(rows.size() == 3, "L-16 every thread reports");
        if (rows.size() == 3) {
            expect(rows[0].script == "LIBRARY/DEEP.LUA" && rows[0].line == 3 && rows[0].thread == 0 && rows[0].instance == 1,
                "L-16 script and line of an error in a module: " + rows[0].script + ":" + std::to_string(rows[0].line));
            expect(rows[0].traceback == "LIBRARY/DEEP.LUA:3\nLIBRARY/DEEP.LUA:6: in global 'Middle'\n"
                                        "LIBRARY/DEEP.LUA:10: in global 'Outer'\nMAIN.LUA:3: in global 'Broken'",
                "L-16 traceback\n" + rows[0].traceback);
            expect(rows[1].code == auth::codes::missing_api && rows[1].script == "MAIN.LUA" && rows[1].line == 7
                    && rows[1].traceback == "[C]: in global 'Test_Missing'\nMAIN.LUA:7: in global 'Missing'",
                "L-16 a missing API reports its call site\n" + rows[1].traceback);
            expect(rows[2].script.empty() && rows[2].line == 0 && rows[2].traceback.empty(),
                "L-16 an error value that is no text does not take an earlier caught error's place\n" + rows[2].traceback);
        }
    }

    // C-05.
    {
        Session session = script_session(
            "function A() Test_Report('kill self', Create_Thread.Kill(GetThreadID())) Create_Thread.Kill_All() "
            "coroutine.yield(true) Test_Report('A still live') coroutine.yield(true) end\n"
            "function B() Test_Report('B ran') coroutine.yield(true) end\n"
            "Create_Thread('A') Create_Thread('B') Create_Thread('B')\n");
        expect(run_script(session, 2).empty(), "C-05 create");
        expect(session.commands == std::vector<std::string>{"1#0 report kill self", "1#1 report A still live"},
               "C-05\n" + joined(session.commands));
    }

    // L-50: Thread is a second name for Create_Thread (Create, Kill, Kill_All, Get_Current_ID), as plain member calls: the C-05 run again.
    {
        Session session = script_session(
            "function A() Test_Report('kill self', Thread.Kill(Thread.Get_Current_ID())) Thread.Kill_All() "
            "coroutine.yield(true) Test_Report('A still live') coroutine.yield(true) end\n"
            "function B() Test_Report('B ran') coroutine.yield(true) end\n"
            "Thread.Create('A') Thread.Create('B') Thread.Create('B', 5)\n");
        expect(run_script(session, 2).empty(), "Thread create");
        expect(session.commands == std::vector<std::string>{"1#0 report kill self", "1#1 report A still live"},
               "Thread aliases\n" + joined(session.commands));
        // A bad call fails, or is ignored, the same way under both names, and the threads that exist go on.
        Session bad = script_session(
            "function A() coroutine.yield(true) Test_Report('A still live') end\n"
            "Create_Thread('A')\n"
            "local function same(first, second)\n"
            "    local ok, text = pcall(first) local again, other = pcall(second)\n"
            "    return ok, ok == again and text == other\n"
            "end\n"
            "Test_Report('create number', same(function() return Create_Thread(5) end, function() return Thread.Create(5) end))\n"
            "Test_Report('create nothing', same(function() return Create_Thread() end, function() return Thread.Create() end))\n"
            "for _, slot in ipairs({'x', -1, 99}) do\n"
            "    Test_Report('kill', same(function() return Create_Thread.Kill(slot) end, function() return Thread.Kill(slot) end))\n"
            "end\n");
        expect(run_script(bad, 2).empty(), "Thread error create");
        expect(bad.commands == std::vector<std::string>{"1#0 report create number false true", "1#1 report create nothing false true",
                   "1#2 report kill true true", "1#3 report kill true true", "1#4 report kill true true", "1#5 report A still live"},
               "Thread aliases fail like Create_Thread\n" + joined(bad.commands));
    }

    // GA-03: Galactic_Time is the galactic frame count times the frame length; a scheduler with no galactic mode (a skirmish) faults.
    {
        Session skirmish = script_session("Test_Report('skirmish', pcall(GetCurrentTime.Galactic_Time))\n");
        expect(run_script(skirmish, 1).empty(), "Galactic_Time skirmish create");
        expect(skirmish.commands.size() == 1 && skirmish.commands[0].rfind("1#0 report skirmish false", 0) == 0,
               "Galactic_Time faults without a galactic mode\n" + joined(skirmish.commands));
        auto config = default_config();
        config.galactic_clock = true;
        Session galactic = make_session({{"Main.lua", "Test_Report('galactic', GetCurrentTime.Galactic_Time() == GetCurrentTime())\n"}}, config);
        expect(run_script(galactic, 1).empty(), "Galactic_Time galactic create");
        expect(galactic.commands == std::vector<std::string>{"1#0 report galactic true"},
               "Galactic_Time reads the galactic frame\n" + joined(galactic.commands));
        // At a later frame the answer is that frame's time, also for the immediate host's query clock.
        for (const bool query : {false, true}) {
            auto later = default_config();
            (query ? later.query_clock : later.galactic_clock) = true;
            Session session = make_session({{"Main.lua", "function Read() Test_Report(GetCurrentTime.Galactic_Time(), GetCurrentTime.Frame()) end\n"}}, later);
            expect(session.scheduler->create_instance(1, "Main.lua").has_value(), "Galactic_Time later create");
            const eawr::sim::InlineExecutor executor;
            auth::ServiceOptions options;
            for (options.time_tick = 1; *options.time_tick < 90; ++*options.time_tick)
                expect(session.scheduler->service(executor, options).has_value(), "Galactic_Time earlier frame");
            auth::ScriptEvent event; event.kind = auth::ScriptEvent::Kind::call;
            event.key = {90, auth::first_simulation_producer, 1, 0}; event.target = 1; event.name = "Read";
            expect(session.scheduler->submit_event(event).has_value(), "Galactic_Time later event");
            const auto report = session.scheduler->service(executor, options);
            expect(report && report.value().commands.size() == 1 && text(report.value().commands.front()) == "1#0 report 3 90",
                std::string("Galactic_Time reads frame 90 as 3 seconds on the ") + (query ? "query" : "galactic") + " clock");
        }
    }

    // L-58: StringCompare is case-insensitive string equality; fewer than two arguments or a non-string answer false.
    {
        Session session = script_session("Test_Report(StringCompare('Rebel', 'REBEL'), StringCompare('a'), StringCompare('a', 5), StringCompare('a', 'ab'), StringCompare('', ''))\n");
        expect(auth::register_string_compare(*session.scheduler).has_value(), "StringCompare binds");
        expect(run_script(session, 1).empty(), "StringCompare create");
        expect(session.commands == std::vector<std::string>{"1#0 report true false false false true"},
               "StringCompare\n" + joined(session.commands));
    }

    // C-06: independent callback and parameter FIFOs, skew and reset.
    {
        Session session = script_session(
            "function Red() end\n"
            "function Blue() end\n"
            "local function count(...) return arg.n end\n"
            "function Reader()\n"
            "  coroutine.yield(true)\n"
            "  local a, b = GetEvent(), GetEvent()\n"
            "  local p, q = GetEvent.Params(), GetEvent.Params()\n"
            "  Test_Report(a == Red, b == Blue, p[1], q[1], count(GetEvent()), count(GetEvent.Params()))\n"
            "  coroutine.yield(true)\n"
            "  local skew = GetEvent()\n"
            "  Test_Report('skew', skew == Red, count(GetEvent.Params()))\n"
            "  GetEvent.Reset()\n"
            "  Test_Report('after reset', count(GetEvent()), count(GetEvent.Params()))\n"
            "  coroutine.yield(true)\n"
            "end\n"
            "Create_Thread('Reader')\n"
            "Test_Signal(1, 0, 'Red', {10}) Test_Signal(1, 0, 'Blue', {20})\n"
            "function Later() Test_Signal(1, 0, 'Red') Test_Signal(1, 0, 'Blue', {30}) end\n"
            "Register_Event('later', Later)\n");
        expect(run_script(session, 1).empty(), "C-06 create");
        const eawr::sim::InlineExecutor executor;
        expect(session.scheduler->submit_event(dispatch_event({2, auth::first_simulation_producer, 0, 0}, 1, "later", {})).has_value(),
               "C-06 submit");
        step(session, executor, 3);
        expect(session.commands == std::vector<std::string>{
                   "1#0 report true true 10 20 0 0", "1#1 report skew true 0", "1#2 report after reset 0 0"},
               "C-06\n" + joined(session.commands));
    }

    // C-07: Register_Event mutation restart.
    {
        Session session = script_session(
            "calls = ''\n"
            "cancelled = false\n"
            "function A() calls = calls .. 'A' end\n"
            "function B() calls = calls .. 'B' if not cancelled then cancelled = true Cancel_Event('range', C) end end\n"
            "function C() calls = calls .. 'C' end\n"
            "function D() calls = calls .. 'D' end\n"
            "function Report() Test_Report(calls) end\n"
            "Register_Event('range', A) Register_Event('range', B) Register_Event('range', C) Register_Event('range', D)\n"
            "Register_Event('report', Report)\n");
        expect(run_script(session, 0).empty(), "C-07 create");
        expect(session.scheduler->submit_event(dispatch_event({1, 20, 5, 0}, 1, "range", {})).has_value(), "C-07 submit");
        expect(session.scheduler->submit_event(dispatch_event({1, 20, 6, 0}, 1, "report", {})).has_value(), "C-07 submit report");
        step(session, inline_executor);
        expect(session.commands == std::vector<std::string>{"1#0 report ABBD"}, "C-07\n" + joined(session.commands));
    }

    // Canonical event order and timer ties: (tick, producer, entity, sequence);
    // timers by (deadline, instance, registration).
    {
        Session session = make_session({
            {"One.lua", "function Log(tag) Test_Report(tag, GetCurrentTime.Frame()) end\nRegister_Event('log', Log)\n"
                        "Test_Timer(0.2, 'log', 'one-a') Test_Timer(0.1, 'log', 'one-b') Test_Timer(0.2, 'log', 'one-c')\n"},
            {"Two.lua", "function Log(tag) Test_Report(tag, GetCurrentTime.Frame()) end\nRegister_Event('log', Log)\n"
                        "Test_Timer(0.2, 'log', 'two-a')\n"},
        });
        expect(session.scheduler->create_instance(2, "Two.lua").has_value(), "timers create 2");
        expect(session.scheduler->create_instance(1, "One.lua").has_value(), "timers create 1");
        using auth::EventKey;
        for (const auto& [key, tag] : std::vector<std::pair<EventKey, std::string>>{
                 {{3, 40, 1, 0}, "p40"}, {{3, 17, 9, 1}, "p17-e9-s1"}, {{3, 17, 9, 0}, "p17-e9-s0"}, {{3, 17, 2, 5}, "p17-e2"},
                 {{2, 99, 0, 0}, "early"}}) {
            expect(session.scheduler->submit_event(dispatch_event(key, 1, "log", {auth::Value::text(tag)})).has_value(),
                   "submit " + tag);
        }
        const eawr::sim::InlineExecutor executor;
        step(session, executor, 8);
        const std::vector<std::string> expected{
            "1#0 report early 1",  "1#1 report p17-e2 2", "1#2 report p17-e9-s0 2", "1#3 report p17-e9-s1 2",
            "1#4 report p40 2",    "1#5 report one-b 4",  "1#6 report one-a 7",     "1#7 report one-c 7",
            "2#0 report two-a 7"};
        expect(session.commands == expected, "event and timer order\n" + joined(session.commands));
    }

    // GetCurrentTime and thread values.
    expect_runs(
        "Test_Report(GetCurrentTime(), GetCurrentTime.Frame(), ThreadValue('x'))\n"
        "ThreadValue.Set('x', 1)\n"
        "Test_Report(ThreadValue('x'))\n",
        "time and thread values outside threads", {"1#0 report 0 0", "1#1 report"});
    // L-28: ThreadValue.Get(key) is the same read as ThreadValue(key): the calling thread's own value or none, none outside a
    // thread, and a wrong argument is a note that answers nothing.
    expect_runs(
        "function A() ThreadValue.Set('x', 5) Test_Report('a', ThreadValue.Get('x'), ThreadValue('x')) end\n"
        "function B() ThreadValue.Set('y', 7) Test_Report('b', ThreadValue.Get('x') == nil, ThreadValue.Get('y'))\n"
        "ThreadValue.Reset() Test_Report('reset', ThreadValue.Get('y') == nil) end\n"
        "Test_Report('outside', ThreadValue.Get('x') == nil)\n"
        "Create_Thread('A') Create_Thread('B')\n",
        "ThreadValue.Get", {"1#0 report outside true", "1#1 report a 5 5", "1#2 report b true 7", "1#3 report reset true"});
    for (const std::string arguments : {"", "1", "'x', 'y'"}) {
        Session session = script_session("Test_Report(ThreadValue.Get(" + arguments + ") == nil)\n");
        expect(run_script(session, 1).empty() && session.commands == std::vector<std::string>{"1#0 report true"}
                && any_contains(session.diagnostics, "ThreadValue expects one string"),
            "ThreadValue.Get(" + arguments + ") is noted and answers nothing");
    }
    {
        Session session = script_session(
            "function T() ThreadValue.Set('x', 5) while true do Test_Report(GetCurrentTime.Frame(), ThreadValue('x')) "
            "coroutine.yield(true) end end\nCreate_Thread('T')\n");
        const eawr::sim::InlineExecutor executor;
        expect(run_script(session, 31).empty(), "time create");
        expect(session.commands.size() == 31 && session.commands[30] == "1#30 report 30 5", "frame 30");
    }
    expect_runs(
        "function T() while true do Test_Report(GetCurrentTime()) coroutine.yield(true) end end\n"
        "Create_Thread('T')\n",
        "time at tick 0");

    // Transactions: a failed resume publishes nothing and consumes no draws.
    {
        Session session = script_session(
            "function Bad() Test_Report('bad', Test_Random()) error('boom') end\n"
            "function Good() Test_Report('good', Test_Random()) end\n"
            "Create_Thread('Bad') Create_Thread('Good')\n");
        expect(run_script(session, 1).empty(), "rollback create");
        expect(session.commands.size() == 1 && contains(session.commands[0], "1#0 report good"), "rollback commands\n" + joined(session.commands));
        Session reference = script_session("function Good() Test_Report('good', Test_Random()) end\nCreate_Thread('Good')\n");
        expect(run_script(reference, 1).empty(), "rollback reference");
        expect(session.commands == reference.commands, "rolled-back draw is reused\n" + joined(reference.commands));
    }

    // Tactical policy keeps prior successful calls, but a failed binding's own
    // staged output is discarded even when Lua catches the error.
    {
        auto config = default_config();
        config.preserve_output_on_lua_error = true;
        Session session = make_session({{"Main.lua",
            "function Bad() Test_Report('first') Test_Fail() end\n"
            "function Good() Test_Report('last') end\n"
            "Create_Thread('Bad') Create_Thread('Good')\n"}}, config);
        expect(session.scheduler->register_binding("Test_Fail", [](auth::BindingContext& context, const auth::ValueList&) {
            context.issue_command("discard", {});
            eawr::core::Diagnostic failure;
            failure.code = "test";
            failure.message = "failed";
            return eawr::core::Result<auth::ValueList>::failure(std::move(failure));
        }).has_value(), "register failing binding");
        expect(session.scheduler->create_instance(1, "Main.lua").has_value(), "preserve instance");
        step(session, eawr::sim::InlineExecutor{}, 1);
        expect(session.commands == std::vector<std::string>{"1#0 report first", "1#1 report last"},
            "successful calls retain their order and failed binding output is discarded\n" + joined(session.commands));
    }

    // Quota failure: the instance is removed and none of its tick output is
    // published; other instances are unaffected.
    {
        Session session = make_session({
            {"Busy.lua", "function Fine() Test_Report('before') end\nfunction Loop() while true do end end\n"
                         "Create_Thread('Fine') Create_Thread('Loop')\n"},
            {"Calm.lua", "function Tick() while true do Test_Report('calm') coroutine.yield(true) end end\nCreate_Thread('Tick')\n"},
        });
        expect(session.scheduler->create_instance(1, "Busy.lua").has_value(), "busy create");
        expect(session.scheduler->create_instance(2, "Calm.lua").has_value(), "calm create");
        const eawr::sim::InlineExecutor executor;
        step(session, executor, 2);
        expect(session.commands == std::vector<std::string>{"2#0 report calm", "2#1 report calm"}, "quota rollback\n" + joined(session.commands));
        expect(session.removed == std::vector<std::uint64_t>{1}, "faulted instance removed");
        expect(any_contains(session.diagnostics, std::string(auth::codes::instruction_budget)), "budget diagnostic");
        expect(session.scheduler->instances() == std::vector<std::uint64_t>{2}, "only the calm instance remains");
    }
    {
        auth::SessionConfig config = default_config();
        config.quotas.thread_slots = 4;
        Session session = script_session("function T() end\nfunction Spawn() for i = 1, 10 do Create_Thread('T') end end\n"
                                         "Create_Thread('Spawn')\n", config);
        expect(run_script(session, 1).empty(), "slot quota create");
        expect(session.removed == std::vector<std::uint64_t>{1} && any_contains(session.diagnostics, std::string(auth::codes::logical_quota)),
               "thread slot quota\n" + joined(session.diagnostics));
    }

    // _ScriptExit keeps the tick's output and ends the instance.
    {
        Session session = script_session(
            "function T() Test_Report('exiting') _ScriptExit() coroutine.yield(false) end\n"
            "function U() Test_Report('never') end\nCreate_Thread('T') Create_Thread('U')\n");
        expect(run_script(session, 2).empty(), "exit create");
        expect(session.commands == std::vector<std::string>{"1#0 report exiting"} && session.removed == std::vector<std::uint64_t>{1},
               "script exit\n" + joined(session.commands));
    }

    // Free_Random has no authoritative form.
    {
        Session session = script_session("");
        auto rejected = session.scheduler->register_binding(
            "GameRandom.Free_Random", [](auth::BindingContext&, const auth::ValueList&) {
                return eawr::core::Result<auth::ValueList>::success({});
            });
        expect(!rejected && rejected.error().code == auth::codes::forbidden_capability, "Free_Random is rejected");
    }
}

// ---- workers ----

struct Outcome {
    std::vector<std::string> digests;
    std::vector<std::string> commands;
};

Outcome run_scenario(const eawr::sim::PartitionExecutor& executor, bool reverse_creation, int ticks, int instances) {
    Session session = make_session({{"Library/Library.lua", auth::test::scenario_library}, {"Ai.lua", auth::test::scenario_ai}});
    std::vector<std::uint64_t> ids;
    for (int index = 1; index <= instances; ++index) ids.push_back(static_cast<std::uint64_t>(index) * 3);
    if (reverse_creation) std::reverse(ids.begin(), ids.end());
    for (const std::uint64_t id : ids) expect(session.scheduler->create_instance(id, "Ai.lua").has_value(), "scenario create");
    Outcome outcome;
    std::uint64_t sequence = 0;
    for (int tick = 1; tick <= ticks; ++tick) {
        for (const std::uint64_t id : ids) {
            if (tick % 7 != static_cast<int>(id % 7)) continue;
            auth::ValueList arguments{auth::Value{auth::Handle{7, id % 24}}, auth::Value::number(integer(tick))};
            expect(session.scheduler
                       ->submit_event(dispatch_event({static_cast<std::uint64_t>(tick), 30, id, sequence++}, id, "attacked", arguments))
                       .has_value(),
                   "scenario submit");
        }
        step(session, executor);
        outcome.digests.push_back(session.scheduler->state_digest());
    }
    outcome.commands = session.commands;
    expect(session.diagnostics.empty(), "scenario diagnostics\n" + joined(session.diagnostics));
    return outcome;
}

void run_workers() {
    object_turn_workers();
    constexpr int ticks = 90;
    constexpr int instances = 24;
    const eawr::sim::InlineExecutor inline_executor;
    const Outcome reference = run_scenario(inline_executor, false, ticks, instances);
    expect(reference.commands.size() > 100, "scenario issues commands");
    std::cout << "scenario: " << reference.commands.size() << " commands, final digest " << reference.digests.back() << '\n';
    for (const std::size_t workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const Outcome outcome = run_scenario(executor, false, ticks, instances);
        expect(outcome.digests == reference.digests, std::to_string(workers) + " workers: per-tick digests");
        expect(outcome.commands == reference.commands, std::to_string(workers) + " workers: commands");
    }
    // Storage perturbation: instance creation order does not change results.
    {
        const eawr::platform::ThreadWorkerAdapter executor(4);
        const Outcome outcome = run_scenario(executor, true, ticks, instances);
        expect(outcome.digests == reference.digests && outcome.commands == reference.commands, "reversed creation order");
    }
    // Allocation perturbation: shifted heap addresses and a different
    // collection schedule are unobservable.
    {
        std::vector<std::unique_ptr<char[]>> ballast;
        for (int index = 0; index < 4096; ++index) ballast.push_back(std::make_unique<char[]>(static_cast<std::size_t>(17 + (index * 37) % 509)));
        for (std::size_t index = 0; index < ballast.size(); index += 3) ballast[index].reset();
        const eawr::platform::ThreadWorkerAdapter executor(2);
        const Outcome outcome = run_scenario(executor, false, ticks, instances);
        expect(outcome.digests == reference.digests && outcome.commands == reference.commands, "allocation perturbation");
    }
    // Locale perturbation.
    for (const char* locale : {"", "de_DE.UTF-8", "German_Germany.1252", "tr_TR.UTF-8"}) {
        if (std::setlocale(LC_ALL, locale) == nullptr) continue;
        const Outcome outcome = run_scenario(inline_executor, false, ticks, instances);
        expect(outcome.digests == reference.digests && outcome.commands == reference.commands,
               std::string("locale '") + locale + "'");
        std::setlocale(LC_ALL, "C");
    }
}


} // namespace lua_sandbox_test_support
