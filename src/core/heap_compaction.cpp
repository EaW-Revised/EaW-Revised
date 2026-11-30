#include "eawr/diagnostics/heap_compaction.hpp"

#include <charconv>
#include <chrono>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace eawr::diagnostics {

std::string_view to_string(const HeapCompactionOutcome outcome) noexcept {
    switch (outcome) {
    case HeapCompactionOutcome::disabled: return "disabled";
    case HeapCompactionOutcome::unsupported: return "unsupported";
    case HeapCompactionOutcome::below_threshold: return "below_threshold";
    case HeapCompactionOutcome::compacted: return "compacted";
    case HeapCompactionOutcome::failed: return "failed";
    }
    return "failed";
}

namespace {

std::uint64_t steady_now_us() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

class ProcessHeapBackend final : public HeapBackend {
public:
    HeapUsage usage() override {
#if defined(_WIN32)
        using SummaryFn = BOOL(WINAPI*)(HANDLE, DWORD, LPHEAP_SUMMARY);
        const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
        if (!kernel) return {};
        const auto summary_fn = reinterpret_cast<SummaryFn>(reinterpret_cast<void*>(GetProcAddress(kernel, "HeapSummary")));
        if (!summary_fn) return {};
        HEAP_SUMMARY summary{};
        summary.cb = static_cast<DWORD>(sizeof(summary));
        if (summary_fn(GetProcessHeap(), 0, &summary) == FALSE) return {};
        return {static_cast<std::uint64_t>(summary.cbAllocated), static_cast<std::uint64_t>(summary.cbCommitted), true};
#else
        return {};
#endif
    }
    bool compact() override {
#if defined(_WIN32)
        SetLastError(ERROR_SUCCESS);
        // HeapCompact returns the largest committed free block; 0 with no error means "nothing free", not a failure.
        return HeapCompact(GetProcessHeap(), 0) != 0 || GetLastError() == ERROR_SUCCESS;
#else
        return false;
#endif
    }
    std::uint64_t now_us() override { return steady_now_us(); }
    bool available() const override {
#if defined(_WIN32)
        return true;
#else
        return false;
#endif
    }
};

} // namespace

HeapBackend& process_heap_backend() {
    static ProcessHeapBackend backend;
    return backend;
}

HeapCompactionReport compact_if_slack(HeapBackend& backend, const HeapCompactionConfig& config) {
    HeapCompactionReport report;
    report.threshold_bytes = config.threshold_bytes;
    if (!config.enabled) return report;
    if (!backend.available()) {
        report.outcome = HeapCompactionOutcome::unsupported;
        return report;
    }
    if (!config.measure) {
        // Production: no usage read at all (the read walks the heap under its lock).
        const std::uint64_t begin = backend.now_us();
        const bool ok = backend.compact();
        report.duration_us = backend.now_us() - begin;
        report.outcome = ok ? HeapCompactionOutcome::compacted : HeapCompactionOutcome::failed;
        return report;
    }
    report.measured = true;
    const std::uint64_t probe_begin = backend.now_us();
    report.before = backend.usage();
    report.probe_us = backend.now_us() - probe_begin;
    report.after = report.before;
    if (!report.before.valid) {
        report.outcome = HeapCompactionOutcome::unsupported;
        return report;
    }
    if (report.before.slack() < config.threshold_bytes) {
        report.outcome = HeapCompactionOutcome::below_threshold;
        return report;
    }
    const std::uint64_t begin = backend.now_us();
    const bool ok = backend.compact();
    report.duration_us = backend.now_us() - begin;
    report.outcome = ok ? HeapCompactionOutcome::compacted : HeapCompactionOutcome::failed;
    if (const HeapUsage after = backend.usage(); after.valid) report.after = after;
    return report;
}

std::string format_heap_compaction_line(const HeapCompactionReport& report) {
    std::string line(heap_compaction_code);
    line += " heap compaction: outcome=";
    line += to_string(report.outcome);
    line += report.measured ? " measured=1" : " measured=0";
    const auto field = [&line](const char* const name, const std::uint64_t value) {
        line += ' ';
        line += name;
        line += '=';
        line += std::to_string(value);
    };
    field("threshold_bytes", report.threshold_bytes);
    field("slack_before_bytes", report.before.slack());
    field("allocated_before_bytes", report.before.allocated);
    field("committed_before_bytes", report.before.committed);
    field("allocated_after_bytes", report.after.allocated);
    field("committed_after_bytes", report.after.committed);
    field("probe_us", report.probe_us);
    field("duration_us", report.duration_us);
    return line;
}

bool apply_heap_compaction_argument(HeapCompactionConfig& config, const std::string_view argument) {
    constexpr std::string_view off = "--eawr-no-heap-compact";
    constexpr std::string_view threshold = "--eawr-heap-compact-threshold-mib=";
    if (argument == off) {
        config.enabled = false;
        return true;
    }
    if (argument.substr(0, threshold.size()) != threshold) return false;
    const std::string_view value = argument.substr(threshold.size());
    std::uint64_t mib = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), mib);
    if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && mib >= 1 && mib <= (1ULL << 40))
        config.threshold_bytes = mib * heap_compaction_mib;
    return true;
}

HeapCompactionRunner::HeapCompactionRunner(HeapBackend& backend) : backend_(backend) {}

HeapCompactionRunner::~HeapCompactionRunner() { join(); }

void HeapCompactionRunner::join() {
    if (worker_.joinable()) worker_.join();
}

std::thread::id HeapCompactionRunner::last_worker() const {
    std::lock_guard lock(mutex_);
    return last_worker_;
}

bool HeapCompactionRunner::start(const HeapCompactionConfig& config, const Sink sink, void* const context) {
    if (!config.enabled) return false;
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return false;
    join(); // the previous worker has finished (running_ was false): reclaim it
    worker_ = std::thread([this, config, sink, context] {
        {
            std::lock_guard lock(mutex_);
            last_worker_ = std::this_thread::get_id();
        }
        const HeapCompactionReport report = compact_if_slack(backend_, config);
        if (sink && report.outcome != HeapCompactionOutcome::disabled) sink(context, format_heap_compaction_line(report), report);
        running_.store(false, std::memory_order_release);
    });
    return true;
}

} // namespace eawr::diagnostics
