#pragma once

#include "eawr/core/load_note.hpp"
#include "eawr/units/unit_tables.hpp"

#include <array>
#include <string_view>

// #9052, #5297, #5382: a load note names where its value was authored (file, load layer, line), never the "stock" default.
// Diagnostic provenance only; it stays out of content identity.
namespace eawr::units {

// A note stamped once keeps its source; an unknown source (synthetic tables) changes nothing.
inline void stamp_note(core::LoadNote& note, const AuthoredSource& source) {
    if (!note.file.empty() || source.file.empty()) return;
    note.file = source.file;
    if (source.line != 0) note.line = source.line;
    if (!source.layer.empty()) note.layer.mod_id = source.layer;
}

// The GameConstants node of `tag`; for an omitted constant the file that left it out, without a line.
[[nodiscard]] inline const AuthoredSource& constant_source(const UnitTables& tables, const std::string_view tag) {
    for (const auto& row : tables.constant_sources)
        if (row.tag == tag) return row.source;
    return tables.constants_file;
}

// The economy tags of a type whose own node a load note can name.
inline constexpr std::array<std::string_view, 6> economy_tags{"Capture_Point_Radius",
    "Capture_Point_Transition_Time_Seconds", "Minimum_Time_Before_Pad_Can_Build_Again",
    "Tactical_Build_Attachment_Bone_Name", "Tactical_Build_Time_Seconds", "Tactical_Respawn_Time_In_Secs"};

// The node that authored the type's effective value of `tag` (its own, or an inherited one in a variant's base);
// the type's definition for a tag without a recorded node.
[[nodiscard]] inline const AuthoredSource& economy_source(const UnitType& type, const std::string_view tag) {
    for (const auto& row : type.economy_sources)
        if (row.tag == tag) return row.source;
    return type.source;
}

} // namespace eawr::units
