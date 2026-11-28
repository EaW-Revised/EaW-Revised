#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <source_location>
#include <string>

namespace eawr::script::foc {

// Async step 4: the AI window body can run on its own lane thread. This flag is true on that thread only (the lane thread sets it for
// its whole life). A LaneRole value holds one copy of a field for the sim thread and one for the lane thread: whichever thread asks
// gets its own, so a field both threads touch (the window flags, the executor, the output lists) never races. Anything the lane
// produced for the world is handed over when the sim joins the lane (the runtime's install step), never by sharing a copy.
inline thread_local bool galactic_ai_lane_thread = false;

template<class T> class LaneRole {
public:
    LaneRole() = default;
    explicit LaneRole(T value) : sim_(value), lane_(value) {}
    [[nodiscard]] T& get() noexcept { return galactic_ai_lane_thread ? lane_ : sim_; }
    [[nodiscard]] const T& get() const noexcept { return galactic_ai_lane_thread ? lane_ : sim_; }
    // The sim thread's copy and the lane thread's copy, whichever thread asks (the hand-over at the join).
    [[nodiscard]] T& sim_side() noexcept { return sim_; }
    [[nodiscard]] T& lane_side() noexcept { return lane_; }
private:
    T sim_{}, lane_{};
};

// Async step 4 tripwire (diagnostic only, never changes behaviour, compiled in only with EAWR_GCAI_TRIPWIRE): true while a window body
// runs on the lane thread. A sim thread that touches an object the lane owns now (galactic_ai_lane_trip), or the lane touching an object
// the sim owns (galactic_ai_sim_trip), records its call site once; sim_headless lists the sites in its report (galactic_ai_trip_sites).
inline std::atomic<bool> galactic_ai_lane_running{false};
#ifdef EAWR_GCAI_TRIPWIRE
struct GalacticAiTripSite {
    std::atomic<std::uint64_t> key{0};
    const char* kind{};
    const char* file{};
    std::uint32_t line{};
    const char* function{};
};
inline GalacticAiTripSite galactic_ai_trip_sites[128];
inline void galactic_ai_lane_report(const char* kind, const std::source_location& where) noexcept {
    constexpr std::size_t slots = 128;
    const std::uint64_t key = ((reinterpret_cast<std::uintptr_t>(where.file_name()) >> 3) * 1000003ULL + where.line() * 31ULL
        + (kind[0] == 'l' ? 7ULL : 3ULL)) | 1ULL;
    for (std::size_t i = 0; i < slots; ++i) {
        auto& slot = galactic_ai_trip_sites[(key + i) % slots];
        std::uint64_t expected = 0;
        if (slot.key.compare_exchange_strong(expected, key)) {
            slot.kind = kind; slot.file = where.file_name(); slot.line = where.line(); slot.function = where.function_name();
            return;
        }
        if (expected == key) return;
    }
}
// A non-lane thread reaches lane-owned state while the lane body runs.
inline void galactic_ai_lane_trip(std::source_location where = std::source_location::current()) noexcept {
    if (galactic_ai_lane_running.load(std::memory_order_relaxed) && !galactic_ai_lane_thread) galactic_ai_lane_report("lane-owned-from-sim", where);
}
// The lane thread (or a partition it runs) reaches sim-owned state.
inline void galactic_ai_sim_trip(std::source_location where = std::source_location::current()) noexcept {
    if (galactic_ai_lane_thread) galactic_ai_lane_report("sim-owned-from-lane", where);
}
#else
inline void galactic_ai_lane_trip(std::source_location = std::source_location::current()) noexcept {}
inline void galactic_ai_sim_trip(std::source_location = std::source_location::current()) noexcept {}
#endif

// Race-hunt switches (diagnostic only, results differ): EAWR_GCAI_DIAG is a comma list. "noapply": the game thread leaves due slices
// unapplied while a body runs and applies them after the join. "delay:N": the game thread sleeps N ms right after it starts the body.
inline std::string galactic_ai_diag_setting() {
#ifdef _MSC_VER
    char value[64]{};
    std::size_t length{};
    if (getenv_s(&length, value, sizeof(value), "EAWR_GCAI_DIAG") != 0 || length == 0) return {};
    return std::string(value);
#else
    const char* value = std::getenv("EAWR_GCAI_DIAG");
    return value ? std::string(value) : std::string();
#endif
}

// The EAWR_GCAI_LANE setting, lower case ("" when unset): off/0 keeps the window bodies on the main thread with the same results;
// classic is a developer diagnostic that runs the pre-lane schedule (standard_async_schedule). The setting is an environment variable
// only: not in the settings, not saved and not synced in a lobby, so every peer of a multiplayer game must run the same value (classic
// against a default peer desyncs; on against off stays in sync).
inline std::string galactic_ai_lane_setting() {
#ifdef _MSC_VER
    char raw[16]{};
    std::size_t length{};
    if (getenv_s(&length, raw, sizeof(raw), "EAWR_GCAI_LANE") != 0 || length == 0) return {};
    std::string value(raw);
#else
    const char* raw = std::getenv("EAWR_GCAI_LANE");
    if (!raw) return {};
    std::string value(raw);
#endif
    for (auto& c : value) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return value;
}

} // namespace eawr::script::foc
