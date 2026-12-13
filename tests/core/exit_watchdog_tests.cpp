// #10067: the bounded process end. The countdown runs the expiry action once when nobody disarms it in time, and
// never when it is disarmed first.
#include "../support/check.hpp"
#include "eawr/core/exit_watchdog.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

namespace {

eawr::testing::Checker checker;
void expect(const bool condition, const char* const message) { checker.check(condition, message, std::cerr); }

using namespace std::chrono_literals;
using eawr::core::ExitWatchdog;

std::atomic<int> expired{0};
std::atomic<bool> other_thread{false};
std::thread::id main_thread;
void count_expiry() { ++expired; }
void count_other_thread_expiry() { other_thread = std::this_thread::get_id() != main_thread; ++expired; }
void must_not_run() { expired += 100; }
std::atomic<int> resorted{0};
void count_last_resort() { ++resorted; }
void block_forever() { ++expired; for (;;) std::this_thread::sleep_for(1h); }

bool wait_for(const std::atomic<int>& counter, const int want, const std::chrono::milliseconds limit) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (counter.load() < want && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(5ms);
    return counter.load() >= want;
}

} // namespace

int main() {
    main_thread = std::this_thread::get_id();
    
    // Disarmed in time: the expiry action never runs.
    expect(ExitWatchdog::arm(60s, count_expiry), "a first countdown arms");
    expect(!ExitWatchdog::arm(1ms, must_not_run), "a second arm while one runs is refused");
    ExitWatchdog::disarm();
    std::this_thread::sleep_for(100ms);
    expect(expired.load() == 0, "a disarmed countdown does not fire");
    expect(!ExitWatchdog::fired(), "a disarmed countdown is not reported as fired");

    // Not disarmed: the expiry action runs once, on another thread, after the limit.
    const auto started = std::chrono::steady_clock::now();
    expect(ExitWatchdog::arm(150ms, count_other_thread_expiry),
        "a countdown arms again after a disarm");
    expect(wait_for(expired, 1, 10s), "an undisturbed countdown fires");
    expect(std::chrono::steady_clock::now() - started >= 140ms, "it does not fire before its limit");
    expect(other_thread.load(), "the expiry action runs on the watchdog thread");
    std::this_thread::sleep_for(100ms);
    expect(expired.load() == 1, "it fires exactly once");
    expect(ExitWatchdog::fired(), "a fired countdown is reported");

    // The latest disarm also covers a countdown that already fired (a later arm starts clean).
    ExitWatchdog::disarm();
    expect(ExitWatchdog::arm(60s, count_expiry), "a countdown arms after a fired one was disarmed");
    ExitWatchdog::disarm();

    // A disarm covers the last resort too.
    expect(ExitWatchdog::arm(60s, count_expiry, 1ms, count_last_resort), "a countdown with a last resort arms");
    ExitWatchdog::disarm();
    std::this_thread::sleep_for(100ms);
    expect(resorted.load() == 0, "a disarmed last resort does not run");

    // The expiry action itself never returns: the last resort still runs, after the grace period.
    const int before = expired.load();
    const auto stuck_start = std::chrono::steady_clock::now();
    expect(ExitWatchdog::arm(50ms, block_forever, 150ms, count_last_resort), "a countdown with a stuck action arms");
    expect(wait_for(resorted, 1, 10s), "the last resort runs while the expiry action is stuck");
    expect(std::chrono::steady_clock::now() - stuck_start >= 190ms, "not before the limit plus the grace period");
    expect(expired.load() == before + 1, "the stuck action ran once");

    return checker.finish();
}
