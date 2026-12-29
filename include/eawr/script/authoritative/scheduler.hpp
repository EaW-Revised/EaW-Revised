#pragma once

#include "eawr/diagnostics/memory_capacity.hpp"

// Authoritative script scheduler (#247, docs/lua-sandbox.md): sandboxed script
// instances serviced once per simulation tick. Each instance owns one Lua
// state of the authoritative numeric profile; its service reads only its own
// state and the tick's inputs and writes only its own staging buffer, so the
// default instance service runs partitioned over the executor (ADR-009) and an
// ordered serial commit publishes commands and events in stable instance order.
// A bounded host can opt into the transactional native action phase below.

#include "eawr/core/result.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/script/authoritative/clock_rng.hpp"
#include "eawr/script/numeric/lua_number.hpp"
#include "eawr/script/script_text.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace eawr::sim {
class PartitionExecutor;
}

namespace eawr::script::authoritative {

inline constexpr std::string_view sandbox_policy_identity = "eawr-lua-sandbox-v5";

// The instance service's executor phase (docs/simulation.md, phase map).
inline constexpr std::string_view script_phase_name = "script-instances";

namespace codes {
inline constexpr std::string_view protected_binding = "EAWR-SCRIPT-0201";
inline constexpr std::string_view weak_or_finalizer = "EAWR-SCRIPT-0202";
inline constexpr std::string_view forbidden_capability = "EAWR-SCRIPT-0203";
inline constexpr std::string_view identity_quota = "EAWR-SCRIPT-0204";
inline constexpr std::string_view instruction_budget = "EAWR-SCRIPT-0205";
inline constexpr std::string_view impure_comparator = "EAWR-SCRIPT-0206";
inline constexpr std::string_view module_rejected = "EAWR-SCRIPT-0207";
inline constexpr std::string_view logical_quota = "EAWR-SCRIPT-0208";
inline constexpr std::string_view session_abort = "EAWR-SCRIPT-0209";
inline constexpr std::string_view invalid_request = "EAWR-SCRIPT-0210";
inline constexpr std::string_view script_error = "EAWR-SCRIPT-0211";
inline constexpr std::string_view save_refused = "EAWR-SCRIPT-0212";
inline constexpr std::string_view load_rejected = "EAWR-SCRIPT-0213";
inline constexpr std::string_view command_unroutable = "EAWR-SCRIPT-0214";
// L-16: a known engine API the host does not implement was called (#79). A binding
// fails with this code; the call stops and the diagnostic carries it.
inline constexpr std::string_view missing_api = "EAWR-SCRIPT-0215";
// A known engine API ran with a documented stand-in result because the host
// does not model what it reads (#79, the #78 fallback record). The call goes on.
inline constexpr std::string_view unsupported_api = "EAWR-SCRIPT-0216";
// A sourced nonfatal Lua API warning. The call and object service continue.
inline constexpr std::string_view script_warning = "EAWR-SCRIPT-0217";
// One line of `print` output in ServiceReport::log (informational, never a fault).
inline constexpr std::string_view script_log = "EAWR-SCRIPT-0218";
// The codes a script's own content raises when it cannot load or runs away: a chunk that is not in the manifest or does not
// parse, a failing root chunk, a spent instruction budget, an identity or logical quota. An allow-list on purpose (FH-17):
// every other code, the host's own refusals (invalid_request, session_abort, ...) and any code added later, is not a
// script fault and keeps refusing. One definition for every host that lets a failing script go on (tactical AI, scoring).
[[nodiscard]] constexpr bool is_script_content_fault(const std::string_view code) noexcept {
    return code == module_rejected || code == script_error || code == instruction_budget || code == identity_quota
        || code == logical_quota;
}
} // namespace codes

// Persistence and state hashing (#248, docs/lua-persistence.md). A changed
// encoding rule needs a new identity.
inline constexpr std::string_view save_format_identity = "eawr-script-save-v5";
// Galactic clock profile plus the shared proximity and object attachment state.
inline constexpr std::string_view galactic_save_format_identity = "eawr-script-galactic-save-v5";
inline constexpr std::string_view query_save_format_identity = "eawr-script-query-save-v2";
inline constexpr std::string_view state_hash_identity = "eawr-script-state-v2";
inline constexpr std::string_view authoritative_state_identity = "eawr-authoritative-state-v1";

struct Handle {
    std::uint32_t kind{};
    std::uint64_t id{}; // full-width host identity; object attachment registries impose their own limits
    std::uint32_t aux{}; // third word: a position wrapper keeps its z here as binary32 bits, a story movement block its
                         // destination planet and the retreat count it began with (0 for every other kind)
    friend bool operator==(const Handle&, const Handle&) = default;
};

// Host value crossing the binding boundary. Numbers are binary64 bits; lists
// become sequential Lua tables (1..n) and back.
struct Value {
    std::variant<std::monostate, bool, numeric::LuaNumber, std::string, Handle, std::vector<Value>> data;

    [[nodiscard]] static Value number(numeric::LuaNumber value) { return Value{value}; }
    [[nodiscard]] static Value text(std::string value) { return Value{std::move(value)}; }
};
using ValueList = std::vector<Value>;

// L-55: a table as the game's GlobalValue registry keeps it, a values-only copy (the keys are not stored), held as the
// canonical bytes of a list value so registries, saves and hashes treat it like a string. Each read decodes a new list.
struct GlobalTable {
    std::string encoded;
    friend bool operator==(const GlobalTable&, const GlobalTable&) = default;
};
// Nothing for a list nested deeper than max_value_list_depth.
[[nodiscard]] std::optional<GlobalTable> encode_global_table(const ValueList& items);
// Nothing for bytes encode_global_table did not write.
[[nodiscard]] std::optional<Value> decode_global_table(const GlobalTable& table);

// WGA-471/472: opt-in semantic release, through the atomic native-effect host.
struct ManagedHandlePolicy {
    std::uint32_t kind{};
    std::string inventory_query{};
    std::string release_action{};
    std::uint64_t interval{1}; // completed invocation domain, independent of wall time
};
struct ManagedHandleWork {
    std::uint64_t objects{}, edges{}, entries{}, host_values{}, censuses{}, released{};
    std::uint64_t nanoseconds{}, service_nanoseconds{}; // observation only, never saved
};

// Lists nest at most this deep in a host value (a flat list is depth 1): the
// save format's bound, so submit_event rejects deeper event values.
inline constexpr int max_value_list_depth = 64;

// A gameplay command a script issued. It is published in (issuer, sequence)
// order after the tick's script service; it never touches world storage during
// the script call.
struct ScriptCommand {
    std::uint64_t tick{};
    std::uint64_t issuer{};
    std::uint64_t sequence{};
    std::string verb;
    ValueList arguments;
};

// Canonical event ordering key: (tick, producer system, entity, producer sequence).
struct EventKey {
    std::uint64_t tick{};
    std::uint32_t producer{};
    std::uint64_t entity{};
    std::uint64_t sequence{};
    friend auto operator<=>(const EventKey&, const EventKey&) = default;
};

// Producer systems below 16 belong to the scheduler.
inline constexpr std::uint32_t producer_script_post = 1;
inline constexpr std::uint32_t producer_script_timer = 2;
inline constexpr std::uint32_t producer_script_question = 3; // ScriptScheduler::ask; never pending, never saved
inline constexpr std::uint32_t first_simulation_producer = 16;

struct ScriptEvent {
    enum class Kind : std::uint8_t {
        // Calls the handlers registered with Register_Event(name, f), with the
        // parameters as arguments (L-32 mutation restart).
        dispatch,
        // Appends the global function `name` and the parameter to the event
        // queues of thread slot `thread` (L-30/L-31).
        thread_signal,
        // The engine calls the global function `name` with the arguments
        // (#79). Nothing happens when the global is absent or not a function
        // (L-10); results are dropped.
        call,
        // The engine sets the global `name` to the parameter, nil when it has
        // none (#79).
        assign,
        // The engine pumps the instance's threads at this point of the
        // delivery (L-22). Only host-paced instances (ServiceOptions) need
        // it; the others are pumped every service.
        pump,
        // The engine creates a thread of the global function `name`
        // (L-20), as Create_Thread would.
        start_thread,
    };
    EventKey key;
    std::uint64_t target{};
    Kind kind{Kind::dispatch};
    std::string name;
    std::int64_t thread{-1};
    ValueList arguments;              // dispatch
    std::optional<Value> parameter;   // thread_signal; nullopt is a null parameter. call: host facts, see BindingContext::call_facts
};

struct Quotas {
    std::int64_t instructions_per_service = 4'000'000;
    std::uint64_t identities = 65'536;
    std::uint32_t thread_slots = 4'096;
    std::uint32_t queued_events = 65'536;
    std::uint32_t pending_timers = 65'536;
    std::uint32_t registrations = 65'536;
    // Logical bytes of Lua objects per instance (docs/lua-sandbox.md).
    std::uint64_t memory_bytes = std::uint64_t{64} << 20;
    // What one instance may stage on the host in one service (docs/lua-sandbox.md, host-side work): commands, posted
    // events and diagnostics. Exceeding one is the logical-quota fault, except for diagnostics: the surplus lines are
    // dropped and the script goes on. Counts, not sizes: the bytes they carry are charged to the instruction budget.
    // Fixed limits of the host, not saved with the session.
    std::uint32_t staged_commands = 4'096;
    std::uint32_t staged_posts = 4'096;
    std::uint32_t staged_diagnostics = 1'024;
};

// Headroom report of the per-service limits (diagnostic only, never saved or hashed): the largest use any one instance
// made of each limit in one service, per scheduler label (SessionConfig::label), since the process started.
// Weights of host-side work in the units of the instruction budget. A unit is about one Lua step (16 ns on the Windows clang
// build host); `galactic_control_host_work_bench` measures the loops these weights are set from (PR #6710).
inline constexpr std::uint64_t host_replay_units = 32;        // one immediate action replayed to rebuild a shadow
inline constexpr std::uint64_t host_record_visit_units = 16;  // one world record visited by a query

struct HostWorkPeaks {
    std::uint64_t commands{}, posts{}, diagnostics{};  // against Quotas::staged_*
    std::uint64_t presentation{};                      // staged presentation requests after coalescing, against Quotas::staged_commands
    std::uint64_t presentation_requests{};             // presentation requests the scripts made before coalescing and the bound
    std::uint64_t host_units{};                        // host work charged in one service (arguments, results, scans)
    std::int64_t instructions{};                       // the script's own steps in one service, against instructions_per_service
    std::uint64_t services{};                          // instance services observed
};
[[nodiscard]] std::vector<std::pair<std::string, HostWorkPeaks>> host_work_peaks();

// Test instrumentation only. The caller owns the sink and serializes its callbacks
// (or makes them thread safe). No observations enter saves or state hashes.
class MissingCallSink {
public:
    virtual ~MissingCallSink() = default;
    virtual bool stub_global(std::string_view name) const = 0;
    virtual void called(std::uint64_t instance, std::string_view name) = 0;
};

struct SessionConfig {
    std::uint64_t seed{};
    TickDuration tick_duration{};
    Quotas quotas{};
    // Module search directories after "./" (L-03), in order, e.g. "Data/Scripts/Library/".
    std::vector<std::string> script_directories;
    // Mode time is supplied at a barrier, independently of service/RNG ticks.
    // The GC save identity persists that mode frame; default saves are unchanged.
    bool galactic_clock{};
    // Galactic clock profile: what an uncaught Lua error does. True (the AI providers' rule): the instance is retired
    // for the rest of the campaign. False (story and object scripts, whose engine ends only the failing thread or
    // call): the failing thread ends, its staged output is rolled back and the instance keeps running. Budget and
    // quota faults retire the instance either way. A host policy, not saved with the session.
    bool retire_on_lua_error = true;
    // Keep successful engine calls when a later Lua error ends the call.
    // The failed binding itself is still atomic. Host policy; not serialized.
    bool preserve_output_on_lua_error = false;
    // Names this scheduler in host_work_peaks() ("story", "object"; empty for the rest). Diagnostic only, not saved.
    std::string label{};
    // Synchronous query sessions receive nondecreasing 1/30-second mode time
    // independently of invocation count. Roots read the last supplied time (0
    // before service); timers use this time. Saves have a distinct identity.
    bool query_clock{};
    MissingCallSink* missing_call_sink{};
};

// The session's pinned effective modules. Logical paths are compared after
// normalisation (ASCII upper case, '/' separators); ".." and absolute paths are
// rejected. require() and instance roots can load nothing else.
class ModuleManifest {
public:
    [[nodiscard]] core::Result<void> add(std::string_view logical_path, ScriptText script);
    [[nodiscard]] const ScriptText* find(std::string_view logical_path) const;
    // SHA-256 over the sorted (path, program_digest) list.
    [[nodiscard]] std::string digest() const;
    [[nodiscard]] static std::optional<std::string> normalise(std::string_view logical_path);
    // A logical name that climbs with ".." folded the way the operating system folds the same name in the original (UB1): the
    // parent step removes the segment before it, and a climb above the first segment is refused (no escape from the mounted layers).
    [[nodiscard]] static std::optional<std::string> fold_parent_steps(std::string_view logical_path);
    // Whether any module's text (SearchableScript, without comments) holds `symbol` as a whole word.
    [[nodiscard]] bool names_symbol(std::string_view symbol) const;

private:
    std::map<std::string, ScriptText, std::less<>> modules_;
};

class BindingContext;
// L-32: the callable stays in the calling instance's Lua registry. Only
// object/filter identities and the query extent reach the engine binding.
struct ProximityQuery {
    Handle object;
    numeric::LuaNumber extent{};
    std::optional<Handle> player;
    std::optional<Handle> type;
};
using ProximityCandidates = std::function<std::vector<Handle>(const ProximityQuery&)>;
// A host binding: arguments in, results out. A failure raises a Lua error with
// its message; the resume or handler that called it is rolled back.
using Binding = std::function<core::Result<ValueList>(BindingContext&, const ValueList&)>;

// Internal binding failure sentinel: a host consistency violation must retire
// the instance and discard its whole turn, even under the tactical Lua policy.
inline constexpr std::string_view fatal_binding_failure = "fatal-binding-failure";

// Opt-in native effects (docs/lua-sandbox.md, immediate effects). A shadow owns
// every mutable dependency of its actions, including notifications and identity
// allocation. Clones share only immutable inputs; queries never mutate state.
class ImmediateEffectState {
public:
    virtual ~ImmediateEffectState() = default;
    [[nodiscard]] virtual std::unique_ptr<ImmediateEffectState> clone() const = 0;
    [[nodiscard]] virtual core::Result<ValueList> apply(std::string_view action, const ValueList&) = 0;
    [[nodiscard]] virtual core::Result<ValueList> query(std::string_view name, const ValueList&) const = 0;
    // Objects the last query scanned (or similar host-side work it did beyond what it returns), taken once by the
    // caller and charged to the instance's budget; 0 for a query that scans nothing.
    [[nodiscard]] virtual std::uint64_t take_query_work() noexcept { return 0; }
    // What one clone of this state costs in the deterministic units of host work (rows and records it copies; at least
    // one). A clone is charged this much to the instance that causes it, and a rebuild from the action log is charged
    // this much plus one unit per replayed action.
    [[nodiscard]] virtual std::uint64_t clone_units() const noexcept { return 1; }
};

class ImmediateEffectHost {
public:
    virtual ~ImmediateEffectHost() = default;
    [[nodiscard]] virtual core::Result<std::unique_ptr<ImmediateEffectState>> capture() const = 0;
    // Atomic publication: failure leaves the host unchanged. No Lua runs here.
    [[nodiscard]] virtual core::Result<void> publish(std::unique_ptr<ImmediateEffectState>) = 0;
};

// What a binding may do during a script call. Everything it stages belongs to
// the calling instance's current transaction.
class BindingContext {
public:
    virtual ~BindingContext() = default;
    [[nodiscard]] virtual std::uint64_t instance() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t tick() const noexcept = 0;
    // Current thread slot, -1 outside a thread.
    [[nodiscard]] virtual std::int64_t thread() const noexcept = 0;
    [[nodiscard]] virtual RandomStream& random() noexcept = 0;
    // The sequence the next issue_command gets. Sequences never repeat within an
    // instance, so a command's sequence can name what the command creates (#449).
    [[nodiscard]] virtual std::uint64_t command_sequence() const noexcept = 0;
    virtual void issue_command(std::string verb, ValueList arguments) = 0;
    virtual void issue_presentation(std::string verb, ValueList arguments) = 0;
    // A presentation request that supersedes an earlier one of the same non-empty `key` staged by this instance in this service:
    // the later request replaces the earlier one's verb and arguments and keeps the earlier one's place and sequence (the last
    // value wins, the order of first appearance stays), so a script that repeats a request cannot grow the list. Counts once
    // against the staged-command bound, and a request over the bound is dropped with one warning diagnostic per service. It
    // must be the last thing a successful call stages: a replacement made by a call that then fails is not undone, and the
    // replacements a rollback can undo are bounded by the same quota. An empty key stages like issue_presentation.
    virtual void issue_presentation_coalesced(std::string verb, ValueList arguments, std::string key) {
        (void)key;
        issue_presentation(std::move(verb), std::move(arguments));
    }
    // Appends `item` to the list that ends the arguments of the calling instance's staged command `index` (staged_commands'
    // numbering), so requests that repeat within a service share one command and one sequence. A rollback undoes it. False
    // when there is no such command or its last argument is no list.
    virtual bool extend_command(std::size_t index, Value item) {
        (void)index;
        (void)item;
        return false;
    }
    // Read-only, calling-instance transaction only; invalidated by issue_command.
    [[nodiscard]] virtual std::span<const ScriptCommand> staged_commands() const noexcept { return {}; }
    // The calling instance's own newest staged GlobalValue.Set of `name` in its current transaction: outer empty when it has
    // staged none, inner empty when the newest one deletes the name. Retail writes the registry at once, so a script that sets a
    // name and reads it back in the same call sees its own write; the registry itself stays committed once per service, after
    // every instance ran, so no instance sees another's write early (#7188).
    [[nodiscard]] virtual std::optional<std::optional<Value>> staged_global_value(std::string_view name) const {
        (void)name;
        return std::nullopt;
    }
    // What the engine attached to the running Kind::call event (its `parameter`); null outside such a call. The script never sees
    // it. The event waits for its service, so a binding can answer for the moment the engine raised it.
    [[nodiscard]] virtual const Value* call_facts() const noexcept { return nullptr; }
    // Host-side work the binding did beyond the values it takes and returns (a scan of host records), in the same
    // deterministic units as the instruction budget; the budget fault is raised when the binding returns.
    virtual void charge_host_work(std::uint64_t units) noexcept = 0;
    // Runs against the ordered service's private shadow. A failed action also
    // discards its partial writes, even if Lua catches the binding error.
    [[nodiscard]] virtual core::Result<ValueList> apply_immediate(std::string_view action, const ValueList& arguments) = 0;
    [[nodiscard]] virtual core::Result<ValueList> query_immediate(std::string_view name, const ValueList& arguments) const = 0;
    // Posts an event to an instance (possibly this one), delivered from the next tick.
    virtual core::Result<void> post_event(ScriptEvent event) = 0;
    // Delivers `event` to this instance once `seconds` have elapsed
    // (ticks_until); its key is (deadline, timer producer, instance, registration).
    virtual core::Result<void> start_timer(numeric::LuaNumber seconds, ScriptEvent event) = 0;
    // Adds a diagnostic to this instance's service report; the call goes on.
    virtual void report(std::string_view code, std::string message) = 0;
    // Requests the same end-of-invocation exit as _ScriptExit; returns normally, independent of Lua pcall.
    virtual void request_exit() noexcept = 0;
    virtual core::Result<void> register_proximity(ProximityQuery query) = 0;
    virtual core::Result<void> cancel_proximity(Handle object) = 0;
    virtual core::Result<void> service_proximities(Handle object, const ProximityCandidates& candidates) = 0;
    // Serial continuation (#9731). True only for a call the scheduler may suspend: the host enabled it for this instance in
    // this service (ServiceOptions::serial_continuation), the call comes straight from a pumped thread of the instance (not from a
    // pcall, metamethod, comparator, handler, callback or nested coroutine), and the instance is not already in its serial round.
    [[nodiscard]] virtual bool serial_continuation_eligible() const noexcept { return false; }
    // A binding that needs serial-only host work (a Script_ evaluator) asks for it: it returns at once, before it staged anything,
    // drew a random number or reported, and the scheduler runs the same binding again in the serial round and hands the thread
    // its results. Only legal when serial_continuation_eligible() was true.
    virtual void request_serial() noexcept {}
};

enum class InstanceOutcome : std::uint8_t {
    running,
    exited,   // _ScriptExit
    faulted,  // quota or budget: the instance is removed and its tick's output dropped
};

struct ScriptDiagnostic {
    std::string code;
    std::string message;
    std::uint64_t tick{};
    std::uint64_t instance{};
    std::int64_t thread{-1};
    // An uncaught Lua error's place (L-16): the logical script and line of the innermost Lua frame, and the frames from there
    // out, one per line. Empty (line 0) for any other diagnostic. For logs only: never hashed and not in a save.
    std::string script{};
    std::uint32_t line{};
    std::string traceback{};
};

// Lua instructions one instance executed in one service: its script load.
struct InstanceLoad {
    std::uint64_t instance{};
    std::int64_t instructions{};
};

// Completed-service observer output. Never part of scheduler state, saves, hashes,
// replay commands or script inputs. Native hosts may attach a diagnostic and UI text.
struct ServiceObserverNotice {
    core::Diagnostic diagnostic;
    std::string text;
};
struct ServiceReport {
    std::uint64_t tick{};
    std::vector<ScriptCommand> commands;
    std::vector<ScriptCommand> presentation; // Transient observer output, never saved or hashed.
    std::vector<ScriptDiagnostic> diagnostics; // ordered by instance, then occurrence
    std::vector<ServiceObserverNotice> observer_notices{};
    // `print` output (code script_log), ordered by instance, then occurrence. Rate limited per instance, dropped with a
    // rolled-back call or a faulted instance. Outside authoritative state: never saved, hashed or replayed.
    std::vector<ScriptDiagnostic> log;
    std::vector<std::uint64_t> removed_instances;
    std::vector<std::uint64_t> exited_instances{}; // those of removed_instances that ended by their own exit, not a fault
    std::vector<InstanceLoad> loads; // every serviced instance, ascending ID
    ManagedHandleWork managed_handles{};
    std::vector<Handle> managed_releases{}; // ordered observation, never saved
    std::vector<core::LoadNote> load_notes{}; // GC instance retirement, ordered at commit
    // Instances (ascending ID) a thread of which ended in an uncaught Lua error during this service, whether or not the
    // instance was retired. A host that ties state to a script thread (story control locks) releases it from here.
    std::vector<std::uint64_t> thread_failures{};
};

// ScriptScheduler::ask: one call of a global function whose result the host wants.
struct ScriptQuestion {
    std::string name;
    ValueList arguments;
};
struct ScriptAnswers {
    // In question order: the first result when it is nil, a boolean, a number, a string or a handle. Empty for another result, a
    // function the script does not have, a call that failed, and every question after a fault ended the script.
    std::vector<std::optional<Value>> values;
    std::vector<ScriptDiagnostic> diagnostics; // what the script reported on the way, in order
    // How the service of the questions left the instance. Not `running`: a service would have removed it, by its own exit or by a
    // fault (the last diagnostic). The rollback brings it back, so only this tells; values given before or after the end stay above.
    InstanceOutcome outcome{InstanceOutcome::running};
    // `exited` by a _ScriptExit of the script's own. False when only a binding requested the exit with its report (L-61): the call
    // that made the report ran on, and so did the ones after it.
    bool exit_called{};
};

// Per-service choices of the host. They are inputs of the tick, like its events.
struct ServiceOptions {
    // A GC host may run its scoring instance before mode service and complete
    // the same scheduler tick at the later story barrier.
    std::optional<std::uint64_t> early_instance{};
    // An in-tick owner defers these instances, including their callbacks,
    // until its next subset service. Fresh definitions can still run at a barrier.
    std::function<bool(std::uint64_t instance)> defer_instance{};
    // Instances whose threads the host paces: they are pumped only by pump
    // events, never after their events. Empty: every instance is pumped.
    std::function<bool(std::uint64_t instance)> host_paced;
    // Default profile only. These instances run alone, in ascending ID on the calling thread, before the
    // partitioned phase; their staging commits in the usual ascending-ID order. `serial_scope(true)` is
    // called before the first of them and `serial_scope(false)` after the last, so a host can admit
    // serial-only bindings (Script_ evaluators, PE-29) there. Empty: every instance runs partitioned.
    std::function<bool(std::uint64_t instance)> serial_first;
    std::function<void(bool serial)> serial_scope;
    // Default profile only (rejected with invalid_request for the galactic, query and immediate-effect profiles, before anything
    // changes). The instances this returns true for may suspend a thread at a binding that calls `request_serial`: the instance's
    // partitioned service stops there, and after the partitioned phase (ascending ID, `serial_scope(true)` before the first and
    // `serial_scope(false)` after the last) the scheduler runs the binding serially, completes the interrupted call with its
    // results and finishes the instance's service. An instance for which `serial_first` is true is never offered this. Empty: never.
    std::function<bool(std::uint64_t instance)> serial_continuation;
    // Immediate-effect hosts only. Names the chain an instance runs in: its owner's. Instances of one chain run
    // in ascending ID over a shadow of their own, one chain after another in ascending key with key 0 (no owner)
    // last, and each chain publishes its changes before the next chain captures. Empty: one chain in ID order.
    std::function<std::uint64_t(std::uint64_t instance)> chain_of;
    // Select an owning host frontier before capturing each chain (zero selects the unowned tail).
    // A selected frontier always captures afresh, even when the preceding chain made no writes.
    // The returned token owns that selection through publication (and the last chain's census).
    // It is released before selecting another chain and on every failure path.
    std::function<core::Result<std::shared_ptr<void>>(std::uint64_t owner)> begin_chain;
    // GC profile: GetCurrentTime reads this mode frame at 1/30 s.
    // Absent, it reads the last set_galactic_frame value. Native timers and
    // random keys retain the scheduler's invocation tick domain.
    // The query profile requires time_tick on every invocation; its upstream
    // clock may advance while this scheduler receives no calls. Query timers
    // use upstream deadlines; elapsed timers precede the invocation's events.
    std::optional<std::uint64_t> time_tick{};
};

// SOS-40/44: lifecycle metadata is distinct from the Lua graph. An ended or
// rejected attachment stays recorded while its object lives, preventing restart.
struct ObjectScript {
    Handle object;
    std::uint64_t generation{};
    std::uint64_t instance{};
    std::string module;
    std::uint64_t registration{}; // GC object-service ordering; zero for the tactical profile
    friend bool operator==(const ObjectScript&, const ObjectScript&) = default;
};

// #8946: a save written by a build with another list of script bindings. A binding is identified by its NAME: the load maps the
// saved list onto the running one (any order, extra running bindings allowed) and rewrites the binding numbers inside the Lua
// graphs, nothing else. `remap[saved index]` is the running index; `inverse[running index]` is the saved index, or the maximum
// uint32 for a running binding the save did not have.
struct ScriptBindingUpgrade {
    std::vector<std::string> saved_names;
    std::vector<std::string> running_names;
    std::vector<std::uint32_t> remap;
    std::vector<std::uint32_t> inverse;
};

class ScriptScheduler {
public:
    [[nodiscard]] static core::Result<ScriptScheduler> create(SessionConfig config, ModuleManifest manifest);
    ScriptScheduler(ScriptScheduler&&) noexcept;
    ScriptScheduler& operator=(ScriptScheduler&&) noexcept;
    ~ScriptScheduler();

    // GC phase rollback reuses immutable Lua graph bytes already encoded by
    // sync_hash/save. Only missing/dirty graphs encode at capture. The phase
    // owner also enlists native owners: this token cannot undo host effects.
    // Explicitly commit or roll back before destruction; an unsettled token
    // aborts the scheduler so speculative VM state cannot silently continue.
    // The scheduler outlives the token and is not moved while it is active.
    class PhaseSavepoint {
    public:
        struct Work { std::uint64_t graph_encodes{}; std::size_t shared_graphs{}, metadata_bytes{}; };
        ~PhaseSavepoint();
        PhaseSavepoint(const PhaseSavepoint&) = delete;
        PhaseSavepoint& operator=(const PhaseSavepoint&) = delete;
        [[nodiscard]] core::Result<void> commit();
        [[nodiscard]] core::Result<void> rollback();
        [[nodiscard]] Work work() const noexcept;
    private:
        struct Saved;
        std::unique_ptr<Saved> saved_;
        explicit PhaseSavepoint(std::unique_ptr<Saved>);
        friend class ScriptScheduler;
    };
    [[nodiscard]] core::Result<std::unique_ptr<PhaseSavepoint>> begin_phase(const sim::PartitionExecutor&);

    // Registers a global binding (or `Table.member` on a binding object) for
    // every instance created afterwards.
    [[nodiscard]] core::Result<void> register_binding(std::string_view name, Binding binding);
    // `GameRandom.Free_Random` draws outside the synchronized stream, so register_binding refuses it. A host whose
    // retail behaviour is sourced binds it here (the galactic story host, RGC-195..199: a separate fixed-seed stream
    // in single-player, the synchronized stream in multiplayer). Everything else about the registration is as for
    // register_binding.
    [[nodiscard]] core::Result<void> register_free_random(Binding binding);
    // Registers a module of the manifest that every instance created afterwards runs in its own state, after the
    // bindings and before its root chunk, so the module's globals are ordinary instance state: saved, hashed,
    // restored and rolled back with the Lua graph. For script-visible APIs that are objects of the script itself
    // (a weighted list holding the script's own values) and need no host storage. Before the first instance.
    [[nodiscard]] core::Result<void> register_prelude(std::string_view module);
    // True when the session manifest holds this logical module path (hosts that add their own pinned module check before a prelude).
    [[nodiscard]] bool has_module(std::string_view logical_path) const;
    // Gives a host's own function to a binding create() added as a do-nothing stand-in (tray_api.hpp). False, and
    // nothing is added, when there is no such stand-in, so a content that never names it keeps its binding list.
    bool replace_stub_binding(std::string_view name, Binding binding);
    // Registers a method of the host handles of one kind: `handle.Method(...)`
    // calls the binding with the handle as its first argument (the retail
    // wrapper objects are called with '.', not ':'). Reading a name no
    // method has gives nil. Before the first instance, like bindings.
    // `object_only`: the method ignores what a script passes after the handle. It is dropped before the arguments are
    // converted, so a value that cannot cross (a keyed table, a function) raises nothing either.
    enum class MethodArguments : std::uint8_t { all, object_only };
    [[nodiscard]] core::Result<void> register_method(std::uint32_t handle_kind, std::string_view method, Binding binding,
        MethodArguments arguments = MethodArguments::all);
    // Registered before the first instance, like the bindings. A host whose objects can be named by more than one handle
    // (a script creation's reference and the object it became) maps every handle it hands to a script to the one handle
    // the script knows the object by, so one object is one Lua value and compares equal to itself (SSU-12).
    [[nodiscard]] core::Result<void> set_handle_canonicalizer(std::function<Handle(const Handle&)> canonical);

    // Opt in at a barrier, before root chunks that use immediate bindings.
    // Services native script instances in ascending ID order on the owner
    // thread. The host supplies a small explicit instance bound; world/entity
    // phases remain partitioned, as does the default scheduler profile.
    [[nodiscard]] core::Result<void> set_immediate_effect_host(
        std::shared_ptr<ImmediateEffectHost> host, std::size_t max_instances);
    [[nodiscard]] core::Result<void> register_managed_handles(ManagedHandlePolicy policy);
    // Retained host aliases (e.g. bridge commands), supplied at the barrier.
    void set_managed_handle_roots(std::function<ValueList()> roots);
    [[nodiscard]] ManagedHandleWork managed_handle_work() const noexcept;

    // Creates an instance from a manifest module, runs its chunk with the
    // service budget at the current tick, then seals its globals. Instance IDs
    // are stable and unique; a failing chunk leaves no instance.
    [[nodiscard]] core::Result<void> create_instance(std::uint64_t instance, std::string_view root_module,
        bool* initial_syntax_error = nullptr);

    // Ordered structural commit of the host's partitioned attachment proposals.
    // Fresh initialization events run in the normal partitioned service, with
    // definitions before main creation and Object assignment (SOS-30/41).
    [[nodiscard]] core::Result<std::vector<ScriptDiagnostic>> reconcile_objects(std::vector<ObjectScript> objects);
    [[nodiscard]] std::vector<ObjectScript> object_scripts() const;

    // Queues an event from the simulation. Its key tick must be later than the
    // completed tick.
    [[nodiscard]] core::Result<void> submit_event(ScriptEvent event);

    // Whether the next galactic early service has queued work for this instance.
    [[nodiscard]] bool has_due_events(std::uint64_t instance) const;

    // Services every instance for the next tick: delivers due events and timers
    // in key order, pumps threads, then commits in instance order. The instance
    // default phase runs partitioned on the executor; an immediate-effect host
    // instead runs its bounded script set in the ordered native action phase.
    [[nodiscard]] core::Result<ServiceReport> service(
        const sim::PartitionExecutor& executor, const ServiceOptions& options = {});

    // Object turn (#3644 A2a, #3702): services only the given object-script
    // instances inside the next tick, before that tick's barrier service(). Due
    // events (key tick up to the next tick) addressed to them are delivered, the
    // threads are pumped on the partitioned script-instances phase, and the
    // staged output is committed in ascending instance ID (a faulted instance
    // drops only its own output and is removed, as in service()). completed_tick
    // does not advance; a later service() of the same tick still runs. The turn
    // draws random numbers from its own key domain (turn_random_domain) on the
    // instance's one draw counter, so no key of the barrier service repeats, also
    // across save() and load() between the turn and the barrier. Commands and
    // posts continue the instance's sequences. Fails with EAWR-SCRIPT-0210,
    // before any state changes, for an unknown or non-object instance, a
    // duplicate ID, the GC or query clock profile, or an immediate-effect host.
    // `options` may carry only serial_continuation and serial_scope (any other member is refused with the same code, before
    // anything changes): the object-turn instances it names may suspend a thread at a binding that calls request_serial, and
    // after the partitioned phase the turn runs those calls serially in ascending instance ID, exactly as service() does
    // (#9731). Nothing is pending when the turn returns.
    [[nodiscard]] core::Result<ServiceReport> service_turn(
        const sim::PartitionExecutor& executor, const std::vector<std::uint64_t>& instances,
        const ServiceOptions& options = {});

    // The engine reads a global of an instance at the tick barrier (#79):
    // its value when it is nil, a boolean, a number, a string or a handle;
    // nullopt otherwise. Reads only.
    [[nodiscard]] core::Result<std::optional<Value>> read_global(std::uint64_t instance, std::string_view name);
    // Asks one instance at the tick barrier and puts the script state back (GC clock profile). The events due to it are delivered
    // first, as its next service would, then the questions run in order; no thread is pumped. Nothing of it remains: commands,
    // posts, native effects, random draws and changes of the script's own values are dropped, so the state hash, a save and the
    // next service are what they would have been without the questions. Costs one rollback of the whole scheduler: not for a tick.
    [[nodiscard]] core::Result<ScriptAnswers> ask(std::uint64_t instance, std::span<const ScriptQuestion> questions);
    // GC object-service tail: after a continuing pump, persist its service stamp and,
    // on the first pump, consume one synchronized draw from that instance.
    [[nodiscard]] core::Result<void> stamp_galactic_object_service(std::uint64_t instance, bool first,
        numeric::LuaNumber rate, numeric::LuaNumber now);

    // Diagnostic const query at a completed tick; caller excludes concurrent stepping.
    [[nodiscard]] diagnostics::MemoryCapacity memory_capacity() const;
    // Const allocator observation; no Lua collection, stack write or synchronized state.
    [[nodiscard]] std::uint64_t diagnostic_lua_bytes() const;
    [[nodiscard]] std::uint64_t completed_tick() const noexcept;
    [[nodiscard]] bool uses_galactic_clock() const noexcept;
    [[nodiscard]] TickDuration tick_duration() const noexcept;
    [[nodiscard]] std::uint64_t galactic_frame() const noexcept;
    // Before engine preparation/attachment so root chunks see mode time too.
    [[nodiscard]] core::Result<void> set_galactic_frame(std::uint64_t frame);
    [[nodiscard]] std::vector<std::uint64_t> instances() const;
    // Changes whenever the set of instance ids does (create, remove, a finished instance leaving, a load). A host that caches the id list
    // reads it again only when this moved. Not saved, not hashed.
    [[nodiscard]] std::uint64_t instance_revision() const noexcept;
    // Conservative state mutation generation; the maximum value disables reuse.
    [[nodiscard]] std::uint64_t state_revision() const noexcept;
    // GC fault tombstones persist across barriers and restore; a retired ID cannot be reused.
    [[nodiscard]] std::vector<std::uint64_t> retired_instances() const;
    // The thread slots of an instance at the tick barrier, in slot order: true for a live
    // thread (PL-42 reads this, #449). Reads only.
    [[nodiscard]] core::Result<std::vector<bool>> thread_slots(std::uint64_t instance) const;
    // Ends an instance at the tick barrier (PL-43, #449): it is removed
    // with its pending events and timers; no script code runs.
    [[nodiscard]] core::Result<void> remove_instance(std::uint64_t instance);
    // SHA-256 over the scheduler state and every instance's reachable global
    // data in canonical order (tables by key order, functions and threads by
    // identity): a test and diagnostics digest; state_hash() is authoritative.
    [[nodiscard]] std::string state_digest();

    // Canonical save of the whole script state at the tick barrier (between
    // services): session identity, pending events and timers, and every
    // instance's host state and reachable Lua graph. Reads only; runs
    // serially. Fails with EAWR-SCRIPT-0212 for a state it cannot represent.
    [[nodiscard]] core::Result<std::string> save();
    // Independent sandbox graphs are encoded on disjoint worker slots, then
    // appended in instance order; bytes and refusal order match save().
    [[nodiscard]] core::Result<std::string> save(const sim::PartitionExecutor& executor);
    // Replaces the script state with a save of this session (same config,
    // manifest and bindings). Validates everything before publishing; on any
    // failure (EAWR-SCRIPT-0213) the scheduler is unchanged. No script code
    // runs: no chunk, initializer or binding installation.
    [[nodiscard]] core::Result<void> load(std::string_view bytes);
    // #8946: by default load() refuses a save of another binding list (every other part must still match). After this call a
    // load of such a save maps the bindings by name (see ScriptBindingUpgrade) and records the upgrade; a save whose list has a
    // name this session lacks, or a repeated name, is still refused. A load of the same list leaves no upgrade.
    void allow_binding_upgrade() noexcept;
    // The upgrade the last successful load applied; empty when that load needed none.
    [[nodiscard]] const std::optional<ScriptBindingUpgrade>& binding_upgrade() const noexcept;
    // The state saved the way the older build saved it: the saved binding list and the saved binding numbers. After an upgrade
    // load it must equal the bytes that were loaded, which proves the load changed nothing but the binding numbers.
    [[nodiscard]] core::Result<std::string> save_before_binding_upgrade();
    // While on (and the last load applied an upgrade), save(), state_hash() and sync_hash() describe the state the way the older
    // build did (its binding list and numbers), touching no cache, so a digest the older build saved can be compared. The host
    // turns it off again before the session runs.
    void set_pre_upgrade_view(bool on) noexcept;
    // Lowercase hex SHA-256 of the versioned script state (state_hash_identity
    // over the canonical save): every value that can affect future ticks.
    [[nodiscard]] core::Result<std::string> state_hash();
    [[nodiscard]] core::Result<std::string> state_hash(const sim::PartitionExecutor& executor);
    // Per-tick actual state digest: cache unchanged sandbox graphs, compose
    // current scheduler metadata. The full archive/state_hash stays available.
    [[nodiscard]] core::Result<std::string> sync_hash(bool verify_graphs = false);
    // Dirty graphs use disjoint fixed partitions, joined before returning.
    // No Lua mutation, save or hash consumer can overlap this capture.
    [[nodiscard]] core::Result<std::string> sync_hash(const sim::PartitionExecutor& executor, bool verify_graphs = false);
    [[nodiscard]] std::uint64_t sync_graph_encodes() const noexcept;

private:
    // save(): `older` null. save_before_binding_upgrade(): the upgrade the last load applied (saved names, saved numbers, no cached graphs).
    [[nodiscard]] core::Result<std::string> save_with(const sim::PartitionExecutor& executor, const ScriptBindingUpgrade* older);
    [[nodiscard]] core::Result<void> install_binding(std::string_view name, Binding binding, bool free_random);
    struct Impl;
    explicit ScriptScheduler(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

// The authoritative state hash of one completed tick: world and script state
// under one versioned, domain-separated encoding (lowercase hex SHA-256 in and
// out). Existing replay hashes are unchanged; this is the combined form for
// sessions that run scripts.
[[nodiscard]] std::string authoritative_state_sha256(
    std::uint64_t completed_tick,
    std::string_view world_state_sha256,
    std::string_view script_state_sha256
);

using GlobalValueReader = std::function<std::optional<Value>(const std::string&)>;
using GlobalValueInstanceReader = std::function<std::optional<Value>(std::uint64_t, const std::string&)>;
inline constexpr std::string_view global_value_command = "foc.global-value";
[[nodiscard]] core::Result<void> register_shared_global_values(ScriptScheduler&, GlobalValueReader,
    GlobalValueInstanceReader = {});
// StringCompare(a, b): the case-insensitive string equality of the original (SC-01, L-58), for every host.
[[nodiscard]] core::Result<void> register_string_compare(ScriptScheduler&);
// The two debug sinks the stock library's `ScriptError` needs (GOL-20), bound to one held-message store: `_ScriptMessage`
// holds the calling instance's last text (never saved or hashed) and `DumpCallStack` answers a string and reports the held
// text once, as "ScriptError: <text>": to `reported` when given (a host that services no reports), else to the instance's diagnostics.
struct ScriptErrorSinks { Binding script_message, dump_call_stack; };
[[nodiscard]] ScriptErrorSinks script_error_sinks(std::function<void(std::string)> reported = {});

} // namespace eawr::script::authoritative
