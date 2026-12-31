#pragma once

#include "debug_draw_mesh.hpp"
#include "eawr/platform/collision_debug_overlay.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>

namespace eawr::presentation::godot_backend {

class LiveSessionView;

// The console's `collision` overlay (#12420): the simulation's own collision shapes as lines, in space and on land. Colours:
// hull green, one hardpoint's mesh box pink, route shape blue, parking outline violet; a structure's hull yellow and its route
// shape and closed cells orange. A half-extent box and a craft's grown box are the dimmed colour of the shape they belong to.
class CollisionOverlayView final {
public:
    explicit CollisionOverlayView(godot::Node3D& host) : mesh_(host, DebugDrawMesh::Kind::lines) {}
    // Without the local reveal only objects the player sees are drawn. `terrain` drapes the flat shapes over the ground (land).
    void frame(const sim::tactical::CollisionOverlayData& data, const sim::tactical::LandTerrain* terrain,
               const LiveSessionView& live);
    [[nodiscard]] std::optional<std::uint64_t> drawn_tick() const noexcept { return drawn_tick_; }
    // The shapes of the last drawn tick, for the report.
    [[nodiscard]] const std::map<sim::tactical::CollisionOverlayUse, std::size_t>& drawn() const noexcept { return drawn_; }

private:
    DebugDrawMesh mesh_;
    std::optional<std::uint64_t> drawn_tick_;
    std::map<sim::tactical::CollisionOverlayUse, std::size_t> drawn_;
};

// The console's `navmesh` overlay (#12420): the cells the land path search walks for one movement class and radius. Green
// open, yellow too tight for the radius, orange closed by an object, red closed by the map. The cells lie on the ground behind
// units, buildings and hills; only the orange ones show through, as the object that closes them stands on top.
class LandNavOverlayView final {
public:
    explicit LandNavOverlayView(godot::Node3D& host) : mesh_(host, DebugDrawMesh::Kind::ground_triangles) {}
    void frame(const sim::tactical::LandNavOverlayData& data, const sim::tactical::LandTerrain& terrain);
    [[nodiscard]] std::optional<std::uint64_t> drawn_revision() const noexcept { return drawn_revision_; }
    void redraw() noexcept { drawn_revision_.reset(); } // another layer: the old cells stay until frame() has the new ones
    [[nodiscard]] const std::map<sim::tactical::LandNavCell, std::size_t>& drawn() const noexcept { return drawn_; }

private:
    DebugDrawMesh mesh_;
    std::optional<std::uint64_t> drawn_revision_;
    std::map<sim::tactical::LandNavCell, std::size_t> drawn_;
};

} // namespace eawr::presentation::godot_backend
