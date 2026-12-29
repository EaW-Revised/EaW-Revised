#pragma once

// Internal state of the authoritative scheduler, shared by scheduler.cpp and
// bindings.cpp. Lua raises errors with longjmp: functions called by Lua keep
// no object with a destructor alive across a call that can raise.

#include "eawr/script/authoritative/scheduler.hpp"
#include "sflua_persist.hpp"
#include "sflua_sandbox.hpp"

#include <array>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eawr::script::authoritative::detail {

namespace sf = ::eawr::script::sflua;
using sf::lua_State;

// SSU-05: an object-script handle is a physical object ID below 2^37, or a direct-creation reference: bit 63 set
// with a nonzero remainder (project-defined namespace). Everything between is never produced.
[[nodiscard]] constexpr bool valid_object_handle(const std::uint64_t id) noexcept {
    constexpr std::uint64_t creation_namespace = std::uint64_t{1} << 63;
    if (id == 0 || id == creation_namespace) return false;
    // MAT-23: a map object that is no unit (the FoC host's hint and map-object namespaces, from bit 62) runs a script too.
    return id < (std::uint64_t{1} << 37) || (id & creation_namespace) != 0 || (id >> 62) == 1;
}

struct ThreadSlot {
    bool live{};
    bool started{};
    lua_State* thread{};
    int thread_reference{};
    int function_reference{};
    int parameter_reference{};   // initial parameter, LUA_NOREF when absent
    int values_reference{};      // ThreadValue table, LUA_NOREF until first Set
    std::deque<int> callbacks;   // registry references; LUA_REFNIL for nil
    std::deque<int> parameters;
};

struct Handler {
    std::uint64_t id{};
    int function_reference{};
};

struct ProximityHandler {
    Handler handler;
    ProximityQuery query;
};
struct ProximityList {
    std::uint64_t generation{};
    std::vector<ProximityHandler> handlers;
};

// A coalesced presentation request kept its key and the rollback epoch it was last saved in (BindingContext::issue_presentation_coalesced).
struct PresentationSlot {
    std::string key;                  // empty: staged as is
    std::uint64_t saved_epoch{};      // the epoch whose rollback already holds this entry's earlier value
};
// The value an in-place replacement overwrote, kept so a rollback of the call that replaced it can restore it.
struct PresentationUndo {
    std::size_t index{};
    ScriptCommand previous;
};

struct Staging {
    std::vector<ScriptCommand> commands;
    std::vector<std::size_t> command_extensions;                    // the command each BindingContext::extend_command added to, in order
    std::vector<ScriptCommand> presentation;
    std::vector<PresentationSlot> presentation_slots;               // parallel to `presentation`
    std::unordered_map<std::string, std::size_t> presentation_keys; // key -> index of the staged request (lookup only, never iterated)
    std::vector<PresentationUndo> presentation_undo;                // bounded by the staged-command quota
    std::uint64_t presentation_dropped{};                           // requests refused at the bound this service
    std::uint64_t presentation_requests{};                          // every coalescable or plain request made this service (diagnostics only)
    std::vector<ScriptEvent> posts;
    std::vector<ScriptEvent> timers;
    std::vector<ScriptDiagnostic> diagnostics;
    std::set<std::string, std::less<>> overflow_codes; // the codes in `diagnostics` once it reached its bound this service; not saved
    std::vector<ScriptDiagnostic> log; // print output; rolled back with the call that wrote it
};

// Host-side state a failed script call must not leave behind.
struct Mark {
    std::size_t commands{};
    std::size_t command_extensions{};
    std::size_t presentation{};
    std::size_t presentation_undo{};
    std::size_t posts{};
    std::size_t timers{};
    std::uint64_t draws{};
    std::uint64_t command_sequence{};
    std::uint64_t post_sequence{};
    std::uint64_t timer_sequence{};
    std::size_t immediate_actions{};
    bool immediate_changed{};
    std::size_t log{};
    friend bool operator==(const Mark&, const Mark&) = default;
};

// #9731: a call a thread of an instance suspended on (BindingContext::request_serial). Plain data: no Lua reference, so a
// failed continuation leaves nothing the save could reach. `resume_mark` and the cursor are written by the pump only when it
// sees the continuation published after its resume.
struct SerialContinuation {
    std::size_t binding{};      // index into Shared::bindings
    ValueList arguments;        // the binding's own arguments (self already dropped / bound handle inserted)
    std::string call_site;      // the Lua call site, taken while the caller frame was on the stack
    std::string host_site;      // the same with a session module's line, for the diagnostic only: never pushed to Lua (CS-05)
    std::size_t slot{};         // the thread slot that is suspended
    Mark resume_mark;           // the Mark the pump took just before the interrupted lua_resume
    std::size_t event{};        // cursor: the inbox event whose pump was interrupted (when not `automatic`)
    bool automatic{};           // cursor: the interrupted pump is the automatic one after the events
};

struct Shared;

struct Instance {
    std::uint64_t id{};
    // #10939 script profile: the interned root module (never saved or hashed; only read with EAWR_SCRIPT_PROFILE on).
    const ::std::string* profile_script{};
    const Shared* shared{};
    std::unique_ptr<sf::Sandbox> sandbox;
    std::vector<ThreadSlot> slots;
    std::int64_t current_thread{-1};
    bool exit_requested{};
    bool exit_called{}; // the script itself called _ScriptExit (a binding may also request the exit); told by ask(), not saved or hashed
    InstanceOutcome outcome{InstanceOutcome::running};
    // Which logical quota the last raise hit (named in the fault diagnostic); invocation-local, not saved or hashed.
    const char* quota_kind{};
    const Value* call_facts{}; // the running call event's parameter, in the inbox; null between calls; not saved or hashed
    std::vector<std::optional<Value>>* answers{}; // ScriptScheduler::ask: where its questions' results go; null in every service
    bool rolled_back{}; // invocation-local; not saved or hashed
    // Bumped by every pump-level mark: an in-place presentation replacement saves the earlier value once per epoch (not saved or hashed).
    mutable std::uint64_t presentation_epoch{};
    bool thread_failed{}; // a thread ended in an uncaught error this service (ServiceReport::thread_failures); not saved
    // Repeats of one failing call site, for the diagnostic flood guard of schedulers that keep an instance after an
    // error; diagnostics are outside authoritative state, so this is neither saved nor hashed.
    std::map<std::string, std::uint32_t> failure_sites;
    // The same flood guard for `print` lines (first 3 of a line, then each power of two, at most 256 distinct lines);
    // diagnostic only, neither saved nor hashed.
    std::map<std::string, std::uint32_t> print_sites;
    std::optional<std::size_t> fault_diagnostic; // service-local first fault, not a diagnostic-only report
    bool tracking_initial_syntax{};
    std::string initial_syntax_message;
    std::map<std::string, std::vector<Handler>, std::less<>> handlers;
    std::map<std::pair<std::uint32_t, std::uint64_t>, ProximityList> proximities;
    std::uint64_t next_handler_id{1};
    std::uint64_t mutation_generation{};
    // Derived graph digest: execution/registry writes invalidate it. Never saved.
    bool sync_graph_dirty{true};
    std::string sync_graph_digest;
    std::shared_ptr<const std::string> sync_graph_bytes;
    std::array<std::uint64_t, 3> sync_graph_sandbox_key{};
    std::uint64_t sync_graph_encodes{};
    std::uint32_t registrations{};
    std::uint32_t queued_events{};
    std::uint32_t pending_timers{};

    // The tick being executed (completed tick + 1) and its random stream.
    std::uint64_t tick{};
    std::uint64_t time_tick{}; // completed ticks: GetCurrentTime
    RandomStream random{0, 0, 0};
    std::uint64_t random_domain{}; // ORed into the stream's tick key: turn_random_domain during an object turn
    std::uint64_t command_sequence{};
    std::uint64_t post_sequence{};
    std::uint64_t timer_sequence{};

    std::vector<ScriptEvent> inbox;
    Staging staging;
    // The working native shadow of this service. It is the chain's shadow itself (`immediate_base`, never written)
    // until the first action; that action takes one private copy, and every later action applies to it in place.
    // `immediate_log` keeps the admitted actions in order, so a rollback or a refused action rebuilds the working
    // state from the base by replaying the first n of them. A service of k actions is O(k): no copy per action.
    std::shared_ptr<ImmediateEffectState> immediate;
    std::shared_ptr<ImmediateEffectState> immediate_base;
    bool immediate_changed{};
    struct ImmediateAction { std::string action; ValueList arguments; };
    std::vector<ImmediateAction> immediate_log;

    // #9731 serial continuation; never saved or hashed. `serial_enabled` is assigned on every instance at the start of every
    // service() or service_turn() that carries the option and cleared when that call ends on any path: it is false everywhere else
    // (the immediate-effect chains, a service without the option). It is the first test of the eligibility check, so an instance that
    // never enables it pays one bool load per binding call. `serial_candidate` is the body's hand-over to the wrapper and is
    // published into `serial` only after the call survived `finish`; `serial` set means the instance's partitioned service stopped.
    bool serial_enabled{};
    bool in_serial_round{};
    std::optional<SerialContinuation> serial_candidate;
    std::optional<SerialContinuation> serial;

    void begin_immediate(std::shared_ptr<ImmediateEffectState> shadow);
    void end_immediate() noexcept;
    void rebuild_immediate(std::size_t actions);
    [[nodiscard]] Mark mark() const noexcept;
    // The mark of a pump that a failed Lua call rolls back (event dispatch, thread resume, proximity callback): it opens a new
    // presentation epoch, so a coalesced request replaced after it keeps what it held before.
    [[nodiscard]] Mark pump_mark() const noexcept;
    void rollback(const Mark& mark);
};

struct BindingEntry {
    std::string name;   // "Global", "Global.member", or "#kind.Method" for a handle method
    Binding binding;
    bool stub{};        // a stand-in create() added, which a host may replace once (replace_stub_binding)
    bool object_only{}; // a handle method that ignores what follows its handle (MethodArguments::object_only)
    mutable const ::std::string* profile_name{}; // #10939: interned `name`, set on the first profiled call
};

// Handle methods are bindings named "#<kind>.<Method>"; they install no global.
inline constexpr char method_binding_prefix = '#';

struct Shared {
    SessionConfig config;
    ModuleManifest manifest;
    // Modules are pinned at creation; save/load reuse this identical identity.
    std::string manifest_digest;
    std::vector<BindingEntry> bindings;
    // Normalised manifest modules every instance runs before its root chunk (register_prelude).
    std::vector<std::string> preludes;
    // Handle kind -> method name -> binding index.
    std::map<std::uint32_t, std::map<std::string, int, std::less<>>> methods;
    // The host's mapping of a handle to the one it gives Lua (set_handle_canonicalizer); empty keeps every handle.
    std::function<Handle(const Handle&)> canonical_handle;
};

// The instance running on the calling thread (set with the sandbox scope).
Instance* current_instance() noexcept;

class InstanceScope {
public:
    explicit InstanceScope(Instance& instance) noexcept;
    ~InstanceScope();
    InstanceScope(const InstanceScope&) = delete;
    InstanceScope& operator=(const InstanceScope&) = delete;

private:
    Instance* previous_;
    sf::Sandbox::Scope sandbox_scope_;
};

[[nodiscard]] inline core::Diagnostic make_error(std::string_view code, std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(code);
    diagnostic.message = std::move(message);
    return diagnostic;
}

// scheduler.cpp: unprotected Lua errors (allocation failure outside a
// protected call) abort the session instead of exiting the process.
int abort_session(lua_State* state);

// bindings.cpp
[[nodiscard]] bool is_infrastructure_name(std::string_view name);
[[nodiscard]] bool can_extend_infrastructure(std::string_view name);
// The infrastructure's C functions with their stable save names.
[[nodiscard]] std::vector<sf::CFunctionEntry> host_functions();
void install_bindings(Instance& instance);
void push_value(lua_State* state, const Value& value);
void add_diagnostic(Instance& instance, std::string_view code, std::string message);
// An uncaught protected Lua call failed, rather than an API reporting a fallback.
// `place` (null: unknown) fills the diagnostic's script, line and traceback.
void add_lua_error(Instance& instance, std::string_view code, std::string message, const sf::ScriptPlace* place);
void end_slot(Instance& instance, std::size_t slot);

// #9731 serial round (bindings.cpp): the host-side mirror of the binding wrapper for a suspended call. The binding of
// `call` runs again over `thread` (a thread that is suspended, not inside lua_resume), in the precedence of the ordinary wrapper
// and finish():
//  - values: the results were charged and pushed on `thread` (`pushed` of them); the caller resumes it with that count;
//  - thread_error: the call failed like an ordinary failing binding; `text` is the message the Lua error would have carried;
//  - instance_fault: a logical or sandbox quota fault was recorded (Sandbox::record_fault); the caller faults the instance.
// It raises no Lua error and runs no Lua, and charges the binding's own work and its result once (the argument charge was made when
// the call was suspended).
enum class SerialStatus : std::uint8_t { values, thread_error, instance_fault };
struct SerialCompletion {
    SerialStatus status{SerialStatus::values};
    int pushed{};
    std::string text;
};
[[nodiscard]] SerialCompletion complete_serial_call(Instance& instance, const SerialContinuation& call, lua_State* thread);

} // namespace eawr::script::authoritative::detail

namespace eawr::script::authoritative {

struct ScriptScheduler::Impl {
    std::unique_ptr<detail::Shared> shared;
    std::map<std::uint64_t, std::unique_ptr<detail::Instance>> instances;
    std::uint64_t instance_revision{}; // bumped whenever the set of instance ids changes (create, remove, finish, load); never saved or hashed
    std::uint64_t state_revision{}; // conservative cache invalidation; never serialized
    void invalidate_state() noexcept {
        if (state_revision != std::numeric_limits<std::uint64_t>::max()) ++state_revision;
    }
    std::map<EventKey, ScriptEvent> pending;
    std::map<std::uint64_t, ObjectScript> objects; // instance order, includes completed attachments
    std::set<std::uint64_t> retired; // GC deterministic fault tombstones; never live simultaneously
    bool binding_upgrade_allowed{}; // #8946: a load may map another binding list by name; never saved or hashed
    std::optional<ScriptBindingUpgrade> binding_upgrade; // the last load's upgrade; never saved or hashed
    bool pre_upgrade_view{}; // #8946: describe the state as the older build did while comparing its digest; never saved or hashed
    [[nodiscard]] const ScriptBindingUpgrade* older_view() const noexcept {
        return pre_upgrade_view && binding_upgrade ? &*binding_upgrade : nullptr;
    }
    std::uint64_t completed_tick{};
    std::uint64_t galactic_frame{}; // persisted only by the GC clock profile
    bool aborted{};
    bool phase_active{}; // in-process rollback owner; never serialized or hashed
    std::shared_ptr<ImmediateEffectHost> immediate_host;
    std::size_t immediate_instance_limit{};
    std::optional<ManagedHandlePolicy> managed_handles{};
    std::function<ValueList()> managed_roots{};
    ManagedHandleWork managed_work{};
    // Scratch of the immediate-effect service: (chain key, ordered index) rows, reused every tick.
    std::vector<std::pair<std::uint64_t, std::size_t>> chain_order;

    [[nodiscard]] core::Result<void> check_usable() const {
        if (aborted) return core::Result<void>::failure(detail::make_error(codes::session_abort, "the script session was aborted"));
        return core::Result<void>::success();
    }
};

} // namespace eawr::script::authoritative
