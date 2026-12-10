#pragma once
// A bounded end for the process (#10067): once the quit has begun, the process must end. The countdown starts when
// the viewer's tree begins to exit; a teardown step that never returns (a joined thread, a blocked read) leaves the
// process "not responding" forever, so after the limit `on_expire` runs on this watchdog's own thread and ends the
// process. A second thread, started at the same time, runs `last_resort` after a grace period in case `on_expire`
// itself blocks on something the hung process holds. The state is process-lifetime and leaked on purpose: the watchdog
// threads may outlive every static.
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace eawr::core {

class ExitWatchdog {
public:
    using Action = void (*)();   // a plain function: the header stays light (no <functional>)
    // Starts the countdown. Returns false (and changes nothing) while a countdown is already running. `last_resort`,
    // when given, runs on its own thread `grace` after the limit unless the countdown was disarmed.
    static bool arm(const std::chrono::milliseconds limit, const Action on_expire,
                    const std::chrono::milliseconds grace = {}, const Action last_resort = nullptr) {
        State& s = state();
        std::uint64_t generation = 0;
        {
            std::lock_guard lock(s.mutex);
            if (s.armed) return false;
            s.armed = true;
            generation = ++s.generation;
        }
        try {
            if (last_resort) start(limit + grace, generation, last_resort);
            start(limit, generation, on_expire);
        } catch (...) {
            std::lock_guard lock(s.mutex);
            s.armed = false;   // no thread: the process simply goes on without the safety net
            ++s.generation;    // and a thread that did start returns without acting
            s.cv.notify_all();
            return false;
        }
        return true;
    }
    // Stops a running countdown (tests; the viewer lets the process end instead).
    static void disarm() {
        State& s = state();
        std::lock_guard lock(s.mutex);
        s.armed = false;
        ++s.generation;
        s.cv.notify_all();
    }
    [[nodiscard]] static bool fired() {
        State& s = state();
        std::lock_guard lock(s.mutex);
        return s.fired;
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable cv;
        bool armed = false;
        bool fired = false;
        std::uint64_t generation = 0;
    };
    static State& state() {
        static State* const instance = new State;
        return *instance;
    }
    static void start(const std::chrono::milliseconds after, const std::uint64_t generation, const Action action) {
        std::thread([after, generation, action] {
            State& st = state();
            std::unique_lock lock(st.mutex);
            if (st.cv.wait_for(lock, after, [&] { return st.generation != generation; })) return;   // disarmed
            st.fired = true;
            lock.unlock();
            if (action) action();
        }).detach();
    }
};

} // namespace eawr::core
