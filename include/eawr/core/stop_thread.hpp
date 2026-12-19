#pragma once
// Stop-token threads that also build on Apple's C++ library (legacy #10461). Apple's libc++ has no std::jthread,
// std::stop_token or the stop-aware condition_variable_any waits unless the experimental library is switched on, and
// the Apple viewer extension is built with the SDK's own compiler. `eawr::core::jthread`, `stop_token` and
// `stop_source` are the std types wherever the standard library has them (Windows, Linux, and the macOS root build
// with -fexperimental-library), so those builds are unchanged. Only a libc++ without the experimental library uses
// the `portable` versions below: std::thread, an atomic stop flag and a wake-up list for the sleeping waits.
//
// What the `portable` types promise is what src/ uses: a jthread started from a callable that may take a stop_token,
// request_stop/join/joinable/get_stop_token, a destructor and a move assignment that stop and join, and a sleep that
// gives up its lock and ends at the deadline or the moment stop is requested (`sleep_until` / `sleep_for`).
// There is no stop_callback and no cv.wait(lock, stop, pred): wait on a predicate that reads stop_requested() and
// notify after request_stop(), or sleep with the helpers here.
#include <version>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

// The portable types are chosen only for a libc++ that has the experimental library off (Apple's SDK compiler), or
// when a test forces them. -fexperimental-library defines _LIBCPP_ENABLE_EXPERIMENTAL.
#if defined(EAWR_FORCE_PORTABLE_STOP) || (defined(_LIBCPP_VERSION) && !defined(_LIBCPP_ENABLE_EXPERIMENTAL))
#define EAWR_CORE_PORTABLE_STOP 1
#else
#define EAWR_CORE_PORTABLE_STOP 0
#include <stop_token>
#endif

namespace eawr::core::portable {

struct nostopstate_t { explicit nostopstate_t() = default; };
inline constexpr nostopstate_t nostopstate{};

class stop_token;

namespace detail {

// One sleeping wait. The notifier sets `signalled` under `mutex`, so a stop that lands between the waiter's check and
// its sleep is never lost.
struct StopWaiter {
    std::mutex mutex;
    std::condition_variable wake;
    bool signalled{};
};

struct StopState {
    std::atomic<bool> requested{false};
    std::mutex mutex; // guards waiters; a waiter's own mutex is only ever taken inside it, never the other way round
    std::vector<StopWaiter*> waiters;

    bool request() {
        if (requested.exchange(true)) return false;
        const std::lock_guard lock(mutex);
        for (StopWaiter* const waiter : waiters) {
            { const std::lock_guard held(waiter->mutex); waiter->signalled = true; }
            waiter->wake.notify_all();
        }
        return true;
    }
};

struct StopAccess;

} // namespace detail

class stop_token {
public:
    stop_token() noexcept = default;
    [[nodiscard]] bool stop_requested() const noexcept { return state_ && state_->requested.load(); }
    [[nodiscard]] bool stop_possible() const noexcept { return state_ != nullptr; }
    void swap(stop_token& other) noexcept { state_.swap(other.state_); }
    friend bool operator==(const stop_token& a, const stop_token& b) noexcept { return a.state_ == b.state_; }
    friend bool operator!=(const stop_token& a, const stop_token& b) noexcept { return a.state_ != b.state_; }

private:
    friend class stop_source;
    friend struct detail::StopAccess;
    explicit stop_token(std::shared_ptr<detail::StopState> state) noexcept : state_(std::move(state)) {}
    std::shared_ptr<detail::StopState> state_;
};

class stop_source {
public:
    stop_source() : state_(std::make_shared<detail::StopState>()) {}
    explicit stop_source(nostopstate_t) noexcept {}
    bool request_stop() noexcept { return state_ && state_->request(); }
    [[nodiscard]] bool stop_requested() const noexcept { return state_ && state_->requested.load(); }
    [[nodiscard]] bool stop_possible() const noexcept { return state_ != nullptr; }
    [[nodiscard]] stop_token get_token() const noexcept { return stop_token(state_); }
    void swap(stop_source& other) noexcept { state_.swap(other.state_); }
    friend bool operator==(const stop_source& a, const stop_source& b) noexcept { return a.state_ == b.state_; }
    friend bool operator!=(const stop_source& a, const stop_source& b) noexcept { return a.state_ != b.state_; }

private:
    std::shared_ptr<detail::StopState> state_;
};

namespace detail {
struct StopAccess {
    static const std::shared_ptr<StopState>& state(const stop_token& token) noexcept { return token.state_; }
};
} // namespace detail

class jthread {
public:
    using id = std::thread::id;

    jthread() noexcept : source_(nostopstate) {}
    template<class F, class = std::enable_if_t<!std::is_same_v<std::decay_t<F>, jthread>>>
    explicit jthread(F&& callable) : source_(), thread_(launch(std::forward<F>(callable), source_.get_token())) {}
    jthread(const jthread&) = delete;
    jthread& operator=(const jthread&) = delete;
    jthread(jthread&& other) noexcept : source_(std::move(other.source_)), thread_(std::move(other.thread_)) {
        other.source_ = stop_source(nostopstate);
    }
    jthread& operator=(jthread&& other) noexcept {
        if (this != &other) {
            stop_and_join();
            source_ = std::move(other.source_);
            thread_ = std::move(other.thread_);
            other.source_ = stop_source(nostopstate);
        }
        return *this;
    }
    ~jthread() { stop_and_join(); }

    [[nodiscard]] bool joinable() const noexcept { return thread_.joinable(); }
    void join() { thread_.join(); }
    void detach() { thread_.detach(); }
    [[nodiscard]] id get_id() const noexcept { return thread_.get_id(); }
    bool request_stop() noexcept { return source_.request_stop(); }
    [[nodiscard]] stop_source get_stop_source() const noexcept { return source_; }
    [[nodiscard]] stop_token get_stop_token() const noexcept { return source_.get_token(); }
    void swap(jthread& other) noexcept { source_.swap(other.source_); thread_.swap(other.thread_); }

private:
    // Like std::jthread: a callable that takes a stop_token gets the thread's token, any other one runs as it is.
    template<class F>
    static std::thread launch(F&& callable, stop_token own) {
        return std::thread([fn = std::decay_t<F>(std::forward<F>(callable)), own = std::move(own)]() mutable {
            if constexpr (std::is_invocable_v<std::decay_t<F>&, stop_token>) fn(own);
            else fn();
        });
    }
    void stop_and_join() {
        if (thread_.joinable()) { source_.request_stop(); thread_.join(); }
    }

    stop_source source_;
    std::thread thread_;
};

// Gives up `lock`, sleeps until `until` or until stop is requested, and takes `lock` again. Nobody else wakes it: it
// stands for condition_variable_any::wait_until(lock, stop, until, [] { return false; }).
template<class Lock, class Clock, class Duration>
void sleep_until(Lock& lock, const stop_token& stop, const std::chrono::time_point<Clock, Duration>& until) {
    const std::shared_ptr<detail::StopState>& state = detail::StopAccess::state(stop);
    if (!state) {
        lock.unlock();
        std::this_thread::sleep_until(until);
        lock.lock();
        return;
    }
    detail::StopWaiter waiter;
    { const std::lock_guard registry(state->mutex); state->waiters.push_back(&waiter); }
    lock.unlock();
    {
        std::unique_lock held(waiter.mutex);
        waiter.wake.wait_until(held, until, [&] { return waiter.signalled || state->requested.load(); });
    }
    {
        const std::lock_guard registry(state->mutex);
        for (auto it = state->waiters.begin(); it != state->waiters.end(); ++it) {
            if (*it == &waiter) { state->waiters.erase(it); break; }
        }
    }
    lock.lock();
}

template<class Lock, class Rep, class Period>
void sleep_for(Lock& lock, const stop_token& stop, const std::chrono::duration<Rep, Period>& length) {
    sleep_until(lock, stop, std::chrono::steady_clock::now() + length);
}

} // namespace eawr::core::portable

namespace eawr::core {

#if EAWR_CORE_PORTABLE_STOP
using portable::jthread;
using portable::sleep_for;
using portable::sleep_until;
using portable::stop_source;
using portable::stop_token;
#else
using std::jthread;
using std::stop_source;
using std::stop_token;

template<class Lock, class Clock, class Duration>
void sleep_until(Lock& lock, const stop_token& stop, const std::chrono::time_point<Clock, Duration>& until) {
    std::condition_variable_any wake;
    static_cast<void>(wake.wait_until(lock, stop, until, [] { return false; }));
}

template<class Lock, class Rep, class Period>
void sleep_for(Lock& lock, const stop_token& stop, const std::chrono::duration<Rep, Period>& length) {
    sleep_until(lock, stop, std::chrono::steady_clock::now() + length);
}
#endif

} // namespace eawr::core
