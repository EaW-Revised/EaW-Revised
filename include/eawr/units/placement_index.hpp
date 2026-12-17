#pragma once

#include "eawr/units/unit_tables.hpp"

namespace eawr::units {

// A hint only. True selects the ordinary table build and its authoritative missing-types fallback.
// Names are the first candidates of an already decoded attract map, in the same mounted catalog.
[[nodiscard]] bool default_map_roots_cover(const data::Catalog& catalog, std::span<const std::string> names);

// Space demo start planning only. The index supplies find(), table order and the map obstacle hazard
// flags consumed by read_start_inputs. It does not contain simulation profiles, links or model data.
// Never pass it to build_start or session_content. Load the final, ordered roots through load_unit_tables.
[[nodiscard]] core::Result<UnitTables> load_space_placement_index(LoadInput input);

} // namespace eawr::units
