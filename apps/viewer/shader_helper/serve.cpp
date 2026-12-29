// The shader translator's own process (docs/behaviour/shader-helper.md). It verifies and loads the translator package, answers
// one request after another and ends with the game. It gets three handles and the package folder, never a mod's path.
#include "serve.hpp"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "../../../src/presentation/shader_stage/helper_protocol.hpp"
#include "eawr/presentation/shader_runtime.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <utility>
#include <vector>

namespace runtime = eawr::presentation::shader_runtime;
namespace helper = eawr::presentation::shader_runtime::helper;
namespace {
HANDLE handle(const wchar_t* text) { return reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(_wcstoui64(text, nullptr, 10))); }
int answer_requests(const HANDLE mapping, const HANDLE request, const HANDLE response, const std::filesystem::path& package) {
    auto* const memory = static_cast<std::byte*>(MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0));
    if (!memory) return 3;
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(memory, &region, sizeof(region)) || region.RegionSize < sizeof(helper::Exchange) + helper::capacity) return 4;
    helper::Exchange head;
    std::memcpy(&head, memory, sizeof(head));
    if (!helper::same_versions(head)) return 4;
    const auto say = [&](const helper::Status status, const std::size_t size) {
        helper::Exchange answer;
        answer.capacity = helper::capacity;
        answer.status = static_cast<std::uint32_t>(status);
        answer.answer_size = size;
        std::memcpy(memory, &answer, sizeof(answer));
    };
    const auto tell = [&](const helper::Status status, const std::size_t size) {
        say(status, size);
        return SetEvent(response) != FALSE;
    };
    runtime::Runtime library;
    if (library.open(package) != runtime::Status::ready) {
        tell(helper::Status::package_refused, 0U);
        return 5;
    }
    runtime::CompilerSession session(std::move(library));
    if (!runtime::compiler_identity(session)) {
        tell(helper::Status::package_refused, 0U);
        return 5;
    }
    if (!tell(helper::Status::ready, 0U)) return 6;
    while (WaitForSingleObject(request, INFINITE) == WAIT_OBJECT_0) {
        std::memcpy(&head, memory, sizeof(head));
        say(helper::Status::taken, 0U);
        if (head.request_size > helper::capacity) return 7;
        const auto* const begin = memory + sizeof(head);
        const std::vector<std::byte> bytes(begin, begin + static_cast<std::size_t>(head.request_size));
        const auto answer = helper::answer_request(session, bytes);
        if (answer.size() > helper::capacity) return 8;
        std::memcpy(memory + sizeof(head), answer.data(), answer.size());
        if (!tell(helper::Status::answered, answer.size())) return 6;
    }
    return 9;
}
} // namespace
int eawr::shader_helper::serve(const wchar_t* const mapping, const wchar_t* const request, const wchar_t* const response,
                               const wchar_t* const package) noexcept {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    try {
        return answer_requests(handle(mapping), handle(request), handle(response), package);
    } catch (...) {
        return 10;
    }
}
