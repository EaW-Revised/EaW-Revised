// #10067: quitting while a background load is in flight. Leaving the owner alive returns at once and destroys nothing;
// destroying it would wait for the load.
#include "../support/check.hpp"
#include "eawr/core/abandoned_work.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <memory>

namespace {

eawr::testing::Checker checker;
void expect(const bool condition, const char* const message) { checker.check(condition, message, std::cerr); }

using eawr::core::AbandonedWork;

// A load as the viewer has it: the jobs' futures live in the state whose data the jobs read.
struct Load {
    explicit Load(std::atomic<bool>& flag) : destroyed(flag) {}
    ~Load() { destroyed = true; }
    std::atomic<bool>& destroyed;
    int data = 7;
    std::future<int> job;
};

} // namespace

int main() {
    std::atomic<bool> destroyed{false};
    std::promise<void> disk;   // the read the job is stuck in
    const std::shared_future<void> read = disk.get_future().share();

    auto load = std::make_unique<Load>(destroyed);
    Load* const kept = load.get();
    load->job = std::async(std::launch::async, [read, kept] { read.wait(); return kept->data; });
    expect(!AbandonedWork::any(), "nothing was left alive yet");

    // The quit: the read has not returned, and must not be waited for.
    const auto started = std::chrono::steady_clock::now();
    AbandonedWork::keep(load);
    expect(std::chrono::steady_clock::now() - started < std::chrono::seconds(5), "the quit does not wait for the load");
    expect(load == nullptr, "the caller no longer owns the load, so its destruction cannot wait later");
    expect(!destroyed.load(), "what the job reads stays alive");
    expect(AbandonedWork::any(), "the process knows it must end without destructors");
    expect(kept->job.wait_for(std::chrono::seconds(0)) != std::future_status::ready,
        "the job is still in flight after the quit went on");

    disk.set_value();
    expect(kept->job.get() == 7, "the late job still reads valid data");
    delete kept;   // the test's own cleanup; the viewer ends the process instead

    return checker.finish();
}
