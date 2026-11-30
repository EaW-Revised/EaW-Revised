#pragma once

// PF #8580: one compaction of the process heap after a battle has returned to the campaign map.
//
// Production: exactly one HeapCompact call per return, no heap read before or after (a small-battle A/B on the rig
// measured the call at 31-93 us, but a HeapSummary read at 135-162 ms for a 1.1 GB heap, with the heap lock held, so it
// is never taken on a player's machine). Measure mode (--eawr-memory-attribution, diagnostic runs): the usage is read
// before, the slack threshold decides whether to compact, and the usage is read again after, for the EAWR-MEM-0001 numbers.
//
// A battle frees its objects, but the Windows heap keeps the freed pages committed (the measured slack after a return
// is about 1.6 GiB against about 1.1 GiB before the battle). One HeapCompact call coalesces the free blocks and gives
// the free ranges back. The call is presentation side only: it never reads or writes simulation state, a hash, a save, a
// replay byte or the network, and the viewer runs it on its own thread, never inside a tick.
//
// This header is engine free: the heap is reached through HeapBackend, so the guard, the timing and the log line are
// tested with a scripted backend and an injected clock (tests/core/heap_compaction_tests.cpp).

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace eawr::diagnostics {

// The one log line of a compaction attempt.
inline constexpr std::string_view heap_compaction_code = "EAWR-MEM-0001";

inline constexpr std::uint64_t heap_compaction_mib = 1024ULL * 1024ULL;
// Slack = committed minus allocated bytes of the process heap. Measured on the owner-month GC save (one process,
// battle, return, reload, battle, return): before a battle 910 and 1086 MiB, after the two returns 1616 and 1681 MiB,
// and 1529 MiB when the second battle starts. 1280 MiB sits between the last pre-battle value of the first cycle and
// the first return; below it nothing is compacted.
inline constexpr std::uint64_t heap_compaction_default_threshold_bytes = 1280ULL * heap_compaction_mib;

struct HeapUsage final {
    std::uint64_t allocated{};
    std::uint64_t committed{};
    bool valid{};
    [[nodiscard]] constexpr std::uint64_t slack() const noexcept { return committed > allocated ? committed - allocated : 0; }
};

struct HeapCompactionConfig final {
    bool enabled{true};
    // Diagnostic runs only: read the usage (slow, locks the heap), apply the threshold, read it again.
    bool measure{false};
    std::uint64_t threshold_bytes{heap_compaction_default_threshold_bytes};
};

enum class HeapCompactionOutcome : std::uint8_t {
    disabled,        // the setting is off: nothing is read, nothing is logged
    unsupported,     // this platform has no process heap to compact
    below_threshold, // the slack is under the threshold: the heap is not touched
    compacted,
    failed,          // the heap refused the call
};

[[nodiscard]] std::string_view to_string(HeapCompactionOutcome outcome) noexcept;

struct HeapCompactionReport final {
    HeapCompactionOutcome outcome{HeapCompactionOutcome::disabled};
    bool measured{};             // the usage fields are real readings (measure mode)
    std::uint64_t threshold_bytes{};
    HeapUsage before{};
    HeapUsage after{}; // equals `before` when nothing was compacted
    std::uint64_t probe_us{};    // the first usage read
    std::uint64_t duration_us{}; // the compaction call alone; 0 when none ran
};

// The heap and the clock. The default backend (process_heap_backend) wraps the Windows process heap.
class HeapBackend {
public:
    virtual ~HeapBackend() = default;
    [[nodiscard]] virtual HeapUsage usage() = 0;
    [[nodiscard]] virtual bool compact() = 0;
    [[nodiscard]] virtual std::uint64_t now_us() = 0;
    // False on a platform without a process heap to compact.
    [[nodiscard]] virtual bool available() const { return true; }
};

[[nodiscard]] HeapBackend& process_heap_backend();

// Production mode (measure off): one compact() call, no usage reads. Measure mode: reads the usage once; compacts only when
// committed - allocated is at least the threshold; reads the usage again after a compaction. One compact() call at most.
[[nodiscard]] HeapCompactionReport compact_if_slack(HeapBackend& backend, const HeapCompactionConfig& config);

// "EAWR-MEM-0001 heap compaction: outcome=compacted measured=0|1 threshold_bytes=... slack_before_bytes=... allocated_before_bytes=...
//  committed_before_bytes=... allocated_after_bytes=... committed_after_bytes=... probe_us=... duration_us=..."
[[nodiscard]] std::string format_heap_compaction_line(const HeapCompactionReport& report);

// Applies one command-line argument to `config`; returns false when the argument is not a compaction setting.
//   --eawr-no-heap-compact                    turns the compaction off
//   --eawr-heap-compact-threshold-mib=<N>     slack threshold in MiB, used in measure mode only (N >= 1; a malformed value keeps the default)
bool apply_heap_compaction_argument(HeapCompactionConfig& config, std::string_view argument);

// Runs compact_if_slack on a worker thread of its own, so the call is not on the frame loop's stack. It does NOT shield the
// frame from the process-heap lock: the C runtime allocates from the process heap, so a main-thread allocation made while
// HeapCompact holds that lock waits for it (the duration in the line is the possible stall). One run at a time.
// The sink is called once on the worker thread with the formatted line (not for the disabled outcome). The destructor
// joins the worker.
class HeapCompactionRunner final {
public:
    // A plain function and its context: this header stays light (include ratchet).
    using Sink = void (*)(void* context, const std::string& line, const HeapCompactionReport& report);

    explicit HeapCompactionRunner(HeapBackend& backend = process_heap_backend());
    ~HeapCompactionRunner();
    HeapCompactionRunner(const HeapCompactionRunner&) = delete;
    HeapCompactionRunner& operator=(const HeapCompactionRunner&) = delete;

    // False when a run is still in flight or the setting is off.
    bool start(const HeapCompactionConfig& config, Sink sink, void* context = nullptr);
    [[nodiscard]] bool running() const noexcept { return running_.load(std::memory_order_acquire); }
    // The worker thread id of the last run (read under the mutex the worker wrote it under), for the "never on the caller's thread" contract.
    [[nodiscard]] std::thread::id last_worker() const;
    void join();

private:
    HeapBackend& backend_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    mutable std::mutex mutex_;
    std::thread::id last_worker_{};
};

} // namespace eawr::diagnostics
