#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

// The order in which the original walks the events of a sub-plot and the sub-plots of a story (WST-99..101,
// docs/behaviour/walks/gc-story.md). Both collections are keyed tables whose walk order follows from the keys and from
// the order the keys were added in. The engine keeps its definitions in document order and visits them in the order
// computed here.
namespace eawr::sim::galactic::story {

// WST-99: the key of a name: the CRC-32 (reflected polynomial 0xEDB88320, initial value and final result inverted) of
// its bytes exactly as given. An event is keyed by its upper-cased name, a sub-plot by its file name as written.
[[nodiscard]] std::uint32_t name_key(std::string_view text) noexcept;

// WST-99: the walk order of a table filled with `keys`, one addition per key in the given order. The result holds, in
// walk order, the position in `keys` of each entry's first addition; adding a key again keeps the first entry's place.
[[nodiscard]] std::vector<std::size_t> table_walk_order(std::span<const std::uint32_t> keys);

} // namespace eawr::sim::galactic::story
