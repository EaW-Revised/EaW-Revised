#include "crash_handler.hpp"

#include <cstdlib>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "crash_writer.hpp"
#include <string_view>
#include <windows.h>
#include <strsafe.h>
#include <tlhelp32.h>
#include <wct.h>

namespace eawr::presentation::godot_backend {
namespace {
using namespace eawr::crash;
struct CrashState : Buffers {
    DWORD main_thread{};
    Channel writer{};
    HANDLE requested{}, finished{}, worker{};
    volatile LONG claimed{}, stopping{};
    LPTOP_LEVEL_EXCEPTION_FILTER previous{};
    void* first_chance{};
} state;

// #10112: the context of a fault as it was raised. The engine wraps main() in __try and its crash handler walks the
// stack on the exception's own context record before passing the exception on, so our filter receives the record rewound
// to the bottom of the stack. A vectored handler sees it before any such frame. One slot per thread and kind, so a C++
// exception thrown and caught while a fault is being handled does not replace the fault.
struct Raised {
    const void* address;
    DWORD code;
    CONTEXT context;
};
thread_local Raised raised[2];
constexpr DWORD cpp_exception_code = 0xE06D7363UL;
Raised& raised_slot(DWORD code) noexcept { return raised[code == cpp_exception_code ? 1 : 0]; }
LONG CALLBACK keep_raised_context(EXCEPTION_POINTERS* pointers) noexcept {
    const EXCEPTION_RECORD& record = *pointers->ExceptionRecord;
    // Codes without the severity bit are not faults (debugger prints, thread names).
    if (record.ExceptionCode & 0x80000000UL) {
        Raised& slot = raised_slot(record.ExceptionCode);
        slot.address = record.ExceptionAddress;
        slot.code = record.ExceptionCode;
        slot.context = *pointers->ContextRecord;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

bool use_process_writer() noexcept {
#if EAWR_CRASH_WRITER_DEFAULT_PROCESS
    char text[16]{};
    const DWORD length = GetEnvironmentVariableA("EAWR_CRASH_WRITER", text, static_cast<DWORD>(sizeof(text)));
    const std::string_view choice = length < sizeof(text) ? std::string_view(text, length) : std::string_view{};
    return choice != "inside";
#else
    // An inside-only build has no matching launcher role, even with an environment override.
    return false;
#endif
}

void start_process_writer() noexcept {
    const ULONGLONG deadline = GetTickCount64() + 3000;
    state.writer = start_writer(deadline);
    const HANDLE handles[]{state.writer.child, state.writer.ready};
    const HANDLE self = GetCurrentProcess();
    const DWORD access = PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_TERMINATE | PROCESS_DUP_HANDLE;
    if (state.writer.child && WaitForMultipleObjects(2, handles, FALSE, remaining_ms(deadline)) == WAIT_OBJECT_0 + 1
        && DuplicateHandle(self, self, state.writer.child, &state.process, access, FALSE, 0)) return;
    stop_writer();
    state.writer = {};
    state.process = nullptr;
}

// Only the process writer can enforce the deadline while DbgHelp suspends the viewer.
void request_report(DWORD code) noexcept {
    const ULONGLONG deadline = state.started + 20000;
    const auto& writer = state.writer;
    if (writer.child && WaitForSingleObject(writer.child, 0) == WAIT_TIMEOUT) {
        *writer.shared = static_cast<const Request&>(state);
        if (SetEvent(writer.request)) {
            const DWORD result = WaitForSingleObject(writer.child, remaining_ms(deadline));
            // Startup consumed the auto-reset ready event. The helper signals it again
            // only after validation. Never overwrite evidence from an accepted request.
            if (result != WAIT_OBJECT_0 || WaitForSingleObject(writer.ready, 0) == WAIT_OBJECT_0) {
                TerminateProcess(GetCurrentProcess(), code);
                return;
            }
        }
    }
    // Inside mode, a dead helper, or a request refused before the helper began writing.
    // The duplicated process handle is valid only in the helper.
    state.process = nullptr;
    SetEvent(state.requested);
    WaitForSingleObject(state.finished, remaining_ms(deadline));
}
// ---- #10067: the quit did not end -------------------------------------------------------------------------------------
const char* wait_object_name(int type) noexcept {
    constexpr const char* names[] = {"an object", "a critical section", "a SendMessage call", "a mutex", "an ALPC call",
        "a COM call", "a thread join/wait", "a process wait", "a thread", "COM activation", "an object", "socket I/O", "SMB I/O"};
    return names[type >= 0 && type < static_cast<int>(sizeof(names) / sizeof(names[0])) ? type : 0];
}
// One thread: where it started (a std::thread starts in the C runtime; the dump's stack names its work) and what
// Windows says it waits on, with the owner.
void describe_thread(Text& out, HWCT session, DWORD id) noexcept {
    using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    out.literal("thread "); out.hex(id);
    if (id == state.main_thread) out.literal(" (main)");
    out.literal(" start ");
    ULONG64 address{};
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto query = ntdll ? reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQueryInformationThread"))) : nullptr;
    if (HANDLE thread = OpenThread(THREAD_QUERY_INFORMATION, FALSE, id)) {
        // 9 = ThreadQuerySetWin32StartAddress.
        if (query && query(thread, 9, &address, sizeof(address), nullptr) < 0) address = 0;
        CloseHandle(thread);
    }
    if (address) frame(out, address);
    else out.literal("<unknown>\r\n");
    WAITCHAIN_NODE_INFO nodes[WCT_MAX_NODE_COUNT]{};
    DWORD count = WCT_MAX_NODE_COUNT;
    BOOL cycle{};
    if (!session || !GetThreadWaitChain(session, 0, 0, id, &count, nodes, &cycle)) {
        out.literal("  wait chain unavailable\r\n");
        return;
    }
    if (count > WCT_MAX_NODE_COUNT) count = WCT_MAX_NODE_COUNT;
    if (count < 2) {
        out.literal("  no lock or join Windows can name (condition variable, event, sleep or I/O); see the dump\r\n");
        return;
    }
    // Nodes alternate: thread, what it waits on, the thread that owns that, what that one waits on, ...
    for (DWORD at = 1; at < count; at += 2) {
        out.literal("  waits on "); out.literal(wait_object_name(static_cast<int>(nodes[at].ObjectType)));
        if (at + 1 < count && nodes[at + 1].ObjectType == WctThreadType) {
            out.literal(", owner thread "); out.hex(nodes[at + 1].ThreadObject.ThreadId);
        } else out.literal(", owner unknown");
        out.literal("\r\n");
    }
    if (cycle) out.literal("  DEADLOCK: this wait chain is a cycle\r\n");
}
bool beside_log(const char* name) noexcept {
    if (FAILED(StringCchCopyW(state.dump, path_capacity, state.directory))) return false;
    const int prefix = lstrlenW(state.dump);
    return MultiByteToWideChar(CP_UTF8, 0, name, -1, state.dump + prefix, static_cast<int>(path_capacity) - prefix) > 0;
}
void save_exit_hang(const char* last_step) noexcept {
    char name_data[300]{};
    Text name{name_data, 0, static_cast<DWORD>(sizeof(name_data) - 5)};
    name.literal("exit-hang-");
    for (DWORD index = 0; index < 215 && state.build[index]; ++index) name.byte(state.build[index]);
    name.literal("-"); name.hex(GetCurrentProcessId());
    const DWORD stem = name.size;
    name.capacity = static_cast<DWORD>(sizeof(name_data));

    Text out{state.text, 0, static_cast<DWORD>(sizeof(state.text))};
    out.literal("EAWR exit watchdog: the game did not end in time after quitting\r\nBuild: "); out.literal(state.build);
    out.literal("\r\nLast shutdown step: ");
    if (last_step && *last_step) redacted(state, out, last_step, static_cast<DWORD>(lstrlenA(last_step)));
    else out.literal("none logged");
    out.literal("\r\nThreads (start = module+offset; the .dmp beside this file has every stack):\r\n");
    name.literal(".txt"); name.byte(0);
    HANDLE report = beside_log(name_data)
        ? CreateFileW(state.dump, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)
        : INVALID_HANDLE_VALUE;
    HWCT session = OpenThreadWaitChainSession(0, nullptr);
    // The main thread first: it is the one that has to return, and its lines go to the log the player sends.
    if (state.main_thread) describe_thread(out, session, state.main_thread);
    HANDLE log = CreateFileW(state.log, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    write_bytes(log, "\r\n", 2);
    write_bytes(log, out.data, out.size);
    if (log != INVALID_HANDLE_VALUE) { FlushFileBuffers(log); CloseHandle(log); }
    write_bytes(report, out.data, out.size);
    // Every other thread, written one by one so a later stall keeps the earlier lines.
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
            if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == state.main_thread
                || entry.th32ThreadID == GetCurrentThreadId()) continue;
            out.size = 0;
            describe_thread(out, session, entry.th32ThreadID);
            write_bytes(report, out.data, out.size);
        }
        CloseHandle(snapshot);
    }
    if (session) CloseThreadWaitChainSession(session);
    if (report != INVALID_HANDLE_VALUE) { FlushFileBuffers(report); CloseHandle(report); }

    name.size = stem;
    name.literal(".dmp"); name.byte(0);
    if (!beside_log(name_data)) return;
    if (!state.writer.child) {
        write_exit_dump(GetCurrentProcess(), state.dump, MiniDumpWriteDump);
        return;
    }
    if (FAILED(StringCchCopyW(state.report, path_capacity, state.dump))) return;
    state.exit_hang = true;
    state.started = GetTickCount64();
    request_report(state.record.ExceptionCode);
}
DWORD WINAPI dump_worker(void*) noexcept {
    WaitForSingleObject(state.requested, INFINITE);
    if (!state.stopping) {
        const DebugFunctions local{MiniDumpWriteDump, SymInitialize, SymRefreshModuleList, SymSetOptions,
            StackWalk64, SymFunctionTableAccess64, SymGetModuleBase64};
        save_crash(state, &local);
    }
    SetEvent(state.finished);
    return 0;
}
LONG WINAPI crash_filter(EXCEPTION_POINTERS* pointers) noexcept {
    if (InterlockedCompareExchange(&state.claimed, 1, 0)) return EXCEPTION_EXECUTE_HANDLER;
    state.started = GetTickCount64();
    state.thread_id = GetCurrentThreadId();
    state.record = *pointers->ExceptionRecord;
    state.record.ExceptionRecord = nullptr;
    const Raised& kept = raised_slot(state.record.ExceptionCode);
    state.context = kept.address == state.record.ExceptionAddress && kept.code == state.record.ExceptionCode
        ? kept.context
        : *pointers->ContextRecord;
    request_report(state.record.ExceptionCode);
    return EXCEPTION_EXECUTE_HANDLER;
}
}

const char* crash_writer_name() noexcept {
    if (!state.worker) return "unavailable";
    return state.writer.child ? "process" : "inside";
}

bool install_crash_handler(const wchar_t* log_path, const char* build_id) noexcept {
    if (state.worker) return true;
    if (!log_path || !build_id) return false;
    size_t path_size{};
    if (FAILED(StringCchLengthW(log_path, path_capacity - 1200, &path_size))) return false;
    const DWORD full_size = GetFullPathNameW(log_path, path_capacity - 1200, state.directory, nullptr);
    if (!full_size || full_size >= path_capacity - 1200) return false;
    for (wchar_t* at = state.directory; *at; ++at) if (*at == L'/') *at = L'\\';
    // Every file operation uses an extended absolute path. The reserved 1200
    // characters cover its prefix and the longest bounded build/dump name,
    // independently of MAX_PATH and the process long-path manifest/policy.
    const bool extended = state.directory[0] == L'\\' && state.directory[1] == L'\\'
        && state.directory[2] == L'?' && state.directory[3] == L'\\';
    if (extended) {
        if (FAILED(StringCchCopyW(state.log, path_capacity, state.directory))) return false;
    } else {
        const bool unc = state.directory[0] == L'\\' && state.directory[1] == L'\\';
        if (FAILED(StringCchCopyW(state.log, path_capacity, unc ? L"\\\\?\\UNC\\" : L"\\\\?\\"))
            || FAILED(StringCchCatW(state.log, path_capacity, state.directory + (unc ? 2 : 0)))) return false;
    }
    if (FAILED(StringCchCopyW(state.directory, path_capacity, state.log))) return false;
    wchar_t* last{};
    for (wchar_t* at = state.directory; *at; ++at) if (*at == '\\' || *at == '/') last = at;
    if (!last) return false;
    last[1] = 0;
    // The log directory normally exists already; also support the crash test
    // before Godot writes its first line.
    CreateDirectoryW(state.directory, nullptr);
    if (FAILED(StringCchCopyW(state.report, path_capacity, state.directory))
        || FAILED(StringCchCatW(state.report, path_capacity, L"crash-report.txt"))) return false;
    unsigned count{};
    for (; build_id[count] && count < sizeof(state.build) - 1; ++count) {
        const char value = build_id[count];
        state.build[count] = ((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z')
            || (value >= '0' && value <= '9') || value == '.' || value == '+' || value == '-' || value == '_') ? value : '_';
    }
    state.build[count] = 0;
    wchar_t home[4096]{};
    const DWORD length = GetEnvironmentVariableW(L"USERPROFILE", home, 4096);
    if (length && length < 4096) {
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, home, -1, state.home, sizeof(state.home), nullptr, nullptr);
        if (bytes > 0) state.home_size = static_cast<DWORD>(bytes - 1);
    }
    state.claimed = 0; state.stopping = 0; state.exit_hang = false;
    state.main_thread = GetCurrentThreadId(); // installed during startup, on the main thread
    state.process = nullptr;
    state.requested = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    state.finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (state.requested && state.finished) state.worker = CreateThread(nullptr, 1024 * 1024, dump_worker, nullptr, 0, nullptr);
    if (!state.worker) { uninstall_crash_handler(); return false; }
    if (use_process_writer()) start_process_writer();
    if (!state.writer.child) {
        SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
        SymInitialize(GetCurrentProcess(), "", TRUE);
    }
    state.previous = SetUnhandledExceptionFilter(crash_filter);
    // Without it (nullptr) a fault still gets its report, with whatever context reaches the filter.
    state.first_chance = AddVectoredExceptionHandler(1, keep_raised_context);
    return true;
}
void uninstall_crash_handler() noexcept {
    if (state.first_chance) {
        RemoveVectoredExceptionHandler(state.first_chance);
        state.first_chance = nullptr;
    }
    if (state.worker) {
        SetUnhandledExceptionFilter(state.previous);
        InterlockedExchange(&state.stopping, 1);
        SetEvent(state.requested);
        WaitForSingleObject(state.worker, INFINITE);
        CloseHandle(state.worker);
        state.worker = nullptr;
        if (state.writer.child) {
            stop_writer();
            state.writer = {};
        } else SymCleanup(GetCurrentProcess());
    }
    if (state.requested) { CloseHandle(state.requested); state.requested = nullptr; }
    if (state.finished) { CloseHandle(state.finished); state.finished = nullptr; }
}
void deliberate_test_crash() noexcept { RaiseException(0xE0424157, EXCEPTION_NONCONTINUABLE, 0, nullptr); }
void end_process_now(const int exit_code) noexcept {
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(exit_code));
    std::_Exit(exit_code);
}
void end_hung_exit(const int exit_code, const char* last_step) noexcept {
    if (state.worker) {
        // Claim the shared buffers like a crash does. A crash already being written gets to finish first.
        if (!InterlockedCompareExchange(&state.claimed, 1, 0)) {
            state.record.ExceptionCode = static_cast<DWORD>(exit_code);
            save_exit_hang(last_step);
        }
        else WaitForSingleObject(state.finished, 20000);
    }
    end_process_now(exit_code);
}
}
#elif !defined(__linux__) // crash_handler_linux.cpp
namespace eawr::presentation::godot_backend {
// TODO: reserve a signal-safe handoff and platform dump writer for macOS.
bool install_crash_handler(const NativePathChar*, const char*) noexcept { return false; }
void uninstall_crash_handler() noexcept {}
void deliberate_test_crash() noexcept {}
void end_process_now(const int exit_code) noexcept { std::_Exit(exit_code); }
void end_hung_exit(const int exit_code, const char*) noexcept { std::_Exit(exit_code); }
}
#endif
