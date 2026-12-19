// Legacy #10461: the stop-token thread types the Apple viewer builds use when Apple's C++ library has no std::jthread.
// The portable versions are tested on every platform (not only where they are selected), so a Windows or Linux run
// proves the code the Apple build compiles in.
#include "../support/check.hpp"
#include "eawr/core/stop_thread.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace {

eawr::testing::Checker checker;
void expect(const bool condition, const char* const message) { checker.check(condition, message, std::cerr); }

using namespace std::chrono_literals;
namespace portable = eawr::core::portable;

bool wait_for_flag(const std::atomic<bool>& flag, const std::chrono::milliseconds limit) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!flag.load() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(2ms);
    return flag.load();
}

void source_and_token() {
    portable::stop_token none;
    expect(!none.stop_possible() && !none.stop_requested(), "a default token has no stop state");
    portable::stop_source source;
    const auto token = source.get_token();
    const auto copy = token;
    expect(source.stop_possible() && token.stop_possible(), "a source and its token can stop");
    expect(!token.stop_requested() && !source.stop_requested(), "nothing is requested at first");
    expect(source.request_stop(), "the first request reports it made the change");
    expect(!source.request_stop(), "a second request reports no change");
    expect(token.stop_requested() && copy.stop_requested() && source.stop_requested(), "every token of the source sees the request");
    expect(token == copy && token != none, "tokens compare by their stop state");
    portable::stop_source empty(portable::nostopstate);
    expect(!empty.stop_possible() && !empty.request_stop() && !empty.get_token().stop_possible(), "a source without state does nothing");
}

void thread_gets_its_token_and_stops() {
    std::atomic<bool> running{false};
    std::atomic<bool> left{false};
    portable::jthread worker([&](portable::stop_token stop) {
        running = true;
        while (!stop.stop_requested()) std::this_thread::sleep_for(1ms);
        left = true;
    });
    expect(worker.joinable(), "a started thread is joinable");
    expect(wait_for_flag(running, 5s), "the thread runs");
    expect(worker.get_stop_token().stop_possible() && !worker.get_stop_token().stop_requested(), "its token is live");
    expect(worker.request_stop(), "request_stop reports the change");
    worker.join();
    expect(left.load(), "the thread saw the stop request");
    expect(!worker.joinable(), "a joined thread is not joinable");
}

void thread_without_token_parameter() {
    std::atomic<int> ran{0};
    {
        portable::jthread worker([&ran] { ++ran; });
        worker.join();
    }
    expect(ran.load() == 1, "a callable without a stop_token parameter runs once");
    int mutated = 0;
    portable::jthread owner([value = 41, &mutated]() mutable { ++value; mutated = value; });
    owner.join();
    expect(mutated == 42, "a mutable callable runs on its own copy");
}

void destructor_stops_and_joins() {
    std::atomic<bool> left{false};
    {
        portable::jthread worker([&](portable::stop_token stop) {
            while (!stop.stop_requested()) std::this_thread::sleep_for(1ms);
            std::this_thread::sleep_for(20ms);
            left = true;
        });
        std::this_thread::sleep_for(10ms);
    }
    expect(left.load(), "the destructor requests stop and waits for the thread");
}

void move_and_assign() {
    std::atomic<int> first_left{0};
    std::atomic<int> second_left{0};
    portable::jthread slot;
    expect(!slot.joinable() && !slot.get_stop_token().stop_possible(), "a default thread owns nothing");
    slot = portable::jthread([&](portable::stop_token stop) { while (!stop.stop_requested()) std::this_thread::sleep_for(1ms); ++first_left; });
    portable::jthread moved(std::move(slot));
    expect(!slot.joinable() && moved.joinable(), "a move hands the thread over");
    moved = portable::jthread([&](portable::stop_token stop) { while (!stop.stop_requested()) std::this_thread::sleep_for(1ms); ++second_left; });
    expect(first_left.load() == 1, "assigning over a running thread stops and joins it first");
    expect(second_left.load() == 0, "the new thread keeps running");
    std::vector<portable::jthread> pool;
    for (int i = 0; i < 3; ++i) pool.emplace_back([&](portable::stop_token stop) { while (!stop.stop_requested()) std::this_thread::sleep_for(1ms); ++second_left; });
    pool.clear();
    moved.request_stop();
    moved.join();
    expect(second_left.load() == 4, "a vector of threads stops and joins every thread");
}

void sleeps_release_the_lock_and_end_on_stop() {
    std::mutex mutex;
    std::atomic<bool> sleeping{false};
    std::atomic<bool> woke{false};
    portable::stop_source source;
    const auto started = std::chrono::steady_clock::now();
    std::thread sleeper([&] {
        std::unique_lock lock(mutex);
        sleeping = true;
        portable::sleep_for(lock, source.get_token(), 60s);
        woke = lock.owns_lock();
    });
    expect(wait_for_flag(sleeping, 5s), "the sleeper starts");
    {
        // The sleeper gave up its lock while it sleeps, so this does not wait a minute.
        std::unique_lock lock(mutex);
        expect(lock.owns_lock(), "a sleeping waiter does not hold the lock");
    }
    source.request_stop();
    sleeper.join();
    expect(woke.load(), "the sleeper holds its lock again after a stop");
    expect(std::chrono::steady_clock::now() - started < 30s, "a stop ends the sleep long before its deadline");
}

void sleeps_run_to_the_deadline_without_a_stop() {
    std::mutex mutex;
    std::unique_lock lock(mutex);
    portable::stop_source source;
    auto before = std::chrono::steady_clock::now();
    portable::sleep_for(lock, source.get_token(), 80ms);
    expect(std::chrono::steady_clock::now() - before >= 70ms, "no stop: the sleep takes its time");
    expect(lock.owns_lock(), "the lock is back after the deadline");
    before = std::chrono::steady_clock::now();
    portable::sleep_for(lock, portable::stop_token{}, 80ms);
    expect(std::chrono::steady_clock::now() - before >= 70ms && lock.owns_lock(), "a token without state just sleeps");
    source.request_stop();
    before = std::chrono::steady_clock::now();
    portable::sleep_for(lock, source.get_token(), 30s);
    expect(std::chrono::steady_clock::now() - before < 10s && lock.owns_lock(), "an already stopped token returns at once");
}

void thread_sleep_wakes_on_destruction() {
    std::mutex mutex;
    std::atomic<bool> sleeping{false};
    const auto started = std::chrono::steady_clock::now();
    {
        portable::jthread worker([&](portable::stop_token stop) {
            std::unique_lock lock(mutex);
            while (!stop.stop_requested()) { sleeping = true; portable::sleep_for(lock, stop, 60s); }
        });
        expect(wait_for_flag(sleeping, 5s), "the worker sleeps");
    }
    expect(std::chrono::steady_clock::now() - started < 30s, "destroying the thread wakes its sleep");
}

void selected_types_work() {
    // The names src/ uses, whichever implementation this platform selects.
    std::atomic<bool> left{false};
    {
        eawr::core::jthread worker([&](eawr::core::stop_token stop) {
            std::mutex mutex;
            std::unique_lock lock(mutex);
            while (!stop.stop_requested()) eawr::core::sleep_for(lock, stop, 60s);
            left = true;
        });
        std::this_thread::sleep_for(20ms);
    }
    expect(left.load(), "eawr::core::jthread and sleep_for stop on destruction");
}

} // namespace

int main() {
    source_and_token();
    thread_gets_its_token_and_stops();
    thread_without_token_parameter();
    destructor_stops_and_joins();
    move_and_assign();
    sleeps_release_the_lock_and_end_on_stop();
    sleeps_run_to_the_deadline_without_a_stop();
    thread_sleep_wakes_on_destruction();
    selected_types_work();
    return checker.finish();
}
