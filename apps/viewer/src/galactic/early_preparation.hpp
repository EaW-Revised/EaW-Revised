#pragma once

#include <atomic>
#include <chrono>
#include <exception>
#include <future> // also std::function
#include <memory>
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
    using Prepare = std::function<std::optional<Result>(const Request&, const std::atomic<bool>& cancelled)>;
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

} // namespace eawr::viewer::galactic
