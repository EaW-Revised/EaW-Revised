// Contracts of the guarded heap compaction (PF #8580): the slack guard, the log line fields, the settings, the worker
// thread, and "no simulation or hash effect". The heap and the clock are scripted; the one real-heap case at the end
// only checks that the real backend can run beside a deterministic computation without changing its digest.

#include "../support/check.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/diagnostics/heap_compaction.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace eawr::diagnostics;

eawr::testing::Checker checker;
void expect(const bool condition, const char* const message) { checker.check(condition, message, std::cerr); }

constexpr std::uint64_t mib = heap_compaction_mib;

// A heap that reports a scripted usage and frees `freed` bytes of commit on compact(). The clock advances by `step_us`
// at every read, so a compaction call between two reads has a known duration.
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

HeapCompactionConfig measured_config() {
    HeapCompactionConfig config;
    config.measure = true;
    return config;
}

class ScriptedHeap final : public HeapBackend {
public:
    bool present{true};
    HeapUsage usage_now{};
    std::uint64_t freed{};
    bool compact_ok{true};
    std::uint64_t step_us{250};
    int usage_calls{}, compact_calls{};
    std::thread::id compact_thread{};

    HeapUsage usage() override {
        ++usage_calls;
        return usage_now;
    }
    bool compact() override {
        ++compact_calls;
        compact_thread = std::this_thread::get_id();
        if (compact_ok) usage_now.committed -= freed;
        return compact_ok;
    }
    std::uint64_t now_us() override { return clock += step_us; }
    bool available() const override { return present; }

private:
    std::uint64_t clock{1000};
};

void guard_below_threshold_never_compacts() {
    ScriptedHeap heap;
    heap.usage_now = {7000 * mib, 7000 * mib + heap_compaction_default_threshold_bytes - 1, true};
    heap.freed = 400 * mib;
    const HeapCompactionReport report = compact_if_slack(heap, measured_config());
    expect(report.outcome == HeapCompactionOutcome::below_threshold, "slack one byte under the threshold is below_threshold");
    expect(heap.compact_calls == 0, "no compaction call below the threshold");
    expect(heap.usage_calls == 1, "the usage is read once when nothing is compacted");
    expect(report.duration_us == 0, "no duration without a call");
    expect(report.before.committed == report.after.committed, "after equals before when nothing ran");
}

void guard_at_threshold_compacts_once() {
    ScriptedHeap heap;
    heap.usage_now = {7731 * mib, 7731 * mib + heap_compaction_default_threshold_bytes, true};
    heap.freed = 367 * mib;
    const HeapCompactionReport report = compact_if_slack(heap, measured_config());
    expect(report.outcome == HeapCompactionOutcome::compacted, "slack at the threshold compacts");
    expect(heap.compact_calls == 1, "exactly one compaction call");
    expect(heap.usage_calls == 2, "usage read before and after");
    expect(report.before.committed - report.after.committed == 367 * mib, "the committed drop is reported");
    expect(report.after.allocated == report.before.allocated, "allocated bytes are untouched");
    expect(report.duration_us == 250, "the duration is the time between the two clock reads around the call");
    expect(report.probe_us == 250, "the probe time is reported separately");
}

void production_mode_never_reads_the_heap() {
    ScriptedHeap heap;
    heap.usage_now = {7731 * mib, 9347 * mib, true};
    heap.freed = 367 * mib;
    const HeapCompactionReport report = compact_if_slack(heap, {});
    expect(!HeapCompactionConfig{}.measure, "measure mode is off by default");
    expect(report.outcome == HeapCompactionOutcome::compacted, "production compacts once");
    expect(heap.usage_calls == 0, "production never reads the heap usage (the read walks the heap under its lock)");
    expect(heap.compact_calls == 1, "exactly one compaction call");
    expect(report.duration_us == 250, "the duration is always reported");
    expect(!report.measured && report.before.committed == 0 && report.after.committed == 0, "no byte readings in production");
    const std::string line = format_heap_compaction_line(report);
    expect(has(line, "outcome=compacted") && has(line, "measured=0") && has(line, "duration_us=250"), "the line carries the duration");
    ScriptedHeap none;
    none.present = false;
    expect(compact_if_slack(none, {}).outcome == HeapCompactionOutcome::unsupported && none.compact_calls == 0,
        "a platform without a process heap is unsupported and calls nothing");
    ScriptedHeap failing;
    failing.compact_ok = false;
    expect(compact_if_slack(failing, {}).outcome == HeapCompactionOutcome::failed && failing.compact_calls == 1, "a refused call is failed, once");
}

void guard_disabled_reads_nothing() {
    ScriptedHeap heap;
    heap.usage_now = {1, 1 + 4000 * mib, true};
    HeapCompactionConfig config;
    config.enabled = false;
    const HeapCompactionReport report = compact_if_slack(heap, config);
    expect(report.outcome == HeapCompactionOutcome::disabled, "disabled outcome");
    expect(heap.usage_calls == 0 && heap.compact_calls == 0, "a disabled setting touches nothing");
}

void guard_unsupported_and_failed() {
    ScriptedHeap none;
    none.usage_now = {};
    expect(compact_if_slack(none, measured_config()).outcome == HeapCompactionOutcome::unsupported, "an invalid usage is unsupported");
    expect(none.compact_calls == 0, "no call without a usage");
    ScriptedHeap failing;
    failing.usage_now = {1, 1 + 4000 * mib, true};
    failing.compact_ok = false;
    const HeapCompactionReport report = compact_if_slack(failing, measured_config());
    expect(report.outcome == HeapCompactionOutcome::failed, "a refused call is failed");
    expect(failing.compact_calls == 1, "a failed call is not retried");
}

void threshold_setting_applies() {
    ScriptedHeap heap;
    heap.usage_now = {100 * mib, 300 * mib, true};
    HeapCompactionConfig config = measured_config();
    config.threshold_bytes = 200 * mib;
    expect(compact_if_slack(heap, config).outcome == HeapCompactionOutcome::compacted, "a lower threshold compacts 200 MiB of slack");
    config.threshold_bytes = 201 * mib;
    heap.usage_now = {100 * mib, 300 * mib, true};
    expect(compact_if_slack(heap, config).outcome == HeapCompactionOutcome::below_threshold, "a higher threshold skips it");
}


void line_has_every_field() {
    ScriptedHeap heap;
    heap.usage_now = {7731 * mib, 9347 * mib, true};
    heap.freed = 367 * mib;
    const HeapCompactionReport report = compact_if_slack(heap, measured_config());
    const std::string line = format_heap_compaction_line(report);
    expect(line.rfind(std::string(heap_compaction_code) + " heap compaction:", 0) == 0, "the line starts with the registered code");
    expect(heap_compaction_code == "EAWR-MEM-0001", "the code is the one the docs name");
    expect(has(line, "outcome=compacted") && has(line, "measured=1"), "outcome and measured fields");
    expect(has(line, "threshold_bytes=" + std::to_string(heap_compaction_default_threshold_bytes)), "threshold field");
    expect(has(line, "slack_before_bytes=" + std::to_string(9347 * mib - 7731 * mib)), "slack field");
    expect(has(line, "allocated_before_bytes=" + std::to_string(7731 * mib)), "allocated before field");
    expect(has(line, "committed_before_bytes=" + std::to_string(9347 * mib)), "committed before field");
    expect(has(line, "allocated_after_bytes=" + std::to_string(7731 * mib)), "allocated after field");
    expect(has(line, "committed_after_bytes=" + std::to_string(9347 * mib - 367 * mib)), "committed after field");
    expect(has(line, "probe_us=250"), "probe time field");
    expect(has(line, "duration_us=250"), "duration field");
    expect(line.find('\n') == std::string::npos, "one line");
    // A skipped run keeps every field: the measurement reads the same columns for every outcome.
    heap.usage_now = {7731 * mib, 7800 * mib, true};
    const std::string skipped = format_heap_compaction_line(compact_if_slack(heap, measured_config()));
    expect(has(skipped, "outcome=below_threshold") && has(skipped, "duration_us=0") && has(skipped, "committed_after_bytes="),
        "a skipped run reports duration 0 and the same fields");
}

void settings_parse() {
    HeapCompactionConfig config;
    expect(config.enabled && config.threshold_bytes == 1280 * mib, "default: on, 1280 MiB");
    expect(apply_heap_compaction_argument(config, "--eawr-heap-compact-threshold-mib=512") && config.threshold_bytes == 512 * mib,
        "threshold argument");
    expect(apply_heap_compaction_argument(config, "--eawr-heap-compact-threshold-mib=junk") && config.threshold_bytes == 512 * mib,
        "a malformed value keeps the value it had");
    expect(apply_heap_compaction_argument(config, "--eawr-heap-compact-threshold-mib=0") && config.threshold_bytes == 512 * mib,
        "zero is refused");
    expect(!apply_heap_compaction_argument(config, "--eawr-memory-attribution"), "an unrelated argument is not consumed");
    expect(config.enabled, "still on");
    expect(apply_heap_compaction_argument(config, "--eawr-no-heap-compact") && !config.enabled, "the off switch");
}

struct SinkProbe final {
    std::atomic<int> calls{0};
    std::string line;
    std::thread::id thread;
    HeapCompactionOutcome outcome{HeapCompactionOutcome::disabled};
    std::chrono::milliseconds delay{0};
    std::atomic<bool> finished{false};
};

void record(void* const context, const std::string& line, const HeapCompactionReport& report) {
    auto& probe = *static_cast<SinkProbe*>(context);
    if (probe.delay.count() > 0) std::this_thread::sleep_for(probe.delay);
    probe.line = line;
    probe.thread = std::this_thread::get_id();
    probe.outcome = report.outcome;
    probe.calls.fetch_add(1);
    probe.finished.store(true);
}

void runner_uses_its_own_thread_once() {
    ScriptedHeap heap;
    heap.usage_now = {7731 * mib, 9347 * mib, true};
    heap.freed = 367 * mib;
    SinkProbe probe;
    {
        HeapCompactionRunner runner(heap);
        expect(runner.start({}, &record, &probe), "the first start runs");
        runner.join();
        expect(!runner.running(), "finished after join");
        expect(heap.compact_calls == 1 && probe.calls.load() == 1, "one compaction, one line");
        expect(probe.outcome == HeapCompactionOutcome::compacted, "the sink gets the report");
        expect(heap.compact_thread != std::this_thread::get_id(), "the compaction does not run on the caller's thread");
        expect(probe.thread == heap.compact_thread && runner.last_worker() == heap.compact_thread, "the worker writes the line");
        expect(has(probe.line, "EAWR-MEM-0001"), "the sink line carries the code");
        HeapCompactionConfig off;
        off.enabled = false;
        expect(!runner.start(off, &record, &probe), "a disabled setting does not start a worker");
        expect(heap.compact_calls == 1, "and does not compact");
    }
    // The destructor joins: a run that is still going when the runner dies finishes first.
    ScriptedHeap slow;
    slow.usage_now = {1, 1 + 3000 * mib, true};
    SinkProbe slow_probe;
    slow_probe.delay = std::chrono::milliseconds(50);
    {
        HeapCompactionRunner runner(slow);
        expect(runner.start({}, &record, &slow_probe), "start");
    }
    expect(slow_probe.finished.load(), "the destructor waits for the worker");
}

std::string digest_of_sequence() {
    std::vector<std::uint8_t> bytes;
    std::uint64_t state = 0x9E3779B97F4A7C15ULL;
    for (int round = 0; round < 20000; ++round) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        bytes.push_back(static_cast<std::uint8_t>(state >> 56));
        if (round % 1000 == 0) {
            // allocation churn like a running tick: blocks come and go
            std::vector<std::vector<std::uint8_t>> blocks(64, std::vector<std::uint8_t>(1024 + static_cast<std::size_t>(round % 97)));
            bytes.push_back(static_cast<std::uint8_t>(blocks.size()));
        }
    }
    return eawr::core::sha256_hex(std::span<const std::uint8_t>(bytes.data(), bytes.size()));
}

void no_simulation_or_hash_effect() {
    const std::string alone = digest_of_sequence();
    // The real heap backend, threshold 1 MiB so that it compacts for real (when the platform has a process heap), runs
    // beside the computation: the digest is a pure function of its inputs, the compaction only moves committed pages.
    HeapCompactionConfig config = measured_config();
    config.threshold_bytes = mib;
    HeapCompactionRunner runner;
    SinkProbe probe;
    const bool started = runner.start(config, &record, &probe);
    const std::string beside = digest_of_sequence();
    runner.join();
    expect(started, "the real runner starts");
    expect(alone == beside, "a computation beside a compaction has the same digest as one without");
    expect(has(probe.line, "EAWR-MEM-0001"), "the real backend also logs the line");
    // Allocation after the compaction still works and still hashes the same.
    expect(digest_of_sequence() == alone, "the digest after the compaction is unchanged");
}

} // namespace

int main() {
    guard_below_threshold_never_compacts();
    production_mode_never_reads_the_heap();
    guard_at_threshold_compacts_once();
    guard_disabled_reads_nothing();
    guard_unsupported_and_failed();
    threshold_setting_applies();
    line_has_every_field();
    settings_parse();
    runner_uses_its_own_thread_once();
    no_simulation_or_hash_effect();
    if (checker.failures != 0) {
        std::cerr << checker.failures << " heap compaction check(s) failed\n";
        return 1;
    }
    std::cout << "heap compaction contracts passed\n";
    return 0;
}
