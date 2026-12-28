#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace eawr::viewer {

// What a running AheadJob sees of its owner, and what it tells it.
class AheadControl final {
public:
    // The owner no longer wants the result: checked between the work's own small units.
    [[nodiscard]] bool stopped() const noexcept { return stop_.load(std::memory_order_acquire); }
    // From here on the work reads nothing its owner holds: the owner may move or change those inputs.
    void inputs_read() {
        {
            const std::lock_guard lock(mutex_);
            inputs_read_ = true;
        }
        changed_.notify_all();
    }

private:
    template<class Result> friend class AheadJob;
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::condition_variable changed_;
    bool inputs_read_{}, done_{}; // guarded by mutex_
};

// One piece of work on a thread of its own, started ahead of the moment its result is wanted and handed from owner to
// owner while it runs. Engine-free. The work is called once with an AheadControl. Dropping the job stops it, waits for the
// unit it is in, and gives its result to nobody. One owner at a time calls the members below.
template<class Result>
class AheadJob final {
public:
    template<class Work>
    explicit AheadJob(Work work) : thread_([this, work = std::move(work)]() mutable {
        try {
            result_.emplace(work(control_));
        } catch (...) {
            error_ = std::current_exception();
        }
        {
            const std::lock_guard lock(control_.mutex_);
            control_.inputs_read_ = control_.done_ = true;
        }
        control_.changed_.notify_all();
    }) {}
    ~AheadJob() {
        stop();
        if (thread_.joinable()) thread_.join();
    }
    AheadJob(const AheadJob&) = delete;
    AheadJob& operator=(const AheadJob&) = delete;

    void stop() noexcept { control_.stop_.store(true, std::memory_order_release); }
    // Whether the work has ended, waiting for it at most `wait`.
    [[nodiscard]] bool done(const std::chrono::milliseconds wait = std::chrono::milliseconds{0}) {
        std::unique_lock lock(control_.mutex_);
        return control_.changed_.wait_for(lock, wait, [this] { return control_.done_; });
    }
    // Whether the work has stopped reading its owner's inputs, waiting at most `wait`.
    [[nodiscard]] bool inputs_read(const std::chrono::milliseconds wait = std::chrono::milliseconds{0}) {
        std::unique_lock lock(control_.mutex_);
        return control_.changed_.wait_for(lock, wait, [this] { return control_.inputs_read_; });
    }
    // Once, after done(): the result; nothing for a stopped job (its result may be partial). Throws what the work threw.
    [[nodiscard]] std::optional<Result> take() {
        if (thread_.joinable()) thread_.join();
        if (control_.stopped()) return std::nullopt;
        if (error_) std::rethrow_exception(std::exchange(error_, nullptr));
        return std::exchange(result_, std::nullopt);
    }

private:
    AheadControl control_;
    std::optional<Result> result_; // written by the thread, read after the join
    std::exception_ptr error_;
    std::thread thread_; // last: it uses everything above
};

// The end of the preparation that started `job`: it stays until the work has ended, so a changed choice (`cancelled`)
// stops both and the next preparation never runs beside a dropped job. Once the battle has taken the preparation
// (`started`), it returns at once and the work runs on in the battle's hands. False: cancelled.
template<class Result>
[[nodiscard]] bool finish_or_hand_over(AheadJob<Result>& job, const std::atomic<bool>& cancelled,
                                       const std::atomic<bool>* started) {
    while (!cancelled.load()) {
        if ((started && started->load()) || job.done(std::chrono::milliseconds{10})) return !cancelled.load();
    }
    job.stop();
    return false;
}

// Before the owner moves the inputs of `job`. False: the owner was cancelled, and the job is stopped with it.
template<class Result>
[[nodiscard]] bool wait_inputs_read(AheadJob<Result>& job, const std::atomic<bool>& cancelled) {
    while (!cancelled.load()) {
        if (job.inputs_read(std::chrono::milliseconds{10})) return true;
    }
    job.stop();
    return false;
}

} // namespace eawr::viewer
