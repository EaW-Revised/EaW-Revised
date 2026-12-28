// Ends in the way its second argument names, with the viewer's Linux crash handler installed (#1843).
#include "crash_handler.hpp"

#include <csignal>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>

namespace {
int* volatile fault_target = nullptr;
[[gnu::noinline]] void fault_inner() { *fault_target = 1; }
[[gnu::noinline]] void fault_middle() { fault_inner(); fault_target = nullptr; }
[[gnu::noinline]] void fault_outer() { fault_middle(); fault_target = nullptr; }

void (*volatile null_function)() = nullptr;
[[gnu::noinline]] void calls_null() { null_function(); fault_target = nullptr; }

volatile int depth_limit = 1 << 30;
[[gnu::noinline]] int overflow(int depth) { // NOLINT(misc-no-recursion)
    volatile char room[4096];
    room[0] = static_cast<char>(depth);
    return depth < depth_limit ? overflow(depth + 1) + room[0] : 0;
}

// Stands for the engine's own crash handler, which is there before ours.
void engine_handler(int) {
    static_cast<void>(!write(STDOUT_FILENO, "engine handler ran\n", 19));
    _exit(77);
}
}

int main(int argc, char** argv) {
    using namespace eawr::presentation::godot_backend;
    if (argc != 3) return 2;
    const std::string_view mode = argv[2];
    if (mode == "long-path") return install_crash_handler(std::string(8192, 'x').c_str(), "probe") ? 4 : 0;
    if (mode == "engine") std::signal(SIGSEGV, engine_handler);
    if (!install_crash_handler(argv[1], "0.1.0+crash probe")) return 3;
    if (mode == "fault" || mode == "engine") fault_outer();
    if (mode == "null-call") calls_null();
    if (mode == "test-crash") deliberate_test_crash();
    if (mode == "exception") throw std::runtime_error("probe");
    if (mode == "overflow") return overflow(0);
    if (mode == "thread") std::thread(fault_outer).join();
    if (mode == "many") {
        std::thread threads[8];
        for (auto& thread : threads) thread = std::thread(fault_outer);
        for (auto& thread : threads) thread.join();
    }
    if (mode == "uninstalled") { uninstall_crash_handler(); fault_outer(); }
    uninstall_crash_handler();
    return 0;
}
