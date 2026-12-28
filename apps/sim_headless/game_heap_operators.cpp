// The C++ allocation functions of sim_headless on Windows (eawr/platform/game_heap.hpp). The viewer library has its own in
// src/presentation/godot/ui/production_view.cpp, which also count allocations.

#include "eawr/platform/game_heap.hpp"

#include <new>

void* operator new(const std::size_t size) { return eawr::platform::game_heap::take(size); }
void* operator new[](const std::size_t size) { return eawr::platform::game_heap::take(size); }
void operator delete(void* memory) noexcept { eawr::platform::game_heap::give(memory); }
void operator delete[](void* memory) noexcept { eawr::platform::game_heap::give(memory); }
void operator delete(void* memory, std::size_t) noexcept { eawr::platform::game_heap::give(memory); }
void operator delete[](void* memory, std::size_t) noexcept { eawr::platform::game_heap::give(memory); }
