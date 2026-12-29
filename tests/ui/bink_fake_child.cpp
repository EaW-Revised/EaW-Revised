#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "../../src/presentation/godot/ui/bink_protocol.hpp"
#include "../../src/presentation/shader_stage/helper_role.hpp"
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
using namespace eawr::presentation::godot_backend;
namespace helper = eawr::presentation::shader_runtime::helper;
// It offers the role like EAWR.exe, for a build with this name (bink_child_tests.cpp).
extern const helper::RoleRecord fake_role_record;
constinit const helper::RoleRecord fake_role_record = helper::role_record("fake-build");
namespace {
// What every helper gets (docs/behaviour/shader-helper.md, SHP-04): low integrity and a job with one process.
bool confined() {
    HANDLE token{};
    alignas(TOKEN_MANDATORY_LABEL) unsigned char label[256]{};
    DWORD size{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    const bool read = GetTokenInformation(token, TokenIntegrityLevel, label, sizeof(label), &size) != FALSE;
    CloseHandle(token);
    if (!read) return false;
    const auto sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(label)->Label.Sid;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    return *GetSidSubAuthority(sid, static_cast<DWORD>(*GetSidSubAuthorityCount(sid) - 1)) == SECURITY_MANDATORY_LOW_RID
        && QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &limits, sizeof(limits), nullptr)
        && limits.BasicLimitInformation.ActiveProcessLimit == 1;
}
} // namespace
int wmain(int argc, wchar_t** argv) {
    const volatile std::uint32_t& offered = fake_role_record.role;
    wchar_t sign[2]{};
    const bool marked = GetEnvironmentVariableW(helper::role_variable, sign, 2) == 1 && sign[0] == L'1';
    if (marked && argc == 8 && helper::role_switch == argv[1] && helper::role_number == argv[2] && helper::role_film == argv[3]
        && offered == helper::role_version) {
        argv += 3;
        argc -= 3;
    } else if (marked) {
        return 2;
    }
    if (argc != 5 || !confined()) return 2;
    auto mapping = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(_wcstoui64(argv[1], nullptr, 10)));
    auto request = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(_wcstoui64(argv[2], nullptr, 10)));
    auto response = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(_wcstoui64(argv[3], nullptr, 10)));
    auto* e = static_cast<BinkExchange*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    if (!e) return 3;
    auto* source = reinterpret_cast<std::uint8_t*>(e + 1);
    const auto mode = source[e->source_size - 1];
    if (mode == 1) {
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
        RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 0, nullptr);
        return 4;
    }
    if (mode == 2) { Sleep(60000); return 5; } // simulated startup hang
    e->width = 2; e->height = 3; e->frames = 1; e->rate_numerator = 30; e->rate_denominator = 1;
    e->output_size = 24; e->status = 1;
    if (mode == 4) e->width = 3;
    // #9022 audio modes (the parent sized the slot from the one-track fixture's header).
    const bool audio = mode >= 8 && mode <= 12 && e->audio_slot != 0;
    if (audio) {
        e->audio_rate = 48000; e->audio_bits = 16; e->audio_channels = 2; e->audio_max = 16;
        if (mode == 10) e->audio_channels = 1;            // disagrees with the header: video only
        if (mode == 12) e->audio_max = e->audio_slot + 4; // bound outside the slot: video only
    }
    SetEvent(response);
    while (WaitForSingleObject(request, INFINITE) == WAIT_OBJECT_0) {
        if (mode == 3) { Sleep(60000); break; } // simulated frame hang
        if (mode == 7) break; // truncated response: child exits without signalling
        std::memset(source + e->source_size, 42, 24);
        e->selected_frame = 1; // the one-based frame just decoded, as the helper reports it with or without tracing
        if (audio) {
            const std::int16_t pcm[4]{-32768, 100, 7, 32767};
            std::memcpy(reinterpret_cast<std::uint8_t*>(e) + bink_audio_offset(e->source_size, 24), pcm, sizeof(pcm));
            e->audio_size = mode == 9 ? 6 : mode == 11 ? 20 : 8;
        }
        e->status = mode == 6 ? 2 : 1;
        if (mode == 5) e->output_size = 23;
        SetEvent(response);
    }
    UnmapViewOfFile(e);
    return 0;
}
