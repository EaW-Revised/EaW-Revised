#pragma once
// Shared by the viewer, the windowless writer and the Windows probe. Only Request crosses processes.
// The saved context and exception record are values. Rebuild EXCEPTION_POINTERS in the writer.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#include <strsafe.h>
#include <cstdlib>

namespace eawr::crash {
constexpr DWORD path_capacity = 32768;
struct Request {
    wchar_t log[path_capacity]{}, directory[path_capacity]{}, report[path_capacity]{};
    char build[256]{}, home[4096]{};
    DWORD home_size{}, thread_id{};
    ULONGLONG started{};
    bool exit_hang{};
    HANDLE process{}; // duplicated into the writer at install time
    EXCEPTION_RECORD record{};
    CONTEXT context{};
};

// The viewer starts an existing helper. The standalone probe starts another copy of itself.
struct Channel {
    HANDLE child{}, request{}, ready{};
    Request* shared{};
};
inline DWORD remaining_ms(ULONGLONG deadline) noexcept {
    const ULONGLONG now = GetTickCount64();
    return now < deadline ? static_cast<DWORD>(deadline - now) : 0;
}
Channel start_writer(ULONGLONG deadline) noexcept;
void stop_writer() noexcept;

struct Buffers : Request {
    wchar_t dump[path_capacity]{};
    char tail[16384]{}, text[32768]{};
};

// Fixed-size byte writer: no formatting library, locale, heap, or Godot calls.
struct Text {
    char* data;
    DWORD size{}, capacity;
    void byte(char value) noexcept { if (size < capacity) data[size++] = value; }
    void literal(const char* value) noexcept { for (; *value; ++value) byte(*value); }
    void hex(ULONG64 value) noexcept {
        literal("0x");
        bool started = false;
        for (int shift = 60; shift >= 0; shift -= 4) {
            const auto digit = static_cast<unsigned>((value >> shift) & 15);
            if (digit || started || !shift) { byte("0123456789abcdef"[digit]); started = true; }
        }
    }
};

inline char folded(char value) noexcept {
    if (value == '\\') return '/';
    return value >= 'A' && value <= 'Z' ? static_cast<char>(value + ('a' - 'A')) : value;
}
inline void write_bytes(HANDLE file, const char* bytes, DWORD count) noexcept {
    while (file != INVALID_HANDLE_VALUE && count) {
        DWORD written{};
        if (!WriteFile(file, bytes, count, &written, nullptr) || !written) break;
        bytes += written; count -= written;
    }
}
inline void redacted(const Request& state, Text& out, const char* input, DWORD count) noexcept {
    for (DWORD at = 0; at < count;) {
        bool match = state.home_size != 0;
        bool partial = false;
        DWORD end = at;
        for (DWORD index = 0; match && index < state.home_size; ++index) {
            // A concurrent log write can leave the tail ending inside a home
            // path. Hold back that prefix just as we redact a complete path.
            if (end == count) { partial = index != 0; match = false; break; }
            match = folded(input[end]) == folded(state.home[index]);
            if (match) {
                ++end;
                // JSON logs may escape each backslash. Consume either spelling.
                if (state.home[index] == '\\' && end < count && input[end - 1] == '\\' && input[end] == '\\') ++end;
            }
        }
        if (match || partial) { out.literal("<home>"); at = end; }
        else { const char value = input[at++]; out.byte(value ? value : '?'); }
    }
}
inline void frame(Text& out, DWORD64 address, HANDLE process = GetCurrentProcess()) noexcept {
    MEMORY_BASIC_INFORMATION memory{};
    wchar_t module[path_capacity]{};
    out.hex(address); out.literal(" ");
    const bool local = process == GetCurrentProcess();
    const auto* pc = reinterpret_cast<const void*>(address);
    const auto queried = local ? VirtualQuery(pc, &memory, sizeof(memory))
                               : VirtualQueryEx(process, pc, &memory, sizeof(memory));
    const auto base = static_cast<HMODULE>(memory.AllocationBase);
    if (queried && memory.Type == MEM_IMAGE
        && (local ? GetModuleFileNameW(base, module, path_capacity)
                  : K32GetModuleFileNameExW(process, base, module, path_capacity))) {
        const wchar_t* name = module;
        for (const wchar_t* at = module; *at; ++at) if (*at == '\\' || *at == '/') name = at + 1;
        for (; *name; ++name) out.byte(*name < 128 ? static_cast<char>(*name) : '?');
        out.literal("+"); out.hex(address - reinterpret_cast<DWORD64>(memory.AllocationBase));
    } else out.literal("<unknown module>");
    out.literal("\r\n");
}

// Keep the launcher's ordinary startup free of DbgHelp imports. The writer never loads a copy from the game directory.
template<class T>
inline T symbol(HMODULE library, const char* name) noexcept {
    return library ? reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(library, name))) : nullptr;
}

// The viewer already links DbgHelp. The launcher resolves the same functions on demand.
struct DebugFunctions {
    decltype(&MiniDumpWriteDump) write_dump;
    decltype(&SymInitialize) initialize;
    decltype(&SymRefreshModuleList) refresh;
    decltype(&SymSetOptions) options;
    decltype(&StackWalk64) walk;
    decltype(&SymFunctionTableAccess64) table;
    decltype(&SymGetModuleBase64) base;
};

inline DebugFunctions load_debug_functions() noexcept {
    const HMODULE library = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return {symbol<decltype(&MiniDumpWriteDump)>(library, "MiniDumpWriteDump"),
            symbol<decltype(&SymInitialize)>(library, "SymInitialize"),
            symbol<decltype(&SymRefreshModuleList)>(library, "SymRefreshModuleList"),
            symbol<decltype(&SymSetOptions)>(library, "SymSetOptions"),
            symbol<decltype(&StackWalk64)>(library, "StackWalk64"),
            symbol<decltype(&SymFunctionTableAccess64)>(library, "SymFunctionTableAccess64"),
            symbol<decltype(&SymGetModuleBase64)>(library, "SymGetModuleBase64")};
}

inline void walk_stack(Text& out, const Request& state, HANDLE process, const DebugFunctions& api) noexcept {
#if defined(_M_X64) || defined(__x86_64__)
    if (!api.initialize || !api.options || !api.walk || !api.table || !api.base) return;
    api.options(SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
    // #10112: the engine may have closed the viewer's session. Reopen or refresh it.
    if (!api.initialize(process, "", TRUE) && api.refresh) api.refresh(process);
    STACKFRAME64 stack{};
    CONTEXT context = state.context;
    stack.AddrPC = {context.Rip, 0, AddrModeFlat};
    stack.AddrStack = {context.Rsp, 0, AddrModeFlat};
    stack.AddrFrame = {context.Rbp, 0, AddrModeFlat};
    HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, state.thread_id);
    if (thread) {
        for (unsigned index = 0; index < 31; ++index) {
            if (!api.walk(IMAGE_FILE_MACHINE_AMD64, process, thread, &stack,
                    &context, nullptr, api.table, api.base, nullptr) || !stack.AddrPC.Offset) break;
            frame(out, stack.AddrPC.Offset, process);
        }
        CloseHandle(thread);
    }
#endif
}

// #10067: the watchdog has already written the wait chains. Include every stack
// and the handle table so a debugger can name the object behind a handle wait.
inline void write_exit_dump(HANDLE process, const wchar_t* path, decltype(&MiniDumpWriteDump) write_dump) noexcept {
    if (!write_dump) return;
    HANDLE dump = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dump == INVALID_HANDLE_VALUE) return;
    write_dump(process, GetProcessId(process), dump,
        static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithHandleData), nullptr, nullptr, nullptr);
    FlushFileBuffers(dump);
    CloseHandle(dump);
}

inline void log_tail(Buffers& state, Text& out, LONGLONG limit = -1) noexcept {
    out.literal("\r\nLast log bytes (home redacted):\r\n");
    HANDLE log = state.home_size ? CreateFileW(state.log, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr) : INVALID_HANDLE_VALUE;
    if (log != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size{}, offset{};
        if (GetFileSizeEx(log, &size)) {
            if (limit >= 0 && size.QuadPart > limit) size.QuadPart = limit;
            const auto capacity = static_cast<LONGLONG>(sizeof(state.tail));
            offset.QuadPart = size.QuadPart > capacity ? size.QuadPart - capacity : 0;
            if (SetFilePointerEx(log, offset, nullptr, FILE_BEGIN)) {
                DWORD read{};
                const auto count = static_cast<DWORD>(size.QuadPart - offset.QuadPart);
                if (ReadFile(log, state.tail, count, &read, nullptr)) {
                    // Drop the partial first line: a truncated home prefix cannot leak.
                    DWORD begin{};
                    if (offset.QuadPart) { while (begin < read && state.tail[begin++] != '\n') {} }
                    redacted(state, out, state.tail + begin, read - begin);
                }
            }
        }
        CloseHandle(log);
    }
}

inline bool name_dump(Buffers& state, HANDLE process) noexcept {
    SYSTEMTIME time{}; GetSystemTime(&time);
    // The filename includes the build identity and a UTC file-time plus PID.
    FILETIME stamp{}; SystemTimeToFileTime(&time, &stamp);
    Text name{state.text, 0, 1024};
    name.literal("crash-");
    // Keep the filename component within 255 characters even for a maximally
    // sized identity; the report retains the complete bounded build identity.
    for (DWORD index = 0; index < 215 && state.build[index]; ++index) name.byte(state.build[index]);
    name.literal("-");
    name.hex((static_cast<ULONG64>(stamp.dwHighDateTime) << 32) | stamp.dwLowDateTime);
    name.literal("-"); name.hex(GetProcessId(process)); name.literal(".dmp"); name.byte(0);
    if (FAILED(StringCchCopyW(state.dump, path_capacity, state.directory))) return false;
    const int prefix = lstrlenW(state.dump);
    return MultiByteToWideChar(CP_UTF8, 0, state.text, -1, state.dump + prefix, static_cast<int>(path_capacity) - prefix) != 0;
}

inline LONGLONG log_dump_name(Buffers& state) noexcept {
    Text notice{state.text, 0, static_cast<DWORD>(sizeof(state.text))};
    notice.literal("\r\nEAWR crash files (local only): ");
    const int count = WideCharToMultiByte(CP_UTF8, 0, state.dump, -1, state.tail,
        sizeof(state.tail), nullptr, nullptr);
    if (count > 0 && state.home_size) redacted(state, notice, state.tail, static_cast<DWORD>(count - 1));
    else notice.literal("beside the active Godot log");
    notice.literal("; crash-report.txt beside the dump\r\n");
    const DWORD access = state.process ? FILE_APPEND_DATA : FILE_APPEND_DATA | FILE_READ_ATTRIBUTES;
    HANDLE log = CreateFileW(state.log, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    // Keep the inside report's tail bounded at the original end, including when
    // the game stopped partway through a home path. Read the actual bytes later.
    LARGE_INTEGER end{};
    if (!state.process && log != INVALID_HANDLE_VALUE && !GetFileSizeEx(log, &end)) end.QuadPart = 0;
    write_bytes(log, notice.data, notice.size);
    if (log != INVALID_HANDLE_VALUE) { FlushFileBuffers(log); CloseHandle(log); }
    return log == INVALID_HANDLE_VALUE ? -1 : end.QuadPart;
}

inline DWORD write_crash_dump(Buffers& state, HANDLE process, decltype(&MiniDumpWriteDump) write_dump) noexcept {
    DWORD dump_error = ERROR_PROC_NOT_FOUND;
    if (write_dump) {
        HANDLE dump = CreateFileW(state.dump, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (dump != INVALID_HANDLE_VALUE) {
            EXCEPTION_POINTERS pointers{&state.record, &state.context};
            MINIDUMP_EXCEPTION_INFORMATION exception{state.thread_id, &pointers, FALSE};
            dump_error = write_dump(process, GetProcessId(process), dump, MiniDumpNormal, &exception, nullptr, nullptr)
                ? ERROR_SUCCESS : GetLastError();
            FlushFileBuffers(dump);
            CloseHandle(dump);
        } else dump_error = GetLastError();
    }
    return dump_error;
}

inline void save_crash(Buffers& state, const DebugFunctions* functions = nullptr) noexcept {
    const HANDLE process = state.process ? state.process : GetCurrentProcess();
    if (state.exit_hang) {
        write_exit_dump(process, state.report, functions ? functions->write_dump : load_debug_functions().write_dump);
        return;
    }
    Text out{state.text, 0, static_cast<DWORD>(sizeof(state.text))};
    out.literal("EAWR crash report\r\nBuild: "); out.literal(state.build);
    out.literal("\r\nException: "); out.hex(state.record.ExceptionCode);
    out.literal("\r\nAddress: "); out.hex(reinterpret_cast<ULONG64>(state.record.ExceptionAddress));
    out.literal(state.process ? "\r\nWriter: process" : "\r\nWriter: inside");
    out.literal("\r\nDump status: see below if the writer finishes.");
    out.literal("\r\nFiles stay on this computer; share only if you choose.\r\n");
    if (state.process) {
        log_tail(state, out);
        out.literal("\r\nFrames (module+offset):\r\n");
        frame(out, reinterpret_cast<DWORD64>(state.record.ExceptionAddress), process);
    }
    HANDLE report = CreateFileW(state.report, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    write_bytes(report, out.data, out.size);
    if (report != INVALID_HANDLE_VALUE) FlushFileBuffers(report);

    const auto api = functions ? *functions : load_debug_functions();
    if (state.process) {
        // The helper can safely collect callers before the dump suspends the viewer.
        out.size = 0;
        walk_stack(out, state, process, api);
        write_bytes(report, out.data, out.size);
        if (report != INVALID_HANDLE_VALUE) FlushFileBuffers(report);
    }
    if (report != INVALID_HANDLE_VALUE) CloseHandle(report);

    DWORD dump_error = ERROR_INVALID_NAME;
    LONGLONG log_end = -1;
    if (name_dump(state, process)) {
        if (state.process) log_dump_name(state);
        dump_error = write_crash_dump(state, process, api.write_dump);
        if (!state.process) log_end = log_dump_name(state);
    }

    // Inside the damaged viewer (including the spare worker), module lookup, stack
    // walking and log reads can block. Leave the short report, dump and notice first.
    out.size = 0;
    out.literal("\r\nDump error (0 = saved): "); out.hex(dump_error); out.literal("\r\n");
    if (!state.process) {
        out.literal("Frames (module+offset):\r\n");
        frame(out, reinterpret_cast<DWORD64>(state.record.ExceptionAddress), process);
        walk_stack(out, state, process, api);
        log_tail(state, out, log_end);
    }
    report = CreateFileW(state.report, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    write_bytes(report, out.data, out.size);
    if (report != INVALID_HANDLE_VALUE) { FlushFileBuffers(report); CloseHandle(report); }
}

// Set only in the helper, after validation and before its worker can suspend the viewer.
// A fault in either helper thread must not leave the target suspended.
inline HANDLE dump_target{};
inline DWORD target_exit_code{};
inline LONG WINAPI writer_failed(EXCEPTION_POINTERS*) noexcept {
    TerminateProcess(dump_target, target_exit_code);
    TerminateProcess(GetCurrentProcess(), 1);
    return EXCEPTION_EXECUTE_HANDLER;
}

struct Writer {
    HANDLE start{};
    const DebugFunctions* functions{};
    Buffers data{};
};
inline DWORD WINAPI write_report(void* parameter) noexcept {
    auto& writer = *static_cast<Writer*>(parameter);
    if (WaitForSingleObject(writer.start, INFINITE) == WAIT_OBJECT_0) save_crash(writer.data, writer.functions);
    return 0;
}

inline int serve(const wchar_t* mapping, const wchar_t* request, const wchar_t* ready,
                 const DebugFunctions* functions = nullptr) noexcept {
    const auto handle = [](const wchar_t* value) { return reinterpret_cast<HANDLE>(_wcstoui64(value, nullptr, 10)); };
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    const auto* message = static_cast<const Request*>(MapViewOfFile(handle(mapping), FILE_MAP_READ, 0, 0, sizeof(Request)));
    static Writer writer;
    writer.functions = functions;
    writer.start = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!message || !writer.start) return 2;
    HANDLE worker = CreateThread(nullptr, 1024 * 1024, write_report, &writer, 0, nullptr);
    if (!worker || !SetEvent(handle(ready)) || WaitForSingleObject(handle(request), INFINITE) != WAIT_OBJECT_0) return 2;
    static_cast<Request&>(writer.data) = *message;
    auto& data = writer.data;
    if (!data.process || !GetProcessId(data.process) || data.home_size >= sizeof(data.home)
        || data.log[path_capacity - 1] || data.directory[path_capacity - 1] || data.report[path_capacity - 1]
        || data.build[sizeof(data.build) - 1]) return 2;
    dump_target = data.process;
    target_exit_code = data.record.ExceptionCode;
    SetUnhandledExceptionFilter(writer_failed);
    // A refusal exits without acknowledging, so the viewer can use its spare worker.
    if (!SetEvent(handle(ready))) return 2;
    // This thread is outside the dump target and never enters DbgHelp or file I/O. Terminate directly:
    // even DLL detach in the writer could wait on the stuck worker's loader lock.
    if (SetEvent(writer.start)) WaitForSingleObject(worker, remaining_ms(data.started + 15000));
    TerminateProcess(dump_target, target_exit_code);
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}
} // namespace eawr::crash
