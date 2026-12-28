#pragma once

#include <atomic>
#include <future>
#include <system_error>
#include <utility>

namespace eawr::core {

// Tests only: called before each launch of run_beside; it may throw what a launch throws.
inline std::atomic<void (*)()> beside_launch_hook{nullptr};

// Runs `work` on a thread of its own, beside the caller. When no thread can be started, the thread that first asks the
// future for its result runs it instead: later, but with the same outcome. The work must be safe to run in either place.
template <class Work>
[[nodiscard]] auto run_beside(Work work) {
    try {
        if (auto* const hook = beside_launch_hook.load()) hook();
        return std::async(std::launch::async, work);
    } catch (const std::system_error&) {
        return std::async(std::launch::deferred, std::move(work));
    }
}

} // namespace eawr::core
