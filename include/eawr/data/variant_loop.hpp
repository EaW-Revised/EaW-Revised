#pragma once

#include "eawr/data/xml.hpp"

#include <optional>
#include <string_view>

namespace eawr::data {

// The authoring mistake behind an object whose Variant_Of_Existing_Type chain loops back to itself (or leads into such a
// loop): a variant_cycle diagnostic that names the chain; none for any other object. The game goes on with such a game object
// (RGC-74, Catalog::resolve), so the tools that report mistakes in the data ask here. No category: the untyped lookup.
[[nodiscard]] std::optional<core::Diagnostic> variant_loop(const Catalog& catalog, std::string_view object_id,
    std::optional<Category> category = std::nullopt);

} // namespace eawr::data
