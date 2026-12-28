#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace eawr::core::perf_diag {

// The last `capacity` records of a run, for the files written at its end (one thread, no locks). It grows as records
// come; once full a new record replaces the oldest one, which is counted in dropped().
template <class T>
class RunHistory final {
public:
    explicit RunHistory(const std::size_t capacity) : capacity_(capacity > 0 ? capacity : 1) {}

    void push(const T& value) {
        if (records_.size() < capacity_) {
            records_.push_back(value);
            return;
        }
        records_[oldest_] = value;
        oldest_ = (oldest_ + 1) % capacity_;
        ++dropped_;
    }

    // Oldest kept record first. Leaves the history as it is: a run may write its files more than once.
    template <class Sink>
    void for_each(Sink&& sink) const {
        for (std::size_t i = oldest_; i < records_.size(); ++i) sink(records_[i]);
        for (std::size_t i = 0; i < oldest_; ++i) sink(records_[i]);
    }

    [[nodiscard]] std::size_t size() const noexcept { return records_.size(); }
    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }

private:
    std::size_t capacity_;
    std::size_t oldest_{};      // stays 0 until the history is full
    std::vector<T> records_;
    std::uint64_t dropped_{};
};

} // namespace eawr::core::perf_diag
