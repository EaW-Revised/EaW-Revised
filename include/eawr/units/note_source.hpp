#pragma once

#include "eawr/core/load_note.hpp"
#include "eawr/units/unit_tables.hpp"

#include <array>
#include <span>
#include <string_view>

// #9052, #5297, #5382: a load note names where its value was authored (file, load layer, line), never the "stock" default.
// Diagnostic provenance only; it stays out of content identity.
namespace eawr::units {

// A note stamped once keeps its source; an unknown source (synthetic tables) changes nothing.
inline void stamp_note(core::LoadNote& note, const AuthoredSource& source) {
    if (!note.file.empty() || source.file.empty()) return;
    note.file = source.file.str();
    if (source.line != 0) note.line = source.line;
    if (!source.layer.empty()) note.layer.mod_id = source.layer.str();
}

// The GameConstants node of `tag`; for an omitted constant the file that left it out, without a line.
[[nodiscard]] inline const AuthoredSource& constant_source(const UnitTables& tables, const std::string_view tag) {
    for (const auto& row : tables.constant_sources)
        if (row.tag == tag) return row.source;
    return tables.constants_file;
}

// XML fields in the order of the tactical combat bonus components.
inline constexpr std::array<std::string_view, 7> combat_bonus_tags{"Health_Bonus_Percentage", "Damage_Bonus_Percentage",
    "Energy_Pool_Bonus_Percentage", "Shield_Bonus_Percentage", "Defense_Bonus_Percentage",
    "Movement_Speed_Bonus_Percentage", "Fire_Range_Bonus_Percentage"};

[[nodiscard]] inline const AuthoredSource* field_source(std::span<const TagSource> sources,
    std::string_view tag, std::size_t slot = 0) {
    for (const auto& row : sources)
        if (row.slot == slot && row.tag == tag) return &row.source;
    return nullptr;
}

inline void stamp_field(core::LoadNote& note, const UnitType& type, std::string_view tag, std::size_t slot = 0) {
    if (const auto* source = field_source(type.economy_sources, tag, slot)) stamp_note(note, *source);
    stamp_note(note, type.source);
}

// Missing and synthetic fields fall back to the type definition.
[[nodiscard]] inline const AuthoredSource& economy_source(const UnitType& type, std::string_view tag) {
    if (const auto* source = field_source(type.economy_sources, tag)) return *source;
    return type.source;
}

} // namespace eawr::units
