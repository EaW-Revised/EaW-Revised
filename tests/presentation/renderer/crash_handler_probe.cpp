#include "crash_handler.hpp"
#include "crash_log_path.hpp"
#include "eawr/core/exit_watchdog.hpp"
#include <windows.h>
#include <dbghelp.h>

#include <chrono>
#include <cstdio>
#include <thread>

namespace {
// #10112: the engine's Windows build wraps main() in __try with its own crash handler as the filter. That handler walks
// the stack with StackWalk64 on the exception's own context record (so the record ends up at the bottom of the stack),
// closes the process's symbol session and passes the exception on; ours only runs after it.
LONG engine_filter(EXCEPTION_POINTERS* pointers) noexcept {
    const HANDLE process = GetCurrentProcess();
    // The engine gives up here when a session is already open; either way it must leave ours able to walk.
    if (!SymInitialize(process, nullptr, FALSE)) SymCleanup(process);
    SymInitialize(process, nullptr, TRUE);
#if defined(_M_X64) || defined(__x86_64__)
    CONTEXT* context = pointers->ContextRecord;
    STACKFRAME64 frame{};
    frame.AddrPC = {context->Rip, 0, AddrModeFlat};
    frame.AddrStack = {context->Rsp, 0, AddrModeFlat};
    frame.AddrFrame = {context->Rbp, 0, AddrModeFlat};
    for (unsigned n = 0; n < 256; ++n) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, GetCurrentThread(), &frame, context, nullptr,
                SymFunctionTableAccess64, SymGetModuleBase64, nullptr) || !frame.AddrReturn.Offset) break;
    }
#endif
    SymCleanup(process);
    return EXCEPTION_CONTINUE_SEARCH;
}

int* volatile fault_target = nullptr;
__declspec(noinline) void fault_inner() { *fault_target = 1; }
__declspec(noinline) void fault_middle() { fault_inner(); fault_target = nullptr; }
__declspec(noinline) void fault_outer() { fault_middle(); fault_target = nullptr; }

int crash_under_engine_handler() {
    __try {
        fault_outer();
    } __except (engine_filter(GetExceptionInformation())) {
        return 1;
    }
    return 6;
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 1 && argc != 3) return 2;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    using namespace eawr::presentation::godot_backend;
    constexpr std::string_view fallback = "user://logs/godot.log";
    if (select_crash_log_path(fallback, "--eawr-test-crash") != fallback
        || select_crash_log_path(fallback, "--eawr-log-file=") != fallback
        || select_crash_log_path(fallback, "--eawr-log-file=C:/Player Logs/viewer.log") != "C:/Player Logs/viewer.log") return 5;
    if (argc == 1) {
        bool argument_read = false;
        const auto selected = resolve_crash_log_path(fallback, 0, [&](std::size_t) {
            argument_read = true;
            return std::string("--eawr-log-file=unexpected");
        });
        if (selected != fallback || argument_read) return 5;
        // The engine supplies its globalized default; no custom user argument
        // is present in this subprocess. The fixture supplies that native path.
        static wchar_t default_log[32768]{};
        const DWORD length = GetEnvironmentVariableW(L"EAWR_CRASH_PROBE_DEFAULT_LOG", default_log, 32768);
        if (!length || length >= 32768) return 2;
        if (!install_crash_handler(default_log, "0.1.0+crash-probe")) return 3;
        deliberate_test_crash();
        return 6;
    }
    if (argv[2][0] == L'l') {
        static wchar_t oversized[32768];
        for (auto& value : oversized) value = L'x';
        return install_crash_handler(oversized, "probe") ? 4 : 0;
    }
    if (lstrcmpW(argv[2], L"hang") == 0) {
        // #10067: a quit that never ends. The main thread joins a thread that waits on an event nobody sets.
        if (!install_crash_handler(argv[1], "0.1.0+crash-probe")) return 3;
        static HANDLE never = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread stuck([] { WaitForSingleObject(never, INFINITE); });
        std::printf("main %#lx stuck %#lx\n", GetCurrentThreadId(), GetThreadId(stuck.native_handle()));
        std::fflush(stdout);
        eawr::core::ExitWatchdog::arm(std::chrono::seconds(2),
            [] { end_hung_exit(7, "probe: joining the stuck thread"); },
            std::chrono::seconds(20), [] { end_process_now(9); });
        stuck.join();
        return 6;
    }
    if (lstrcmpW(argv[2], L"engine") == 0) {
        if (!install_crash_handler(argv[1], "0.1.0+crash-probe")) return 3;
        return crash_under_engine_handler();
    }
    static char maximum_build[256]{};
    for (unsigned index = 0; index < sizeof(maximum_build) - 1; ++index) maximum_build[index] = 'b';
    const bool maximum = argv[2][0] == L'm';
    if (!install_crash_handler(argv[1], maximum ? maximum_build : "0.1.0+crash-probe")) return 3;
    if (argv[2][0] == L'c' || maximum) deliberate_test_crash();
    uninstall_crash_handler();
    return 0;
}
