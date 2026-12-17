#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace eawr::presentation::space {

// Dense ship indices like the other compose arrays. Growing a vector of maps
// can copy every active pose on MSVC. Here only the directory of pages moves.
// The owner grows or rolls back slots between batches of animation work.
template<class Row>
class ComposeSlotPages final {
public:
    ComposeSlotPages() = default;
    ComposeSlotPages(const ComposeSlotPages&) = delete;
    ComposeSlotPages& operator=(const ComposeSlotPages&) = delete;
    ComposeSlotPages(ComposeSlotPages&&) noexcept = default;
    ComposeSlotPages& operator=(ComposeSlotPages&&) noexcept = default;

    [[nodiscard]] std::size_t size() const noexcept {
        return pages_.empty() ? 0 : (pages_.size() - 1) * page_size + pages_.back().size();
    }
    Row& operator[](std::size_t ship) noexcept { return pages_[ship / page_size][ship % page_size]; }
    const Row& operator[](std::size_t ship) const noexcept { return pages_[ship / page_size][ship % page_size]; }

    void clear() noexcept { pages_.clear(); }

    void resize(std::size_t count) {
        const auto before = size();
        if (count == before) return;
        if (count < before) return truncate(count);
        try {
            while (size() < count) {
                if (pages_.empty() || pages_.back().size() == page_size) {
                    auto& page = pages_.emplace_back();
                    page.reserve(page_size);
                }
                auto& page = pages_.back();
                page.resize(page.size() + std::min(page_size - page.size(), count - size()));
            }
        } catch (...) {
            // A failed append can be retried at the same indices.
            truncate(before);
            throw;
        }
    }

private:
    static constexpr std::size_t page_size = 128;
    std::vector<std::vector<Row>> pages_;

    void truncate(std::size_t count) noexcept {
        if (count == 0) return clear();
        const auto last = (count - 1) / page_size;
        while (pages_.size() > last + 1) pages_.pop_back();
        pages_.back().resize(count - last * page_size);
    }
};

} // namespace eawr::presentation::space
