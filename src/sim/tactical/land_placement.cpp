#include "eawr/sim/tactical/land_placement.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/math/trig.hpp"

#include <algorithm>

namespace eawr::sim::tactical {
namespace {
using math::Fixed;

constexpr std::int32_t step_x[8] = {1, 1, 0, -1, -1, -1, 0, 1};
constexpr std::int32_t step_y[8] = {0, 1, 1, 1, 0, -1, -1, -1};
} // namespace

std::optional<std::uint32_t> land_common_mask(const std::span<const std::uint32_t> member_masks) noexcept {
    if (member_masks.empty()) return std::nullopt;
    auto common = member_masks.front();
    for (const auto mask : member_masks) common &= mask;
    return common;
}

bool land_is_authored_class(const LandTerrain& terrain, const std::uint32_t mask) noexcept {
    for (const auto& authored : terrain.movement_masks()) if (authored.bits == mask) return true;
    return false;
}

LandZones LandZones::build(const LandOccupancy& occupancy, const std::uint32_t mask, const std::uint32_t width) {
    LandZones zones;
    zones.rebuild(occupancy, mask, width);
    return zones;
}

void LandZones::rebuild(const LandOccupancy& occupancy, const std::uint32_t mask, const std::uint32_t width) {
    const auto& terrain = occupancy.terrain();
    columns_ = terrain.width();
    const auto rows = terrain.height();
    const auto grid = occupancy.cells();
    mask_ = mask;
    width_ = width;
    revision_ = occupancy.revision();
    count_ = 0;
    zones_.assign(grid.size(), 0);
    // Classify each centre once. A one-cell neck connects point zones but can split the
    // occupation grid. Use the same even-width offset and corner rule as the search.
    std::vector<bool> admitted;
    if (width > 1) {
        admitted.resize(grid.size());
        // Largest open square ending at each bottom-right corner. Keep one row
        // so even very wide authored footprints take linear time and space.
        const auto high = static_cast<std::uint32_t>(land_terrain_footprint(width, {}, terrain.spacing()).high);
        std::vector<std::uint32_t> squares(columns_);
        for (std::uint32_t y = 0; y < rows; ++y) {
            std::uint32_t diagonal = 0, left = 0;
            for (std::uint32_t x = 0; x < columns_; ++x) {
                const auto above = squares[x];
                left = (grid[static_cast<std::size_t>(y) * columns_ + x] & ~mask) == 0
                    ? 1 + std::min({above, left, diagonal}) : 0;
                squares[x] = left;
                diagonal = above;
                if (left >= width) admitted[static_cast<std::size_t>(y - high) * columns_ + x - high] = true;
            }
        }
    }
    const auto allowed = [&](std::size_t cell) {
        return width > 1 ? admitted[cell] : (grid[cell] & ~mask) == 0;
    };
    const auto open = [&](const std::int64_t x, const std::int64_t y) {
        return x >= 0 && y >= 0 && x < columns_ && y < rows
            && allowed(static_cast<std::size_t>(y * columns_ + x));
    };
    for (std::size_t first = 0; first < grid.size(); ++first) {
        if (zones_[first] != 0 || !allowed(first)) continue;
        const auto label = ++count_;
        queue_.clear();
        queue_.push_back(static_cast<std::uint32_t>(first));
        zones_[first] = label;
        for (std::size_t head = 0; head < queue_.size(); ++head) {
            const std::int64_t x = queue_[head] % columns_, y = queue_[head] / columns_;
            for (int direction = 0; direction < 8; ++direction) {
                const auto nx = x + step_x[direction], ny = y + step_y[direction];
                if (!open(nx, ny)) continue;
                // The search's corner rule (LP-05): a diagonal join needs both orthogonal neighbours.
                if ((direction & 1) != 0 && !(open(x + step_x[direction], y) && open(x, y + step_y[direction]))) continue;
                const auto cell = static_cast<std::uint32_t>(ny * columns_ + nx);
                if (zones_[cell] != 0) continue;
                zones_[cell] = label;
                queue_.push_back(cell);
            }
        }
    }
}

void LandZoneCache::prepare(const LandOccupancy& occupancy, const std::span<const std::uint32_t> masks, const std::uint32_t width) {
    for (const auto mask : masks) {
        auto found = std::find_if(zones_.begin(), zones_.end(), [mask, width](const LandZones& zones) { return zones.mask() == mask && zones.width() == width; });
        if (found == zones_.end()) zones_.push_back(LandZones::build(occupancy, mask, width));
        else if (found->revision() != occupancy.revision() || found->cell_count() != occupancy.cells().size()) found->rebuild(occupancy, mask, width);
    }
}

const LandZones* LandZoneCache::find(const std::uint32_t mask, const std::uint32_t width) const noexcept {
    const auto found = std::find_if(zones_.begin(), zones_.end(), [mask, width](const LandZones& zones) { return zones.mask() == mask && zones.width() == width; });
    return found == zones_.end() ? nullptr : &*found;
}

Fixed land_placement_padding(const Fixed radius, const Fixed formation_spacing) noexcept {
    // 0.3 * (spacing * 20) = spacing * 6, exactly in raw units.
    const auto quarter = std::max<std::int64_t>(radius.raw(), 0) / 4;
    const auto spaced = std::max<std::int64_t>(formation_spacing.raw(), 0) * 6;
    return Fixed::from_raw(std::max(quarter, spaced));
}

LandCreationRings land_creation_rings(const Fixed half_x, const Fixed half_y, const Fixed facing) noexcept {
    const auto half = std::max(half_x, half_y);
    LandCreationRings rings{{}, facing};
    if (half <= Fixed{}) return rings;
    // 1.2 times a side of twice the half extent. At least one unit (ours), so a sliver of an object cannot ask for
    // thousands of rings.
    if (!math::try_multiply(half, Fixed::from_ratio(12, 5).value(), rings.step)) rings.step = {};
    else rings.step = std::max(rings.step, Fixed::from_raw(Fixed::scale));
    return rings;
}

namespace {
// WLPA-25, LP-21, LP-24, LC-111: the rings every search of this file shares. The first is one unit wider than the start and
// each increment is 0.8 larger than the one before, up to the smaller of 10 and 1.5 hard radii (5 for a zero radius).
constexpr std::int64_t first_ring_increment = Fixed::scale;
std::int64_t next_ring_increment(const std::int64_t increment, const Fixed radius) {
    const std::int64_t unit = Fixed::scale;
    const std::int64_t cap = radius.raw() > 0 ? std::min(10 * unit, radius.raw() * 3 / 2) : 5 * unit;
    return std::min(cap, increment + unit * 4 / 5);
}
// The places on a ring: its circumference over the hard radius, plus one, and at least four, except on the first one.
// 710 / 113 is a full turn in radians.
std::int64_t ring_places(const std::int64_t ring, const Fixed radius, const bool first = false) {
    if (radius.raw() <= 0) return 4;
    const auto places = ring * 710 / 113 / radius.raw() + 1;
    return first ? places : std::max<std::int64_t>(places, 4);
}
} // namespace

LandPlacement land_find_open_position(const LandOccupancy& occupancy, const LandPlacementQuery& query) {
    const auto& terrain = occupancy.terrain();
    const auto spacing = terrain.spacing();
    const auto columns = terrain.width(), rows = terrain.height();
    LandPlacement placement;
    placement.position = query.desired;

    // WLPA-25: the ground is tested without any padding.
    const auto footprint = land_terrain_footprint(query.occupation_width, query.footprint, spacing);
    std::uint32_t origin_zone = 0;
    if (query.zones != nullptr) {
        const auto column = land_cell_of(query.from.x, spacing, columns), row = land_cell_of(query.from.y, spacing, rows);
        if (column && row) origin_zone = query.zones->zone_of(*row * columns + *column);
    }
    const auto legal = [&](const math::Vec2 at) {
        const auto column = land_cell_of(at.x, spacing, columns), row = land_cell_of(at.y, spacing, rows);
        if (!column || !row) return false;
        // WLPA-05: a centre at or past the playable boundary is unplayable; a map without bounds has none.
        const auto playable = terrain.playable_centre(at.x, at.y);
        if (playable && !*playable) return false;
        if (query.zones != nullptr && origin_zone != 0 && query.zones->zone_of(*row * columns + *column) != origin_zone) return false;
        const std::int64_t low_x = static_cast<std::int64_t>(*column) + footprint.low, high_x = static_cast<std::int64_t>(*column) + footprint.high;
        const std::int64_t low_y = static_cast<std::int64_t>(*row) + footprint.low, high_y = static_cast<std::int64_t>(*row) + footprint.high;
        if (low_x < 0 || low_y < 0 || high_x >= columns || high_y >= rows) return false;
        if (!occupancy.admits_footprint(static_cast<std::uint32_t>(low_x), static_cast<std::uint32_t>(low_y),
                static_cast<std::uint32_t>(high_x), static_cast<std::uint32_t>(high_y), query.mask)) return false;
        return query.filter == nullptr || !query.filter->rejects(at);
    };

    const auto at_ring = [&](const Fixed radius, const Fixed turn) -> std::optional<math::Vec2> {
        const auto direction = math::sin_cos_turn(turn);
        Fixed along_x, along_y;
        math::Vec2 at;
        if (!math::try_multiply(radius, direction.cosine, along_x) || !math::try_multiply(radius, direction.sine, along_y)
            || !math::try_add(query.desired.x, along_x, at.x) || !math::try_add(query.desired.y, along_y, at.y)
            || !legal(at)) return std::nullopt;
        return at;
    };
    if (query.creation) {
        placement.tries = 1;
        if (legal(query.desired)) {
            placement.status = LandPlacementStatus::exact;
            return placement;
        }
        const auto step = query.creation->step;
        if (step <= Fixed{}) return placement;
        const auto reach = Fixed::from_raw(land_creation_reach * Fixed::scale);
        for (auto radius = step; radius < reach; radius = Fixed::from_raw(radius.raw() + step.raw())) {
            ++placement.tries;
            for (std::int64_t bearing = 0; bearing < 16; ++bearing) {
                Fixed turn;
                if (!math::try_add(query.creation->facing, Fixed::from_raw((bearing - 2) * Fixed::scale / 16), turn)) continue;
                if (const auto at = at_ring(radius, math::wrap_turn(turn))) {
                    placement.status = LandPlacementStatus::adjusted;
                    placement.position = *at;
                    return placement;
                }
            }
        }
        return placement;
    }

    // WLPA-25: every ring is tried counter-clockwise from one direction.
    Fixed base_angle;
    if (query.facing) base_angle = *query.facing;
    else if (query.from != query.desired) {
        Fixed dx, dy;
        if (math::try_subtract(query.from.x, query.desired.x, dx) && math::try_subtract(query.from.y, query.desired.y, dy)) {
            if (auto angle = math::atan2_turn(dy, dx)) base_angle = angle.value();
        }
    }
    std::int64_t ring = std::max<std::int64_t>(query.start_radius.raw(), 0), increment = first_ring_increment;
    for (std::uint32_t attempt = 0; attempt < land_placement_tries; ++attempt) {
        placement.tries = attempt + 1;
        if (attempt == 0 && ring == 0) {
            if (legal(query.desired)) {
                placement.status = LandPlacementStatus::exact;
                return placement;
            }
            continue;
        }
        if (attempt != 0) {
            ring += increment;
            increment = next_ring_increment(increment, query.radius);
        }
        const auto places = ring_places(ring, query.radius, attempt == 0);
        for (std::int64_t place = 0; place < places; ++place) {
            const bool outside = query.sweep && place * Fixed::scale > query.sweep->raw() * places;
            if (outside && query.outside_radius <= Fixed{}) break;
            Fixed angle;
            if (!math::try_add(base_angle, Fixed::from_raw(place * Fixed::scale / places), angle)) continue;
            if (const auto at = at_ring(outside ? query.outside_radius : Fixed::from_raw(ring), math::wrap_turn(angle))) {
                placement.status = LandPlacementStatus::adjusted;
                placement.position = *at;
                return placement;
            }
        }
    }
    return placement;
}

std::optional<math::Vec2> land_find_standoff_position(const LandOccupancy& occupancy, const LandStandoffQuery& query) {
    const auto& terrain = occupancy.terrain();
    const auto spacing = terrain.spacing();
    const auto columns = terrain.width(), rows = terrain.height();
    const auto zone_at = [&](const math::Vec2 at) -> std::optional<std::uint32_t> {
        const auto column = land_cell_of(at.x, spacing, columns), row = land_cell_of(at.y, spacing, rows);
        if (!column || !row) return std::nullopt;
        return query.zones != nullptr ? query.zones->zone_of(*row * columns + *column) : 0U;
    };
    const auto apart = [&](const math::Vec2 at) -> std::optional<Fixed> {
        math::Vec2 delta;
        if (!math::try_subtract(at.x, query.target.x, delta.x) || !math::try_subtract(at.y, query.target.y, delta.y)) return std::nullopt;
        const auto length = math::length(delta);
        return length ? std::optional(length.value()) : std::nullopt;
    };
    const auto origin = zone_at(query.from);
    const auto gap = apart(query.from);
    if (!origin || !gap) return std::nullopt;
    Fixed away;
    if (gap->raw() > 0) {
        const auto angle = math::atan2_turn(Fixed::from_raw(query.from.y.raw() - query.target.y.raw()),
            Fixed::from_raw(query.from.x.raw() - query.target.x.raw()));
        if (!angle) return std::nullopt;
        away = angle.value();
    }
    const std::int64_t unit = Fixed::scale;
    std::int64_t ring = std::max<std::int64_t>(query.minimum.raw() - gap->raw(), 0), increment = first_ring_increment;
    for (std::uint32_t attempt = 0; attempt < land_placement_tries; ++attempt) {
        const auto samples = ring_places(ring, query.radius, attempt == 0);
        for (std::int64_t sample = 0; sample < samples; ++sample) {
            const auto direction = math::sin_cos_turn(math::wrap_turn(Fixed::from_raw(away.raw() + sample * unit / samples)));
            Fixed along_x, along_y;
            math::Vec2 at;
            if (!math::try_multiply(Fixed::from_raw(ring), direction.cosine, along_x)
                || !math::try_multiply(Fixed::from_raw(ring), direction.sine, along_y)
                || !math::try_add(query.from.x, along_x, at.x) || !math::try_add(query.from.y, along_y, at.y)) continue;
            const auto distance = apart(at);
            if (!distance || *distance < query.distance) continue;
            const auto playable = terrain.playable_centre(at.x, at.y);
            if (playable && !*playable) continue;
            const auto zone = zone_at(at);
            if (!zone || (*origin != 0 && *zone != *origin)) continue;
            return at;
        }
        ring += increment;
        increment = next_ring_increment(increment, query.radius);
    }
    return std::nullopt;
}

LandPlacement land_find_flee_position(const LandOccupancy& occupancy, const LandFleeQuery& query) {
    const auto& terrain = occupancy.terrain();
    LandPlacement placement;
    placement.position = query.from;
    bool valid = true;
    const auto sub = [&](Fixed a, Fixed b) { Fixed r; valid &= math::try_subtract(a, b, r); return r; };
    const auto add = [&](Fixed a, Fixed b) { Fixed r; valid &= math::try_add(a, b, r); return r; };
    const auto mul = [&](Fixed a, Fixed b) { Fixed r; valid &= math::try_multiply(a, b, r); return r; };
    const math::Vec2 leg{sub(query.leg_end.x, query.leg_start.x), sub(query.leg_end.y, query.leg_start.y)};
    Fixed length;
    if (!valid || !math::try_length(leg, length) || length <= Fixed{}) return placement;
    math::Vec2 axis;
    if (!math::try_divide(leg.x, length, axis.x) || !math::try_divide(leg.y, length, axis.y)) return placement;
    const auto clear = [&](const math::Vec2 at) {
        const math::Vec2 offset{sub(at.x, query.leg_start.x), sub(at.y, query.leg_start.y)};
        const auto along = std::clamp(add(mul(offset.x, axis.x), mul(offset.y, axis.y)), Fixed{}, length);
        Fixed gap;
        return math::try_length(math::Vec2{sub(offset.x, mul(axis.x, along)), sub(offset.y, mul(axis.y, along))}, gap)
            && valid && gap >= query.clearance;
    };
    if (clear(query.from)) { placement.status = LandPlacementStatus::exact; return placement; }
    if (!valid) return placement;
    const auto open = [&](const math::Vec2 at) {
        const auto playable = terrain.playable_centre(at.x, at.y);
        return (!playable || *playable) && land_segment_admitted(occupancy, at, at, query.footprint, query.mask)
            && (query.filter == nullptr || !query.filter->rejects(at));
    };
    const auto lateral = sub(mul(sub(query.from.y, query.leg_start.y), axis.x), mul(sub(query.from.x, query.leg_start.x), axis.y));
    const auto heading = math::atan2_turn(leg.y, leg.x);
    if (!heading || !valid) return placement;
    const std::int64_t unit = Fixed::scale;
    const auto search = [&](const bool sweep) {
        std::int64_t ring = 0, increment = first_ring_increment;
        for (std::uint32_t attempt = 1; attempt < land_placement_tries; ++attempt) {
            ring += increment;
            increment = next_ring_increment(increment, query.radius);
            ++placement.tries;
            const auto samples = ring_places(ring, query.radius);
            for (std::int64_t sample = 0; sample == 0 || (sweep && 2 * sample <= samples); ++sample) {
                const auto turn = math::wrap_turn(Fixed::from_raw(heading.value().raw() - unit / 8 + sample * unit / samples));
                const auto direction = math::sin_cos_turn(turn);
                valid = true;
                const math::Vec2 at{add(query.from.x, mul(Fixed::from_raw(ring), direction.cosine)),
                    add(query.from.y, mul(Fixed::from_raw(ring), direction.sine))};
                if (!valid || !clear(at) || !open(at)) continue;
                placement.status = LandPlacementStatus::adjusted;
                placement.position = at;
                return true;
            }
        }
        return false;
    };
    const bool left = lateral > Fixed{};
    if (!search(left) && !left) static_cast<void>(search(true));
    return placement;
}

std::optional<math::Vec2> land_nearest_zone_position(const LandOccupancy& occupancy,
    const LandZones& zones, const math::Vec2 from, const math::Vec2 desired) {
    const auto& terrain = occupancy.terrain();
    const auto spacing = terrain.spacing();
    const auto width = terrain.width(), height = terrain.height();
    const auto fx = land_cell_of(from.x, spacing, width), fy = land_cell_of(from.y, spacing, height);
    const auto gx = land_cell_of(desired.x, spacing, width), gy = land_cell_of(desired.y, spacing, height);
    if (!fx || !fy || !gx || !gy) return std::nullopt;
    const auto origin = zones.zone_of(*fy * width + *fx);
    if (origin == 0) return std::nullopt;
    if (zones.zone_of(*gy * width + *gx) == origin) return desired;

    // WLPA-100: the debug build visits the two horizontal edges in opposite pairs, then the vertical edges.
    // Its strict distance comparison keeps the first of equally distant candidates.
    for (std::int64_t ring = 1; ring < 30; ++ring) {
        std::optional<math::Vec2> best;
        Fixed best_distance;
        const auto candidate = [&](const std::int64_t x, const std::int64_t y) {
            if (x < 0 || y < 0 || x >= width || y >= height) return false;
            const math::Vec2 point{land_cell_centre(static_cast<std::uint32_t>(x), spacing),
                land_cell_centre(static_cast<std::uint32_t>(y), spacing)};
            if (const auto playable = terrain.playable_centre(point.x, point.y); playable && !*playable) return false;
            if (zones.zone_of(static_cast<std::uint32_t>(y) * width + static_cast<std::uint32_t>(x)) == origin) {
                Fixed dx, dy, distance;
                if (math::try_subtract(point.x, from.x, dx) && math::try_subtract(point.y, from.y, dy)
                    && math::try_length({dx, dy}, distance) && (!best || distance < best_distance)) {
                    best = point; best_distance = distance;
                }
            }
            return true;
        };
        for (auto offset = -ring; offset <= ring; ++offset) {
            static_cast<void>(candidate(static_cast<std::int64_t>(*gx) + offset, static_cast<std::int64_t>(*gy) + ring));
            static_cast<void>(candidate(static_cast<std::int64_t>(*gx) - offset, static_cast<std::int64_t>(*gy) - ring));
        }
        for (auto offset = -ring + 1; offset < ring; ++offset) {
            static_cast<void>(candidate(static_cast<std::int64_t>(*gx) + ring, static_cast<std::int64_t>(*gy) + offset));
            static_cast<void>(candidate(static_cast<std::int64_t>(*gx) - ring, static_cast<std::int64_t>(*gy) - offset));
        }
        if (best) return best;
    }
    return std::nullopt;
}

Fixed land_formation_width(const std::uint32_t count, const Fixed largest_extent, const Fixed area_sum) noexcept {
    if (count == 0) return {};
    if (count == 1) return largest_extent;
    std::uint64_t rows = 1;
    while (rows * rows < count) ++rows;
    // ceil(sqrt(N)) rows of the largest member plus 0.25, against sqrt(max(1, 1.8 * area_sum)); code constants.
    Fixed tall;
    if (!math::try_multiply(Fixed::from_raw(static_cast<std::int64_t>(rows) * Fixed::scale), largest_extent, tall)
        || !math::try_add(tall, Fixed::from_raw(Fixed::scale / 4), tall)) return largest_extent;
    auto scaled = Fixed::from_raw(std::max<std::int64_t>(area_sum.raw(), 0) / 5 * 9);
    if (scaled.raw() < Fixed::scale) scaled = Fixed::from_raw(Fixed::scale);
    Fixed area_width;
    if (!math::try_sqrt(scaled, area_width)) return tall;
    return std::max(tall, area_width);
}

} // namespace eawr::sim::tactical
