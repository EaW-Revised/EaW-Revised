#pragma once

#include <cstddef>
#include <initializer_list>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace eawr::sim::tactical {

// A list that never changes once it is made. Copies share the rows, so a session and the snapshots it published can hold
// the same list without copying it (#5907). A new state is a new list.
template <class T>
class SharedList final {
public:
    SharedList() = default;
    SharedList(std::vector<T> rows)
        : rows_(rows.empty() ? nullptr : std::make_shared<const std::vector<T>>(std::move(rows))) {}
    SharedList(std::initializer_list<T> rows) : SharedList(std::vector<T>(rows)) {}

    [[nodiscard]] const T* data() const noexcept { return rows_ ? rows_->data() : nullptr; }
    [[nodiscard]] std::size_t size() const noexcept { return rows_ ? rows_->size() : 0; }
    [[nodiscard]] bool empty() const noexcept { return size() == 0; }
    [[nodiscard]] const T* begin() const noexcept { return data(); }
    [[nodiscard]] const T* end() const noexcept { return data() + size(); }
    [[nodiscard]] const T& operator[](const std::size_t index) const noexcept { return data()[index]; }
    // A list of its own to change.
    [[nodiscard]] std::vector<T> copy() const { return {begin(), end()}; }

private:
    std::shared_ptr<const std::vector<T>> rows_;
};

} // namespace eawr::sim::tactical
