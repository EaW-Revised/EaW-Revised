// #10067: quitting in the middle of the menu backdrop's load, after its map file was read. The busy worker then belongs
// to a queued load step, not to the load's context, and destroying either the job or the state would wait for it. And
// quitting a match while its session starts, when the new simulation thread drives the match already.
#include "../support/check.hpp"
#include "eawr/core/result.hpp"
#include "load_job.hpp"
#include "load_quit.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

eawr::testing::Checker checker;
void expect(const bool condition, const char* const message) { checker.check(condition, message, std::cerr); }

using eawr::core::AbandonedWork;
using eawr::presentation::godot_backend::leave_unfinished_load;
using eawr::presentation::godot_backend::LoadJob;
using eawr::presentation::godot_backend::stop_pending_start;
using eawr::presentation::godot_backend::wait_load_worker;
using Log = std::vector<std::string>;

struct Context {
    std::future<int> map_job;
    bool map_read{};
};

struct Match {
    explicit Match(Log& value) : log(value) {}
    Log& log;
    std::atomic<int> drivers{}; // simulation threads using the match
    void cancel() { log.push_back(drivers.load() == 0 ? "match left" : "match cancelled under its driver"); }
};

// A started simulation: its thread drives the match until it is stopped.
class Simulation {
public:
    explicit Simulation(Match& match) : match_(match) {
        ++match_.drivers;
        thread_ = std::thread([this] {
            while (!stop_.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });
    }
    Simulation(const Simulation&) = delete;
    Simulation& operator=(const Simulation&) = delete;
    ~Simulation() { stop(); }
    void stop() {
        stop_ = true;
        if (!thread_.joinable()) return;
        thread_.join();
        --match_.drivers;
    }

private:
    Match& match_;
    std::atomic<bool> stop_{};
    std::thread thread_;
};
using Started = eawr::core::Result<std::unique_ptr<Simulation>>;

// What the quit calls of LiveSessionView, with its start in the same two parts.
struct Session {
    explicit Session(Log& value) : log(value) {}
    Log& log;
    std::optional<Started> start_result;
    std::future<Started> start_future;
    void stop_for_quit() {
        stop_pending_start(start_future, start_result);
        log.push_back("session stopped");
    }
};

// What the quit reads of MapMode::State.
struct State {
    explicit State(bool& flag) : destroyed(flag) {}
    ~State() { destroyed = true; }
    bool& destroyed;
    struct Options {
        std::shared_ptr<Match> lan;
    } options;
    std::unique_ptr<Session> live_session;
    struct ReadyLoad {
        std::unique_ptr<LoadJob<Context>> job;
    };
    std::shared_ptr<ReadyLoad> ready_load;
};

bool poll(LoadJob<Context>& job, const std::shared_ptr<std::future<void>>& worker) {
    if (worker->wait_for(std::chrono::seconds(0)) == std::future_status::ready) return true;
    job.append([&job, worker](Context&) { return poll(job, worker); });
    wait_load_worker();
    return true;
}

// The backdrop's load up to the population stage: the map file has been read, and a later worker is stuck on `disk`.
std::unique_ptr<State> loading_backdrop(bool& destroyed, const std::shared_future<void>& disk) {
    auto state = std::make_unique<State>(destroyed);
    state->ready_load = std::make_shared<State::ReadyLoad>();
    auto load = state->ready_load.get();
    std::vector<LoadJob<Context>::Step> steps{
        [](Context& context) {
            context.map_job = std::async(std::launch::async, [] { return 1; });
            return true;
        },
        [](Context& context) {
            context.map_read = context.map_job.get() == 1;
            return context.map_read;
        },
        [load, disk](Context&) {
            auto worker = std::make_shared<std::future<void>>(
                std::async(std::launch::async, [disk] { disk.wait(); }));
            return poll(*load->job, worker);
        },
        [](Context&) { return true; },
    };
    load->job = std::make_unique<LoadJob<Context>>(std::make_unique<Context>(), std::move(steps));
    for (int step = 0; step < 3; ++step) {
        expect(load->job->advance() == LoadJob<Context>::Status::pending, "the load is still running");
    }
    return state;
}

// Releases the stuck read after `limit` if the test has not, so a quit that waits for it fails instead of hanging.
struct Disk {
    std::promise<void> read;
    std::shared_future<void> done = read.get_future().share();
    std::promise<void> released;
    std::thread guard{[this, test = released.get_future()] {
        static_cast<void>(test.wait_for(std::chrono::seconds(10)));
        read.set_value();
    }};
    void release() {
        released.set_value();
        guard.join();
    }
};

bool returns_at_once(const std::chrono::steady_clock::time_point started) {
    return std::chrono::steady_clock::now() - started < std::chrono::seconds(5);
}

// Where the session's start is when the window closes.
enum class Start {
    none,          // no session yet
    taken_over,    // finish_start ran
    starting,      // between begin_start and finish_start, still on its worker
    finished,      // the worker returned, finish_start has not run
    synchronous,   // begin_start without a worker holds the result
};

} // namespace

int main() {
    Log log;
    const auto quiesce = [&log](State&) { log.push_back("quiesced"); };

    // Not a quit, and a finished load: nothing is left behind, the caller destroys the state as usual.
    {
        Disk disk;
        bool destroyed = false;
        auto state = loading_backdrop(destroyed, disk.done);
        state->options.lan = std::make_shared<Match>(log);
        expect(!leave_unfinished_load(state, false, quiesce), "a battle that ends without a quit is destroyed");
        expect(state != nullptr, "the caller still owns it");
        disk.release();
        state->ready_load.reset();
        expect(!leave_unfinished_load(state, true, quiesce), "a finished load is destroyed as usual");
        expect(state != nullptr && log.empty() && !AbandonedWork::any(), "nothing was touched");
    }

    // The quit in the middle of the backdrop's load.
    {
        Disk disk;
        bool destroyed = false;
        auto state = loading_backdrop(destroyed, disk.done);
        State* const kept = state.get();
        const auto started = std::chrono::steady_clock::now();
        expect(leave_unfinished_load(state, true, quiesce), "an unfinished load is left alive past the map file too");
        expect(returns_at_once(started), "the quit does not wait for the stuck worker");
        expect(state == nullptr && !destroyed, "the state and its queued steps are not destroyed");
        expect(AbandonedWork::any(), "the process knows it must end without destructors");
        expect(log == Log{"quiesced"}, "without a match there is nothing to leave");
        disk.release();
        expect(kept->ready_load->job->run_to_completion(), "the load's data is still whole");
        delete kept; // the test's own cleanup; the viewer ends the process instead
    }

    // A match quit while loading: whatever drives the match stops, then the peers are told.
    for (const Start start : {Start::none, Start::taken_over, Start::starting, Start::finished, Start::synchronous}) {
        log.clear();
        Disk disk;
        bool destroyed = false;
        auto state = loading_backdrop(destroyed, disk.done);
        State* const kept = state.get();
        state->options.lan = std::make_shared<Match>(log);
        Match& match = *state->options.lan;
        std::promise<void> world; // the session start's world build
        std::thread builder;
        if (start != Start::none) state->live_session = std::make_unique<Session>(log);
        const auto launch = [&match] { return Started::success(std::make_unique<Simulation>(match)); };
        if (start == Start::starting) {
            state->live_session->start_future = std::async(std::launch::async,
                [launch, built = world.get_future()] {
                    built.wait();
                    return launch();
                });
            builder = std::thread([&world] {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                world.set_value();
            });
        } else if (start == Start::finished) {
            state->live_session->start_future = std::async(std::launch::async, launch);
            state->live_session->start_future.wait();
        } else if (start == Start::synchronous) {
            state->live_session->start_result = launch();
        }
        expect(leave_unfinished_load(state, true, quiesce), "a match's unfinished load is left alive");
        expect(log == (start == Start::none ? Log{"quiesced", "match left"}
                                            : Log{"quiesced", "session stopped", "match left"}),
            "the match is left only once no simulation thread drives it");
        if (builder.joinable()) builder.join();
        disk.release();
        delete kept;
    }

    return checker.finish();
}
