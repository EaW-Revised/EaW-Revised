#pragma once

#include "eawr/units/unit_tables.hpp"

#include <map>
#include <span>
#include <utility>

namespace eawr::units {

inline constexpr std::string_view revised_fixes_path = "data/xml/revisedfixes.xml";

struct RevisedFixes {
    RouteBoxMode global{};
    std::map<std::string, RouteBoxMode> objects;
    std::vector<std::string> notes;

    [[nodiscard]] RouteBoxMode resolve(std::span<const std::string> chain, const UnitType& type,
        sim::tactical::BattleDomain domain) const;
    [[nodiscard]] std::string canonical() const;
};

[[nodiscard]] RevisedFixes read_revised_fixes(const vfs::Vfs& filesystem, const data::Catalog* catalog,
    std::vector<InputFile>* consumed = nullptr);

// Unscaled along/across values. Callers keep their existing scale and bounds checks.
[[nodiscard]] std::pair<Fixed, Fixed> route_box_extents(const SpaceFootprint& box, bool route = true);

// Shared scaled and clamped pair for space consumers outside the motion table.
[[nodiscard]] sim::math::Vec2 scaled_route_box(const UnitType& type, core::LoadNoteBuffer* notes);

} // namespace eawr::units
