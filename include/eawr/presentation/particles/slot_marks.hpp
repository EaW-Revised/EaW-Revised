#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace eawr::presentation::particles {

// A set of pooled slots, marked in any order and any number of times, read back in slot order. One bit per slot: a
// frame that marks its few hundred busy slots out of tens of thousands reads one word per 64 slots to find them again,
// instead of looking at the state of every slot.
class SlotMarks final {
public:
    // Forgets every mark; slots `0 .. slots - 1` can be marked from now on.
    void reset(const std::size_t slots) {
        slots_ = slots;
        words_.assign((slots + 63U) / 64U, 0U);
    }
    // A slot outside the range is ignored.
    void mark(const std::size_t slot) noexcept {
        if (slot < slots_) words_[slot / 64U] |= std::uint64_t{1} << (slot % 64U);
    }
    void mark(const std::span<const std::size_t> slots) noexcept {
        for (const std::size_t slot : slots) mark(slot);
    }
    // Calls `visit(slot)` once per marked slot, ascending.
    template <class Visit>
    void each(Visit&& visit) const {
        for (std::size_t word = 0; word < words_.size(); ++word) {
            for (std::uint64_t bits = words_[word]; bits != 0U; bits &= bits - 1U)
                visit(word * 64U + static_cast<std::size_t>(std::countr_zero(bits)));
        }
    }

private:
    std::vector<std::uint64_t> words_;
    std::size_t slots_{};
};

} // namespace eawr::presentation::particles
