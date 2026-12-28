#include "eawr/presentation/shader_helper.hpp"
#include "helper_protocol.hpp"
#include "internal.hpp"

#include <string>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <array>
#include <cstring>
#include <vector>
#endif

namespace eawr::presentation::shader_runtime {
namespace {
StageResult refused(const DiagnosticPhase phase, const DiagnosticReason reason, const char* detail) {
    return {{}, {{phase, reason, Severity::error, std::nullopt, detail}}};
}
} // namespace
#ifdef _WIN32
namespace {
class Handle final {
public:
    Handle() = default;
    explicit Handle(const HANDLE value) : value_(value) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    void reset(const HANDLE value = nullptr) noexcept {
        if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_);
        value_ = value;
    }
    [[nodiscard]] HANDLE get() const noexcept { return value_; }
    [[nodiscard]] HANDLE* out() noexcept { reset(); return &value_; }
    explicit operator bool() const noexcept { return value_ && value_ != INVALID_HANDLE_VALUE; }
private:
    HANDLE value_{};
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
bool low_token(Handle& result) {
    Handle own;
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
} // namespace

struct Helper::Impl {
    explicit Impl(HelperSettings values) : settings(std::move(values)) {}
    ~Impl() { stop(); }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    enum class Wait { answered, ended, timeout, cancelled };

    [[nodiscard]] bool running() const noexcept { return process && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT; }
    void stop() noexcept {
        if (job) TerminateJobObject(job.get(), 1);
        if (process) WaitForSingleObject(process.get(), 3000);
        if (exchange) UnmapViewOfFile(exchange);
        exchange = nullptr;
        process.reset(); job.reset(); mapping.reset(); request.reset(); response.reset();
    }
    Wait wait(const std::atomic<bool>* cancelled) const {
        const std::array<HANDLE, 2> handles{response.get(), process.get()};
        const auto deadline = std::chrono::steady_clock::now() + settings.time_limit;
        for (;;) {
            const auto result = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, 25);
            if (result == WAIT_OBJECT_0) return Wait::answered;
            if (result != WAIT_TIMEOUT) return Wait::ended;
            if (cancelled && cancelled->load()) return Wait::cancelled;
            if (std::chrono::steady_clock::now() >= deadline) return Wait::timeout;
        }
    }
    // The head as it is now, read once.
    [[nodiscard]] helper::Exchange head() const {
        helper::Exchange copy;
        std::memcpy(&copy, exchange, sizeof(copy));
        return copy;
    }
    bool fail_start(const char* step) {
        const auto code = GetLastError();
        note = std::string("the translator's helper program could not start (") + step + ", Windows error " + std::to_string(code) + ")";
        stop();
        return false;
    }
    bool missing() {
        note = "the translator's helper program is missing";
        stop();
        return false;
    }
    bool launch() {
        // Never a name the system would look up in the current folder.
        if (!full_path(settings.program)) return missing();
        SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        constexpr std::uint64_t size = sizeof(helper::Exchange) + helper::capacity;
        mapping.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, static_cast<DWORD>(size >> 32U),
            static_cast<DWORD>(size & 0xffffffffU), nullptr));
        request.reset(CreateEventW(&inherit, FALSE, FALSE, nullptr));
        response.reset(CreateEventW(&inherit, FALSE, FALSE, nullptr));
        if (!mapping || !request || !response) return fail_start("shared memory");
        exchange = MapViewOfFile(mapping.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
        if (!exchange) return fail_start("shared memory");
        helper::Exchange first;
        first.capacity = helper::capacity;
        std::memcpy(exchange, &first, sizeof(first));

        // One process, a memory limit, no windows or clipboard, no error dialog, and an end together with the game.
        job.reset(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS
            | JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        limits.BasicLimitInformation.ActiveProcessLimit = 1;
        limits.ProcessMemoryLimit = settings.memory_bytes;
        JOBOBJECT_BASIC_UI_RESTRICTIONS windows{JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS | JOB_OBJECT_UILIMIT_EXITWINDOWS
            | JOB_OBJECT_UILIMIT_GLOBALATOMS | JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD
            | JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD};
        if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))
            || !SetInformationJobObject(job.get(), JobObjectBasicUIRestrictions, &windows, sizeof(windows))) return fail_start("limits");

        Handle token;
        if (!low_token(token)) return fail_start("rights");
        // In the job from its first moment: if the game dies here, no helper stays behind.
        Attributes attributes(2);
        HANDLE jobs[]{job.get()};
        std::array<HANDLE, 3> inherited{mapping.get(), request.get(), response.get()};
        if (!attributes.get() || !UpdateProcThreadAttribute(attributes.get(), 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                sizeof(inherited), nullptr, nullptr)
            || !UpdateProcThreadAttribute(attributes.get(), 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, jobs, sizeof(jobs), nullptr, nullptr))
            return fail_start("handles");
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = attributes.get();
        PROCESS_INFORMATION child{};
        const auto numeric = [](const HANDLE value) { return std::to_wstring(reinterpret_cast<std::uintptr_t>(value)); };
        // A Windows path holds no quote; the executable is also passed on its own.
        auto command = L"\"" + settings.program + L"\" " + numeric(mapping.get()) + L" " + numeric(request.get())
            + L" " + numeric(response.get()) + L" \"" + settings.package + L"\"";
        if (!CreateProcessAsUserW(token.get(), settings.program.c_str(), command.data(), nullptr, nullptr, TRUE,
                CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr,
                &startup.StartupInfo, &child)) {
            const auto code = GetLastError();
            return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? missing() : fail_start("process");
        }
        process.reset(child.hProcess);
        const Handle thread(child.hThread);
        // Another program started by the game must not get them too.
        for (const auto value : inherited) SetHandleInformation(value, HANDLE_FLAG_INHERIT, 0);
        ++starts;
        effects = 0;
        return true;
    }
    // Starts the helper when none runs. The first wait is for the package it verifies and loads.
    std::optional<StageResult> ensure(const std::atomic<bool>* cancelled) {
        constexpr auto package = DiagnosticPhase::package_load;
        if (absent) return refused(package, DiagnosticReason::dependency_unavailable, "the translator's helper program is not available");
        // It may have ended while nothing was asked of it; that is no effect's fault.
        if (process && !running()) stop();
        if (process) return {};
        if (!launch()) {
            absent = true;
            return refused(package, DiagnosticReason::dependency_unavailable, "the translator's helper program is not available");
        }
        const auto result = wait(cancelled);
        const auto first = result == Wait::answered ? head() : helper::Exchange{};
        if (first.status == static_cast<std::uint32_t>(helper::Status::ready) && helper::same_versions(first)) {
            got_ready = true;
            return {};
        }
        const auto status = first.status;
        stop();
        if (result == Wait::cancelled) return refused(package, DiagnosticReason::cancelled, "shader operation cancelled");
        absent = true;
        if (status == static_cast<std::uint32_t>(helper::Status::package_refused)) {
            note = "the translator's helper program refused the translator package";
            return refused(package, DiagnosticReason::dependency_integrity, "the translator's helper program refused the package");
        }
        if (status == static_cast<std::uint32_t>(helper::Status::ready)) {
            note = "the translator's helper program belongs to another version of the game";
            return refused(package, DiagnosticReason::dependency_abi, "the translator's helper program has another version");
        }
        note = result == Wait::timeout ? "the translator's helper program did not get ready in time" : "the translator's helper program ended at its start";
        return refused(package, DiagnosticReason::dependency_unavailable, "the translator's helper program is not available");
    }
    // The request in the shared memory ended badly. Only a request the helper has begun to read is to blame for it.
    StageResult fail(const char* what) {
        const bool taken = exchange && head().status != static_cast<std::uint32_t>(helper::Status::waiting);
        stop();
        failure = taken;
        note = std::string("the translator's helper program ") + what;
        if (++in_a_row >= settings.failures_in_a_row) {
            absent = true;
            note += "; it is not started again in this load";
        }
        if (!taken) return refused(DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable, "the translator's helper program is not available");
        return refused(DiagnosticPhase::stage_compile, DiagnosticReason::translator_stopped, "the translator's helper program stopped");
    }

    HelperSettings settings;
    Handle mapping, request, response, job, process;
    void* exchange{};
    std::string note, layer;
    std::size_t starts{}, effects{}, in_a_row{};
    std::atomic<bool> busy{};
    bool absent{}, failure{}, got_ready{};
};

StageResult Helper::translate(const assets::EffectProgram& program, const PreparedStageRequest& asked, const std::atomic<bool>* cancelled) {
    auto& state = *impl_;
    struct Busy { std::atomic<bool>& flag; explicit Busy(std::atomic<bool>& value) : flag(value) { flag = true; } ~Busy() { flag = false; } };
    const Busy busy(state.busy);
    if (cancelled && cancelled->load()) return refused(DiagnosticPhase::stage_input, DiagnosticReason::cancelled, "shader operation cancelled");
    const auto request = helper::encode_request(program, asked);
    if (request.size() > helper::capacity) return refused(DiagnosticPhase::stage_input, DiagnosticReason::budget_exceeded, "stage input budget exceeded");
    if (auto problem = state.ensure(cancelled)) return std::move(*problem);

    helper::Exchange head;
    head.capacity = helper::capacity;
    head.request_size = request.size();
    std::memcpy(static_cast<std::byte*>(state.exchange) + sizeof(head), request.data(), request.size());
    std::memcpy(state.exchange, &head, sizeof(head));
    if (!SetEvent(state.request.get())) return state.fail("could not be asked");
    switch (state.wait(cancelled)) {
    case Impl::Wait::answered: break;
    case Impl::Wait::ended: return state.fail("ended while it translated");
    case Impl::Wait::timeout: return state.fail("ran over the time limit");
    case Impl::Wait::cancelled:
        state.stop(); // it still works on the stage; the next one gets a new helper
        return refused(DiagnosticPhase::stage_compile, DiagnosticReason::cancelled, "shader operation cancelled");
    }
    const auto answer = state.head();
    if (answer.status != static_cast<std::uint32_t>(helper::Status::answered) || !helper::same_versions(answer) || answer.answer_size > helper::capacity)
        return state.fail("gave an answer that is not valid");
    // A copy of our own first: the helper could change the shared memory while we check it.
    const auto* begin = static_cast<const std::byte*>(state.exchange) + sizeof(head);
    const std::vector<std::byte> bytes(begin, begin + static_cast<std::size_t>(answer.answer_size));
    auto result = helper::decode_answer(bytes, asked);
    if (!result) return state.fail("gave an answer that is not valid");
    if (result->artifact) state.in_a_row = 0; // a refusal says nothing about whether the helper works
    return std::move(*result);
}
void Helper::next_effect(const std::string_view layer) {
    auto& state = *impl_;
    const auto limit = state.settings.effects_per_helper;
    if (state.process && (layer != state.layer || (limit != 0U && ++state.effects >= limit))) state.stop();
    state.layer = layer;
}
#else
struct Helper::Impl {
    explicit Impl(HelperSettings values) : settings(std::move(values)) {}
    HelperSettings settings;
    std::string note;
    std::size_t starts{};
    std::atomic<bool> busy{};
    bool absent{true}, failure{}, got_ready{};
    [[nodiscard]] bool running() const noexcept { return false; }
};
StageResult Helper::translate(const assets::EffectProgram&, const PreparedStageRequest&, const std::atomic<bool>*) {
    return refused(DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable, "the translator's helper program is for Windows only");
}
void Helper::next_effect(std::string_view) {}
#endif

Helper::Helper(HelperSettings settings) : impl_(std::make_unique<Impl>(std::move(settings))) {}
Helper::~Helper() = default;
bool Helper::take_failure() noexcept { return std::exchange(impl_->failure, false); }
std::string Helper::take_note() { return std::exchange(impl_->note, {}); }
std::size_t Helper::starts() const noexcept { return impl_->starts; }
bool Helper::running() const noexcept { return impl_->running(); }
bool Helper::busy() const noexcept { return impl_->busy.load(); }
bool Helper::cannot_run() const noexcept { return impl_->absent && !impl_->got_ready; }
} // namespace eawr::presentation::shader_runtime
