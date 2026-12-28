#pragma once

#include "eawr/assets/map.hpp"
#include "eawr/core/result.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace eawr::campaign {
struct PreparationAhead;

// The object types one map places: each placement whose type is one catalog object, in placement order, a repeated name once.
struct MapPlacedTypes {
    std::optional<assets::MapKind> kind;
    std::vector<std::string> names;
};

// Decodes every map of `paths` and answers in their order, however many threads decode (the calling thread is one of them; a
// thread that cannot start leaves its share to the others). Only the names are kept, so at most `threads` decoded maps are held
// at a time. Once `ahead` is stopped the rest is not decoded and fails; the caller drops the whole preparation then.
[[nodiscard]] std::vector<core::Result<MapPlacedTypes>> map_placed_types(const vfs::Vfs&, std::span<const std::string> paths,
    const assets::ObjectTypeCatalog&, std::size_t threads, const PreparationAhead* ahead = nullptr);

} // namespace eawr::campaign
