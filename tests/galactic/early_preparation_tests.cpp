// The preparation ahead of Start (apps/viewer/src/galactic/early_preparation.hpp) with an injected prepare function: what
// Start takes, what is cancelled, and that nothing but wait_idle ever waits for a dropped job.
#include "../../apps/viewer/src/ahead_job.hpp"
#include "../../apps/viewer/src/galactic/early_preparation.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;

int failures{};
void expect(const bool condition, const std::string& message) {
    if (!condition) { ++failures; std::cerr << "FAIL: " << message << '\n'; }
}

struct Request {
    std::string name;
    [[nodiscard]] bool same(const Request& other) const { return name == other.name; }
};
using Preparation = eawr::viewer::galactic::EarlyPreparation<Request, std::string>;

// Each call runs until the test opens the gate; a cooperative call also ends once it is cancelled.
struct Worker {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> started, ended, cancelled;
    bool open{}, cooperative{true};
    int running{}, most_running{};

    Preparation::Prepare prepare() {
        return [this](const Request& request, const std::atomic<bool>& stop) -> std::optional<std::string> {
            std::unique_lock lock(mutex);
            started.push_back(request.name);
            most_running = std::max(most_running, ++running);
            changed.notify_all();
            const auto deadline = std::chrono::steady_clock::now() + 20s; // a test that would hang fails instead
            while (!open && !(cooperative && stop.load()) && std::chrono::steady_clock::now() < deadline)
                changed.wait_for(lock, 1ms);
            if (stop.load()) cancelled.push_back(request.name);
            ended.push_back(request.name);
            --running;
            changed.notify_all();
            return request.name + " prepared";
        };
    }
    void set_open(const bool value) {
        const std::lock_guard lock(mutex);
        open = value;
        changed.notify_all();
    }
    void wait_started(const std::size_t count) {
        std::unique_lock lock(mutex);
        changed.wait_for(lock, 20s, [&] { return started.size() >= count; });
    }
    [[nodiscard]] std::size_t ended_count() { const std::lock_guard lock(mutex); return ended.size(); }
    [[nodiscard]] std::size_t started_count() { const std::lock_guard lock(mutex); return started.size(); }
};

void offer_until_started(Preparation& preparation, Worker& worker, const Request& request, const std::size_t count) {
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (worker.started_count() < count && std::chrono::steady_clock::now() < deadline) {
        preparation.offer(request);
        std::this_thread::sleep_for(1ms);
    }
}

void matching_take_waits_for_the_result() {
    Worker worker;
    Preparation preparation(worker.prepare(), 0ms);
    preparation.offer(Request{"a"});
    worker.wait_started(1);
    std::thread opener([&] { std::this_thread::sleep_for(20ms); worker.set_open(true); });
    const auto result = preparation.take({"a"});
    opener.join();
    expect(result == "a prepared", "take returns the matching job's result");
    expect(worker.cancelled.empty(), "a taken job is not cancelled");
    expect(!preparation.take({"a"}), "a result is taken once");
}

void mismatched_take_does_not_wait() {
    Worker worker;
    worker.cooperative = false; // a job inside a long step: it cannot see the cancel yet
    Preparation preparation(worker.prepare(), 0ms);
    preparation.offer(Request{"a"});
    worker.wait_started(1);
    expect(!preparation.take({"b"}), "another request gets nothing");
    expect(worker.ended_count() == 0, "take returned while the stale job still ran");
    worker.set_open(true);
    preparation.wait_idle();
    expect(worker.cancelled.size() == 1, "the stale job was cancelled");
}

void changed_back_and_forth_prepares_again() {
    Worker worker;
    Preparation preparation(worker.prepare(), 0ms);
    preparation.offer(Request{"a"});
    worker.wait_started(1);
    offer_until_started(preparation, worker, {"b"}, 2);
    offer_until_started(preparation, worker, {"a"}, 3);
    worker.set_open(true);
    expect(preparation.take({"a"}) == "a prepared", "A, B, A ends with a prepared A");
    expect(worker.started == std::vector<std::string>{"a", "b", "a"}, "one job per settled change");
    expect(worker.cancelled == std::vector<std::string>{"a", "b"}, "the replaced jobs were cancelled");
    expect(worker.most_running == 1, "one preparation at a time");
}

void next_job_waits_for_a_dropped_one() {
    Worker worker;
    worker.cooperative = false;
    Preparation preparation(worker.prepare(), 0ms);
    preparation.offer(Request{"a"});
    worker.wait_started(1);
    for (int frame = 0; frame < 20; ++frame) preparation.offer(Request{"b"});
    expect(worker.started_count() == 1, "no second job beside a dropped one");
    worker.set_open(true);
    offer_until_started(preparation, worker, {"b"}, 2);
    expect(preparation.take({"b"}) == "b prepared", "the next request starts once the dropped job ended");
}

void release_cancels_a_running_job() {
    Worker worker;
    Preparation preparation(worker.prepare(), 0ms);
    preparation.offer(Request{"a"});
    worker.wait_started(1);
    preparation.release(); // Back
    expect(!preparation.take({"a"}), "a released job is not taken");
    preparation.wait_idle();
    expect(worker.cancelled.size() == 1, "release cancels the job");
    preparation.offer(Request{"a"}); // reopening the screen prepares again
    worker.wait_started(2);
    worker.set_open(true);
    expect(preparation.take({"a"}) == "a prepared", "a released request prepares again");
}

void a_passing_highlight_keeps_the_job() {
    Worker worker;
    Preparation preparation(worker.prepare(), 200ms);
    offer_until_started(preparation, worker, {"a"}, 1);
    preparation.offer(Request{"b"});
    preparation.offer(Request{"a"});
    worker.set_open(true);
    expect(preparation.take({"a"}) == "a prepared", "the job survives a highlight shorter than the settle time");
    expect(worker.cancelled.empty() && worker.started.size() == 1, "nothing was cancelled or restarted");
}

// A load worker joining a handed-over job: the load's cancel reaches the job, which then ends.
void a_cancelled_load_stops_the_joined_job() {
    Worker worker;
    Preparation preparation(worker.prepare(), 0ms);
    preparation.offer(Request{"a"});
    worker.wait_started(1);
    auto running = preparation.take_running({"a"});
    expect(running.has_value(), "the running job is handed over");
    if (!running) return;
    std::atomic<bool> load_cancelled{false};
    std::thread quitter([&] { std::this_thread::sleep_for(30ms); load_cancelled.store(true); });
    static_cast<void>(eawr::viewer::galactic::join_forwarding_cancel(running->result, *running->cancelled, &load_cancelled));
    quitter.join();
    expect(worker.cancelled.size() == 1, "the joined job saw the load's cancel");
}

void an_uncancelled_join_returns_the_result() {
    Worker worker;
    Preparation preparation(worker.prepare(), 0ms);
    preparation.offer(Request{"a"});
    worker.wait_started(1);
    auto running = preparation.take_running({"a"});
    if (!running) { expect(false, "the running job is handed over"); return; }
    const std::atomic<bool> load_cancelled{false};
    std::thread opener([&] { std::this_thread::sleep_for(30ms); worker.set_open(true); });
    const auto result = eawr::viewer::galactic::join_forwarding_cancel(running->result, *running->cancelled, &load_cancelled);
    opener.join();
    expect(result == "a prepared", "the join returns the result");
    expect(worker.cancelled.empty(), "nothing cancelled the job");
}

// A multiplayer lobby's kept preparation: the choices can change after it was built, and it can finish after the room
// was left. Neither is ever given out.
void a_stale_held_result_is_never_taken() {
    eawr::viewer::galactic::HeldPreparation<Request, std::string> held;
    // Built for "a"; the lobby changed to "b" before Start and no newer preparation ran.
    const auto first = held.begin();
    held.keep(first, {"a"}, "a prepared");
    expect(!held.take({"b"}).has_value(), "a result for other choices is not taken");
    expect(!held.take({"a"}).has_value(), "and nothing is kept after a take");
    // Built for the current choices: taken once.
    const auto second = held.begin();
    held.keep(second, {"b"}, "b prepared");
    expect(held.take({"b"}) == "b prepared", "the matching result is taken");
    expect(!held.take({"b"}).has_value(), "only once");
    // A preparation still running when the room is left keeps nothing.
    const auto left = held.begin();
    held.drop();
    held.keep(left, {"a"}, "a prepared");
    expect(!held.take({"a"}).has_value(), "a result finishing after the drop is not kept");
    // A newer preparation releases the older result at once.
    held.keep(held.begin(), {"a"}, "a prepared");
    static_cast<void>(held.begin());
    expect(!held.take({"a"}).has_value(), "a newer preparation releases the previous result");
}

// The skirmish preparation's shape (prepare_skirmish_head): its own work, and beside it a job that reads the prepared
// tables and may outlive it once the battle has taken it.
struct Prepared {
    std::shared_ptr<const std::string> tables;
    std::shared_ptr<eawr::viewer::AheadJob<std::string>> effects;
};
struct EffectsWork {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> started, stopped;
    bool tables_open{}, open{};
    int running{}, most_running{};

    std::string make(const std::string& tables, eawr::viewer::AheadControl& control) {
        std::unique_lock lock(mutex);
        started.push_back(tables);
        most_running = std::max(most_running, ++running);
        changed.notify_all();
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        const auto wait = [&](const bool& gate) {
            while (!gate && !control.stopped() && std::chrono::steady_clock::now() < deadline) changed.wait_for(lock, 1ms);
        };
        wait(tables_open);
        auto made = tables + " effects"; // the last read of the owner's tables
        lock.unlock();
        control.inputs_read();
        lock.lock();
        wait(open);
        if (control.stopped()) stopped.push_back(made);
        --running;
        changed.notify_all();
        return made;
    }
    void set(bool EffectsWork::* gate) {
        const std::lock_guard lock(mutex);
        this->*gate = true;
        changed.notify_all();
    }
    [[nodiscard]] bool wait_started(const std::size_t count) {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, 20s, [&] { return started.size() >= count; });
    }
};
using EffectsPreparation = eawr::viewer::galactic::EarlyPreparation<Request, std::shared_ptr<Prepared>>;

EffectsPreparation::Prepare prepare_with_effects(EffectsWork& work, const std::shared_ptr<std::atomic<bool>>& started) {
    return [&work, started](const Request& request, const std::atomic<bool>& stop) -> std::optional<std::shared_ptr<Prepared>> {
        auto prepared = std::make_shared<Prepared>();
        prepared->tables = std::make_shared<const std::string>(request.name + " tables");
        prepared->effects = std::make_shared<eawr::viewer::AheadJob<std::string>>(
            [&work, tables = prepared->tables](eawr::viewer::AheadControl& control) { return work.make(*tables, control); });
        if (!eawr::viewer::finish_or_hand_over(*prepared->effects, stop, started.get())) return std::nullopt;
        return prepared;
    };
}

void a_changed_setup_stops_the_effects_and_starts_them_again() {
    EffectsWork work;
    const auto started = std::make_shared<std::atomic<bool>>(false);
    EffectsPreparation preparation(prepare_with_effects(work, started), 0ms);
    preparation.offer(Request{"a"});
    expect(work.wait_started(1), "the first setup's effects run");
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    for (bool second = false; !second && std::chrono::steady_clock::now() < deadline; std::this_thread::sleep_for(1ms)) {
        preparation.offer(Request{"b"}); // the player changed the setup; never waits
        const std::lock_guard lock(work.mutex);
        second = work.started.size() >= 2;
    }
    work.set(&EffectsWork::tables_open);
    work.set(&EffectsWork::open);
    expect(!preparation.take({"a"}).has_value(), "the old setup's preparation is never given out");
    // That take was for another setup: it dropped "b" too, as Start with other choices does.
    preparation.wait_idle();
    preparation.offer(Request{"b"});
    const auto prepared = preparation.take({"b"});
    expect(prepared.has_value(), "the shown setup is prepared");
    if (!prepared) return;
    expect((*prepared)->effects->done() && (*prepared)->effects->take() == "b tables effects", "with its own effects");
    expect(!work.stopped.empty() && work.stopped.front() == "a tables effects", "the old effects were stopped while they ran");
    expect(work.most_running == 1, "never two effects jobs at once");
}

void start_takes_over_effects_that_still_run() {
    EffectsWork work;
    const auto started = std::make_shared<std::atomic<bool>>(false);
    EffectsPreparation preparation(prepare_with_effects(work, started), 0ms);
    preparation.offer(Request{"a"});
    expect(work.wait_started(1), "the effects run");
    auto running = preparation.take_running({"a"});
    expect(running.has_value(), "the running preparation is handed over");
    if (!running) return;
    started->store(true);
    std::atomic<bool> load_cancelled{false};
    const auto joined = eawr::viewer::galactic::join_forwarding_cancel(running->result, *running->cancelled, &load_cancelled);
    expect(joined.has_value(), "the battle gets the preparation");
    if (!joined) return;
    auto& prepared = **joined;
    expect(!prepared.effects->done(), "without waiting for the effects");
    expect(!prepared.effects->inputs_read(), "which still read the tables");
    const std::weak_ptr<const std::string> inputs = prepared.tables;
    auto session = std::move(prepared.tables);
    const auto effects = std::move(prepared.effects);
    expect(*session == "a tables" && !effects->inputs_read(), "session uses its tables before effects release them");
    session.reset();
    expect(!inputs.expired(), "the job alone keeps its inputs alive");
    work.set(&EffectsWork::tables_open);
    expect(eawr::viewer::wait_inputs_read(*effects, load_cancelled), "effects finish reading the original tables");
    expect(!effects->done(), "the effects still run in the battle's hands");
    work.set(&EffectsWork::open);
    expect(effects->done(20s), "and end there");
    expect(effects->take() == "a tables effects", "with the result a waiting Start would have got");
    expect(inputs.expired(), "joined work releases its inputs");
    expect(work.stopped.empty(), "nothing stopped them");
}

void a_dropped_battle_stops_the_effects_it_took() {
    EffectsWork work;
    const auto started = std::make_shared<std::atomic<bool>>(true);
    EffectsPreparation preparation(prepare_with_effects(work, started), 0ms);
    preparation.offer(Request{"a"});
    auto prepared = preparation.take({"a"});
    expect(prepared.has_value(), "the battle has the preparation");
    if (!prepared) return;
    expect(work.wait_started(1), "its effects run");
    const std::atomic<bool> load_cancelled{true};
    expect(!eawr::viewer::wait_inputs_read(*(*prepared)->effects, load_cancelled), "a cancelled load does not wait for the tables");
    expect((*prepared)->effects->done(20s), "the effects end");
    expect(!(*prepared)->effects->take().has_value(), "a stopped job gives nothing out");
}

void failed_work_throws_at_take() {
    eawr::viewer::AheadJob<std::string> job([](eawr::viewer::AheadControl&) -> std::string { throw std::runtime_error("no"); });
    expect(job.inputs_read(20s) && job.done(20s), "failed work has ended and reads nothing");
    bool thrown{};
    try {
        static_cast<void>(job.take());
    } catch (const std::runtime_error&) {
        thrown = true;
    }
    expect(thrown, "its error reaches the owner");
}
} // namespace

int main() {
    a_changed_setup_stops_the_effects_and_starts_them_again();
    start_takes_over_effects_that_still_run();
    a_dropped_battle_stops_the_effects_it_took();
    failed_work_throws_at_take();
    a_stale_held_result_is_never_taken();
    matching_take_waits_for_the_result();
    mismatched_take_does_not_wait();
    changed_back_and_forth_prepares_again();
    next_job_waits_for_a_dropped_one();
    release_cancels_a_running_job();
    a_passing_highlight_keeps_the_job();
    a_cancelled_load_stops_the_joined_job();
    an_uncancelled_join_returns_the_result();
    return failures == 0 ? 0 : 1;
}
