#pragma once

// Where this program's C++ `new` gets its memory: from the C runtime, or on Windows from mimalloc (third_party/mimalloc),
// which keeps free blocks per thread. A battle step makes thousands of small allocations, many of them on a worker that the
// simulation thread frees later, and the Windows heap took about a quarter of that thread's time.
//
// The choice is read once, at the first allocation of the process, and never changes, so a block always goes back to the
// allocator it came from. EAWR_GAME_HEAP=system or EAWR_GAME_HEAP=mimalloc in the environment overrides the build's
// default (EAWR_GAME_HEAP_DEFAULT in src/platform/game_heap/CMakeLists.txt). A launch option would come too late: the first
// allocations run while the library loads. Results never depend on the choice.
//
// Only C++ `new` and `delete` of our own binary go through here. The engine's objects and arrays use the engine's allocator
// on both sides, and std::malloc/std::free stay the C runtime's (docs/performance/game-heap.md).

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace eawr::platform::game_heap {

// The setting's text against the build's default: any other text keeps the default.
[[nodiscard]] bool choose_mimalloc(std::string_view setting, bool default_mimalloc) noexcept;

// True when this process takes its C++ memory from mimalloc. Always false in a build without it (every system but Windows).
[[nodiscard]] bool uses_mimalloc() noexcept;
// "mimalloc" or "system", for the log.
[[nodiscard]] const char* name() noexcept;

// The bodies of `operator new` and `operator delete`. take() throws std::bad_alloc; give() accepts a null pointer.
[[nodiscard]] void* take(std::size_t size);
void give(void* memory) noexcept;

// Gives memory that is free now back to the system, without waiting for mimalloc's own delay. Any thread; does nothing with
// the C runtime's heap, which has its own call (eawr/diagnostics/heap_compaction.hpp).
void give_back_free_memory() noexcept;

struct Usage final {
    std::uint64_t allocated{}; // blocks in use, as mimalloc last counted them
    std::uint64_t committed{};
    std::uint64_t reserved{};
    bool valid{};              // false with the C runtime's heap: the Windows heap report covers that one
};
[[nodiscard]] Usage usage() noexcept;

} // namespace eawr::platform::game_heap
