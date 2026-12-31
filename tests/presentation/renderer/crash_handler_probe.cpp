#include "crash_handler.hpp"
#include "crash_log_path.hpp"
#include "eawr/core/exit_watchdog.hpp"
#include "crash_writer.hpp"
#include <windows.h>
#include <dbghelp.h>

#include <chrono>
#include <cstdio>
#include <thread>

// The probe has no launcher. Give a second copy the same mapping and two events as the viewer.
namespace eawr::crash {
namespace {
Channel channel;
HANDLE mapping{};
bool attempted{}, refuse_start{};
ULONGLONG startup_begin{};
const wchar_t* child_mode = L"writer";
}
Channel start_writer(ULONGLONG) noexcept {
    startup_begin = GetTickCount64();
    attempted = true;
    if (refuse_start) return {};
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, sizeof(Request), nullptr);
    channel.request = CreateEventW(&inherit, FALSE, FALSE, nullptr);
    channel.ready = CreateEventW(&inherit, FALSE, FALSE, nullptr);
    if (!mapping || !channel.request || !channel.ready) return {};
    channel.shared = static_cast<Request*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Request)));
    static wchar_t program[path_capacity];
    const DWORD length = GetModuleFileNameW(nullptr, program, path_capacity);
    wchar_t command[160]{};
    if (!channel.shared || !length || length >= path_capacity
        || FAILED(StringCchPrintfW(command, 160, L"probe %ls %llu %llu %llu", child_mode,
            reinterpret_cast<ULONG64>(mapping), reinterpret_cast<ULONG64>(channel.request), reinterpret_cast<ULONG64>(channel.ready)))) return {};
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    // Spend part of the shared startup budget before the readiness wait.
    if (lstrcmpW(child_mode, L"silent") == 0) Sleep(1250);
    if (!CreateProcessW(program, command, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child)) return {};
    CloseHandle(child.hThread);
    channel.child = child.hProcess;
    return channel;
}
void stop_writer() noexcept {
    if (channel.child) {
        if (lstrcmpW(child_mode, L"early") == 0 || lstrcmpW(child_mode, L"silent") == 0) {
            std::printf("startup_ms %llu\n", GetTickCount64() - startup_begin);
            std::fflush(stdout);
        }
        TerminateProcess(channel.child, 0);
        CloseHandle(channel.child);
    }
    if (channel.shared) UnmapViewOfFile(channel.shared);
    if (channel.request) CloseHandle(channel.request);
    if (channel.ready) CloseHandle(channel.ready);
    if (mapping) CloseHandle(mapping);
    mapping = nullptr;
    channel = {};
}
} // namespace eawr::crash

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

// Stand in for DbgHelp only in a child probe. Suspend the faulting probe thread
// so its own 20-second wait cannot rescue a broken helper deadline or filter.
bool stall_dump{};
BOOL WINAPI interrupted_dump(HANDLE process, DWORD pid, HANDLE file, MINIDUMP_TYPE,
                             PMINIDUMP_EXCEPTION_INFORMATION fault, PMINIDUMP_USER_STREAM_INFORMATION,
                             PMINIDUMP_CALLBACK_INFORMATION) {
    if (!fault || pid != GetProcessId(process)) return FALSE;
    HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_QUERY_LIMITED_INFORMATION, FALSE, fault->ThreadId);
    if (!thread) return FALSE;
    const bool suspended = GetProcessIdOfThread(thread) == pid && SuspendThread(thread) != static_cast<DWORD>(-1);
    CloseHandle(thread);
    if (!suspended) return FALSE;
    eawr::crash::write_bytes(file, stall_dump ? "stall" : "fault", 5);
    FlushFileBuffers(file);
    if (stall_dump) Sleep(INFINITE);
    else fault_inner();
    return FALSE;
}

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
    if (argc == 5 && (lstrcmpW(argv[1], L"stall") == 0 || lstrcmpW(argv[1], L"fault") == 0)) {
        stall_dump = lstrcmpW(argv[1], L"stall") == 0;
        auto functions = eawr::crash::load_debug_functions();
        functions.write_dump = interrupted_dump;
        return eawr::crash::serve(argv[2], argv[3], argv[4], &functions);
    }
    if (argc == 5 && lstrcmpW(argv[1], L"early") == 0) return 2;
    if (argc == 5 && lstrcmpW(argv[1], L"silent") == 0) {
        Sleep(10000); // Never signal readiness. The parent should stop us first.
        return 2;
    }
    if (argc == 5 && lstrcmpW(argv[1], L"refuse") == 0) {
        // Complete startup, then reject the request without signalling acceptance.
        if (!SetEvent(reinterpret_cast<HANDLE>(_wcstoui64(argv[4], nullptr, 10)))) return 3;
        WaitForSingleObject(reinterpret_cast<HANDLE>(_wcstoui64(argv[3], nullptr, 10)), 30000);
        return 2;
    }
    if (argc == 5 && lstrcmpW(argv[1], L"writer") == 0) return eawr::crash::serve(argv[2], argv[3], argv[4]);
    if (argc == 2 && lstrcmpW(argv[1], L"--writer-build") == 0) {
        std::puts(EAWR_CRASH_WRITER_DEFAULT_PROCESS ? "process" : "inside");
        return 0;
    }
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
    if (lstrcmpW(argv[2], L"heap") == 0) {
        if (!install_crash_handler(argv[1], "0.1.0+crash-probe")) return 3;
        static HANDLE locked = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!locked) return 7;
        std::thread owner([] {
            if (!HeapLock(GetProcessHeap())) TerminateProcess(GetCurrentProcess(), 8);
            SetEvent(locked);
            Sleep(INFINITE);
        });
        WaitForSingleObject(locked, INFINITE);
        fault_outer();
        owner.join();
        return 6;
    }
    if (lstrcmpW(argv[2], L"engine") == 0) {
        if (!install_crash_handler(argv[1], "0.1.0+crash-probe")) return 3;
        return crash_under_engine_handler();
    }
    const bool startup_failure = lstrcmpW(argv[2], L"early") == 0 || lstrcmpW(argv[2], L"silent") == 0;
    if (startup_failure || lstrcmpW(argv[2], L"gone") == 0 || lstrcmpW(argv[2], L"refuse") == 0
        || lstrcmpW(argv[2], L"stall") == 0 || lstrcmpW(argv[2], L"fault") == 0) {
        const bool gone = lstrcmpW(argv[2], L"gone") == 0;
        if (!gone) eawr::crash::child_mode = argv[2];
        if (!install_crash_handler(argv[1], "0.1.0+crash-probe")) return 3;
        if (std::string_view(crash_writer_name()) != (startup_failure ? "inside" : "process")) return 7;
        if (gone) {
            const HANDLE child = eawr::crash::channel.child;
            if (!TerminateProcess(child, 1) || WaitForSingleObject(child, 3000) != WAIT_OBJECT_0) return 8;
        }
        deliberate_test_crash();
        return 6;
    }
    eawr::crash::refuse_start = lstrcmpW(argv[2], L"fallback") == 0;
    static char maximum_build[256]{};
    for (unsigned index = 0; index < sizeof(maximum_build) - 1; ++index) maximum_build[index] = 'b';
    const bool maximum = argv[2][0] == L'm';
    if (!install_crash_handler(argv[1], maximum ? maximum_build : "0.1.0+crash-probe")) return 3;
    if (argv[2][0] == L'c' || maximum || eawr::crash::refuse_start) deliberate_test_crash();
    std::printf("%s %d\n", crash_writer_name(), static_cast<int>(eawr::crash::attempted));
    uninstall_crash_handler();
    return 0;
}
