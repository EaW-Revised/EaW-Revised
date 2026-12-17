#pragma once

#include "eawr/assets/ui_map_markers.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/sim/commands.hpp"
#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/types.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace eawr::viewer::galactic {

enum class PlanetDetailAccess { closed, view_only, edit };
[[nodiscard]] inline bool detail_pads_visible(PlanetDetailAccess access) { return access != PlanetDetailAccess::closed; }
[[nodiscard]] inline bool detail_can_edit(PlanetDetailAccess access) { return access == PlanetDetailAccess::edit; }
[[nodiscard]] inline PlanetDetailAccess planet_detail_access(bool owner, bool ground_intel,
    bool corrupted, bool benefits_from_corruption, bool surface_accessible) {
    if (!surface_accessible) return PlanetDetailAccess::closed;
    if (owner) return PlanetDetailAccess::edit;
    if (ground_intel || (corrupted && benefits_from_corruption)) return PlanetDetailAccess::view_only;
    return PlanetDetailAccess::closed;
}

// #9398: the day bar's bottom edge in shell units (y up). It sits where the `day_clock` bone is, measured from the day
// text's rect through the two bones' origins: a shell that authors the bone below the text (the Remake shell, 20 units)
// draws the bar below the label, one that authors it on the same row (stock) draws it on the text row.
[[nodiscard]] inline float day_bar_bottom(float text_rect_y, float text_origin_y, float clock_origin_y, float icon_offset_y) {
    return text_rect_y + (clock_origin_y - text_origin_y) + icon_offset_y;
}

// #9398: whether the shell's plate (its largest mesh by area) draws opaque. An opaque plate (stock: the gloss shader)
// covers the window's 4:3 area and the window around it is black with no galaxy scene; a blending plate (the Remake's)
// lets the scene show through and across the whole window.
[[nodiscard]] inline bool shell_plate_opaque(const std::vector<presentation::ui::HudShellMesh>& meshes) {
    const presentation::ui::HudShellMesh* plate = nullptr;
    double best = -1.0;
    for (const auto& mesh : meshes) {
        double area = 0.0;
        for (const auto& triangle : mesh.triangles) {
            const auto& a = triangle.vertices[0].position; const auto& b = triangle.vertices[1].position;
            const auto& c = triangle.vertices[2].position;
            const double cross = (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y)
                - (static_cast<double>(c.x) - a.x) * (static_cast<double>(b.y) - a.y);
            area += std::abs(cross) * 0.5;
        }
        if (area > best) { best = area; plate = &mesh; }
    }
    return plate && plate->blend == presentation::ui::ShellBlend::opaque;
}

// #9398: the shell's `build_pad` components sorted by group. `kinds` has one entry per component index: -1 absent,
// 0 base pad, 1 reinforcement-point pad, 2 bunker / build-pad marker pad. Each list holds component indices in order,
// whatever the numbering (gaps and interleaved groups included).
struct DetailPadGroups { std::vector<std::size_t> base, posts, strongpoints; };
[[nodiscard]] inline DetailPadGroups detail_pad_groups(const std::vector<int>& kinds) {
    DetailPadGroups groups;
    for (std::size_t slot = 0; slot < kinds.size(); ++slot) {
        if (kinds[slot] == 0) groups.base.push_back(slot);
        else if (kinds[slot] == 1) groups.posts.push_back(slot);
        else if (kinds[slot] == 2) groups.strongpoints.push_back(slot);
    }
    return groups;
}
// A marker's picture is drawn at its own size, centred on the marker (shell units, y up).
struct DetailIconBox { float x{}, y{}, width{}, height{}; };
[[nodiscard]] inline DetailIconBox centred_icon_box(float marker_x, float marker_y, float width, float height) {
    return {marker_x - width * 0.5F, marker_y - height * 0.5F, width, height};
}

struct DetailStructure {
    sim::EntityId id{};
    sim::galactic::TypeId type{};
    std::string name, base_position, every_marker_type, additional_type;
    float shield_radius{};
    std::optional<std::uint32_t> remembered;
};
struct DetailUnit {
    sim::EntityId id{};
    sim::galactic::TypeId type{};
    std::optional<std::uint32_t> remembered;
};
struct DetailPad {
    assets::UiMapMarker marker;
    std::optional<sim::EntityId> object;
    sim::galactic::TypeId type{};
    std::string specific_type;
    float shield_radius{};
    bool fixed{};
};
// #9398: `posts` are the reinforcement-point markers and `strongpoints` the bunker and skirmish build-pad markers, in marker
// order; they are display-only groups (the shell gives each its own pad components).
struct PlanetDetailLayout {
    std::vector<DetailPad> builds, units;
    std::vector<assets::UiMapMarker> posts, strongpoints;
};

// The picture a pad shows: its structure's own (the type placed at every marker and companion types draw none).
[[nodiscard]] inline std::optional<sim::galactic::TypeId> detail_pad_icon_type(const DetailPad& pad) {
    if (!pad.object || pad.type == 0) return std::nullopt;
    return pad.type;
}

inline std::string detail_fold(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}
inline bool detail_marker_accepts(const assets::UiMapMarker& marker, const std::string& name) {
    const auto target = detail_fold(name);
    auto values = detail_fold(marker.specific_types);
    std::size_t at = 0;
    while (at < values.size()) {
        const auto end = values.find_first_of(", \t\r\n", at);
        if (values.substr(at, end == std::string::npos ? end : end - at) == target && !target.empty()) return true;
        if (end == std::string::npos) break;
        at = end + 1;
    }
    return false;
}
// GPD-16/17/20: compute a display layout without mutating the snapshot.
inline PlanetDetailLayout planet_detail_layout(const std::vector<assets::UiMapMarker>& markers,
    const std::vector<DetailStructure>& structures, const std::vector<DetailUnit>& units,
    std::size_t base_slots = static_cast<std::size_t>(-1)) {
    PlanetDetailLayout result;
    for (const auto& marker : markers) {
        if (marker.kind == assets::UiMarkerKind::in_base || marker.kind == assets::UiMarkerKind::out_base
            || marker.kind == assets::UiMarkerKind::specific) {
            // Only as many base markers as the shell has pads of the base group; the rest has no component to show it.
            if (result.builds.size() < base_slots)
                result.builds.push_back({marker, {}, {}, {}, {}, marker.kind == assets::UiMarkerKind::specific});
        }
        else if (marker.kind == assets::UiMarkerKind::defender) result.units.push_back({marker, {}, {}, {}, {}, false});
        else if (marker.kind == assets::UiMarkerKind::reinforcement) result.posts.push_back(marker);
        else if (marker.kind == assets::UiMarkerKind::bunker || marker.kind == assets::UiMarkerKind::build_pad)
            result.strongpoints.push_back(marker);
    }
    for (const auto& structure : structures) {
        for (auto& pad : result.builds) {
            if (!pad.fixed || pad.object || !detail_marker_accepts(pad.marker,
                    structure.every_marker_type.empty() ? structure.name : structure.every_marker_type)) continue;
            pad.object = structure.id; pad.type = structure.type;
            // GPD-16: only a structure's own matching marker shows its shield range; an every-marker picture does not.
            pad.specific_type = structure.every_marker_type;
            pad.shield_radius = structure.every_marker_type.empty() ? structure.shield_radius : 0.0F;
            if (structure.every_marker_type.empty()) break;
        }
        if (!structure.additional_type.empty()) for (auto& pad : result.builds) {
            if (!pad.fixed || pad.object || !detail_marker_accepts(pad.marker, structure.additional_type)) continue;
            pad.object = structure.id; pad.specific_type = structure.additional_type;
        }
    }
    const auto assigned_structure = [&](sim::EntityId id) {
        return std::any_of(result.builds.begin(), result.builds.end(), [&](const auto& pad) { return pad.object == id && pad.type != 0; });
    };
    // Remembered identities reserve their pads before default fill.
    for (const auto& structure : structures) {
        if (!structure.remembered || assigned_structure(structure.id)) continue;
        auto chosen = std::find_if(result.builds.begin(), result.builds.end(), [&](const auto& pad) {
            return !pad.fixed && !pad.object && pad.marker.record == *structure.remembered;
        });
        if (chosen != result.builds.end()) { chosen->object = structure.id; chosen->type = structure.type; }
    }
    for (const auto& structure : structures) {
        if (assigned_structure(structure.id) || !structure.every_marker_type.empty()) continue;
        const auto base = detail_fold(structure.base_position);
        if (base != "IN_BASE" && base != "OUT_BASE") continue;
        const auto preferred = base == "OUT_BASE" ? assets::UiMarkerKind::out_base : assets::UiMarkerKind::in_base;
        auto chosen = std::find_if(result.builds.begin(), result.builds.end(), [&](const auto& pad) {
            return !pad.fixed && !pad.object && pad.marker.kind == preferred;
        });
        if (chosen == result.builds.end()) chosen = std::find_if(result.builds.begin(), result.builds.end(), [&](const auto& pad) {
            return !pad.fixed && !pad.object;
        });
        if (chosen != result.builds.end()) { chosen->object = structure.id; chosen->type = structure.type; }
    }
    for (const auto& unit : units) {
        if (!unit.remembered) continue;
        auto chosen = std::find_if(result.units.begin(), result.units.end(), [&](const auto& pad) {
            return !pad.object && pad.marker.record == *unit.remembered;
        });
        if (chosen != result.units.end()) { chosen->object = unit.id; chosen->type = unit.type; }
    }
    for (const auto& unit : units) {
        if (std::any_of(result.units.begin(), result.units.end(), [&](const auto& pad) { return pad.object == unit.id; })) continue;
        auto chosen = std::find_if(result.units.begin(), result.units.end(), [](const auto& pad) { return !pad.object; });
        if (chosen != result.units.end()) { chosen->object = unit.id; chosen->type = unit.type; }
    }
    return result;
}
// GPD-18/21: one atomic command moves or swaps same-class pads.
[[nodiscard]] inline std::vector<sim::galactic::GroundLayoutChange> detail_move(
    const PlanetDetailLayout& layout, bool building, std::size_t source, std::size_t target, bool editable) {
    const auto& pads = building ? layout.builds : layout.units;
    if (!editable || source >= pads.size() || target >= pads.size() || source == target
        || !pads[source].object || pads[source].fixed || pads[target].fixed) return {};
    std::vector<sim::galactic::GroundLayoutChange> entries{{*pads[source].object, pads[target].marker.record}};
    if (pads[target].object) entries.push_back({*pads[target].object, pads[source].marker.record});
    return entries;
}
[[nodiscard]] inline std::vector<sim::galactic::GroundLayoutChange> detail_defaults(
    const PlanetDetailLayout& layout, const std::vector<sim::galactic::GroundLayoutEntry>& remembered) {
    std::vector<sim::galactic::GroundLayoutChange> entries;
    const auto collect = [&](const auto& pads) {
        for (const auto& pad : pads) {
            if (!pad.object || pad.fixed) continue;
            const auto known = std::find_if(remembered.begin(), remembered.end(), [&](const auto& entry) { return entry.object == *pad.object; });
            if (known == remembered.end() || known->marker != pad.marker.record)
                entries.push_back({*pad.object, pad.marker.record});
        }
    };
    collect(layout.builds); collect(layout.units);
    return entries;
}
} // namespace eawr::viewer::galactic
