#pragma once

#include "eawr/sim/tactical/land_path.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// Land destinations (docs/behaviour/land-pathfinding.md, LP-18..LP-23): the movement class a group shares,
// the connected zones of a class, the nearest open position around a blocked destination and the width of a
// formation. Pure functions of the terrain, the committed occupancy and their inputs.
namespace eawr::sim::tactical {

// WLPA-24/27: the multiplier 20 on a company's formation spacing is a code constant of the original, not the terrain pitch.
inline constexpr std::int64_t land_formation_spacing_scale = 20;
// WLPA-25: at most this many tries (rings) around a destination.
inline constexpr std::uint32_t land_placement_tries = 20;

// WLPA-12: a group moves with the intersection of its members' movement masks. Empty input has no mask.
[[nodiscard]] std::optional<std::uint32_t> land_common_mask(std::span<const std::uint32_t> member_masks) noexcept;
// WLPA-12: the intersection must still be an authored movement class; otherwise the group has no class (a
// distinct failure, never the least restrictive member's mask).
[[nodiscard]] bool land_is_authored_class(const LandTerrain& terrain, std::uint32_t mask) noexcept;

// WLPA-13, WLPA-25: the 8-connected components of the cells a mask admits, with the search's corner rule, so
// an authored square can narrow or split the point grid. Zone 0 is "not admitted".
class LandZones final {
public:
    [[nodiscard]] static LandZones build(const LandOccupancy& occupancy, std::uint32_t mask, std::uint32_t width = 1);
    // Rebuilds in place, keeping the buffers' capacity.
    void rebuild(const LandOccupancy& occupancy, std::uint32_t mask, std::uint32_t width = 1);
    [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t mask() const noexcept { return mask_; }
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }
    [[nodiscard]] std::uint32_t zone_of(std::uint32_t cell) const noexcept {
        return cell < zones_.size() ? zones_[cell] : 0;
    }
    [[nodiscard]] std::uint32_t zone_count() const noexcept { return count_; }
    [[nodiscard]] std::size_t cell_count() const noexcept { return zones_.size(); }
    [[nodiscard]] bool connected(std::uint32_t a, std::uint32_t b) const noexcept {
        const auto zone = zone_of(a);
        return zone != 0 && zone == zone_of(b);
    }
private:
    std::uint32_t mask_{}, count_{}, columns_{}, width_{1};
    std::uint64_t revision_{};
    std::vector<std::uint32_t> zones_, queue_;
};

// Serial preparation, parallel reads: prepare() runs at the commit point (it rebuilds the zones of a class
// whose occupancy revision moved); partitioned workers only call find().
class LandZoneCache final {
public:
    void prepare(const LandOccupancy& occupancy, std::span<const std::uint32_t> masks, std::uint32_t width = 1);
    [[nodiscard]] const LandZones* find(std::uint32_t mask, std::uint32_t width = 1) const noexcept;
private:
    std::vector<LandZones> zones_;
};

// WLPA-25: further rejections the caller owns (object collisions and predicted-segment overlap are land
// local movement's), asked for a candidate position after the grid gates passed. The padding of WLPA-24 belongs here:
// it keeps a distance to other objects and never widens the ground test.
class LandPlacementFilter {
public:
    virtual ~LandPlacementFilter() = default;
    [[nodiscard]] virtual bool rejects(math::Vec2 position) const = 0;
};

// PL-03, SSU-13: the rings of the original's creation search, which places a new object rather than a move's end. They
// lie `step` apart (1.2 times the larger side of the object) while their radius is below the reach; each is tried from
// the creation's facing less 45 degrees, counter-clockwise in sixteenths of a turn.
inline constexpr std::int64_t land_creation_reach = 2500;
struct LandCreationRings {
    math::Fixed step{};   // zero tries the point only
    math::Fixed facing{}; // turns
};
// `half_x` and `half_y` are half extents of the box the object is tried with, before its Scale_Factor.
[[nodiscard]] LandCreationRings land_creation_rings(math::Fixed half_x, math::Fixed half_y, math::Fixed facing) noexcept;

struct LandPlacementQuery {
    std::uint32_t mask{};
    math::Vec2 from{};     // the mover: its zone is the connectivity origin
    // Turns. Each ring is tried counter-clockwise from here; the original takes the unit's own facing, and zero for a new
    // team, whose search names no unit. Without one the first place of a ring lies on the side of `from` (ours, for searches
    // the original does not have).
    std::optional<math::Fixed> facing{};
    // Past this counter-clockwise sweep a push uses a fixed distance on every ring (WLPA-57).
    // With no outside radius the search ends each ring at the sweep.
    std::optional<math::Fixed> sweep{};
    math::Fixed outside_radius{};
    // The first ring lies this far out instead of on the wanted point itself (WLAB-16).
    math::Fixed start_radius{};
    math::Vec2 desired{};
    math::Fixed radius{};  // the hard radius of the object: it caps the ring step and sets the places on a ring
    // LP-21: the ground a candidate needs, as the route to it does: the authored grid (land_terrain_footprint), so one cell
    // for every stock type. Zero converts `footprint`, the soft radius that route keeps clear.
    std::uint32_t occupation_width{1};
    math::Fixed footprint{};
    // Candidates must share the mover's zone (WLPA-25). Without zones the gate is off; a mover on ground its mask does not admit has no zone, which also switches the gate off.
    const LandZones* zones{};
    const LandPlacementFilter* filter{};
    // Set for a new object: these rings replace the ones of a move destination (WLPA-25).
    std::optional<LandCreationRings> creation{};
};
enum class LandPlacementStatus : std::uint8_t {
    exact,     // the desired position itself is legal
    adjusted,  // a position on a later ring
    none,      // no legal position within the tries: the desired position is unchanged (a distinct result)
};
struct LandPlacement {
    LandPlacementStatus status{LandPlacementStatus::none};
    math::Vec2 position{};
    std::uint32_t tries{};  // rings looked at, the first being the desired position itself
};
// WLPA-24: the larger of a quarter of the hard radius and 0.3 times the spacing times the scale; zero radius
// and spacing give no padding. A distance to other objects, not to closed ground.
[[nodiscard]] math::Fixed land_placement_padding(math::Fixed radius, math::Fixed formation_spacing) noexcept;
[[nodiscard]] LandPlacement land_find_open_position(const LandOccupancy& occupancy, const LandPlacementQuery& query);

// LP-24, LC-31, WLPA-25: where a mover that stands too close to its ordered target walks to. The original's search with a minimum
// distance: rings around the mover itself, the first as wide as it is short of `minimum`, later ones wider by 1, 1.8, 2.6 and
// so on up to the smaller of 10 and 1.5 radii. Each is tried from straight away from the target, counter-clockwise, at
// one sample per radius of its circumference (at least 4 from the second ring on). The first position at least `distance`
// from the target, inside the playable bounds and in the mover's zone wins; none within 20 rings gives nothing.
// The caller stops the walk on its way there, as soon as the target is no longer too close.
struct LandStandoffQuery {
    math::Vec2 from{}, target{};
    math::Fixed minimum{}, distance{};
    math::Fixed radius{}; // the hard radius of the mover
    const LandZones* zones{};
};
[[nodiscard]] std::optional<math::Vec2> land_find_standoff_position(const LandOccupancy& occupancy, const LandStandoffQuery& query);

// LC-111: where idle infantry runs from an approaching crusher. Rings as in LP-24, around the mover itself and with no minimum
// distance. A position is clear when it lies at least `clearance` from the crusher's present leg. Samples start 45 degrees to
// the right of that leg. On the leg or right of it each ring tries that one direction. Left of it each ring goes on
// counter-clockwise through half a turn. A mover that finds nothing on its one direction gets the half turn too.
struct LandFleeQuery {
    std::uint32_t mask{};
    math::Vec2 from{}, leg_start{}, leg_end{};
    math::Fixed clearance{};
    math::Fixed radius{};    // the hard radius of the mover: the ring step cap and the sample count
    math::Fixed footprint{}; // the radius tested against the ground
    const LandPlacementFilter* filter{};
};
// `exact`: the mover already stands clear. `none`: no clear position within the tries.
[[nodiscard]] LandPlacement land_find_flee_position(const LandOccupancy& occupancy, const LandFleeQuery& query);

// WLPA-100: adjust an ordinary ground route end into the source's connected zone.
[[nodiscard]] std::optional<math::Vec2> land_nearest_zone_position(const LandOccupancy& occupancy,
    const LandZones& zones, math::Vec2 from, math::Vec2 desired);

// WLPA-29: the base width of a formation of `count` members: the larger of ceil(sqrt(count)) rows of the
// largest member plus a quarter, and sqrt(max(1, 1.8 * area_sum)). One member is just its extent. The
// extents and the area sum come from the members' authored geometry.
[[nodiscard]] math::Fixed land_formation_width(std::uint32_t count, math::Fixed largest_extent, math::Fixed area_sum) noexcept;

} // namespace eawr::sim::tactical
