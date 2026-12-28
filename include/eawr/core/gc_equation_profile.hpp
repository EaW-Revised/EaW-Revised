#pragma once

// Per-equation and per-perception-query-kind attribution for the AI desire equations (#8542). Observer data only: process-local, never
// saved, hashed or read by a decision. Off unless gc_profile::enabled (EAWR_PROFILE_GALACTIC_AI=1 or EAWR_GC_TICK_TRACE=<path>); then a
// scope costs one relaxed load and nothing else.
//
// The names come from game data (equation names, perception lookup tokens), so nothing here is a hard-coded name list: a name is
// interned the first time it is seen and the counters are indexed by the interned id. The tick trace carries the ids per tick and
// the id -> name table once, in the row where a name first appears ("eq_names" / "qk_names").
//
// Time uses the same steady_clock reads as gc_profile::Scope (this header is outside the simulation sources, so the sim boundary
// check does not see a clock in them).

#include "eawr/core/gc_profile.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eawr::gc_profile {

// Id 0 is the overflow row: names seen after the table is full are counted there, so memory stays bounded.
inline constexpr std::size_t name_slots = 1024;

class NameTable final {
public:
    NameTable() { names_.emplace_back("(other)"); }
    [[nodiscard]] std::uint32_t intern(std::string_view name) {
        const std::lock_guard lock(mutex_);
        if (const auto found = ids_.find(std::string(name)); found != ids_.end()) return found->second;
        if (names_.size() >= name_slots) return 0;
        const auto id = static_cast<std::uint32_t>(names_.size());
        names_.emplace_back(name);
        ids_.emplace(names_.back(), id);
        return id;
    }
    [[nodiscard]] std::size_t size() const {
        const std::lock_guard lock(mutex_);
        return names_.size();
    }
    // The names with id >= `from` (a writer asks for the ones it has not written yet).
    [[nodiscard]] std::vector<std::pair<std::uint32_t, std::string>> since(std::size_t from) const {
        const std::lock_guard lock(mutex_);
        std::vector<std::pair<std::uint32_t, std::string>> out;
        for (auto id = from; id < names_.size(); ++id) out.emplace_back(static_cast<std::uint32_t>(id), names_[id]);
        return out;
    }
private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::uint32_t> ids_;
    std::vector<std::string> names_;
};

struct NamedValues { std::uint64_t calls{}, inclusive_ns{}, exclusive_ns{}; };
struct NamedCounter { std::atomic<std::uint64_t> calls{}, inclusive_ns{}, exclusive_ns{}; };
using NamedSnapshot = std::array<NamedValues, name_slots>;

inline NameTable equation_names;
inline NameTable query_names;
inline std::array<NamedCounter, name_slots> equation_counters{};
inline std::array<NamedCounter, name_slots> query_counters{};

[[nodiscard]] inline NamedSnapshot named_snapshot(const std::array<NamedCounter, name_slots>& counters) noexcept {
    NamedSnapshot values{};
    for (std::size_t i = 0; i < name_slots; ++i)
        values[i] = {counters[i].calls.load(std::memory_order_relaxed), counters[i].inclusive_ns.load(std::memory_order_relaxed),
            counters[i].exclusive_ns.load(std::memory_order_relaxed)};
    return values;
}
[[nodiscard]] inline NamedSnapshot equation_snapshot() noexcept { return named_snapshot(equation_counters); }
[[nodiscard]] inline NamedSnapshot query_snapshot() noexcept { return named_snapshot(query_counters); }

class EquationScope;
inline thread_local EquationScope* current_equation{};

// One equation evaluation (including each nested Function_X.Evaluate, which is its own scope). Exclusive time leaves out the nested
// equations, so the rows add up to the wall time under the outermost one.
class EquationScope final {
public:
    explicit EquationScope(std::string_view name) noexcept : active_(enabled.load(std::memory_order_relaxed)) {
        if (!active_) return;
        id_ = equation_names.intern(name);
        parent_ = current_equation;
        current_equation = this;
        start_ = std::chrono::steady_clock::now();
    }
    EquationScope(const EquationScope&) = delete;
    EquationScope& operator=(const EquationScope&) = delete;
    ~EquationScope() {
        if (!active_) return;
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start_).count();
        const auto ns = elapsed > 0 ? static_cast<std::uint64_t>(elapsed) : 0;
        current_equation = parent_;
        if (parent_) parent_->children_ns_ += ns;
        auto& row = equation_counters[id_];
        row.calls.fetch_add(1, std::memory_order_relaxed);
        row.inclusive_ns.fetch_add(ns, std::memory_order_relaxed);
        row.exclusive_ns.fetch_add(ns > children_ns_ ? ns - children_ns_ : 0, std::memory_order_relaxed);
    }
private:
    bool active_;
    std::uint32_t id_{};
    EquationScope* parent_{};
    std::uint64_t children_ns_{};
    std::chrono::steady_clock::time_point start_{};
};

// One perception lookup (a leaf: the kind is the lookup's tokens joined with '.', e.g. VARIABLE_TARGET.ENEMYFORCE.SPACETOTALUNNORMALIZED).
// Nested equation evaluation is not a query kind: the caller leaves FUNCTION_ lookups to their own EquationScope.
class QueryScope final {
public:
    template<class Tokens>
    explicit QueryScope(const Tokens& tokens) noexcept : active_(enabled.load(std::memory_order_relaxed)) {
        if (!active_) return;
        thread_local std::string joined;
        joined.clear();
        for (const auto& token : tokens) {
            if (!joined.empty()) joined += '.';
            joined += token;
        }
        id_ = query_names.intern(joined);
        start_ = std::chrono::steady_clock::now();
    }
    QueryScope(const QueryScope&) = delete;
    QueryScope& operator=(const QueryScope&) = delete;
    ~QueryScope() {
        if (!active_) return;
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start_).count();
        const auto ns = elapsed > 0 ? static_cast<std::uint64_t>(elapsed) : 0;
        auto& row = query_counters[id_];
        row.calls.fetch_add(1, std::memory_order_relaxed);
        row.inclusive_ns.fetch_add(ns, std::memory_order_relaxed);
        row.exclusive_ns.fetch_add(ns, std::memory_order_relaxed);
    }
private:
    bool active_;
    std::uint32_t id_{};
    std::chrono::steady_clock::time_point start_{};
};

} // namespace eawr::gc_profile
