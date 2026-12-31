#include "child_start.hpp"
#ifdef _WIN32
#include "helper_role.hpp"
#include "launch_wait.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <array>
#include <cstring>
#include <cwchar>
#include <thread>

namespace eawr::presentation::shader_runtime::helper {
void OwnedHandle::reset(void* const value) noexcept {
    if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_);
    value_ = value;
}
OwnedHandle::operator bool() const noexcept { return value_ && value_ != INVALID_HANDLE_VALUE; }
void Child::stop() noexcept {
    if (job) TerminateJobObject(job.get(), 1);
    if (process) WaitForSingleObject(process.get(), 200);
    if (shared) UnmapViewOfFile(shared);
    shared = nullptr;
    process.reset(); job.reset(); mapping.reset(); request.reset(); response.reset();
}
bool Child::running() const noexcept { return process && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT; }

namespace {
std::atomic<int> under_way{0}, given_up{0};
// The place of one start among `most_starts`. It is freed when everything of that start is gone.
class Place final {
public:
    Place() = default;
    ~Place() {
        if (given_up_) --given_up;
        if (taken_) --under_way;
    }
    Place(const Place&) = delete;
    Place& operator=(const Place&) = delete;
    [[nodiscard]] bool take() noexcept {
        auto count = under_way.load();
        while (count < most_starts)
            if (under_way.compare_exchange_weak(count, count + 1)) return taken_ = true;
        return false;
    }
    // By the caller, which still holds the start then.
    void give_up() noexcept {
        given_up_ = true;
        ++given_up;
    }
private:
    bool taken_{}, given_up_{};
};
class Attributes final {
public:
    explicit Attributes(const DWORD count) {
        SIZE_T size{};
        InitializeProcThreadAttributeList(nullptr, count, 0, &size);
        storage_.resize(size);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if (InitializeProcThreadAttributeList(list, count, 0, &size)) list_ = list;
    }
    ~Attributes() { if (list_) DeleteProcThreadAttributeList(list_); }
    Attributes(const Attributes&) = delete;
    Attributes& operator=(const Attributes&) = delete;
    [[nodiscard]] LPPROC_THREAD_ATTRIBUTE_LIST get() const noexcept { return list_; }
private:
    std::vector<unsigned char> storage_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_{};
};
// "C:\..." or "\\server\...".
bool full_path(const std::wstring_view path) {
    const auto slash = [](const wchar_t letter) { return letter == L'\\' || letter == L'/'; };
    return path.size() > 2U && ((path[1] == L':' && slash(path[2])) || (slash(path[0]) && slash(path[1])));
}
// This process's own token, lowered: the helper may read the package but write to nothing of the player's.
bool low_token(OwnedHandle& result) {
    OwnedHandle own;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT, own.out())) return false;
    if (!DuplicateTokenEx(own.get(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT, nullptr,
            SecurityAnonymous, TokenPrimary, result.out())) return false;
    std::array<unsigned char, SECURITY_MAX_SID_SIZE> sid{};
    auto size = static_cast<DWORD>(sid.size());
    if (!CreateWellKnownSid(WinLowLabelSid, nullptr, sid.data(), &size)) return false;
    TOKEN_MANDATORY_LABEL label{};
    label.Label.Sid = sid.data();
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    return SetTokenInformation(result.get(), TokenIntegrityLevel, &label, static_cast<DWORD>(sizeof(label) + size)) != FALSE;
}
// The whole file through a handle that is already open. Empty when it cannot be read or is no program of a sensible size.
std::vector<std::byte> read_program(const HANDLE file) {
    constexpr LONGLONG most = 64LL * 1024LL * 1024LL;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > most) return {};
    std::vector<std::byte> bytes(static_cast<std::size_t>(size.QuadPart));
    DWORD got{};
    if (!ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) || got != bytes.size()) return {};
    return bytes;
}
// This process's environment and the sign for the role, as one block for the child.
std::vector<wchar_t> role_environment() {
    std::vector<wchar_t> block;
    if (auto* const own = GetEnvironmentStringsW()) {
        const wchar_t* const begin = own;
        const wchar_t* end = begin;
        while (*end) end += std::wcslen(end) + 1U;
        block.assign(begin, end);
        FreeEnvironmentStringsW(own);
    }
    const auto sign = std::wstring(role_variable) + L"=1";
    block.insert(block.end(), sign.begin(), sign.end());
    block.insert(block.end(), 2U, L'\0');
    return block;
}

// Keeps the module that holds this code loaded for the life of the process. A start that is left to
// finish on its own thread returns into this code (the attempt's destructor and the thread epilogue)
// after a Skip or a close may already have unloaded the viewer, which is a Godot extension DLL. Pinning
// keeps that code valid until the process ends. It is idempotent and is never undone.
bool pin_this_module() noexcept {
    HMODULE module{};
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
        reinterpret_cast<LPCWSTR>(&pin_this_module), &module) != FALSE;
}

// One start that owns only its own launch state. It is built on a thread of its own so the caller never stands in
// CreateProcessAsUserW, which the system may hold for a while. If the start runs over its limit the caller lets go of this object
// and leaves the thread to finish; this object, as the last to let go of it, ends any helper it managed to create (Child). It
// touches nothing else, so a late finish cannot reach the caller.
struct LaunchAttempt {
    explicit LaunchAttempt(ChildPlan values) : plan(std::move(values)) {}
    using Outcome = ChildStart::Outcome;

    void run() noexcept {
        // A worker thread that lets an exception out would end the game; turn it into a failed start.
        try { outcome = build(); }
        catch (...) { outcome = Outcome::failed; step = "start"; code = 0; }
        done.store(true, std::memory_order_release);
    }
    [[nodiscard]] Outcome fail(const char* which) noexcept {
        step = which;
        code = GetLastError();
        return Outcome::failed;
    }
    Outcome build() {
        // Never a name the system would look up in the current folder.
        if (!full_path(plan.program)) return Outcome::missing;
        const bool role = !plan.role_build.empty();
        if (role) {
            // EAWR.exe of another build could open as the launcher. The file is read through a handle that lets nobody change,
            // rename or replace it, and that stays open until the start call is back, however late.
            program_file.reset(CreateFileW(plan.program.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
            if (!program_file) {
                step = "program file";
                code = GetLastError();
                return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? Outcome::missing : Outcome::failed;
            }
            if (!offers_role(read_program(program_file.get()), plan.role_build)) return Outcome::other_build;
        }
        SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        const auto body = plan.body ? plan.body->size() : 0U;
        if (plan.head.size() > plan.shared_bytes || body > plan.shared_bytes - plan.head.size()) return fail("shared memory");
        child.mapping.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, static_cast<DWORD>(plan.shared_bytes >> 32U),
            static_cast<DWORD>(plan.shared_bytes & 0xffffffffU), nullptr));
        child.request.reset(CreateEventW(&inherit, FALSE, FALSE, nullptr));
        child.response.reset(CreateEventW(&inherit, FALSE, FALSE, nullptr));
        if (!child.mapping || !child.request || !child.response) return fail("shared memory");
        child.shared = MapViewOfFile(child.mapping.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
        if (!child.shared) return fail("shared memory");
        std::memcpy(child.shared, plan.head.data(), plan.head.size());
        if (body != 0U) std::memcpy(static_cast<std::byte*>(child.shared) + plan.head.size(), plan.body->data(), body);
        plan.body.reset(); // the helper has its copy

        // One process, a memory limit, no windows or clipboard, no error dialog, and an end together with the game.
        child.job.reset(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS
            | JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        limits.BasicLimitInformation.ActiveProcessLimit = 1;
        limits.ProcessMemoryLimit = plan.memory_bytes;
        JOBOBJECT_BASIC_UI_RESTRICTIONS windows{JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS | JOB_OBJECT_UILIMIT_EXITWINDOWS
            | JOB_OBJECT_UILIMIT_GLOBALATOMS | JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD
            | JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD};
        if (!child.job || !SetInformationJobObject(child.job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))
            || !SetInformationJobObject(child.job.get(), JobObjectBasicUIRestrictions, &windows, sizeof(windows))) return fail("limits");

        OwnedHandle token;
        // The crash writer needs to write beside the log and inspect the viewer's threads.
        // Run only that role as the caller. Shader and film workers still run at low integrity.
        if (plan.role != role_crash && !low_token(token)) return fail("rights");
        // In the job from its first moment: if the game dies here, no helper stays behind.
        Attributes attributes(2);
        HANDLE jobs[]{child.job.get()};
        std::array<HANDLE, 3> inherited{child.mapping.get(), child.request.get(), child.response.get()};
        if (!attributes.get() || !UpdateProcThreadAttribute(attributes.get(), 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                sizeof(inherited), nullptr, nullptr)
            || !UpdateProcThreadAttribute(attributes.get(), 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, jobs, sizeof(jobs), nullptr, nullptr))
            return fail("handles");
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = attributes.get();
        PROCESS_INFORMATION made{};
        const auto numeric = [](const HANDLE value) { return std::to_wstring(reinterpret_cast<std::uintptr_t>(value)); };
        // A Windows path holds no quote; the executable is also passed on its own.
        auto command = L"\"" + plan.program + L"\" ";
        if (role) command.append(role_switch).append(L" ").append(role_number).append(L" ").append(plan.role).append(L" ");
        command += numeric(child.mapping.get()) + L" " + numeric(child.request.get()) + L" " + numeric(child.response.get()) + L" \"" + plan.argument + L"\"";
        auto environment = role ? role_environment() : std::vector<wchar_t>{};
        // DETACHED_PROCESS, not CREATE_NO_WINDOW: the helper gets no console at all, so no console host
        // is started for it under any theory. With the GUI subsystem (apps/viewer/CMakeLists.txt) that is
        // belt and braces. The two flags are mutually exclusive; the helper uses no console in any case.
        const DWORD flags = DETACHED_PROCESS | EXTENDED_STARTUPINFO_PRESENT | BELOW_NORMAL_PRIORITY_CLASS
            | (role ? CREATE_UNICODE_ENVIRONMENT : 0U);
        auto* const block = role ? environment.data() : nullptr;
        const BOOL started = plan.role == role_crash
            ? CreateProcessW(plan.program.c_str(), command.data(), nullptr, nullptr, TRUE,
                flags, block, nullptr, &startup.StartupInfo, &made)
            : CreateProcessAsUserW(token.get(), plan.program.c_str(), command.data(), nullptr, nullptr, TRUE,
                flags, block, nullptr, &startup.StartupInfo, &made);
        if (!started) {
            code = GetLastError();
            step = "process";
            return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? Outcome::missing : Outcome::failed;
        }
        child.process.reset(made.hProcess);
        const OwnedHandle thread(made.hThread);
        // Another program started by the game must not get them too.
        for (const auto value : inherited) SetHandleInformation(value, HANDLE_FLAG_INHERIT, 0);
        return Outcome::started;
    }

    Place place; // first, so that it is freed last
    ChildPlan plan;
    OwnedHandle program_file;
    Child child;
    const char* step{""};
    DWORD code{};
    Outcome outcome{Outcome::failed};
    std::atomic<bool> done{false};
};
} // namespace

int starts_under_way() noexcept { return under_way.load(); }

ChildStart start_child(const ChildPlan& plan, const std::chrono::milliseconds limit, const std::atomic<bool>* const cancelled, Child& child) {
    using Outcome = ChildStart::Outcome;
    using Clock = std::chrono::steady_clock;
    ChildStart result;
    auto attempt = std::make_shared<LaunchAttempt>(plan);
    const auto begin = Clock::now();
    const auto deadline = begin + limit;
    for (;;) {
        const auto now = Clock::now();
        result.took = now - begin;
        if (cancelled && cancelled->load()) result.outcome = Outcome::cancelled;
        else if (now >= deadline) result.outcome = Outcome::timed_out; // before a free place: no start without any time left
        else if (attempt->place.take()) break;
        else if (given_up.load() >= most_starts) result.outcome = Outcome::busy;
        else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        return result;
    }
    // The thread may outlive a Skip or a close, returning into this code, so the module that holds it must stay loaded. Pin before
    // the thread exists; if the pin fails, start nothing.
    if (!pin_this_module()) {
        result.outcome = Outcome::no_module;
        result.code = GetLastError();
        return result;
    }
    std::thread worker;
    try {
        worker = std::thread([attempt] { attempt->run(); });
    } catch (...) {
        result.outcome = Outcome::no_thread; // no thread owns the attempt, so it is cleaned up here; nothing was started
        return result;
    }
    if (!shader_runtime::detail::await_start(attempt->done, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()), cancelled, result.took)) {
        attempt->place.give_up(); // before the thread can be the last to hold the attempt
        worker.detach();
        result.outcome = cancelled && cancelled->load() ? Outcome::cancelled : Outcome::timed_out;
        return result;
    }
    worker.join(); // done is set: this returns at once
    result.outcome = attempt->outcome;
    result.step = attempt->step;
    result.code = attempt->code;
    if (result.outcome != Outcome::started) return result;
    // The start came back in time; take over everything it built.
    child.stop();
    child.mapping = std::move(attempt->child.mapping);
    child.request = std::move(attempt->child.request);
    child.response = std::move(attempt->child.response);
    child.job = std::move(attempt->child.job);
    child.process = std::move(attempt->child.process);
    child.shared = std::exchange(attempt->child.shared, nullptr); // ours now; the attempt must not unmap it
    return result;
}
} // namespace eawr::presentation::shader_runtime::helper
#endif
