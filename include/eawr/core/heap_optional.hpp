#pragma once

#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

namespace eawr::core {

// An optional<T> whose storage lives on the heap while it holds a value: sizeof is one pointer, an empty one costs no
// heap block. For a large T that is empty in most records (std::optional<T> reserves sizeof(T) inline in every record,
// whether it holds a value or not). Copies are deep, so it behaves as a value like std::optional does; the interface is
// the subset of std::optional the callers use.
template <class T>
class HeapOptional final {
public:
    HeapOptional() noexcept = default;
    HeapOptional(std::nullopt_t) noexcept {}
    HeapOptional(const T& value) : storage_(std::make_unique<T>(value)) {}
    HeapOptional(T&& value) : storage_(std::make_unique<T>(std::move(value))) {}
    HeapOptional(const std::optional<T>& value) { if (value) storage_ = std::make_unique<T>(*value); }
    HeapOptional(std::optional<T>&& value) { if (value) storage_ = std::make_unique<T>(std::move(*value)); }
    HeapOptional(const HeapOptional& other) : storage_(other.storage_ ? std::make_unique<T>(*other.storage_) : nullptr) {}
    HeapOptional(HeapOptional&&) noexcept = default;
    ~HeapOptional() = default;

    HeapOptional& operator=(const HeapOptional& other) {
        if (this == &other) return *this;
        if (!other.storage_) storage_.reset();
        else if (storage_) *storage_ = *other.storage_;
        else storage_ = std::make_unique<T>(*other.storage_);
        return *this;
    }
    HeapOptional& operator=(HeapOptional&&) noexcept = default;
    HeapOptional& operator=(std::nullopt_t) noexcept { storage_.reset(); return *this; }
    HeapOptional& operator=(const T& value) {
        if (storage_) *storage_ = value; else storage_ = std::make_unique<T>(value);
        return *this;
    }
    HeapOptional& operator=(T&& value) {
        if (storage_) *storage_ = std::move(value); else storage_ = std::make_unique<T>(std::move(value));
        return *this;
    }

    template <class... Args>
    T& emplace(Args&&... args) {
        storage_ = std::make_unique<T>(std::forward<Args>(args)...);
        return *storage_;
    }
    void reset() noexcept { storage_.reset(); }

    [[nodiscard]] bool has_value() const noexcept { return storage_ != nullptr; }
    explicit operator bool() const noexcept { return storage_ != nullptr; }
    [[nodiscard]] T& operator*() noexcept { return *storage_; }
    [[nodiscard]] const T& operator*() const noexcept { return *storage_; }
    [[nodiscard]] T* operator->() noexcept { return storage_.get(); }
    [[nodiscard]] const T* operator->() const noexcept { return storage_.get(); }
    [[nodiscard]] T& value() { if (!storage_) throw std::bad_optional_access(); return *storage_; }
    [[nodiscard]] const T& value() const { if (!storage_) throw std::bad_optional_access(); return *storage_; }

private:
    std::unique_ptr<T> storage_;
};

} // namespace eawr::core
