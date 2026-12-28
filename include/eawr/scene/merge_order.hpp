#pragma once

// Which decorations of a map the original merges into one object, and in which order their see-through parts are drawn
// (docs/behaviour/batch-mesh-light.md, BML-05 and BML-06). Plain numbers in the space of the map; nothing here draws.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace eawr::scene {

// BML-05. The groups of the objects of one type from their places on the ground, each group in the order in which it was put
// together. Every object is in exactly one group; the numbers are places in `places`.
[[nodiscard]] std::vector<std::vector<std::uint32_t>> merge_groups(std::span<const std::array<float, 2>> places);

// One mesh of an object after the merge: the box around its corners, where the merge puts them.
struct MergedPart final {
    std::array<float, 3> low{}, high{};
};

// How one such part is sorted: with the middle of its merged object, and among the parts of that object by its number.
struct SortPlace final {
    std::array<float, 3> middle{};
    std::uint32_t number{};
    bool operator==(const SortPlace&) const = default;
};

// BML-06, for one mesh of all objects of a type. `parts` runs like the places above. A merged object takes no more corners and
// triangles than the original allows, so a large group has several.
[[nodiscard]] std::vector<SortPlace> merged_sort_places(std::span<const std::vector<std::uint32_t>> groups,
    std::span<const MergedPart> parts, std::size_t corners, std::size_t triangles);

} // namespace eawr::scene
