// Starts a program with eawr_heapprof.dll loaded before its first instruction (legacy #3858).
//   eawr_heaprun <eawr_heapprof.dll> <program.exe> [arguments...]
// The program runs in a job object that is closed with this process, so killing eawr_heaprun ends it too.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <string>

namespace {

std::wstring quoted(const std::wstring& argument) {
    if (!argument.empty() && argument.find_first_of(L" \t\"") == std::wstring::npos) return argument;
    std::wstring result = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++slashes;
        } else {
            if (c == L'"') result.append(slashes + 1, L'\\');
            slashes = 0;
        }
        result += c;
    }
    result.append(slashes, L'\\');
    result += L'"';
    return result;
}

int fail(const char* what) {
    std::fprintf(stderr, "eawr_heaprun: %s failed, error %lu\n", what, GetLastError());
    return 125;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        std::fputs("usage: eawr_heaprun <eawr_heapprof.dll> <program.exe> [arguments...]\n", stderr);
        return 2;
    }
    wchar_t dll[MAX_PATH * 2];
    const DWORD length = GetFullPathNameW(argv[1], MAX_PATH * 2, dll, nullptr);
    if (!length || length >= MAX_PATH * 2) return fail("GetFullPathName");
    if (!GetEnvironmentVariableW(L"EAWR_HEAPPROF_OUT", nullptr, 0)) {
        std::fputs("eawr_heaprun: set EAWR_HEAPPROF_OUT to the dump path prefix\n", stderr);
        return 2;
    }
    std::wstring command;
    for (int index = 2; index < argc; ++index) {
        if (index > 2) command += L' ';
        command += quoted(argv[index]);
    }
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit))) return fail("job object");

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(argv[2], command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &startup, &process))
        return fail("CreateProcess");
    const auto abandon = [&](const char* what) {
        const int code = fail(what);
        TerminateProcess(process.hProcess, 125);
        return code;
    };
    if (!AssignProcessToJobObject(job, process.hProcess)) return abandon("AssignProcessToJobObject");
    const SIZE_T bytes = (static_cast<SIZE_T>(length) + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process.hProcess, nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!remote || !WriteProcessMemory(process.hProcess, remote, dll, bytes, nullptr)) return abandon("writing the DLL path");
    const auto load = reinterpret_cast<LPTHREAD_START_ROUTINE>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW")));
    const HANDLE thread = CreateRemoteThread(process.hProcess, nullptr, 0, load, remote, 0, nullptr);
    if (!thread) return abandon("CreateRemoteThread");
    DWORD module = 0;
    if (WaitForSingleObject(thread, 60000) != WAIT_OBJECT_0 || !GetExitCodeThread(thread, &module) || !module)
        return abandon("loading the profiler DLL");
    CloseHandle(thread);
    std::printf("eawr_heaprun: pid %lu\n", process.dwProcessId);
    std::fflush(stdout);
    ResumeThread(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    return static_cast<int>(code);
}
