#pragma once

#include "upload_identity.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend::detail {

// Pure CPU jobs: either the complete canonical upload bytes, or a job that owns shared immutable snapshots and
// evaluates the identity itself (UploadIdentityInputs). No renderer state or Godot resources cross the worker
// boundary. Retained futures own only a digest, including on MSVC where packaged-task captures can survive: a job
// drops its inputs before its digest becomes observable. A job that throws (an allocation failing while it builds the
// identity, say) does not end the worker or the process: the exception is stored in the job's future, so the caller's
// get() rethrows it where the identity is read, and the pool keeps serving.
class UploadIdentityPool final {
public:
    struct Stats final {
        std::size_t pending{};
        std::size_t input_capacity{};
        std::size_t peak_input_capacity{};
        std::size_t peak_pending{};
    };

    explicit UploadIdentityPool(const std::size_t workers = 4,
        const std::size_t byte_budget = 64U * 1024U * 1024U,
        const std::size_t job_budget = 256)
        : byte_budget_(byte_budget), job_budget_(job_budget) {
        if (workers == 0 || byte_budget == 0 || job_budget == 0)
            throw std::invalid_argument("upload identity pool requires positive limits");
        // Construct the shared gate before any long-lived pool can outlive it.
        static_cast<void>(gate());
        threads_.reserve(workers);
        try {
            for (std::size_t index = 0; index < workers; ++index)
                threads_.emplace_back([this] { run(); });
        } catch (...) {
            stop();
            throw;
        }
    }

    ~UploadIdentityPool() {
        stop();
        std::lock_guard lock(mutex_);
        refresh_saturation_locked(); // stopping: release this pool from the gate
    }
    UploadIdentityPool(const UploadIdentityPool&) = delete;
    UploadIdentityPool& operator=(const UploadIdentityPool&) = delete;

    // External backpressure: a submit never waits for admission (as for an unbounded one); the caller watches
    // any_saturated() between its own steps instead and holds the next step while it is true. The budget is then
    // overshot by what one step submits, and a main thread that waited inside submit (a frame of 100 ms or more) waits
    // between steps (the loading screen keeps drawing). The identity values are the same.
    void set_external_backpressure(const bool enabled) {
        std::lock_guard lock(mutex_);
        external_ = enabled;
        refresh_saturation_locked();
    }

    // True while any pool in external-backpressure mode holds its job or byte budget: the work submitted so far has not
    // drained. Any thread.
    [[nodiscard]] static bool any_saturated() noexcept { return gate().count.load(std::memory_order_relaxed) > 0; }

    // Only the loading thread waits here. A worker can wake it the moment
    // the last full pool drains, even when the OS rounds short sleeps up.
    [[nodiscard]] static bool wait_for_space(const std::chrono::microseconds limit) {
        auto& state = gate();
        std::unique_lock lock(state.mutex);
        return state.changed.wait_for(lock, limit, [] { return !any_saturated(); });
    }

    // `bounded` false: the job is accepted at once even over the admission budget (play-time uploads never wait here).
    [[nodiscard]] std::shared_future<UploadIdentity> submit(std::vector<std::uint8_t> bytes, const bool bounded = true) {
        return enqueue(std::make_shared<Work>(std::move(bytes)), bounded);
    }

    // A job that evaluates its own identity; `inputs->cost` (the input bytes it keeps alive) is its admission size.
    // Throws std::invalid_argument for null inputs: the caller is at fault, and a worker would only crash on them.
    [[nodiscard]] std::shared_future<UploadIdentity> submit(std::shared_ptr<const UploadIdentityInputs> inputs, const bool bounded = true) {
        if (!inputs) throw std::invalid_argument("upload identity inputs are missing");
        const std::size_t cost = inputs->cost;
        return submit_job([held = std::move(inputs)] { return held->evaluate(); }, cost, bounded);
    }

    // Any pure-CPU job with the bytes it keeps alive as its admission size; what the job captures is dropped before its
    // digest is observable, and an exception it throws is delivered through the future.
    template <typename Job>
    [[nodiscard]] std::shared_future<UploadIdentity> submit_job(Job&& job, const std::size_t cost, const bool bounded = true) {
        return enqueue(std::make_shared<Work>(std::make_unique<JobHolder<std::decay_t<Job>>>(std::forward<Job>(job)), cost), bounded);
    }

    [[nodiscard]] Stats stats() const {
        std::lock_guard lock(mutex_);
        return {pending_, input_capacity_, peak_input_capacity_, peak_pending_};
    }

private:
    // Type-erased job; a small holder here instead of std::function so the header needs no <functional>.
    struct JobBase {
        virtual ~JobBase() = default;
        virtual UploadIdentity run() = 0;
    };
    template <typename Callable>
    struct JobHolder final : JobBase {
        explicit JobHolder(Callable&& callable) : callable_(std::move(callable)) {}
        explicit JobHolder(const Callable& callable) : callable_(callable) {}
        UploadIdentity run() override { return callable_(); }
        Callable callable_;
    };

    struct Work final {
        explicit Work(std::vector<std::uint8_t> input) : bytes(std::move(input)), cost(bytes.capacity()) {}
        Work(std::unique_ptr<JobBase> work, const std::size_t declared_cost)
            : job(std::move(work)), cost(declared_cost) {}
        std::vector<std::uint8_t> bytes;
        std::unique_ptr<JobBase> job;
        std::size_t cost{};
        std::promise<UploadIdentity> result;
    };

    [[nodiscard]] std::shared_future<UploadIdentity> enqueue(std::shared_ptr<Work> work, const bool bounded = true) {
        auto result = work->result.get_future().share();
        const std::size_t capacity = work->cost;
        {
            std::unique_lock lock(mutex_);
            space_.wait(lock, [&] {
                // One input larger than the budget runs alone. Count empty
                // jobs too, so metadata cannot grow without a bound.
                return stopping_ || !bounded || external_ || pending_ == 0
                    || (pending_ < job_budget_ && input_capacity_ <= byte_budget_
                        && capacity <= byte_budget_ - input_capacity_);
            });
            if (stopping_) throw std::logic_error("upload identity pool is stopping");
            // Queue allocation may throw; publish accounting only after it
            // succeeds, while workers still cannot observe the new job.
            work_.push_back(std::move(work));
            ++pending_;
            peak_pending_ = std::max(peak_pending_, pending_);
            input_capacity_ += capacity;
            peak_input_capacity_ = std::max(peak_input_capacity_, input_capacity_);
            refresh_saturation_locked();
        }
        ready_.notify_one();
        return result;
    }

    void run() {
        for (;;) {
            std::shared_ptr<Work> work;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [&] { return stopping_ || !work_.empty(); });
                if (work_.empty()) return;
                work = std::move(work_.front());
                work_.pop_front();
            }
            const std::size_t capacity = work->cost;
            std::optional<UploadIdentity> digest;
            std::exception_ptr failure;
            try {
                digest = work->job ? work->job->run() : core::sha256(work->bytes);
            } catch (...) {
                failure = std::current_exception();
            }
            // Release both consumed capacity and queue admission before the
            // digest becomes observable. A discarded future is safe too.
            std::vector<std::uint8_t>().swap(work->bytes);
            work->job = nullptr;
            {
                std::lock_guard lock(mutex_);
                input_capacity_ -= capacity;
                --pending_;
                refresh_saturation_locked();
            }
            space_.notify_all();
            if (failure) work->result.set_exception(failure);
            else work->result.set_value(*digest);
        }
    }

    struct Gate {
        std::atomic<std::size_t> count{0};
        std::mutex mutex;
        std::condition_variable changed;
    };
    static Gate& gate() noexcept {
        static Gate state;
        return state;
    }
    // Pool mutex first. The waiter never needs a pool lock. Serialize only
    // transitions with the wait predicate so there is no lost wakeup.
    void refresh_saturation_locked() {
        const bool now = external_ && !stopping_ && (pending_ >= job_budget_ || input_capacity_ >= byte_budget_);
        if (now == counted_) return;
        counted_ = now;
        auto& state = gate();
        {
            std::lock_guard lock(state.mutex);
            if (now) {
                state.count.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            if (state.count.fetch_sub(1, std::memory_order_relaxed) != 1) return;
        }
        state.changed.notify_all();
    }

    void stop() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_all();
        space_.notify_all();
        for (std::thread& thread : threads_) thread.join();
    }

    const std::size_t byte_budget_;
    const std::size_t job_budget_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::condition_variable space_;
    std::deque<std::shared_ptr<Work>> work_;
    std::vector<std::thread> threads_;
    bool stopping_{};
    bool external_{};
    bool counted_{};
    std::size_t pending_{};
    std::size_t input_capacity_{};
    std::size_t peak_input_capacity_{};
    std::size_t peak_pending_{};
};

} // namespace eawr::presentation::godot_backend::detail
