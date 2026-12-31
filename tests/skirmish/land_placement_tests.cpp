#include "eawr/sim/tactical/land_placement.hpp"
#include "land_test_support.hpp"
#include "../support/check.hpp"

#include <array>
#include <cmath>
#include <iostream>

namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
using sim::math::Fixed;
testing::Checker checks;
void expect(const bool condition, const char* message) { checks.check(condition, message, std::cerr); }

void common_class() {
    auto field = make_field({"..", ".."});
    const std::vector<std::uint32_t> masks{hover, infantry, walker};
    expect(land_common_mask(masks) == walker, "WLPA-12: the group mask is the members' intersection");
    expect(land_is_authored_class(*field.terrain, walker), "the intersection is an authored class here");
    const std::vector<std::uint32_t> crossing{hover, infantry};
    expect(land_common_mask(crossing) == clear, "water and infantry-only ground leave only clear ground");
    expect(!land_common_mask({}), "an empty group has no mask");
    const std::vector<std::uint32_t> odd{water, infantry_only};
    expect(land_common_mask(odd) == 0u && !land_is_authored_class(*field.terrain, 0), "WLPA-12: an unauthored intersection is its own failure");
}

void zones() {
    auto field = make_field({
        "..#..",
        "..#..",
        "..#..",
        "..#..",
    });
    const auto left = LandZones::build(field.occupancy, walker);
    expect(left.zone_count() == 2, "a full wall splits the ground into two zones");
    expect(!left.connected(0, 4) && left.connected(0, 1 * 5 + 1) && left.zone_of(2) == 0, "zones separate the sides; a closed cell is zone 0");
    auto lake = make_field({"..~..", "..~..", "..~..", "..~.."});
    expect(LandZones::build(lake.occupancy, walker).zone_count() == 2 && LandZones::build(lake.occupancy, hover).zone_count() == 1,
        "WLPA-13: a class that crosses water joins the shores");
    auto diagonal = make_field({".#", "#."});
    expect(LandZones::build(diagonal.occupancy, walker).zone_count() == 2, "a diagonal join needs both orthogonal neighbours");

    auto neck = make_field({"...#...", "...#...", ".......", "...#...", "...#..."});
    LandZoneCache widths;
    const std::array classes{walker};
    widths.prepare(neck.occupancy, classes);
    widths.prepare(neck.occupancy, classes, 3);
    const auto& wide = *widths.find(walker, 3);
    expect(widths.find(walker)->connected(15, 19) && !wide.connected(15, 19)
        && wide.zone_of(19) != 0, "a narrow neck splits only the wide mover's zones");
    expect(land_nearest_zone_position(neck.occupancy, wide, centre(1, 2), centre(5, 2)) == centre(1, 2),
        "a legal but isolated footprint snaps to the reachable side");

    const auto even = LandZones::build(neck.occupancy, walker, 2);
    expect(even.zone_of(0) && !even.zone_of(2) && !even.zone_of(6),
        "even squares extend toward the positive edge and cannot cross the boundary");

    // The cache rebuilds a class only when the occupancy revision moved.
    auto open = make_field({"....", "....", "...."});
    LandZoneCache cache;
    const std::vector<std::uint32_t> wanted{walker};
    cache.prepare(open.occupancy, wanted);
    expect(cache.find(walker) && cache.find(walker)->zone_count() == 1 && !cache.find(hover), "the cache holds the prepared class only");
    sim::InlineExecutor executor;
    const std::vector<LandOccupation> wall_column{{1, wall, 0, {1, 5, 9}, {}}};
    expect(bool(open.occupancy.commit(wall_column, executor)), "wall committed");
    expect(cache.find(walker)->zone_count() == 1, "the cache is stale until prepared");
    cache.prepare(open.occupancy, wanted);
    expect(cache.find(walker)->zone_count() == 2 && !cache.find(walker)->connected(0, 3), "prepare rebuilds the class after a commit");
}

void padding_and_width() {
    expect(land_placement_padding(whole(8), whole(0)) == whole(2), "WLPA-24: a quarter of the hard radius");
    expect(land_placement_padding(whole(2), Fixed::from_ratio(1, 2).value()) == Fixed::from_raw(Fixed::scale / 2 * 6),
        "0.3 times the spacing times 20: a spacing of 0.5 gives 3");
    expect(land_placement_padding(whole(0), whole(0)) == whole(0), "no radius and no spacing give no padding");
    expect(land_formation_width(1, whole(3), whole(9)) == whole(3), "WLPA-29: one member is its own extent");
    expect(land_formation_width(4, whole(2), whole(8)) == Fixed::from_raw(Fixed::scale * 17 / 4),
        "four members take two rows of the largest plus a quarter when the area term is smaller");
    const auto crowded = land_formation_width(4, whole(2), whole(16));
    expect(crowded > Fixed::from_raw(Fixed::scale * 5) && crowded < Fixed::from_raw(Fixed::scale * 6), "a large area sum takes the area term, sqrt(28.8)");
    expect(land_formation_width(9, whole(1), whole(0)) == Fixed::from_raw(Fixed::scale * 13 / 4), "three rows plus a quarter; the area floor is one");
    expect(land_formation_width(0, whole(1), whole(1)) == whole(0), "no members, no width");
}

class RejectNear final : public LandPlacementFilter {
public:
    explicit RejectNear(const sim::math::Vec2 centre) : centre_(centre) {}
    bool rejects(const sim::math::Vec2 position) const override {
        const auto dx = position.x.raw() - centre_.x.raw(), dy = position.y.raw() - centre_.y.raw();
        return dx > -(15 * Fixed::scale) && dx < 15 * Fixed::scale && dy > -(15 * Fixed::scale) && dy < 15 * Fixed::scale;
    }
private:
    sim::math::Vec2 centre_;
};

// Takes nothing and notes every place it is asked for.
class NoteAll final : public LandPlacementFilter {
public:
    mutable std::vector<sim::math::Vec2> places;
    bool rejects(const sim::math::Vec2 position) const override { places.push_back(position); return true; }
};

// LP-21: ring n lies 1, then 1.8, 2.6 and so on further out. It holds its circumference over the hard radius, plus one, at least
// four, places, counter-clockwise from the unit's facing.
void placement_rings() {
    auto open = make_field(std::vector<std::string>(40, std::string(40, '.')));
    NoteAll all;
    LandPlacementQuery query;
    query.mask = walker;
    query.from = centre(5, 5); // with a facing the side of the mover does not count
    query.desired = centre(20, 20);
    query.radius = whole(10);
    query.facing = Fixed::from_ratio(1, 4).value();
    query.filter = &all;
    const auto none = land_find_open_position(open.occupancy, query);
    expect(none.status == LandPlacementStatus::none && none.tries == land_placement_tries, "every ring was tried");
    const auto lies = [&](const std::size_t index, const Fixed x, const Fixed y) {
        const auto matches = [](const std::int64_t a, const std::int64_t b) { return a - b < Fixed::scale / 1000 && b - a < Fixed::scale / 1000; };
        return index < all.places.size() && matches(all.places[index].x.raw() - query.desired.x.raw(), x.raw())
            && matches(all.places[index].y.raw() - query.desired.y.raw(), y.raw());
    };
    const auto tenths = [](const std::int64_t value) { return Fixed::from_ratio(value, 10).value(); };
    expect(lies(0, {}, {}) && lies(1, {}, whole(1)) && lies(2, whole(-1), {}) && lies(3, {}, whole(-1)) && lies(4, whole(1), {}),
        "the first ring has four places, counter-clockwise from the facing");
    expect(lies(5, {}, tenths(28)) && lies(9, {}, tenths(54)) && lies(13, {}, tenths(88)), "the next two rings have four as well");
    expect(lies(19, {}, whole(13)) && lies(28, {}, whole(18)), "a ring of 8.8 has six places and one of 13 has nine");

    all.places.clear();
    query.radius = {};
    static_cast<void>(land_find_open_position(open.occupancy, query));
    expect(all.places.size() == 1 + 4 * (land_placement_tries - 1), "an object without a radius has four places on every ring");
    expect(lies(1 + 4 * 18, {}, whole(83)), "its rings grow by five at most");

    // WLPA-57: only the places up to 45 degrees counter-clockwise of the facing.
    all.places.clear();
    query.radius = whole(10); query.facing = Fixed{}; query.sweep = Fixed::from_ratio(1, 8).value();
    static_cast<void>(land_find_open_position(open.occupancy, query));
    expect(lies(1, whole(1), {}) && lies(2, tenths(28), {}) && lies(3, tenths(54), {}) && lies(4, tenths(88), {}),
        "rings of four and six places keep one in an eighth of a turn");
    expect(std::ranges::all_of(all.places, [&](const auto& at) {
        const auto x = at.x.raw() - query.desired.x.raw(), y = at.y.raw() - query.desired.y.raw();
        return y >= -Fixed::scale / 1000 && x >= y - Fixed::scale / 1000;
    }), "no place lies outside the sweep");

    all.places.clear();
    query.outside_radius = Fixed::from_ratio(33, 100).value();
    static_cast<void>(land_find_open_position(open.occupancy, query));
    expect(lies(1, whole(1), {}) && lies(2, {}, query.outside_radius) && lies(5, tenths(28), {})
        && lies(6, {}, query.outside_radius), "WLPA-57: beyond the cutoff each ring uses the same short distance");
    query.outside_radius = {};

    // WLAB-16: a search that starts 50 units out does not try the point itself.
    all.places.clear();
    query.sweep.reset(); query.start_radius = whole(50);
    static_cast<void>(land_find_open_position(open.occupancy, query));
    expect(lies(0, whole(50), {}) && lies(32, whole(51), {}),
        "the first ring lies 50 out with 32 places, the next one 51");
}

void placement() {
    auto field = make_field({
        "...............",
        "...............",
        "...............",
        "....#####......",
        "....#####......",
        "....#####......",
        "...............",
        "...............",
        "...............",
    });
    LandPlacementQuery query;
    query.mask = walker;
    query.from = centre(1, 1);
    query.desired = centre(2, 2);
    auto exact = land_find_open_position(field.occupancy, query);
    expect(exact.status == LandPlacementStatus::exact && exact.position == query.desired && exact.tries == 1, "a legal destination is kept");

    // A destination inside the block moves out of it, toward the mover's side.
    query.desired = centre(6, 4);
    const auto moved = land_find_open_position(field.occupancy, query);
    expect(moved.status == LandPlacementStatus::adjusted && moved.tries > 1, "a blocked destination moves");
    const auto column = land_cell_of(moved.position.x, whole(20), 15), row = land_cell_of(moved.position.y, whole(20), 9);
    expect(column && row && field.occupancy.admits(*column, *row, walker), "the new position is on open ground");
    query.facing = Fixed{};
    const auto faced = land_find_open_position(field.occupancy, query);
    expect(faced.status == LandPlacementStatus::adjusted && faced.tries == 10 && faced.position.y > query.desired.y
        && faced.position.x > centre(5, 4).x && faced.position.x < centre(7, 4).x,
        "the first ring that reaches past the block is tried counter-clockwise from the facing, so its north side wins");
    query.facing.reset();
    expect(land_find_open_position(field.occupancy, query).position == moved.position, "the search is deterministic");

    // LP-20/21: neither the radius nor its padding widens the ground test, so a wide object may stand beside the wall.
    LandPlacementQuery wide = query;
    wide.desired = centre(3, 4);
    wide.radius = whole(14);
    expect(land_find_open_position(field.occupancy, wide).status == LandPlacementStatus::exact, "WLPA-25: a wide object keeps an open cell beside the wall");
    wide.desired = centre(4, 4);
    expect(land_find_open_position(field.occupancy, wide).status == LandPlacementStatus::adjusted, "its own cell must be open");
    wide.desired = centre(3, 4);

    // LP-03: an authored grid of three cells to a side needs all nine; width zero converts the footprint radius.
    wide.occupation_width = 0; wide.footprint = whole(14);
    expect(land_find_open_position(field.occupancy, wide).status == LandPlacementStatus::adjusted, "width zero converts the footprint radius and moves off the wall's edge");
    wide.occupation_width = 3;
    const auto roomy = land_find_open_position(field.occupancy, wide);
    expect(roomy.status == LandPlacementStatus::adjusted, "a three-cell grid moves off the wall's edge");
    const auto wide_column = land_cell_of(roomy.position.x, whole(20), 15), wide_row = land_cell_of(roomy.position.y, whole(20), 9);
    expect(wide_column && wide_row && *wide_column > 0 && *wide_row > 0 && field.occupancy.admits_footprint(*wide_column - 1, *wide_row - 1,
            *wide_column + 1, *wide_row + 1, walker), "the whole three-cell grid is open");

    // The caller's filter rejects candidates after the grid gates.
    RejectNear near_filter(centre(2, 2));
    LandPlacementQuery filtered;
    filtered.mask = walker;
    filtered.from = centre(0, 0);
    filtered.desired = centre(2, 2);
    filtered.filter = &near_filter;
    const auto away = land_find_open_position(field.occupancy, filtered);
    expect(away.status == LandPlacementStatus::adjusted && !near_filter.rejects(away.position), "the filter pushes the position out");

    // PL-03, SSU-13: a new object's search. Rings 1.2 times the larger side apart, from the facing less 45 degrees.
    {
        auto open = make_field(std::vector<std::string>(40, std::string(40, '.')));
        RejectNear taken(centre(20, 20));
        LandPlacementQuery create;
        create.mask = walker;
        create.from = create.desired = centre(20, 20);
        create.radius = whole(10);
        create.filter = &taken;
        create.creation = land_creation_rings(whole(20), whole(10), {});
        expect(create.creation->step.raw() / Fixed::scale == 47 || create.creation->step == whole(48), "a side of 40 gives rings 48 apart");
        const auto first = land_find_open_position(open.occupancy, create);
        const auto along_x = first.position.x.raw() - create.desired.x.raw(), along_y = create.desired.y.raw() - first.position.y.raw();
        expect(first.status == LandPlacementStatus::adjusted && first.tries == 2 && along_x > 33 * Fixed::scale
            && along_x < 35 * Fixed::scale && along_y > 33 * Fixed::scale && along_y < 35 * Fixed::scale,
            "the first candidate lies 45 degrees clockwise of the facing");
        expect(land_creation_rings(whole(10), whole(20), {}).step == create.creation->step, "the larger side sets the step");

        // A patch wider than a move destination's search still has free ground within the creation's reach.
        auto picture = std::vector<std::string>(40, std::string(40, '.'));
        for (std::size_t line = 8; line < 32; ++line) picture[line].replace(8, 24, std::string(24, '#'));
        const auto walled = make_field(picture);
        create.filter = nullptr;
        expect(land_find_open_position(walled.occupancy, create).status == LandPlacementStatus::adjusted, "the creation search reaches past the patch");
        create.creation.reset();
        expect(land_find_open_position(walled.occupancy, create).status == LandPlacementStatus::none, "a move destination's search does not");
        create.creation = land_creation_rings({}, {}, {});
        expect(land_find_open_position(walled.occupancy, create).status == LandPlacementStatus::none, "an object without a size has only the point");
    }

    // The mover's zone gates candidates (WLPA-25): a pocket the mover cannot reach is refused.
    auto pocket = make_field({
        "...#........",
        "...#........",
        "...#........",
        "...#........",
    });
    LandZoneCache cache;
    const std::vector<std::uint32_t> wanted{walker};
    cache.prepare(pocket.occupancy, wanted);
    LandPlacementQuery gated;
    gated.mask = walker;
    gated.from = centre(1, 1);
    gated.desired = centre(8, 1);
    gated.zones = cache.find(walker);
    const auto cut_off = land_find_open_position(pocket.occupancy, gated);
    expect(cut_off.status == LandPlacementStatus::none && cut_off.position == gated.desired && cut_off.tries == land_placement_tries,
        "a destination in another zone has no legal position and keeps the request");
    gated.zones = nullptr;
    expect(land_find_open_position(pocket.occupancy, gated).status == LandPlacementStatus::exact, "without the zone gate the cut-off side is fine");

    // Nothing within twenty rings: a large closed block.
    auto closed = make_field({
        "..............................",
        ".############################.",
        ".############################.",
        ".############################.",
        ".############################.",
        ".############################.",
        ".############################.",
        ".############################.",
        ".############################.",
        ".############################.",
        ".############################.",
        ".############################.",
        ".############################.",
        ".############################.",
        ".############################.",
        "..............................",
    });
    LandPlacementQuery buried;
    buried.mask = walker;
    buried.from = centre(0, 0);
    buried.desired = centre(15, 8);
    expect(land_find_open_position(closed.occupancy, buried).status == LandPlacementStatus::none, "a destination deeper than the rings reach has no position");
}

void ground_zone_destination() {
    auto field = make_field({".....", "..#..", "..#..", ".....", "....."});
    const auto zones = LandZones::build(field.occupancy, walker);
    const auto from = centre(2, 0);
    expect(land_nearest_zone_position(field.occupancy, zones, from, centre(1, 0)) == centre(1, 0),
        "WLPA-100: a destination in the source zone stays exact");
    const auto chosen = land_nearest_zone_position(field.occupancy, zones, from, centre(2, 2));
    expect(chosen == centre(3, 1), "WLPA-100: first equal-distance candidate in the first eligible ring wins");
    auto isolated = make_field({"..#..", "..#..", "..#.."});
    const auto isolated_zones = LandZones::build(isolated.occupancy, walker);
    const auto near_side = land_nearest_zone_position(isolated.occupancy, isolated_zones, centre(0, 1), centre(4, 1));
    expect(near_side == centre(1, 1), "a disconnected destination adjusts to the source side");
    auto building = make_field({".....", ".....", ".....", ".....", "....."});
    sim::InlineExecutor executor;
    const std::vector<LandOccupation> occupation{{42, wall, 0, {12}, {}}};
    expect(bool(building.occupancy.commit(occupation, executor)), "building occupation committed");
    const auto building_zones = LandZones::build(building.occupancy, walker);
    const auto building_end = land_nearest_zone_position(building.occupancy, building_zones, centre(2, 0), centre(2, 2));
    expect(building_end == centre(2, 1), "a structure-occupied destination adjusts outside its footprint");
    std::vector<std::string> deep_rows(65, std::string(65, '#'));
    deep_rows[0][0] = '.';
    auto deep = make_field(deep_rows);
    const auto deep_zones = LandZones::build(deep.occupancy, walker);
    expect(!land_nearest_zone_position(deep.occupancy, deep_zones, centre(0, 0), centre(40, 40)),
        "no source-zone cell in the bounded rings returns no position");

    auto edge = make_field({"###", "#.#", "###"});
    const auto edge_zones = LandZones::build(edge.occupancy, walker);
    expect(land_nearest_zone_position(edge.occupancy, edge_zones, centre(1, 1), centre(1, 2)) == centre(1, 1),
        "the valid opposite horizontal edge is considered when its partner is outside the map");
    expect(land_nearest_zone_position(edge.occupancy, edge_zones, centre(1, 1), centre(2, 1)) == centre(1, 1),
        "the valid opposite vertical edge is considered when its partner is outside the map");

    LandTerrainInput bounded;
    bounded.width = bounded.height = 5; bounded.spacing = whole(20);
    bounded.heights.resize(25); bounded.surfaces.resize(25); bounded.passability.assign(25, wall);
    bounded.passability[7] = clear;
    bounded.movement_masks = {{"walker", walker}};
    bounded.map_bounds = LandBounds{whole(0), whole(0), whole(80), whole(60)};
    auto terrain = std::make_shared<const LandTerrain>(LandTerrain::build(std::move(bounded)).value());
    auto occupancy = LandOccupancy::create(terrain, clear).value();
    const auto bounded_zones = LandZones::build(occupancy, walker);
    expect(land_nearest_zone_position(occupancy, bounded_zones, centre(2, 1), centre(2, 2)) == centre(2, 1),
        "the valid opposite edge is considered when its partner is outside playable bounds");
}
} // namespace

// LC-31, WLPA-25: the walk out of a minimum range. The numbers are a stock AT-AT's: minimum 90, attack distance 400, so at
// least 152 from the target. From 60 away the rings start at 30 and reach 94.8, the first that is wide enough.
void standoff() {
    const auto apart = [](const sim::math::Vec2 a, const sim::math::Vec2 b) {
        return std::hypot(static_cast<double>(a.x.raw() - b.x.raw()), static_cast<double>(a.y.raw() - b.y.raw())) / Fixed::scale;
    };
    auto open = make_field(std::vector<std::string>(40, std::string(40, '.')));
    LandZoneCache cache;
    const std::vector<std::uint32_t> wanted{walker};
    cache.prepare(open.occupancy, wanted);
    LandStandoffQuery query;
    query.target = centre(20, 20);
    query.from = {Fixed::from_raw(query.target.x.raw() - 60 * Fixed::scale), query.target.y};
    query.minimum = Fixed::from_integer(90).value(); query.distance = Fixed::from_integer(152).value();
    query.radius = Fixed::from_integer(12).value(); query.zones = cache.find(walker);
    const auto straight = land_find_standoff_position(open.occupancy, query);
    expect(straight && std::abs(apart(*straight, query.target) - 154.8) < 0.01 && std::abs(apart(*straight, query.from) - 94.8) < 0.01,
        "in the open the walk goes straight away from the target, to the first ring that is far enough");
    // From any distance inside the minimum the rings end at the same distance.
    query.from.x = Fixed::from_raw(query.target.x.raw() - 20 * Fixed::scale);
    const auto nearer = land_find_standoff_position(open.occupancy, query);
    expect(nearer && std::abs(apart(*nearer, query.target) - 154.8) < 0.01, "a closer start ends at the same distance");
    query.from = query.target;
    expect(land_find_standoff_position(open.occupancy, query).has_value(), "a mover on top of its target still finds a way out");

    // The rings widen by at most 1.5 radii, 20 times: a tiny body with a long gun runs out of them, a larger one does not.
    auto small = query;
    small.from = {Fixed::from_raw(query.target.x.raw() - 80 * Fixed::scale), query.target.y};
    small.minimum = Fixed::from_integer(140).value(); small.distance = Fixed::from_integer(172).value();
    small.radius = Fixed::from_integer(1).value();
    expect(!land_find_standoff_position(open.occupancy, small), "a body of radius 1 finds no end 92 away");
    small.radius = Fixed::from_integer(4).value();
    const auto wider = land_find_standoff_position(open.occupancy, small);
    expect(wider && std::abs(apart(*wider, small.target) - 175.8) < 0.01, "a body of radius 4 does");

    // Ground in another zone straight behind it: the next sample counter-clockwise that is far enough.
    std::vector<std::string> rows(40, std::string(40, '.'));
    for (std::size_t row = 18; row < 24; ++row) for (std::size_t column = 6; column < 16; ++column) rows[row][column] = '#';
    auto walled = make_field(rows);
    LandZoneCache walls;
    walls.prepare(walled.occupancy, wanted);
    query.zones = walls.find(walker);
    query.from = {Fixed::from_raw(query.target.x.raw() - 60 * Fixed::scale), query.target.y};
    const auto aside = land_find_standoff_position(walled.occupancy, query);
    expect(aside && apart(*aside, query.target) >= 152 && apart(*aside, query.from) > 94.8 && aside->y != query.from.y,
        "blocked ground behind it sends the walk to the side");
    std::vector<std::string> pit(40, std::string(40, '#'));
    pit[20][17] = pit[20][18] = '.';
    auto closed = make_field(pit);
    LandZoneCache pits;
    pits.prepare(closed.occupancy, wanted);
    query.zones = pits.find(walker);
    query.from = centre(17, 20);
    expect(!land_find_standoff_position(closed.occupancy, query), "a mover without room gets no position");
}

int main() {
    common_class(); zones(); padding_and_width(); placement_rings(); placement(); standoff(); ground_zone_destination();
    return checks.finish();
}
