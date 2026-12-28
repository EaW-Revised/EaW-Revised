#include "eawr/platform/game_heap.hpp"

#include <atomic>
#include <cstdlib>
#include <new>

#if defined(EAWR_GAME_HEAP_MIMALLOC)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <mimalloc.h>
#include <mimalloc-stats.h>
#endif

namespace eawr::platform::game_heap {

bool choose_mimalloc(const std::string_view setting, const bool default_mimalloc) noexcept {
    if (setting == "mimalloc") return true;
    if (setting == "system") return false;
    return default_mimalloc;
}

#if defined(EAWR_GAME_HEAP_MIMALLOC)

namespace {

// Constant-initialized: `new` can run before any constructor of this binary. 0 = not read yet.
enum : int { unread = 0, mimalloc_heap = 1, system_heap = 2 };
constinit std::atomic<int> chosen{unread};

// Two threads may both read the environment here; they read the same text and store the same answer.
[[nodiscard]] bool read_choice() noexcept {
    char text[16]{};
    // No C++ and no C runtime environment here: this runs inside the first `new`. Longer text is no known setting.
    const DWORD length = GetEnvironmentVariableA("EAWR_GAME_HEAP", text, static_cast<DWORD>(sizeof(text)));
    const std::string_view setting = length < sizeof(text) ? std::string_view(text, length) : std::string_view{};
    const bool mimalloc = choose_mimalloc(setting, EAWR_GAME_HEAP_DEFAULT_MIMALLOC != 0);
    chosen.store(mimalloc ? mimalloc_heap : system_heap, std::memory_order_relaxed);
    return mimalloc;
}

} // namespace

bool uses_mimalloc() noexcept {
    const int now = chosen.load(std::memory_order_relaxed);
    return now == unread ? read_choice() : now == mimalloc_heap;
}

void* take(const std::size_t size) {
    if (void* memory = uses_mimalloc() ? mi_malloc(size) : std::malloc(size == 0 ? 1 : size)) return memory;
    throw std::bad_alloc();
}

void give(void* const memory) noexcept {
    if (uses_mimalloc()) mi_free(memory);
    else std::free(memory);
}

void give_back_free_memory() noexcept {
    if (uses_mimalloc()) mi_collect(true);
}

Usage usage() noexcept {
    if (!uses_mimalloc()) return {};
    mi_stats_t_decl(stats);
    if (!mi_stats_get(&stats)) return {};
    const auto bytes = [](const std::int64_t value) { return value > 0 ? static_cast<std::uint64_t>(value) : 0U; };
    return {bytes(stats.allocated.current), bytes(stats.committed.current), bytes(stats.reserved.current), true};
}

#else

bool uses_mimalloc() noexcept { return false; }

void* take(const std::size_t size) {
    if (void* memory = std::malloc(size == 0 ? 1 : size)) return memory;
    throw std::bad_alloc();
}

void give(void* const memory) noexcept { std::free(memory); }
void give_back_free_memory() noexcept {}
Usage usage() noexcept { return {}; }

#endif

const char* name() noexcept { return uses_mimalloc() ? "mimalloc" : "system"; }

} // namespace eawr::platform::game_heap
