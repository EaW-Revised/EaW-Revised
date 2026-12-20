#pragma once

// Per-script cost trace of the authoritative Lua scheduler (#10939). Off by default: with no switch every hook is one relaxed
// atomic load. On (EAWR_SCRIPT_PROFILE=<report path>, or set_report_path), it tallies, per script (the instance's root module) and
// per host API call: calls, wall time split into argument conversion, the binding itself and result conversion, the units that
// crossed the boundary; per script the wall time of its service turns split into the host API calls, the sandbox built-ins
// (pairs, next, table.*) and the rest (the Lua VM). The report (JSON and a text table) is written at process exit or by
// write_report(). Observation only: nothing in the simulation, a hash, a save or the network reads it.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace eawr::core::script_profile {

extern std::atomic<bool> g_enabled;
[[nodiscard]] inline bool enabled() noexcept { return g_enabled.load(std::memory_order_relaxed); }
[[nodiscard]] inline std::uint64_t now_ns() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// A name that stays valid for the life of the process (script paths and API names are tallied by pointer).
[[nodiscard]] const std::string* intern(std::string_view text);

// The script the calling thread is running; the scheduler sets it around a service turn or a root chunk.
void set_current(const std::string* script) noexcept;
[[nodiscard]] const std::string* current() noexcept;

enum class Builtin : std::uint8_t { pairs, next, foreach_, foreachi, sort, insert, remove, concat, tostring, loadstring, count };

void record_api(const std::string* script, const std::string* api, std::uint64_t arg_ns, std::uint64_t call_ns,
                std::uint64_t result_ns, std::uint64_t arg_units, std::uint64_t result_units);
void record_builtin(Builtin which, std::uint64_t ns, std::uint64_t units);
// One service turn of an instance of `script`: its wall time, minus what the API calls and built-ins inside took.
void record_service(const std::string* script, std::uint64_t total_ns, std::uint64_t api_ns, std::uint64_t builtin_ns);
void record_load(const std::string* script, std::uint64_t ns);

// The per-thread totals a service scope subtracts (host API and built-in time spent since begin_service).
void begin_service() noexcept;
struct ServiceTotals { std::uint64_t api_ns{}, builtin_ns{}; };
[[nodiscard]] ServiceTotals end_service() noexcept;

// An empty path turns the profile off (the tallies stay for the next write_report).
void set_report_path(std::string path);
// Writes <path> (JSON) and <path>.txt; returns false when no path is set or the files cannot be written.
bool write_report();

// The size a built-in reports for the call being timed (keys visited, elements moved); read and cleared by timed_builtin.
void set_units(std::uint64_t units) noexcept;
[[nodiscard]]std::uint64_t take_units() noexcept;

// Times one sandbox built-in (pairs, next, table.sort ...). A plain function, no object with a destructor: the built-ins raise Lua
// errors with longjmp, which must not unwind a C++ frame; an error just drops that sample.
template <class State>
int timed_builtin(const Builtin which, int (*body)(State*), State* state) {
    if (!enabled()) return body(state);
    (void)take_units();
    const std::uint64_t start = now_ns();
    const int results = body(state);
    record_builtin(which, now_ns() - start, take_units());
    return results;
}

} // namespace eawr::core::script_profile
