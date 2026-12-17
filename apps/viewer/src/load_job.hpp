#pragma once

#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

// Nested loaders append their work to the same ordered job. Inputs captured by
// those callbacks must be owned by the job or by the callback itself.
using LoadStep = std::function<bool()>;

// Diagnostics only (--eawr-menu-timeline): where the running load step was queued from. Set by the queue wrapper below when
// tracking is on, read and cleared by the timeline when it reports the finished step. Main thread only.
inline bool& load_origin_tracking() noexcept {
    static bool enabled = false;
    return enabled;
}
inline std::source_location& load_origin_current() noexcept {
    static thread_local std::source_location where{};
    return where;
}

// The queue a nested loader appends its steps to. Calling it records the call site of each step (only while tracking is
// on), so a slow callback can be traced to the code that queued it.
class EnqueueLoadStep final {
public:
    using Sink = std::function<void(LoadStep)>;
    EnqueueLoadStep() = default;
    template<class Callable, class = std::enable_if_t<!std::is_same_v<std::decay_t<Callable>, EnqueueLoadStep>
        && std::is_invocable_v<Callable&, LoadStep>>>
    EnqueueLoadStep(Callable&& sink) : sink_(std::forward<Callable>(sink)) {}
    explicit operator bool() const noexcept { return static_cast<bool>(sink_); }
    void operator()(LoadStep step, const std::source_location where = std::source_location::current()) const {
        if (load_origin_tracking()) {
            step = [inner = std::move(step), where]() -> bool {
                load_origin_current() = where;
                return inner();
            };
        }
        sink_(std::move(step));
    }

private:
    Sink sink_;
};

// A step that is waiting on something outside the job (a worker thread) calls this after re-queuing itself: run_for
// then ends the pump after that step instead of running it again, so the frame is not held for the rest of its budget.
// Main thread only (one flag per thread, shared by every LoadJob type); the work and its order are unchanged, only the
// frame the next step runs in.
inline bool& load_yield_requested() noexcept {
    static thread_local bool requested = false;
    return requested;
}
inline void yield_load_frame() noexcept { load_yield_requested() = true; }

// A step that only waits for a worker thread (a future, a read-ahead) calls this after re-queuing itself instead of
// yield_load_frame. The pump keeps polling the waiting step for the rest of its time budget (sleeping briefly between
// polls) and ends only when the budget is used up, so a chain of dependent worker results costs the worker's own latency
// and not one display frame per link. The pump still ends within its budget (plus one poll), so the UI keeps drawing.
// Steps that need a drawn frame (a node that must enter the tree and be processed) keep using yield_load_frame.
inline bool& load_worker_wait_requested() noexcept {
    static thread_local bool requested = false;
    return requested;
}
inline void wait_load_worker() noexcept { load_worker_wait_requested() = true; }

// Main-thread load callbacks retain their inputs until completion or cancellation.
// A callback is indivisible; a time budget only yields between callbacks. While the player's input is pending
// run_for starts no callback at all (bounded, so a long interaction cannot starve the load): the work and its order
// are unchanged, only the frames it runs in.
template<class Context>
class LoadJob final {
public:
    using Step = std::function<bool(Context&)>;
    // Reports each finished callback's ordinal (0-based, in execution order) and duration; unset costs nothing.
    using StepObserver = std::function<void(std::size_t, std::chrono::steady_clock::duration)>;
    // Consecutive input-deferred pumps after which one callback runs anyway.
    static constexpr std::size_t max_deferred_pumps = 300;
    enum class Status { pending, complete, failed };

    LoadJob(std::unique_ptr<Context> context, std::vector<Step> steps)
        : context_(std::move(context)), steps_(steps.begin(), steps.end()) {}
    LoadJob(const LoadJob&) = delete;
    LoadJob& operator=(const LoadJob&) = delete;

    [[nodiscard]] Status status() const noexcept { return status_; }

    void observe_steps(StepObserver observer) { observer_ = std::move(observer); }

    // A gate for work that is running behind the job (a worker pool the steps submit to): while it returns true no step
    // starts, and run_for waits inside its budget as for a worker wait, so the frame still ends on time. A gate that has
    // held continuously for `max_hold` lets steps through until it opens once, so a pool that never drains cannot hold the
    // load. Main thread only; the work and its order are unchanged.
    using GateWait = std::function<void(std::chrono::microseconds)>;
    void set_gate(std::function<bool()> gate, const std::chrono::steady_clock::duration max_hold = std::chrono::seconds(20),
                  GateWait wait = {}) {
        gate_wait_ = std::move(wait);
        gate_ = std::move(gate);
        gate_hold_ = max_hold;
        gate_since_.reset();
    }

    void append(Step step) {
        if (!context_) return;
        // Child steps run before the caller's continuation. The current callback
        // has been removed from the deque, so insertion cannot invalidate it.
        if (running_) {
            steps_.insert(steps_.begin() + static_cast<std::ptrdiff_t>(inserted_), std::move(step));
            ++inserted_;
        } else {
            steps_.push_back(std::move(step));
        }
    }

    [[nodiscard]] Status advance() {
        if (status_ != Status::pending) return status_;
        if (!context_) return finish(Status::failed);
        if (steps_.empty()) return finish(Status::complete);
        // Also terminal if a callback throws: a partially performed step is never retried.
        status_ = Status::failed;
        auto step = std::move(steps_.front());
        steps_.pop_front();
        inserted_ = 0;
        running_ = true;
        bool succeeded = false;
        const auto started = observer_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const std::size_t ordinal = executed_++;
        try {
            succeeded = step(*context_);
        } catch (...) {
            running_ = false;
            step = {};
            finish(Status::failed);
            throw;
        }
        running_ = false;
        step = {};
        if (observer_) observer_(ordinal, std::chrono::steady_clock::now() - started);
        if (!succeeded) return finish(Status::failed);
        status_ = Status::pending;
        return steps_.empty() ? finish(Status::complete) : status_;
    }

    // `input_pending`: the player is interacting now. No callback starts for up to max_deferred_pumps calls in a row.
    [[nodiscard]] Status run_for(const std::chrono::steady_clock::duration budget, const bool input_pending = false) {
        if (status_ != Status::pending) return status_;
        if (input_pending && deferred_ < max_deferred_pumps) {
            ++deferred_;
            return status_;
        }
        deferred_ = 0;
        load_yield_requested() = false;
        load_worker_wait_requested() = false;
        const auto start = std::chrono::steady_clock::now();
        do {
            if (gate_) {
                if (!gate_()) {
                    gate_since_.reset();
                } else {
                    const auto now = std::chrono::steady_clock::now();
                    if (!gate_since_) gate_since_ = now;
                    if (now - *gate_since_ < gate_hold_) {
                        constexpr auto slice = std::chrono::microseconds(250);
                        if (gate_wait_) gate_wait_(slice);
                        else std::this_thread::sleep_for(slice);
                        continue; // the budget decides whether the gate is asked again in this frame
                    }
                }
            }
            if (advance() != Status::pending) return status_;
            if (load_yield_requested()) {
                load_yield_requested() = false;
                load_worker_wait_requested() = false;
                return status_;
            }
            if (load_worker_wait_requested()) {
                // The next step is a poll of a worker: give the worker a moment instead of the whole frame.
                load_worker_wait_requested() = false;
                if (std::chrono::steady_clock::now() - start < budget) std::this_thread::sleep_for(std::chrono::microseconds(250));
            }
        } while (std::chrono::steady_clock::now() - start < budget);
        return status_;
    }

    [[nodiscard]] bool run_to_completion() {
        while (advance() == Status::pending) {}
        return status_ == Status::complete;
    }

private:
    Status finish(const Status status) {
        status_ = status;
        steps_.clear();
        context_.reset();
        return status_;
    }

    // Callbacks are destroyed before the storage they may reference.
    std::unique_ptr<Context> context_;
    std::deque<Step> steps_;
    StepObserver observer_;
    std::function<bool()> gate_;
    GateWait gate_wait_;
    std::chrono::steady_clock::duration gate_hold_{};
    std::optional<std::chrono::steady_clock::time_point> gate_since_;
    std::size_t inserted_{};
    std::size_t executed_{};
    std::size_t deferred_{};
    bool running_{};
    Status status_{Status::pending};
};

} // namespace eawr::presentation::godot_backend
