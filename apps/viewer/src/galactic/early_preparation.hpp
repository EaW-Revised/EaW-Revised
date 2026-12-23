#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {

// Work done ahead of the player's Start: one wanted request at a time, on its own thread. A request has `same()`. Every
// call but the prepare function itself is made from one thread. A dropped job is cancelled through its flag and never
// waited for, except by wait_idle() and the destructor; the next request starts once no dropped job still runs.
template<class Request, class Result>
class EarlyPreparation {
public:
    // Any thread; returns nothing when it cannot prepare the request or sees `cancelled` set.
    // Any callable of that shape. Not std::function: <functional> is not allowed in a project header, and Apple's libc++
    // does not bring it in with <future>. Copies share the callable; one job runs at a time.
    class Prepare final {
    public:
        template<class Function>
        Prepare(Function function) : held_(std::make_shared<Held<Function>>(std::move(function))) {}
        std::optional<Result> operator()(const Request& request, const std::atomic<bool>& cancelled) const {
            return held_->run(request, cancelled);
        }

    private:
        struct Callable {
            virtual ~Callable() = default;
            virtual std::optional<Result> run(const Request&, const std::atomic<bool>&) const = 0;
        };
        template<class Function> struct Held final : Callable {
            explicit Held(Function value) : function(std::move(value)) {}
            std::optional<Result> run(const Request& request, const std::atomic<bool>& cancelled) const override {
                return function(request, cancelled);
            }
            Function function;
        };
        std::shared_ptr<const Callable> held_;
    };
    static constexpr std::chrono::milliseconds default_settle{300};

    explicit EarlyPreparation(Prepare prepare, const std::chrono::milliseconds settle = default_settle)
        : prepare_(std::move(prepare)), settle_(settle) {}
    ~EarlyPreparation() { wait_idle(); }
    EarlyPreparation(const EarlyPreparation&) = delete;
    EarlyPreparation& operator=(const EarlyPreparation&) = delete;

    // Every frame of the selection screen: the request Start would make now, if any. One that stays for a moment starts.
    void offer(std::optional<Request> request) {
        reap();
        if (!request) {
            release();
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (!wanted_ || !wanted_->same(*request)) {
            wanted_ = std::move(request);
            wanted_since_ = now;
        }
        // A running job is left alone until another request has settled, so a passing highlight costs nothing.
        if (job_ && job_->request.same(*wanted_)) return;
        if (now - wanted_since_ < settle_) return;
        drop();
        if (!dropped_.empty()) return;
        Job job{*wanted_, std::make_shared<std::atomic<bool>>(false), {}};
        job.result = std::async(std::launch::async, [prepare = prepare_, copy = job.request, flag = job.cancelled] {
            try {
                auto result = prepare(copy, *flag);
                if (flag->load()) result.reset();
                return result;
            } catch (const std::exception&) {
                return std::optional<Result>{};
            }
        });
        job_.emplace(std::move(job));
    }

    // Back, another screen, any other start: the job is cancelled; nothing blocks.
    void release() {
        wanted_.reset();
        drop();
    }

    // At Start: the result for exactly this request (waiting for it if it still runs), otherwise nothing, without waiting.
    [[nodiscard]] std::optional<Result> take(const Request& request) {
        wanted_.reset();
        reap();
        if (!job_) return std::nullopt;
        if (!job_->request.same(request)) {
            drop();
            return std::nullopt;
        }
        auto result = job_->result.get();
        job_.reset();
        return result;
    }

    // A running or finished job handed over without waiting: the caller joins `result` where waiting is cheap (a load
    // worker) and owns the stop flag. A job for another request is dropped (never waited for) and nothing is returned.
    struct Handoff final {
        std::shared_ptr<std::atomic<bool>> cancelled;
        std::future<std::optional<Result>> result;
    };
    [[nodiscard]] std::optional<Handoff> take_running(const Request& request) {
        wanted_.reset();
        reap();
        if (!job_) return std::nullopt;
        if (!job_->request.same(request)) {
            drop();
            return std::nullopt;
        }
        Handoff handoff{job_->cancelled, std::move(job_->result)};
        job_.reset();
        return handoff;
    }

    // No worker runs afterwards.
    void wait_idle() {
        release();
        for (auto& job : dropped_) job.result.wait();
        dropped_.clear();
    }

private:
    struct Job final {
        Request request;
        std::shared_ptr<std::atomic<bool>> cancelled;
        std::future<std::optional<Result>> result;
    };

    [[nodiscard]] static bool ended(const Job& job) {
        return job.result.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }
    void drop() {
        if (!job_) return;
        job_->cancelled->store(true);
        if (!ended(*job_)) dropped_.push_back(std::move(*job_));
        job_.reset();
    }
    // An ended job's result is destroyed here.
    void reap() { std::erase_if(dropped_, [](const Job& job) { return ended(job); }); }

    Prepare prepare_;
    std::chrono::milliseconds settle_;
    std::optional<Job> job_;
    std::vector<Job> dropped_;
    std::optional<Request> wanted_;
    std::chrono::steady_clock::time_point wanted_since_{};
};

// Joins a handed-over job (EarlyPreparation::take_running) on a load worker. While it waits, a set `load_cancelled` is
// forwarded to the job's own flag, so a dropped load never waits for the whole job.
template<class Result>
[[nodiscard]] std::optional<Result> join_forwarding_cancel(std::future<std::optional<Result>>& result,
    std::atomic<bool>& job_cancelled, const std::atomic<bool>* load_cancelled) {
    if (!result.valid()) return std::nullopt;
    while (load_cancelled && result.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
        if (load_cancelled->load()) job_cancelled.store(true);
    }
    return result.get();
}

// One finished result kept for the request it was made for (a multiplayer lobby's preparation, held until Start). Any
// thread. A prepare takes a generation from begin(), which releases the previous result; drop() and take() end that
// generation, so a prepare still running then keeps nothing. take() compares the request: a result for choices that
// changed meanwhile is never given out.
template<class Request, class Result>
class HeldPreparation {
public:
    [[nodiscard]] std::uint64_t begin() {
        const std::scoped_lock lock(mutex_);
        held_.reset();
        return generation_;
    }
    void keep(const std::uint64_t generation, Request request, Result result) {
        const std::scoped_lock lock(mutex_);
        if (generation == generation_) held_.emplace(std::move(request), std::move(result));
    }
    void drop() {
        const std::scoped_lock lock(mutex_);
        ++generation_;
        held_.reset();
    }
    // The kept result for exactly this request; either way nothing is kept afterwards.
    [[nodiscard]] std::optional<Result> take(const Request& request) {
        const std::scoped_lock lock(mutex_);
        ++generation_;
        std::optional<Result> result;
        if (held_ && held_->first.same(request)) result.emplace(std::move(held_->second));
        held_.reset();
        return result;
    }

private:
    std::mutex mutex_;
    std::uint64_t generation_{};
    std::optional<std::pair<Request, Result>> held_;
};

} // namespace eawr::viewer::galactic
