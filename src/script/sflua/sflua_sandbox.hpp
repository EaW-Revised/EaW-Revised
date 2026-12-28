#pragma once

// Authoritative Lua sandbox (#247, docs/lua-sandbox.md): the library allow-list,
// canonical iteration, protected bindings, per-state object identities and the
// instruction budget of one Lua state of the authoritative profile.
//
// The sandbox enforces its table-write rules from inside the VM (the upstream
// table writes and thread creation are interposed in upstream/ltable.cpp and
// upstream/lapi.cpp). The rules apply only while a Sandbox is active on the
// calling thread, which the owner arranges with Sandbox::Scope around every call
// into the state; a state is used by one thread at a time.

#include "sflua.hpp"

#include "eawr/script/script_text.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::script::EAWR_SFLUA_NAMESPACE {

struct SandboxLimits {
    // Tables, functions, threads and userdata that received an identity (as a
    // table key or through tostring) stay alive for the instance lifetime.
    ::std::uint64_t identities = 65'536; // at most 2^30
    // Instructions between two budget checks of the count hook.
    int hook_granularity = 128;
    // Logical memory quota: bytes of Lua objects by the fixed sizes of
    // docs/lua-sandbox.md, not the host allocator's usage.
    ::std::uint64_t memory_bytes = ::std::uint64_t{64} << 20;
};

enum class SandboxFault : ::std::uint8_t {
    none,
    instruction_budget,
    identity_quota,
    logical_quota,
    memory_quota,
};

// Opaque host object handle (for example a game object): ordered as a table key
// by (kind, id), interned per state so equal handles are one Lua value.
struct HostHandle {
    ::std::uint32_t kind{};
    ::std::uint64_t id{};
    ::std::uint32_t aux{}; // a position wrapper's z as binary32 bits
};

// WGA-471: semantic ownership excludes private interning/identity caches.
// Counters describe work, never allocator addresses or elapsed-time decisions.
struct HandleCensus {
    ::std::vector<HostHandle> handles{};
    ::std::uint64_t objects{}, edges{}, entries{};
};

// For the host's logs only: where a Lua error was raised, or where a suspended thread stands. `script` and `line` are the
// first Lua frame that has a line (empty and 0 without one); `traceback` has one line per frame, innermost first.
struct ScriptPlace {
    ::std::string script;
    ::std::uint32_t line{};
    ::std::string traceback;
};

class Sandbox {
public:
    struct Impl;

    // Opens a state with the allow-listed libraries. Returns nullptr when
    // allocation fails.
    [[nodiscard]] static ::std::unique_ptr<Sandbox> open(const SandboxLimits& limits);
    // True when open() installs a global of this name (the base, coroutine,
    // string and table libraries and the sandbox's replacements). Hosts must
    // not bind over one.
    [[nodiscard]] static bool installs_global(::std::string_view name);
    ~Sandbox();

    Sandbox(const Sandbox&) = delete;
    Sandbox& operator=(const Sandbox&) = delete;

    [[nodiscard]] lua_State* state() const noexcept;

    // Makes this sandbox the active one of the calling thread for its lifetime.
    class Scope {
    public:
        explicit Scope(Sandbox& sandbox) noexcept;
        ~Scope();
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        Impl* previous_;
    };

    // Instruction budget of the current operation. Pairs, next and sort charge
    // their C-side work to it too (docs/lua-sandbox.md, costs).
    void set_budget(::std::int64_t instructions) noexcept;
    [[nodiscard]] ::std::int64_t budget() const noexcept;
    // The host-side work charged to the budget since it was set; what remains is the script's own steps.
    [[nodiscard]] ::std::uint64_t host_work() const noexcept;
    [[nodiscard]] SandboxFault fault() const noexcept;

    // Protects every current global of the state and freezes the library tables.
    // Call after the host has registered its bindings, before any script runs.
    void seal();
    // Makes the table at index read-only for scripts.
    void freeze_table(int index);

    // True while a table.sort comparator runs: every table write raises EAWR-SCRIPT-0206 then. A host function that
    // holds C++ objects tests this before it writes a table, because the raise would skip their destructors.
    [[nodiscard]] bool sorting() const noexcept;

    // Records a sticky fault and raises it as a Lua error in `thread`: every
    // later instruction of the state raises again, so pcall cannot absorb it.
    void raise_fault(lua_State* thread, SandboxFault fault);
    // The non-raising twin of raise_fault, for host code that runs outside any protected call (the serial round of a
    // suspended call): it assigns the sticky fault unconditionally, like raise_fault (a later fault replaces an earlier
    // one) and arms the same count hook on `thread`, but raises no Lua error.
    void record_fault(lua_State* thread, SandboxFault fault) noexcept;

    // The budget and host-work counters at one point, to put back exactly (a suspended call discards the work of its
    // aborted attempt, which the serial round then does once). Restoring is only meaningful with no fault recorded.
    struct WorkMark {
        ::std::int64_t budget{};
        ::std::uint64_t host_units{};
    };
    [[nodiscard]] WorkMark work_mark() const noexcept;
    void restore_work(const WorkMark& mark) noexcept;

    // True when a host function running on `thread` may return lua_yield: exactly the conditions lua_yield itself
    // checks (no C call boundary below it, the calling frame is a Lua function). False for pcall, a metamethod, a
    // table.sort comparator, a handler or callback called from C, and a native caller.
    [[nodiscard]] bool can_yield(const lua_State* thread) const noexcept;

    // Loads source text as a function onto the stack (0) or leaves an error
    // message (nonzero). Precompiled chunks are rejected.
    [[nodiscard]] int load_source(::std::string_view bytes, ::std::string_view chunk_name);
    // The same for a module of the session: compiled code from the game's own archives is accepted too.
    // Its memory is charged by the loaded program, so source and compiled code of one script cost the same.
    // A script is compiled at its first load only; later loads, in any sandbox, take that chunk (CS-07).
    [[nodiscard]] int load_script(const ScriptText& script, ::std::string_view chunk_name);
    // For the host's logs: `text`, the error message on top of `thread`, with the script's line. A module's line numbers
    // are not in the message itself (CS-05).
    [[nodiscard]] ::std::string located_error(lua_State* thread, ::std::string text) const;
    // The place of that error, for the error message on top of `thread`; null when the message is not the last error's.
    [[nodiscard]] const ScriptPlace* error_place(lua_State* thread) const noexcept;
    // The place where `thread` stands now.
    [[nodiscard]] ScriptPlace place(lua_State* thread) const;
    // For the host's logs: " (at chunk:line)" of the first Lua frame of `thread`; empty when there is no line.
    [[nodiscard]] ::std::string call_site(lua_State* thread) const;
    // SHA-256 of the program a script compiles to, without its debug records; nullopt for one that does not load.
    [[nodiscard]] static ::std::optional<::std::array<::std::uint8_t, 32>> program_sha256(const ScriptText& script);

    // Pushes an array (1..n) of the keys of the table at index, in canonical
    // order, and returns true; returns false (pushing nothing) when a key has no
    // canonical order. Host traversal: charges nothing and never raises.
    [[nodiscard]] bool push_canonical_keys(int index);
    // The same for a table on `thread` (the state or one of its coroutines); the keys are pushed there.
    [[nodiscard]] bool push_canonical_keys(lua_State* thread, int index);

    // Raw host inspection: pushes a global without executing Lua or charging
    // the temporary lookup key to the script's logical allocation quota.
    void push_global(::std::string_view name);

    // Pushes the interned userdata of a handle onto `thread` (the state or one
    // of its coroutines), or reads one from its stack.
    void push_handle(lua_State* thread, HostHandle handle);
    // Before seal(): makes `index` the `__index` of every handle, so a host can
    // resolve methods on handles. The function must be a registered C function.
    void set_handle_index(lua_CFunction index);
    [[nodiscard]] bool to_handle(lua_State* thread, int index, HostHandle& handle) const;
    [[nodiscard]] HandleCensus handle_census(::std::uint32_t kind) const;

    [[nodiscard]] ::std::uint64_t identity_count() const noexcept;

    // Logical memory (docs/lua-sandbox.md): the reachable graph's size at the
    // last measurement plus what scripts created since. Exceeding the quota
    // is a sticky fault.
    [[nodiscard]] ::std::uint64_t memory_measured() const noexcept;
    [[nodiscard]] ::std::uint64_t memory_charged() const noexcept;
    // At a tick barrier: measures the reachable graph when enough was charged
    // since the last measurement (or a thread's stack grew past the
    // allowance) and records the quota fault when the measurement exceeds it.
    void settle_memory();
    // Around host code that keeps C++ objects alive across Lua API calls
    // (binding bodies): a quota fault is recorded but not raised inside, so
    // the caller raises it once those objects are gone.
    void begin_host_call() noexcept;
    void end_host_call() noexcept;
    // Host-side work of a binding (bytes copied across the binding boundary, objects scanned for a query) debits the
    // same instruction budget as the script's own steps, in deterministic units. Exhaustion is recorded, not raised:
    // the binding's caller raises it once its C++ objects are gone, exactly as for a memory quota fault.
    void charge_host_work(::std::uint64_t units) noexcept;

private:
    friend struct PersistAccess; // sflua_persist.cpp
    explicit Sandbox(::std::unique_ptr<Impl> impl) noexcept;
    ::std::unique_ptr<Impl> impl_;
};

} // namespace eawr::script::EAWR_SFLUA_NAMESPACE
