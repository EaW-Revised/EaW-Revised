#pragma once

#include "eawr/sim/commands.hpp"

#include <algorithm>
#include <cstddef>

namespace eawr::sim::tactical::detail {

// Live rows have strictly increasing IDs. At most id - first rows can
// precede a match, and at most last - id can follow it. Contiguous fleets
// therefore need one probe. Gaps from casualties or sparse IDs only widen
// the binary search, without allocating a table indexed by the largest ID.
template<class Rows, class Key>
[[nodiscard]] auto find_entity(Rows& rows, const EntityId id, Key key) noexcept -> decltype(&rows.front()) {
    if (rows.empty()) return nullptr;
    const auto first = key(rows.front());
    if (id < first) return nullptr;
    const auto last = key(rows.back());
    if (id > last) return nullptr;
    const auto end = rows.size() - 1;
    const auto low = end - std::min<EntityId>(end, last - id);
    const auto high = std::min<EntityId>(end, id - first);
    if (low == high) return &rows[low];
    const auto found = std::lower_bound(rows.begin() + static_cast<std::ptrdiff_t>(low),
        rows.begin() + static_cast<std::ptrdiff_t>(high), id,
        [key](const auto& row, const EntityId wanted) { return key(row) < wanted; });
    return key(*found) == id ? &*found : nullptr;
}

} // namespace eawr::sim::tactical::detail
