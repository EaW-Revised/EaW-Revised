#pragma once

#include <cstddef>
#include <mutex>
#include <ostream>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

// Its own namespace on purpose: argument-dependent lookup on a handle must not pull in eawr::core's helpers (iequals and
// friends), which would clash with the local helpers that take these strings as string_view.
namespace eawr::interned {

// An immutable string shared through one process-wide pool: a handle is one pointer, copies are free, and equal
// contents are one heap block. For strings that repeat across millions of records (XML tag and attribute names, the
// per-file source location). The pool never frees: it holds only distinct values (file paths, tag names), which are
// bounded by the content, not by the record count. Reads behave as a const std::string (implicit conversions,
// comparisons, concatenation) so existing readers compile unchanged; there is no mutation.
class InternedString final {
public:
    using value_type = char; // container-like to generic readers (the memory census)
    InternedString() noexcept : text_(&empty_text()) {}
    InternedString(const std::string& value) : text_(intern(value)) {}
    InternedString(std::string&& value) : text_(intern(value)) {}
    InternedString(std::string_view value) : text_(intern(value)) {}
    InternedString(const char* value) : text_(intern(std::string_view(value))) {}

    InternedString& operator=(const std::string& value) { text_ = intern(value); return *this; }
    InternedString& operator=(std::string_view value) { text_ = intern(value); return *this; }
    InternedString& operator=(const char* value) { text_ = intern(std::string_view(value)); return *this; }

    [[nodiscard]] const std::string& str() const noexcept { return *text_; }
    operator const std::string&() const noexcept { return *text_; }
    operator std::string_view() const noexcept { return *text_; }

    [[nodiscard]] bool empty() const noexcept { return text_->empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return text_->size(); }
    [[nodiscard]] std::size_t length() const noexcept { return text_->size(); }
    [[nodiscard]] std::size_t capacity() const noexcept { return text_->capacity(); }
    [[nodiscard]] const char* c_str() const noexcept { return text_->c_str(); }
    [[nodiscard]] const char* data() const noexcept { return text_->data(); }
    [[nodiscard]] auto begin() const noexcept { return text_->begin(); }
    [[nodiscard]] auto end() const noexcept { return text_->end(); }
    [[nodiscard]] char operator[](const std::size_t index) const noexcept { return (*text_)[index]; }
    [[nodiscard]] std::size_t find(const char ch, const std::size_t pos = 0) const noexcept { return text_->find(ch, pos); }
    [[nodiscard]] std::size_t find(std::string_view text, const std::size_t pos = 0) const noexcept { return text_->find(text, pos); }
    [[nodiscard]] std::size_t find_last_of(const char ch, const std::size_t pos = std::string::npos) const noexcept { return text_->find_last_of(ch, pos); }
    [[nodiscard]] char front() const noexcept { return text_->front(); }
    [[nodiscard]] char back() const noexcept { return text_->back(); }
    [[nodiscard]] int compare(std::string_view other) const noexcept { return std::string_view(*text_).compare(other); }
    [[nodiscard]] std::size_t rfind(const char ch, const std::size_t pos = std::string::npos) const noexcept { return text_->rfind(ch, pos); }
    [[nodiscard]] std::size_t rfind(std::string_view text, const std::size_t pos = std::string::npos) const noexcept { return text_->rfind(text, pos); }
    [[nodiscard]] std::size_t find_first_of(std::string_view chars, const std::size_t pos = 0) const noexcept { return text_->find_first_of(chars, pos); }
    [[nodiscard]] std::size_t find_first_not_of(std::string_view chars, const std::size_t pos = 0) const noexcept { return text_->find_first_not_of(chars, pos); }
    [[nodiscard]] std::size_t find_last_not_of(std::string_view chars, const std::size_t pos = std::string::npos) const noexcept { return text_->find_last_not_of(chars, pos); }
    [[nodiscard]] std::string substr(const std::size_t pos = 0, const std::size_t count = std::string::npos) const { return text_->substr(pos, count); }
    [[nodiscard]] bool starts_with(std::string_view prefix) const noexcept { return std::string_view(*text_).starts_with(prefix); }
    [[nodiscard]] bool ends_with(std::string_view suffix) const noexcept { return std::string_view(*text_).ends_with(suffix); }
    [[nodiscard]] bool contains(std::string_view text) const noexcept { return std::string_view(*text_).find(text) != std::string_view::npos; }

    // Two handles of equal contents hold the same pointer.
    friend bool operator==(const InternedString& left, const InternedString& right) noexcept { return left.text_ == right.text_; }
    friend bool operator!=(const InternedString& left, const InternedString& right) noexcept { return left.text_ != right.text_; }
    friend bool operator==(const InternedString& left, std::string_view right) noexcept { return std::string_view(*left.text_) == right; }
    friend bool operator!=(const InternedString& left, std::string_view right) noexcept { return std::string_view(*left.text_) != right; }
    friend bool operator==(std::string_view left, const InternedString& right) noexcept { return left == std::string_view(*right.text_); }
    friend bool operator!=(std::string_view left, const InternedString& right) noexcept { return left != std::string_view(*right.text_); }
    friend bool operator==(const InternedString& left, const std::string& right) noexcept { return *left.text_ == right; }
    friend bool operator!=(const InternedString& left, const std::string& right) noexcept { return *left.text_ != right; }
    friend bool operator==(const std::string& left, const InternedString& right) noexcept { return left == *right.text_; }
    friend bool operator!=(const std::string& left, const InternedString& right) noexcept { return left != *right.text_; }
    friend bool operator==(const InternedString& left, const char* right) noexcept { return std::string_view(*left.text_) == right; }
    friend bool operator!=(const InternedString& left, const char* right) noexcept { return std::string_view(*left.text_) != right; }
    friend bool operator==(const char* left, const InternedString& right) noexcept { return std::string_view(*right.text_) == left; }
    friend bool operator!=(const char* left, const InternedString& right) noexcept { return std::string_view(*right.text_) != left; }
    friend bool operator<(const InternedString& left, const InternedString& right) noexcept { return *left.text_ < *right.text_; }

    friend std::string operator+(const InternedString& left, const InternedString& right) { return *left.text_ + *right.text_; }
    friend std::string operator+(const InternedString& left, const std::string& right) { return *left.text_ + right; }
    friend std::string operator+(const std::string& left, const InternedString& right) { return left + *right.text_; }
    friend std::string operator+(const InternedString& left, const char* right) { return *left.text_ + right; }
    friend std::string operator+(const char* left, const InternedString& right) { return left + *right.text_; }
    friend std::string operator+(std::string&& left, const InternedString& right) { left += *right.text_; return std::move(left); }
    friend std::ostream& operator<<(std::ostream& out, const InternedString& value) { return out << *value.text_; }

    [[nodiscard]] static std::size_t pool_size() {
        const std::shared_lock lock(pool().mutex);
        return pool().values.size();
    }

private:
    struct Hash {
        using is_transparent = void;
        std::size_t operator()(std::string_view value) const noexcept { return std::hash<std::string_view>{}(value); }
    };
    struct Equal {
        using is_transparent = void;
        bool operator()(std::string_view left, std::string_view right) const noexcept { return left == right; }
    };
    struct Pool {
        std::shared_mutex mutex;
        std::unordered_set<std::string, Hash, Equal> values;
    };
    static Pool& pool() { static Pool instance; return instance; }
    static const std::string& empty_text() { static const std::string value; return value; }
    static const std::string* intern(std::string_view value) {
        if (value.empty()) return &empty_text();
        // One-entry per-thread memo: a parse interns the same name or path many times in a row.
        thread_local const std::string* last = nullptr;
        if (last != nullptr && std::string_view(*last) == value) return last;
        Pool& shared = pool();
        {
            const std::shared_lock lock(shared.mutex);
            const auto found = shared.values.find(value);
            if (found != shared.values.end()) return last = &*found;
        }
        const std::unique_lock lock(shared.mutex);
        // unordered_set nodes are stable, so a handle's pointer survives later inserts and rehashes.
        return last = &*shared.values.emplace(value).first;
    }

    const std::string* text_;
};

} // namespace eawr::interned

namespace eawr::core {
using InternedString = eawr::interned::InternedString;
}
