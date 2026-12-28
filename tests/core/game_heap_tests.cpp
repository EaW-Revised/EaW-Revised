// Contracts of the game heap (eawr/platform/game_heap.hpp): the setting, which allocator each system uses, blocks that cross
// threads both ways, and that memory which is free goes back to the system. This binary replaces `new` and `delete` with the
// game heap like the viewer library does, so the standard library's own allocations run through it as well.

#include "../support/check.hpp"
#include "eawr/platform/game_heap.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace game_heap = eawr::platform::game_heap;

void* operator new(const std::size_t size) { return game_heap::take(size); }
void* operator new[](const std::size_t size) { return game_heap::take(size); }
void operator delete(void* memory) noexcept { game_heap::give(memory); }
void operator delete[](void* memory) noexcept { game_heap::give(memory); }
void operator delete(void* memory, std::size_t) noexcept { game_heap::give(memory); }
void operator delete[](void* memory, std::size_t) noexcept { game_heap::give(memory); }

namespace {

eawr::testing::Checker checker;
void expect(const bool condition, const char* const message) { checker.check(condition, message, std::cerr); }

void the_setting_overrides_the_default() {
    expect(game_heap::choose_mimalloc("mimalloc", false), "mimalloc turns it on");
    expect(!game_heap::choose_mimalloc("system", true), "system turns it off");
    for (const std::string_view text : {"", "1", "off", "MIMALLOC", "mimalloc ", "systems"}) {
        expect(game_heap::choose_mimalloc(text, true), "other text keeps the default: on");
        expect(!game_heap::choose_mimalloc(text, false), "other text keeps the default: off");
    }
}

// `expected` is what CTest set EAWR_GAME_HEAP to.
void the_process_uses_the_chosen_heap(const std::string_view expected) {
#if defined(_WIN32)
    expect(game_heap::name() == expected, "Windows follows EAWR_GAME_HEAP");
#else
    static_cast<void>(expected);
    expect(std::string_view(game_heap::name()) == "system", "every other system keeps the C runtime's heap");
#endif
    expect(game_heap::uses_mimalloc() == (std::string_view(game_heap::name()) == "mimalloc"), "name and choice agree");
}

void blocks_are_usable_and_aligned() {
    std::vector<std::pair<unsigned char*, std::size_t>> blocks;
    for (std::size_t size = 0; size < 300'000; size = size * 2 + 1) {
        auto* const block = static_cast<unsigned char*>(game_heap::take(size));
        expect(block != nullptr, "a block, also for size 0");
        expect(size < alignof(std::max_align_t) || reinterpret_cast<std::uintptr_t>(block) % alignof(std::max_align_t) == 0,
            "aligned for every ordinary type");
        std::memset(block, static_cast<int>(size % 251), size);
        blocks.emplace_back(block, size);
    }
    for (const auto& [block, size] : blocks) {
        expect(std::all_of(block, block + size, [&](const unsigned char byte) { return byte == size % 251; }), "contents kept");
        game_heap::give(block);
    }
    game_heap::give(nullptr);
}

void a_size_nobody_has_throws() {
    bool thrown = false;
    try {
        game_heap::give(game_heap::take(std::numeric_limits<std::size_t>::max() / 4));
    } catch (const std::bad_alloc&) {
        thrown = true;
    }
    expect(thrown, "std::bad_alloc for a size the system cannot give");
}

// A step takes memory on its workers and frees it on the simulation thread, and the other way round.
void blocks_cross_threads() {
    constexpr std::size_t threads = 4, rounds = 40;
    std::vector<std::vector<std::unique_ptr<std::string>>> from_worker(threads), from_here(threads);
    std::size_t wrong = 0;
    for (std::size_t round = 0; round < rounds; ++round) {
        for (auto& list : from_here) {
            list.clear();
            for (std::size_t i = 0; i < 500; ++i) list.push_back(std::make_unique<std::string>(16 + i % 90, 'h'));
        }
        std::vector<std::thread> workers;
        for (std::size_t w = 0; w < threads; ++w) {
            workers.emplace_back([&, w] {
                from_here[w].clear(); // taken by the main thread
                for (std::size_t i = 0; i < 500; ++i) from_worker[w].push_back(std::make_unique<std::string>(16 + i % 90, 'w'));
            });
        }
        for (auto& worker : workers) worker.join();
        for (auto& list : from_worker) {
            for (std::size_t i = 0; i < list.size(); ++i) wrong += *list[i] != std::string(16 + i % 90, 'w');
            list.clear(); // taken by a thread that has ended
        }
    }
    expect(wrong == 0, "blocks keep their contents across threads");
}

void free_memory_goes_back() {
    constexpr std::uint64_t mib = 1024 * 1024;
    expect(game_heap::usage().valid == game_heap::uses_mimalloc(), "usage is known for mimalloc only");
    if (!game_heap::uses_mimalloc()) {
        game_heap::give_back_free_memory(); // allowed, does nothing
        return;
    }
    std::map<int, std::vector<unsigned char>> held;
    for (int i = 0; i < 2000; ++i) held[i].assign(64 * 1024, 1); // 125 MiB
    game_heap::give_back_free_memory();
    const auto full = game_heap::usage();
    held.clear();
    game_heap::give_back_free_memory();
    const auto empty = game_heap::usage();
    std::cout << "committed MiB with 125 MiB held / after: " << full.committed / mib << " / " << empty.committed / mib << '\n';
    expect(full.committed >= 125 * mib, "held memory is counted");
    expect(empty.committed + 100 * mib < full.committed, "free memory went back to the system");
}

} // namespace

int main(const int argc, const char* const* const argv) {
    the_setting_overrides_the_default();
    the_process_uses_the_chosen_heap(argc > 1 ? argv[1] : "mimalloc");
    blocks_are_usable_and_aligned();
    a_size_nobody_has_throws();
    blocks_cross_threads();
    free_memory_goes_back();
    if (checker.failures != 0) {
        std::cerr << checker.failures << " game heap check(s) failed\n";
        return 1;
    }
    std::cout << "game heap contracts passed on " << game_heap::name() << '\n';
    return 0;
}
