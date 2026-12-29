// A stand-in for the translator's own process that misbehaves on purpose. EAWR_FAKE_HELPER names how; the client passes the
// environment on. No translator package is needed or loaded.
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "../../../src/presentation/shader_stage/helper_role.hpp"

#include <cstring>
#include <string>
#include <vector>

namespace runtime = eawr::presentation::shader_runtime;
namespace helper = eawr::presentation::shader_runtime::helper;
namespace {
std::wstring variable(const wchar_t* name) {
    std::wstring value(32768, L'\0');
    value.resize(GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size())));
    return value;
}
HANDLE handle(const wchar_t* text) { return reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(_wcstoui64(text, nullptr, 10))); }
std::vector<std::byte> refusal(const runtime::DiagnosticReason reason) {
    return helper::encode_answer({{}, {{runtime::DiagnosticPhase::stage_compile, reason, runtime::Severity::error, {}, {}}}});
}
// What the client takes away: writing a file beside this program's own folder, a child process, more memory than the limit.
bool confined() {
    const auto file = CreateFileW(variable(L"EAWR_FAKE_HELPER_FILE").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) { CloseHandle(file); return false; }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    std::wstring self(32768, L'\0');
    self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    if (CreateProcessW(self.c_str(), nullptr, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child)) {
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
        return false;
    }
    auto* const memory = VirtualAlloc(nullptr, std::size_t{256U} * 1024U * 1024U, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (memory) { VirtualFree(memory, 0, MEM_RELEASE); return false; }
    return true;
}
} // namespace
// It offers the role like EAWR.exe, for a build with this name (helper_tests.cpp).
extern const helper::RoleRecord fake_role_record;
constinit const helper::RoleRecord fake_role_record = helper::role_record("0.3.16+1111111111111111111111111111111111111111+gcsync1");
int wmain(int argc, wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const volatile std::uint32_t& offered = fake_role_record.role;
    if (argc == 8 && helper::role_switch == argv[1] && helper::role_number == argv[2] && helper::role_shader == argv[3]
        && offered == helper::role_version && variable(helper::role_variable) == L"1") {
        argv += 3;
        argc -= 3;
    } else if (!variable(helper::role_variable).empty()) {
        return 2;
    }
    if (argc != 5) return 2;
    const auto mode = variable(L"EAWR_FAKE_HELPER");
    auto* const memory = static_cast<std::byte*>(MapViewOfFile(handle(argv[1]), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0));
    if (!memory) return 3;
    helper::Exchange head;
    const auto say = [&](const helper::Status status, const std::uint64_t size) {
        head = {};
        head.capacity = helper::capacity;
        head.status = static_cast<std::uint32_t>(status);
        head.answer_size = size;
        if (mode == L"old-checks") --head.checks;
        if (mode == L"old-protocol") --head.version;
        std::memcpy(memory, &head, sizeof(head));
        if (status != helper::Status::taken) SetEvent(handle(argv[3]));
    };
    if (mode == L"start-hangs") Sleep(INFINITE);
    if (mode == L"start-ends") return 4;
    if (mode == L"package-refused") { say(helper::Status::package_refused, 0U); return 5; }
    say(helper::Status::ready, 0U);
    unsigned requests{};
    while (WaitForSingleObject(handle(argv[2]), INFINITE) == WAIT_OBJECT_0) {
        std::memcpy(&head, memory, sizeof(head));
        if (mode == L"ends-before-reading") return 8;
        const std::vector<std::byte> bytes(memory + sizeof(head), memory + sizeof(head) + static_cast<std::size_t>(head.request_size));
        say(helper::Status::taken, 0U);
        ++requests;
        if (mode == L"hangs" || (mode == L"second-hangs" && requests == 2U)) Sleep(INFINITE);
        if (mode == L"ends") return 6;
        if (mode == L"faults") RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 0, nullptr);
        if (mode == L"too-much") { say(helper::Status::answered, helper::capacity + 1U); continue; }
        if (mode == L"far-too-much") { say(helper::Status::answered, ~std::uint64_t{}); continue; }
        if (mode == L"no-status") { say(helper::Status::ready, 0U); continue; }
        std::vector<std::byte> answer;
        if (mode == L"nonsense") answer.assign(4096U, std::byte{0x5a});
        else if (mode == L"empty") answer.clear();
        else if (mode == L"another-reason") answer = refusal(runtime::DiagnosticReason::dependency_integrity);
        else if (mode == L"tail") { answer = refusal(runtime::DiagnosticReason::invalid_shader); answer.push_back(std::byte{0}); }
        else if (mode == L"confined") answer = refusal(confined() ? runtime::DiagnosticReason::invalid_shader : runtime::DiagnosticReason::backend_failure);
        else answer = refusal(helper::decode_request(bytes) ? runtime::DiagnosticReason::invalid_shader : runtime::DiagnosticReason::malformed_stage);
        std::memcpy(memory + sizeof(head), answer.data(), answer.size());
        say(helper::Status::answered, answer.size());
        if (mode == L"ends-idle") return 9;
    }
    return 7;
}
