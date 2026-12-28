#pragma once

#include "eawr/platform/collision_debug_overlay.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>

// The builders of the collision and navmesh overlays (#12420). They read a live session, so only the platform includes this;
// presentation sees the copies (collision_debug_overlay.hpp).
namespace eawr::sim::tactical {

// Every live object's shapes at the completed tick. Reads the session only: the tracking leaves, the land bodies, the committed
// land grid, the combat table and the placement the combat phase shares with the snapshot (WWP-73, BK-05: yaw, pitch and roll).
[[nodiscard]] CollisionOverlayData build_collision_overlay(const TacticalSession& session, CollisionOverlayFilter filter = {});

// `mask` is an authored movement class (LandTerrain::movement_masks), `radius` the mover's soft radius; both as a
// LandPathRequest takes them.
[[nodiscard]] LandNavOverlayData build_land_nav_overlay(const LandOccupancy& grid, std::uint32_t mask, math::Fixed radius);

// Nothing for an object that is neither a squad nor a member of one.
[[nodiscard]] std::optional<LandNavLayer> land_nav_layer(const TacticalSession& session, EntityId object);

// The layer of the last object in `selection` (its own order) that has one; `layer` stays when none has (nothing selected, a building).
void follow_land_nav_layer(const TacticalSession& session, std::span<const EntityId> selection, std::optional<LandNavLayer>& layer);

// For a feed that polls every frame under its session lock: null when nothing changed since what it drew.
[[nodiscard]] std::shared_ptr<const CollisionOverlayData> next_collision_overlay(const TacticalSession& session,
    CollisionOverlayFilter filter, std::optional<std::uint64_t> drawn_tick);
[[nodiscard]] std::shared_ptr<const LandNavOverlayData> next_land_nav_overlay(const TacticalSession& session,
    LandNavLayer layer, std::optional<std::uint64_t> drawn_revision);

} // namespace eawr::sim::tactical
