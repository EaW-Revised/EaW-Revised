#pragma once

#include "eawr/sim/tactical/land_terrain.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <cstdint>
#include <vector>

namespace eawr::sim::tactical {

// Read-only debugging views of what collides and where land units may walk (#12420). Display values only: plain doubles in
// world units, never fed back into the simulation, never serialized or hashed. Beside build_land_overlay (land_debug_overlay.hpp).

struct CollisionOverlayPoint {
    double x{}, y{}, z{};
    friend bool operator==(const CollisionOverlayPoint&, const CollisionOverlayPoint&) = default;
};

enum class CollisionOverlayUse : std::uint8_t {
    // The route shape: what the movement planner keeps clear of.
    route,     // the outline it measures against: space, the blended reach, a rounded curve (AV-04); land, the swept disc (WLPA-82)
    extents,   // the half extents behind that: space, along and across the heading; land, the box two idle bodies test (WLPA-95)
    blocked,   // land: the grid cells a structure closes for the path search (WLPA-07..11)
    // The parking circle, space only: what a group slot or an attack position keeps free for the ship (FM-04, OR-28).
    parking,
    // The hull: what a shot hits.
    hull,      // the box projectiles test (DG-31), or the box around the collision meshes that gates them (DG-36)
    hardpoint, // the box around one hardpoint's own collision mesh, which takes that hardpoint's hits (DG-36)
    grown,     // the world-aligned box of a small craft's second hit test (DG-37)
};
enum class CollisionOverlayForm : std::uint8_t {
    outline, // `points` is a closed loop on the ground plane (land: drape it over the terrain)
    box,     // `points` holds eight corners; bit 0 is the high x, bit 1 the high y, bit 2 the high z of the model box
    cells,   // `cells` holds grid cells (row * columns + column)
};

struct CollisionOverlayShape {
    EntityId object{};
    CollisionOverlayUse use{CollisionOverlayUse::route};
    CollisionOverlayForm form{CollisionOverlayForm::outline};
    bool structure{}; // it does not move: a station, an obstacle, a building or a build pad
    std::vector<CollisionOverlayPoint> points;
    std::vector<std::uint32_t> cells;
    friend bool operator==(const CollisionOverlayShape&, const CollisionOverlayShape&) = default;
};

struct CollisionOverlayData {
    std::uint64_t tick{};
    std::vector<CollisionOverlayShape> shapes;
    friend bool operator==(const CollisionOverlayData&, const CollisionOverlayData&) = default;
};

struct CollisionOverlayFilter {
    bool hull{true};    // hull, hardpoint, grown
    bool route{true};   // route, extents, blocked
    bool parking{true}; // parking
    friend bool operator==(const CollisionOverlayFilter&, const CollisionOverlayFilter&) = default;
};

// One cell of the grid the land path search walks, for one movement class and one mover radius.
enum class LandNavCell : std::uint8_t {
    open,    // the search may put a mover's centre here
    tight,   // the cell itself admits the class, but the mover's footprint around it meets a closed cell or the map's edge
    object,  // an object on the map closes it for this class
    terrain, // the map's own passability closes it for this class
};

struct LandNavOverlayData {
    std::uint64_t revision{}; // LandOccupancy::revision: it moves when a building or blocker changes a cell
    std::uint32_t mask{};
    math::Fixed radius{};
    std::uint32_t columns{}, rows{};
    double spacing{}; // a cell's centre is (column * spacing, row * spacing)
    std::vector<LandNavCell> cells;
};

// The class and radius a squad's path requests use: the common mask of its members and the widest member (WLPA-12). `object`
// is the squad or one of its members (land_nav_layer in collision_debug_overlay_build.hpp).
struct LandNavLayer {
    std::uint32_t mask{};
    math::Fixed radius{};
    friend bool operator==(const LandNavLayer&, const LandNavLayer&) = default;
};

} // namespace eawr::sim::tactical
