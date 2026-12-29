// #80 part A: where the viewer draws a live session's units between two published ticks
// (presentation::live::interpolate_units). Synthetic snapshots only.

#include "../../../apps/viewer/src/live_pose_lookup.hpp"
#include "../../../apps/viewer/src/live_tick_reuse.hpp"
#include "../../../apps/viewer/src/no_fog_option.hpp"
#include "../../support/check.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include "eawr/presentation/space/snapshot_index.hpp"
#include "eawr/presentation/space/script_mesh_hide.hpp"
#include "eawr/presentation/live/unit_fade.hpp"
#include "eawr/presentation/particles/render.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace space = eawr::presentation::space;
namespace live = eawr::presentation::live;
namespace tactical = eawr::sim::tactical;
namespace math = eawr::sim::math;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string& message) {
    if (!condition) local_checker.check_before_print(condition, message, std::cerr, "FAIL: ");
}

[[nodiscard]] bool near(const double a, const double b) { return std::abs(a - b) <= 1.0e-3; }

// A yaw-only transform at (x, y, 0): forward column (cos, sin).
[[nodiscard]] math::Mat3x4 pose(const double x, const double y, const double yaw_degrees) {
    const auto fixed = [](const double value) {
        return math::Fixed::from_raw(static_cast<std::int64_t>(std::llround(value * 16777216.0)));
    };
    const double radians = yaw_degrees * 3.14159265358979323846 / 180.0;
    math::Mat3x4 matrix{};
    matrix.rows[0] = {fixed(std::cos(radians)), fixed(-std::sin(radians)), fixed(0.0), fixed(x)};
    matrix.rows[1] = {fixed(std::sin(radians)), fixed(std::cos(radians)), fixed(0.0), fixed(y)};
    matrix.rows[2] = {fixed(0.0), fixed(0.0), fixed(1.0), fixed(0.0)};
    return matrix;
}

// Rz(yaw) Rx(roll) at the origin (#351, space-movement BK-05).
[[nodiscard]] math::Mat3x4 banked(const double yaw_degrees, const double roll_degrees) {
    const auto fixed = [](const double value) {
        return math::Fixed::from_raw(static_cast<std::int64_t>(std::llround(value * 16777216.0)));
    };
    const double y = yaw_degrees * 3.14159265358979323846 / 180.0;
    const double r = roll_degrees * 3.14159265358979323846 / 180.0;
    math::Mat3x4 matrix{};
    matrix.rows[0] = {fixed(std::cos(y)), fixed(-std::sin(y) * std::cos(r)), fixed(std::sin(y) * std::sin(r)), fixed(0.0)};
    matrix.rows[1] = {fixed(std::sin(y)), fixed(std::cos(y) * std::cos(r)), fixed(-std::cos(y) * std::sin(r)), fixed(0.0)};
    matrix.rows[2] = {fixed(0.0), fixed(std::sin(r)), fixed(std::cos(r)), fixed(0.0)};
    return matrix;
}

// Players 1 (team 1) and 2 (team 2); visible_to bit 0 is player 1.
[[nodiscard]] tactical::TacticalSnapshot snapshot(const std::uint64_t tick, std::vector<tactical::TacticalInstance> units) {
    return {tick, {{1, 1}, {2, 2}}, std::move(units), {}};
}

void test_interpolation() {
    const auto previous = snapshot(10, {
        {1, 100, 1, 1, pose(0.0, 0.0, 170.0), 0b01, {}, {}},
        {2, 100, 2, 2, pose(50.0, 0.0, 0.0), 0b11, {}, {}},
        {3, 100, 1, 1, pose(0.0, 0.0, 0.0), 0b01, {}, {}},
    });
    const auto latest = snapshot(11, {
        {1, 100, 1, 1, pose(10.0, -20.0, -170.0), 0b01, {}, {}},
        {2, 100, 2, 2, pose(60.0, 0.0, 0.0), 0b10, {}, {}},
        {4, 100, 1, 1, pose(5.0, 5.0, 90.0), 0b01, {}, {}},
    });
    const auto half = live::interpolate_units(previous, latest, 0.5, 1);
    expect(half.size() == 2, "player 1 draws its own units and not the enemy it no longer sees");
    if (half.size() == 2) {
        expect(half[0].entity == 1 && near(half[0].position[0], 5.0) && near(half[0].position[1], -10.0),
               "a unit in both ticks moves half way");
        expect(near(std::abs(half[0].yaw_degrees), 180.0), "the turn from 170 to -170 goes the short way through 180");
        expect(half[1].entity == 4 && near(half[1].position[0], 5.0) && near(half[1].yaw_degrees, 90.0),
               "a new unit stands at its latest pose");
        expect(half[0].instance == &latest.instances()[0], "the pose points at the newer instance");
    }
    const auto enemy = live::interpolate_units(previous, latest, 0.25, 2);
    expect(enemy.size() == 1 && enemy[0].entity == 2 && near(enemy[0].position[0], 52.5),
           "player 2 sees only its own unit");
    const auto clamped = live::interpolate_units(previous, latest, 7.0, 1);
    expect(!clamped.empty() && near(clamped[0].position[0], 10.0), "alpha above 1 holds the latest pose");
    expect(live::interpolate_units(previous, latest, 0.5, 9).empty(), "an unknown player sees nothing");
    expect(near(live::instance_yaw_degrees(pose(0.0, 0.0, -90.0)), -90.0), "yaw is read from the forward column");
    expect(near(live::instance_yaw_degrees(pose(0.0, 0.0, 180.0)), 180.0), "yaw 180 stays in (-180, 180]");
    expect(!half.empty() && near(half[0].roll_degrees, 0.0), "a level unit draws no roll");
}

void test_wind_disturbance_behavior() {
    expect(live::wind_disturbance_behavior({}, "ABILITY_COUNTDOWN, BIKE_LOCOMOTOR, IDLE, wind_disturbance,DAMAGE_TRACKING")
        && live::wind_disturbance_behavior("WIND_DISTURBANCE", {}),
        "WLEN-44: WIND_DISTURBANCE in either behavior list, in any case, makes a disturbance source");
    expect(!live::wind_disturbance_behavior("WALK_LOCOMOTOR, IDLE", "WIND_DISTURBANCE_X, NOT_WIND_DISTURBANCE")
        && !live::wind_disturbance_behavior({}, {}), "WLEN-44: only the whole behavior token counts");
}

void test_map_prop_fog_visibility() {
    const std::string idle{"SPACE_OBSTACLE, IDLE, UNIT_AI"};
    const std::string hidden{"HIDE_WHEN_FOGGED"};
    const std::string team{"team"};
    expect(!live::map_prop_fog_bound(idle, {}) && !live::map_prop_fog_bound({}, {}),
           "FW-24: asteroid and behavior-free props are not fog-bound");
    expect(live::map_prop_fog_bound(hidden, {}) && live::map_prop_fog_bound({}, hidden)
        && live::map_prop_fog_bound(team, idle), "FW-24: either behavior list can bind a prop to fog");
    expect(live::map_prop_fog_bound(" IDLE, hide_when_fogged\tUNIT_AI ", {})
        && !live::map_prop_fog_bound("TEAM_LOCOMOTOR, NOT_HIDE_WHEN_FOGGED", {}),
        "FW-24: comma/whitespace lists match whole behavior tokens without substring admission");
    // Geonosis places SpaceUnit derelicts with neither behavior list declared.
    expect(!live::map_prop_fog_bound({}, {}),
           "FW-24: behavior-free placed derelicts remain unfogged regardless of XML type");

    const std::vector<eawr::sim::EntityId> visible{2, 6}, alive{1, 2, 4, 6}, props{1, 2, 3, 4, 7};
    std::vector<eawr::sim::EntityId> drawn;
    live::map_prop_draw_visibility(visible, alive, props, drawn);
    expect(drawn == std::vector<eawr::sim::EntityId>{1, 2, 4, 6},
           "unfogged props merge in ID order once, excluding destroyed owners");
    expect(visible == std::vector<eawr::sim::EntityId>{2, 6}, "drawing preserves sensor contacts");

    const auto previous = snapshot(10, {
        {1, 100, 2, 2, pose(0, 0, 0), 0b10, {}, {}},
        {2, 200, 2, 2, pose(50, 0, 0), 0b10, {}, {}},
    });
    const auto latest = snapshot(11, {
        {1, 100, 2, 2, pose(10, 0, 0), 0b10, {}, {}},
        {2, 200, 2, 2, pose(60, 0, 0), 0b10, {}, {}},
    });
    const std::vector<eawr::sim::EntityId> prop{1}, living{1, 2};
    live::map_prop_draw_visibility({}, living, prop, drawn);
    std::vector<live::LiveUnitPose> poses;
    expect(live::interpolate_visible_units(previous, latest, 0.5, drawn, false, {}, poses)
        && poses.size() == 1 && poses.front().entity == 1 && near(poses.front().position[0], 5),
        "a fogged prop keeps its true interpolated pose while an unseen enemy remains hidden");
    live::UnitFade fade;
    fade.advance(drawn, living, 1);
    expect(fade.opacity(1).value_or(0) == 1 && !fade.opacity(2),
           "the prop remains fully opaque from its first frame without revealing an enemy");
    const auto historical = live::interpolate_units(previous, latest, 0.5, 1, false, prop);
    expect(historical.size() == 1 && historical.front().entity == 1,
           "emitter catch-up samples retain the same unfogged owner");
    expect(latest.visible_entities(1).empty(), "map-prop drawing never changes snapshot visibility");
}

// #351: the bank roll is read from the transform and eases between ticks like the position.
void test_roll() {
    expect(near(live::instance_roll_degrees(banked(40.0, -12.0)), -12.0), "roll is read about the forward axis");
    expect(near(live::instance_yaw_degrees(banked(40.0, -12.0)), 40.0), "a roll leaves the yaw");
    const auto previous = snapshot(10, {{1, 100, 1, 1, banked(40.0, -4.0), 0b01, {}, {}}});
    const auto latest = snapshot(11, {{1, 100, 1, 1, banked(41.0, -6.0), 0b01, {}, {}}});
    const auto poses = live::interpolate_units(previous, latest, 0.25, 1);
    expect(poses.size() == 1 && near(poses[0].roll_degrees, -4.5) && near(poses[0].yaw_degrees, 40.25),
           "roll and yaw ease a quarter of the way");
}

// #535: `fading` keeps drawing an entity `viewer` no longer sees, at its true (still moving)
// position, without duplicating one the visibility test already includes.
void test_fading_entities() {
    const auto previous = snapshot(10, {
        {1, 100, 1, 1, pose(0.0, 0.0, 0.0), 0b01, {}, {}},
        {2, 100, 2, 2, pose(0.0, 0.0, 0.0), 0b00, {}, {}},
    });
    const auto latest = snapshot(11, {
        {1, 100, 1, 1, pose(10.0, 0.0, 0.0), 0b01, {}, {}},
        {2, 100, 2, 2, pose(10.0, 0.0, 0.0), 0b00, {}, {}},
    });
    const std::vector<eawr::sim::EntityId> fading{2};
    const auto poses = live::interpolate_units(previous, latest, 0.5, 1, false, fading);
    expect(poses.size() == 2, "a fading entity outside visible_entities is drawn alongside it");
    if (poses.size() == 2) {
        expect(poses[1].entity == 2 && near(poses[1].position[0], 5.0),
               "the fading entity still eases its true position between ticks");
    }
    const std::vector<eawr::sim::EntityId> fading_own{1};
    expect(live::interpolate_units(previous, latest, 0.5, 1, false, fading_own).size() == 1,
           "an entity already visible is not drawn twice when it is also listed as fading");
}

// #80 (--eawr-live-reveal, a viewer debug aid): the reveal flag bypasses TacticalSnapshot
// visibility entirely, a presentation-only draw-path choice with no effect on the snapshots.
void test_reveal() {
    const auto previous = snapshot(10, {
        {1, 100, 1, 1, pose(0.0, 0.0, 170.0), 0b01, {}, {}},
        {2, 100, 2, 2, pose(50.0, 0.0, 0.0), 0b11, {}, {}},
    });
    const auto latest = snapshot(11, {
        {1, 100, 1, 1, pose(10.0, -20.0, -170.0), 0b01, {}, {}},
        {2, 100, 2, 2, pose(60.0, 0.0, 0.0), 0b10, {}, {}},
        {4, 100, 1, 1, pose(5.0, 5.0, 90.0), 0b01, {}, {}},
    });
    const auto hidden = live::interpolate_units(previous, latest, 0.5, 2);
    expect(hidden.size() == 1 && hidden[0].entity == 2, "without reveal player 2 sees only its own unit");
    const auto revealed = live::interpolate_units(previous, latest, 0.5, 2, true);
    expect(revealed.size() == 3, "reveal draws every instance of the latest snapshot");
    if (revealed.size() == 3) {
        expect(revealed[0].entity == 1 && revealed[1].entity == 2 && revealed[2].entity == 4,
               "reveal keeps ascending entity order");
        expect(near(revealed[0].position[0], 5.0) && near(revealed[0].position[1], -10.0),
               "a revealed unit still interpolates between its two ticks");
    }
    expect(live::interpolate_units(previous, latest, 0.5, 9, true).size() == 3,
           "reveal draws every instance even for a viewer the snapshot never names");
}

// --eawr-no-fog (the launcher's "Fog of war: off") is the one flag behind this reveal in a tactical battle
// (space and land use the same draw path): with it every enemy instance is drawn for the local player, without
// it only what the player sees, and a multiplayer match refuses it instead of dropping it.
void test_no_fog_flag() {
    const auto previous = snapshot(10, {
        {1, 100, 1, 1, pose(0.0, 0.0, 170.0), 0b01, {}, {}},
        {2, 100, 2, 2, pose(50.0, 0.0, 0.0), 0b11, {}, {}},
    });
    const auto latest = snapshot(11, {
        {1, 100, 1, 1, pose(10.0, -20.0, -170.0), 0b01, {}, {}},
        {2, 100, 2, 2, pose(60.0, 0.0, 0.0), 0b10, {}, {}},
        {4, 100, 1, 1, pose(5.0, 5.0, 90.0), 0b01, {}, {}},
    });
    const std::vector<std::string> with_flag{"--eawr-game-root", "game", "--eawr-no-fog"};
    const std::vector<std::string> without_flag{"--eawr-game-root", "game", "--eawr-no-fog-later"};
    const bool open = eawr::viewer::no_fog_requested(with_flag);
    const bool closed = eawr::viewer::no_fog_requested(without_flag);
    expect(open && !closed && !eawr::viewer::no_fog_requested({}), "only the exact flag turns the fog off");
    const auto hidden = live::interpolate_units(previous, latest, 0.5, 2, closed);
    expect(hidden.size() == 1 && hidden[0].entity == 2, "without the flag player 2 sees only its own unit");
    const auto shown = live::interpolate_units(previous, latest, 0.5, 2, open);
    expect(shown.size() == 3, "with the flag every enemy instance of the battle is drawn");
    expect(!eawr::viewer::no_fog_refusal(true, false) && !eawr::viewer::no_fog_refusal(false, true),
           "single player, or no flag, is never refused");
    const char* refusal = eawr::viewer::no_fog_refusal(true, true);
    expect(refusal != nullptr && std::string(refusal).find("single-player only") != std::string::npos,
           "a multiplayer match refuses the flag with a clear message");
}

// Rz(yaw) Ry(pitch) Rx(roll) at (x, 0, 0) (space-fighters FM-02; positive pitch lowers the nose).
[[nodiscard]] math::Mat3x4 craft(const double x, const double yaw_degrees, const double pitch_degrees,
                                 const double roll_degrees) {
    const auto fixed = [](const double value) {
        return math::Fixed::from_raw(static_cast<std::int64_t>(std::llround(value * 16777216.0)));
    };
    constexpr double radians = 3.14159265358979323846 / 180.0;
    const double cy = std::cos(yaw_degrees * radians), sy = std::sin(yaw_degrees * radians);
    const double cp = std::cos(pitch_degrees * radians), sp = std::sin(pitch_degrees * radians);
    const double cr = std::cos(roll_degrees * radians), sr = std::sin(roll_degrees * radians);
    math::Mat3x4 matrix{};
    matrix.rows[0] = {fixed(cy * cp), fixed(cy * sp * sr - sy * cr), fixed(cy * sp * cr + sy * sr), fixed(x)};
    matrix.rows[1] = {fixed(sy * cp), fixed(sy * sp * sr + cy * cr), fixed(sy * sp * cr - cy * sr), fixed(0.0)};
    matrix.rows[2] = {fixed(-sp), fixed(cp * sr), fixed(cp * cr), fixed(0.0)};
    return matrix;
}

[[nodiscard]] tactical::TacticalSnapshot spinning(const std::uint64_t tick, std::vector<tactical::TacticalInstance> units,
                                                  std::vector<tactical::SpinningCraft> spins) {
    return {tick, {{1, 1}, {2, 2}}, std::move(units), {}, {}, {}, std::nullopt, std::move(spins)};
}

[[nodiscard]] tactical::SpinningCraft spin(const double x, const double pitch_degrees, const double roll_degrees) {
    const auto fixed = [](const double value) {
        return math::Fixed::from_raw(static_cast<std::int64_t>(std::llround(value * 16777216.0)));
    };
    return {5, 100, 1, craft(x, 0.0, pitch_degrees, roll_degrees), fixed(roll_degrees), fixed(pitch_degrees), fixed(0.0),
            0b01};
}

// #447 with #506: a killed craft spinning away eases from its live pitched pose in its death tick,
// then from spin pose to spin pose, along the shortest arc between the two rotations.
void test_spinning() {
    const auto died = spinning(10, {{5, 100, 1, 1, craft(0.0, 0.0, 30.0, 0.0), 0b01, {}, {}}}, {});
    const auto first = spinning(11, {}, {spin(10.0, 30.0, 20.0)});
    const auto half = live::interpolate_spinning(died, first, 0.5, 1);
    expect(half.size() == 1, "the owner sees its spinning craft");
    if (half.size() == 1) {
        expect(half[0].spinning && half[0].instance == nullptr, "a spinning craft is no instance");
        expect(near(half[0].position[0], 5.0), "it moves half way from where the craft died");
        expect(near(half[0].pitch_degrees, 30.0) && near(half[0].roll_degrees, 10.0) && near(half[0].yaw_degrees, 0.0),
               "it keeps the live craft's pitch and rolls half way");
    }
    expect(live::interpolate_spinning(died, first, 0.5, 2).empty(), "the enemy does not see it");
    expect(live::interpolate_spinning(died, first, 0.5, 2, true).size() == 1, "reveal draws it for the enemy too");
    const auto second = spinning(12, {}, {spin(20.0, 30.0, 40.0)});
    const auto quarter = live::interpolate_spinning(first, second, 0.25, 1);
    expect(quarter.size() == 1 && near(quarter[0].position[0], 12.5) && near(quarter[0].roll_degrees, 25.0)
               && near(quarter[0].pitch_degrees, 30.0),
           "between two spin poses it rolls a quarter of the way");
}

void test_snapshot_index_budget() {
    std::vector<tactical::TacticalInstance> rows(1024);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto& row = rows[i];
        row.entity_id = 1 + i * 1000000;
        row.type_id = 7;
        row.team = (i % 2 == 0) ? 10U : 20U;
        row.visible_to = (i % 2 == 0) ? 1U : 2U;
        row.reveal_range = math::Fixed::from_raw(100 * math::Fixed::scale);
    }
    const std::vector<tactical::SnapshotPlayer> players{{1, 10}, {2, 20}};
    const auto snapshot = std::make_shared<const tactical::TacticalSnapshot>(5, players, rows, std::vector<tactical::Event>{});
    space::SnapshotIndex index;
    index.refresh(snapshot, 1);
    expect(index.visible() == snapshot->visible_entities(1), "cached visibility matches the published visibility");
    eawr::platform::LiveFog fog;
    fog.rules = {math::Fixed::from_raw(0), math::Fixed::from_raw(100 * math::Fixed::scale),
                 math::Fixed::from_raw(100 * math::Fixed::scale), 3, 1};
    fog.player = 1;
    fog.values.push_back(std::make_shared<const std::vector<std::uint8_t>>(
        std::initializer_list<std::uint8_t>{255, 0, 1}));
    const auto at = [](const int x, const int y = 50) {
        return math::Vec3{math::Fixed::from_raw(x * math::Fixed::scale),
                          math::Fixed::from_raw(y * math::Fixed::scale), {}};
    };
    expect(index.point_visible(2, at(50), &fog) && index.point_visible(2, at(250), &fog),
           "WPJ-38: projectile positions at visible endpoints are admitted by the observer grid");
    expect(!index.point_visible(2, at(150), &fog),
           "WPJ-38: visible endpoints cannot reveal fogged intermediate flight");
    expect(index.point_visible(2, at(250), &fog),
           "WPJ-38: point admission does not need a surviving shooter instance");
    expect(index.point_visible(1, at(150), &fog) && index.point_visible(2, at(150), nullptr)
           && index.point_visible(2, at(150), &fog, true), "visibility owner retains allied and fog-off exceptions");
    expect(!index.point_visible(2, at(50), &fog, false, true), "enemy object stealth overrides clear fog");
    expect(!index.point_visible(2, at(-1), &fog) && !index.point_visible(2, at(300), &fog)
           && !index.point_visible(2, at(50, 101), &fog), "outside-grid projectile positions remain fogged");
    const auto work_before = index.work().instance_rows;
    for (int shot = 0; shot < 1000; ++shot) static_cast<void>(index.point_visible(2, at(150), &fog));
    expect(index.work().instance_rows == work_before, "projectile admission adds no per-shot unit scans");
    expect(index.alive().size() == 1024 && index.revealers().size() == 512, "liveness and allied sensors share one tick pass");
    for (int frame = 0; frame < 100; ++frame) index.refresh(snapshot, 1);
    expect(index.work().refreshes == 1 && index.work().instance_rows == 1024,
           "one hundred fractional/paused frames do no repeated instance scan");
    std::uint64_t comparisons = 0;
    for (const auto& row : rows) {
        expect(space::find_instance(*snapshot, row.entity_id, &comparisons) == index.instance(row.entity_id)
               && index.instance(row.entity_id) != nullptr && index.instance(row.entity_id)->entity_id == row.entity_id,
               "sparse IDs use the snapshot's sorted index");
    }
    expect(comparisons <= 1024 * 11, "craft lookups cost at most logarithmic comparisons, never a full scan per craft");
    expect(index.instance(2) == nullptr && index.instance(0) == nullptr && index.instance(rows.back().entity_id + 1) == nullptr,
           "missing sparse IDs never select a neighbouring instance");
    index.refresh(snapshot, 2);
    expect(index.visible() == snapshot->visible_entities(2) && index.work().instance_rows == 2048,
           "changing viewer invalidates visibility even while the tick holds");
    rows.front().type_id = 9;
    rows.front().visible_to = 2;
    auto replacement = std::make_shared<const tactical::TacticalSnapshot>(5, players, rows, std::vector<tactical::Event>{});
    index.refresh(replacement, 2);
    expect(index.instance(rows.front().entity_id)->type_id == 9 && index.work().instance_rows == 3072,
           "a different snapshot of the same tick invalidates the cache and its pointers");
    index.refresh(replacement, 99);
    expect(index.visible().empty() && index.revealers().empty() && index.alive().size() == 1024,
           "an unknown viewer sees no units or allied sensors");
    index.refresh(nullptr, 99);
    expect(index.alive().empty() && index.instance(1) == nullptr, "clearing a snapshot drops every borrowed pointer");
}

// WST-13 (#1887): the viewer's one visibility list drops a stealth-invisible enemy for every viewer
// that cannot detect it (draw, fade, selection, minimap, economy and audio read it), while the
// cloaked unit's owner and its allies keep seeing it.
void test_stealth_visibility() {
    std::vector<tactical::TacticalInstance> rows(3);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i].entity_id = 1 + i;
        rows[i].type_id = 7;
        rows[i].visible_to = 0b111; // fog alone would show every unit to every seat
    }
    rows[0].owner = 1; rows[0].team = 10U; rows[0].stealth_on = true; rows[0].stealth_invisible = true;
    rows[1].owner = 3; rows[1].team = 10U;  // an ally of the cloaked unit
    rows[2].owner = 2; rows[2].team = 20U;  // its enemy
    const std::vector<tactical::SnapshotPlayer> players{{1, 10}, {2, 20}, {3, 10}};
    const auto snapshot = std::make_shared<const tactical::TacticalSnapshot>(5, players, rows, std::vector<tactical::Event>{});
    space::SnapshotIndex index;
    const auto sees = [&](const tactical::PlayerId viewer, const eawr::sim::EntityId entity) {
        index.refresh(snapshot, viewer);
        return std::binary_search(index.visible().begin(), index.visible().end(), entity);
    };
    expect(!sees(2, 1), "WST-13: an enemy viewer's visible list excludes the cloaked unit");
    expect(sees(2, 2) && sees(2, 3), "WST-13: other units stay visible to the enemy");
    expect(sees(1, 1) && sees(3, 1), "WST-13: the owner and its ally still see the cloaked unit");
    index.refresh(snapshot, 2);
    expect(index.visible() == snapshot->visible_entities(2), "WST-13: the cached list matches visible_entities");
    rows[0].stealth_invisible = false; // revealed by a detector
    const auto revealed = std::make_shared<const tactical::TacticalSnapshot>(6, players, rows, std::vector<tactical::Event>{});
    index.refresh(revealed, 2);
    expect(std::binary_search(index.visible().begin(), index.visible().end(), 1), "WST-09: a detected cloaked unit is visible again");
}

class PoseExecutor final : public eawr::presentation::particles::StepExecutor {
public:
    explicit PoseExecutor(std::size_t threads) : threads_(threads) {}
    bool run(std::size_t count, const std::function<void(std::size_t)>& task) const override {
        ++runs;
        std::atomic<std::size_t> next{0};
        const auto work = [&] {
            for (std::size_t i = next.fetch_add(1); i < count; i = next.fetch_add(1)) {
                task(i);
                ++tasks;
            }
        };
        std::vector<std::thread> helpers;
        for (std::size_t i = 1; i < threads_; ++i) helpers.emplace_back(work);
        work();
        for (auto& helper : helpers) helper.join();
        return true;
    }
    mutable std::size_t runs{};
    mutable std::atomic<std::size_t> tasks{};
private:
    std::size_t threads_{};
};

void test_script_view_lists() {
    // TL-14/TL-15: the index publishes the units whose Lua Hide / Set_Selectable(false) flags are set, ascending.
    std::vector<tactical::TacticalInstance> rows(5);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i].entity_id = static_cast<eawr::sim::EntityId>(10 + i);
        rows[i].team = 10U;
        rows[i].visible_to = 1U;
    }
    rows[1].script_hidden = true;
    rows[3].script_hidden = true;
    rows[3].script_unselectable = true;
    rows[4].script_unselectable = true;
    const std::vector<tactical::SnapshotPlayer> players{{1, 10}};
    const auto snapshot = std::make_shared<const tactical::TacticalSnapshot>(5, players, rows, std::vector<tactical::Event>{});
    space::SnapshotIndex index;
    index.refresh(snapshot, 1);
    expect(index.script_hidden() == std::vector<eawr::sim::EntityId>{11, 13}
               && index.script_unselectable() == std::vector<eawr::sim::EntityId>{13, 14},
           "TL-14/TL-15: the index lists hidden and unselectable units");
    expect(index.is_script_hidden(11) && !index.is_script_hidden(12) && index.script_unselectable_contains(14)
               && !index.script_unselectable_contains(11), "TL-14/TL-15: membership answers by entity");
    expect(index.visible().size() == 5, "TL-14: a hidden unit stays in the sensor list (selection, minimap, orders)");
    rows[1].script_hidden = false;
    rows[3].script_hidden = false;
    rows[3].script_unselectable = false;
    rows[4].script_unselectable = false;
    index.refresh(std::make_shared<const tactical::TacticalSnapshot>(6, players, rows, std::vector<tactical::Event>{}), 1);
    expect(index.script_hidden().empty() && index.script_unselectable().empty(), "TL-14/TL-15: cleared flags leave the lists");
    rows[2].unloading = true;
    index.refresh(std::make_shared<const tactical::TacticalSnapshot>(7, players, rows, std::vector<tactical::Event>{}), 1);
    expect(index.script_unselectable() == std::vector<eawr::sim::EntityId>{12} && index.script_hidden().empty()
               && index.visible().size() == 5, "LR5-14: a unit of an unloading company is unselectable and stays visible");
}

void test_script_mesh_hide() {
    const std::vector<std::string> names{"Hull", "hULL", "HullChild", "Wing"};
    std::set<std::uint32_t> hidden;
    space::set_script_mesh_hidden(names, hidden, "HULL", true);
    expect(hidden == std::set<std::uint32_t>{0}, "mesh hide matches case-insensitively and only the first full name");
    space::set_script_mesh_hidden(names, hidden, "HullC", true);
    space::set_script_mesh_hidden(names, hidden, "missing", true);
    expect(hidden == std::set<std::uint32_t>{0}, "mesh hide ignores prefixes and missing names");
    space::set_script_mesh_hidden(names, hidden, "wing", true);
    space::set_script_mesh_hidden(names, hidden, "hull", false);
    expect(hidden == std::set<std::uint32_t>{3}, "mesh show clears only the named mesh");
}

void test_live_pose_lookup() {
    struct Frame {
        std::array<double, 3> position;
        double yaw;
        tactical::TypeId type;
        double roll;
        double pitch;
    };
    std::map<eawr::sim::EntityId, Frame> frames;
    std::vector<live::LiveUnitPose> poses(4);
    tactical::TacticalInstance made{};
    made.script_identity = 99;
    poses[0].entity = 1;
    poses[1].entity = 3;
    poses[2].entity = 5;
    poses[2].instance = &made;
    poses[3].entity = 7;
    live::refresh_unit_frames(frames, poses, {});
    expect(frames.size() == 4 && frames.contains(3), "live pose lookup admits a fresh roster");
    const auto* retained = &frames.at(3);
    const auto old = poses;
    poses.erase(poses.begin());
    poses.pop_back();
    poses[0].yaw_degrees = 42;
    poses[1].entity = 4;
    poses[1].position[0] = 18;
    poses[1].pitch_degrees = -6;
    poses[1].roll_degrees = 12;
    live::refresh_unit_frames(frames, poses, std::span(old).first(2));
    expect(frames.size() == 3 && frames.contains(1) && frames.contains(4) && !frames.contains(5)
               && !frames.contains(7) && &frames.at(3) == retained && frames.at(3).yaw == 42
               && frames.at(4).position[0] == 18 && frames.at(4).pitch == -6 && frames.at(4).roll == 12,
           "continuing poses update in place, live wins over spin, departed poses leave the frame");
    expect(live::story_unit_pose(poses, 3) == &poses[0] && live::story_unit_pose(poses, 99) == &poses[1]
               && !live::story_unit_pose(poses, 0) && !live::story_unit_pose(poses, 7),
           "story attachment reads entity and script keys only from the posed roster");
    made.script_identity = 3;
    expect(live::story_unit_pose(poses, 3) == &poses[1], "the last pose writing a camera key wins");
    live::refresh_unit_frames(frames, {}, {});
    expect(frames.empty() && !live::story_unit_pose({}, 3), "empty frames leave no stale attachments");
}

// The index answers what a walk over the whole list answers, also for slots appended after a lookup.
void test_launch_slot_index() {
    struct Slot {
        tactical::TypeId type;
        std::size_t ship;
        tactical::PlayerId station_owner;
    };
    std::vector<Slot> slots;
    live::LaunchSlotIndex index;
    std::size_t ship = 0;
    for (std::size_t round = 0; round < 8; ++round) {
        for (std::size_t added = 0; added < 37; ++added) {
            ship += 1 + (slots.size() % 3);
            slots.push_back({static_cast<tactical::TypeId>(10 + slots.size() * 7 % 5), ship,
                             static_cast<tactical::PlayerId>(1 + slots.size() * 11 % 3)});
        }
        index.sync(slots);
        for (tactical::TypeId type = 9; type < 16; ++type) for (tactical::PlayerId owner = 0; owner < 5; ++owner) {
            std::vector<std::uint32_t> walked;
            for (std::size_t slot = 0; slot < slots.size(); ++slot)
                if (slots[slot].type == type && slots[slot].station_owner == owner)
                    walked.push_back(static_cast<std::uint32_t>(slot));
            const auto found = index.of_kind(type, owner);
            expect(std::equal(found.begin(), found.end(), walked.begin(), walked.end()),
                   "the slots of a type and owner come in list order");
        }
        for (std::size_t probe = 0; probe < ship + 3; ++probe) {
            const auto walked = std::find_if(slots.begin(), slots.end(), [&](const Slot& slot) { return slot.ship == probe; });
            const auto found = index.of_ship(probe);
            expect(walked == slots.end() ? !found : found == static_cast<std::size_t>(walked - slots.begin()),
                   "a ship leads to the slot that draws it");
        }
    }
}

// One walk per snapshot and the pending units after it release what a walk every frame releases.
void test_slot_release() {
    struct Row { eawr::sim::EntityId entity_id; };
    struct Snapshot {
        std::vector<Row> rows;
        [[nodiscard]] std::span<const Row> instances() const { return rows; }
    };
    std::uint64_t state = 17;
    const auto roll = [&](const std::uint64_t below) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return (state >> 33) % below;
    };
    std::map<eawr::sim::EntityId, std::size_t> reused, walked;
    live::SlotRelease release;
    std::shared_ptr<const Snapshot> latest;
    std::size_t releases = 0, later = 0;
    for (std::size_t frame = 0; frame < 600; ++frame) {
        const bool new_tick = frame % 5 == 0;
        if (new_tick) {
            auto made = std::make_shared<Snapshot>();
            for (eawr::sim::EntityId id = 1; id <= 90; ++id) if (roll(3) != 0) made->rows.push_back({id});
            latest = std::move(made);
        }
        std::set<eawr::sim::EntityId> clones;
        for (eawr::sim::EntityId id = 1; id <= 90; ++id) if (roll(8) == 0) clones.insert(id);
        const auto cloned = [&](const eawr::sim::EntityId id) { return clones.contains(id); };
        std::set<eawr::sim::EntityId> expected, released;
        for (auto binding = walked.begin(); binding != walked.end();) {
            const bool standing = std::any_of(latest->rows.begin(), latest->rows.end(),
                [&](const Row& row) { return row.entity_id == binding->first; });
            if (standing || cloned(binding->first)) {
                ++binding;
                continue;
            }
            expected.insert(binding->first);
            binding = walked.erase(binding);
        }
        release.release(latest, reused, cloned, [&](const eawr::sim::EntityId id, const std::size_t ship) {
            expect(ship == id * 2 && released.insert(id).second, "a binding is released once, with its ship");
        });
        expect(released == expected && reused == walked, "frame " + std::to_string(frame) + " releases what a full walk does");
        releases += released.size();
        if (!new_tick) later += released.size();
        for (std::size_t bind = 0; bind < 6; ++bind) {
            const eawr::sim::EntityId id = 1 + roll(90);
            if (walked.emplace(id, id * 2).second) {
                reused.emplace(id, id * 2);
                release.bound(id);
            }
        }
    }
    expect(releases > later && later > 100, "both the snapshot walk and the frames after it release bindings");
}

void test_tick_memo() {
    live::TickMemo<int> memo;
    const auto first = std::make_shared<int>(1);
    const auto second = std::make_shared<int>(2);
    memo.begin(first, 1);
    expect(memo.find(3) == nullptr, "a new memo holds nothing");
    memo.keep(3, 30);
    memo.keep(7, 70);
    memo.keep(5, 50);
    memo.begin(first, 1);
    expect(memo.find(2) == nullptr, "an unseen unit is looked up");
    const auto* three = memo.find(3);
    expect(three && *three == 30 && memo.find(5) == nullptr, "a unit kept out of order is not held");
    const auto* seven = memo.find(7);
    expect(seven && *seven == 70, "later frames of a snapshot read the kept values");
    memo.begin(first, 2);
    expect(memo.find(3) == nullptr, "another viewer starts over");
    memo.keep(3, 31);
    memo.begin(second, 2);
    expect(memo.find(3) == nullptr, "another snapshot starts over");
}

void test_pose_block_matching() {
    // Removed IDs shift the same-slot hint. New units interleave with survivors, then fill
    // the tail after the previous roster is exhausted. Both ID lists include stale entries.
    std::vector<tactical::TacticalInstance> before, after;
    std::vector<eawr::sim::EntityId> visible, fading;
    for (eawr::sim::EntityId id = 1; id <= 720; ++id) {
        const double x = static_cast<double>(id);
        if (id <= 675 && id % 7 != 0) before.push_back({id, 100, 1, 1, pose(-x, 0, 170), 1, {}, {}});
        if (id % 5 != 0) {
            after.push_back({id, 100, 1, 1, pose(3 * x, 0, -170), 1, {}, {}});
            if (id % 31 == 0) after.back().arrival = 0;
        }
        if (id % 2 == 0) visible.push_back(id);
        if (id % 3 == 0) fading.push_back(id);
    }
    const auto previous = snapshot(1, std::move(before));
    const auto latest = snapshot(2, std::move(after));
    PoseExecutor executor(4);
    std::vector<live::LiveUnitPose> poses;
    expect(live::interpolate_visible_units(previous, latest, .5, visible, false, fading, poses, &executor),
           "mixed visible and fading poses complete in parallel");
    expect(executor.runs == 1 && executor.tasks == 24 && poses.size() == 372,
           "overlap, stale IDs and hidden arrivals leave 23 complete blocks and a four-pose tail");
    std::size_t index = 0;
    for (const auto& instance : latest.instances()) {
        const auto id = instance.entity_id;
        if ((id % 2 != 0 && id % 3 != 0) || id % 31 == 0) continue;
        const bool survived = id <= 675 && id % 7 != 0;
        const double x = static_cast<double>(id);
        expect(index < poses.size() && poses[index].entity == id && poses[index].instance == &instance
               && poses[index].position[0] == (survived ? x : 3 * x)
               && near(poses[index].yaw_degrees, survived ? 180.0 : -170.0),
               "each block matches the earlier pose by ID and retains the current instance in order");
        ++index;
    }
    expect(index == poses.size(), "each selected instance occurs once");
}

void test_requested_poses() {
    using Id = eawr::sim::EntityId;
    std::vector<tactical::TacticalInstance> before{
        {2, 101, 1, 1, craft(2, 170, 45, -20), 1, {}, {}},
        {4, 102, 2, 2, pose(4, 2, 175), 1, {}, {}},
        {6, 103, 1, 1, pose(6, 0, 0), 1, {}, {}}, // removed
        {8, 104, 2, 2, pose(8, 0, 0), 0, {}, {}},
    };
    std::vector<tactical::TacticalInstance> after{
        {2, 101, 1, 1, craft(12, -160, 70, 25), 1, {}, {}},
        {4, 102, 2, 2, pose(14, -8, -175), 0, {}, {}}, // fading only
        {8, 104, 2, 2, pose(18, 0, 20), 0, {}, {}},   // reveal only
        {10, 105, 1, 1, pose(20, 0, 0), 1, {}, {}},
        {14, 106, 1, 1, pose(24, 0, 90), 1, {}, {}}, // new
    };
    after[3].arrival = 0;
    std::vector<Id> visible{2, 6, 10, 14};
    const std::vector<Id> fading{2, 4, 6, 10};
    // Make the unrestricted roster large enough to dispatch even though only a few poses are needed.
    for (Id id = 20; id < 532; ++id) {
        before.push_back({id, 107, 1, 1, pose(1, 0, 0), 1, {}, {}});
        after.push_back({id, 107, 1, 1, pose(3, 0, 45), 1, {}, {}});
        visible.push_back(id);
    }
    const auto previous = snapshot(1, std::move(before));
    const auto latest = snapshot(2, std::move(after));
    const std::vector<Id> requested{1, 2, 2, 4, 6, 7, 8, 10, 10, 14, 529, 529, 900};
    const std::vector<Id> missing{1, 6, 7, 10, 900};
    const auto same_pose = [](const live::LiveUnitPose& a, const live::LiveUnitPose& b) {
        return a.entity == b.entity && a.type == b.type && a.owner == b.owner && a.position == b.position
            && a.yaw_degrees == b.yaw_degrees && a.roll_degrees == b.roll_degrees
            && a.pitch_degrees == b.pitch_degrees && a.instance == b.instance && a.spinning == b.spinning;
    };
    for (const bool reveal : {false, true}) {
        PoseExecutor executor(4);
        std::vector<live::LiveUnitPose> full, poses;
        expect(live::interpolate_visible_units(previous, latest, .375, visible, reveal, fading, full, &executor, {})
               && full.size() == (reveal ? 516U : 515U) && executor.runs == 1,
               "an empty request still interpolates the whole large roster");
        std::vector<live::LiveUnitPose> expected;
        for (const auto& unit : full) {
            if (std::binary_search(requested.begin(), requested.end(), unit.entity)) expected.push_back(unit);
        }
        expect(live::interpolate_visible_units(previous, latest, .375, visible, reveal, fading, poses, &executor, requested)
               && poses.size() == (reveal ? 5U : 4U)
               && std::equal(poses.begin(), poses.end(), expected.begin(), expected.end(), same_pose),
               "requested poses exactly match the ordered subset, including pitched craft and snapshot pointers");
        expect(live::interpolate_visible_units(previous, latest, .375, visible, reveal, fading, poses, &executor, missing)
               && poses.empty(), "absent, removed and hidden arrivals leave no stale poses, even under reveal");
        expect(executor.runs == 1, "small and empty requested results stay inline despite the large roster");
    }
}

void test_pose_worker_budget() {
    std::vector<tactical::TacticalInstance> before(512), after(512);
    for (std::size_t i = 0; i < before.size(); ++i) {
        before[i].entity_id = 1 + 2 * i;
        before[i].fixed_transform = banked(170, 170);
        after[i] = before[i];
        after[i].fixed_transform = banked(-170, -170);
        after[i].fixed_transform.rows[0][3] = math::Fixed::from_raw(10 * math::Fixed::scale);
    }
    tactical::TacticalSnapshot previous(0, {{1, 1}}, before, {});
    tactical::TacticalSnapshot latest(1, {{1, 1}}, after, {});
    const auto canonical = latest.canonical_bytes();
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        PoseExecutor executor(workers);
        std::vector<live::LiveUnitPose> poses;
        expect(live::interpolate_visible_units(previous, latest, .5, {}, true, {}, poses, &executor),
               "pose executor completed");
        expect(executor.runs == 1 && executor.tasks == 32 && poses.size() == 512,
               "512 poses share 32 disjoint blocks at every worker count");
        for (std::size_t i = 0; i < poses.size(); ++i) {
            expect(poses[i].entity == after[i].entity_id && poses[i].instance == &latest.instances()[i]
                   && poses[i].position[0] == 5.0 && poses[i].yaw_degrees == 180.0 && poses[i].roll_degrees == 180.0,
                   "worker order preserves sorted poses, short-way angles and borrowed snapshot pointers");
        }
        const auto* buffer = poses.data();
        const std::vector<eawr::sim::EntityId> visible{1};
        expect(live::interpolate_visible_units(previous, latest, 1, visible, false, {}, poses, &executor)
               && poses.size() == 1 && poses.data() == buffer && poses[0].position[0] == 10.0,
               "smaller frames reuse storage without leaving stale poses");
        expect(executor.runs == 1, "a small frame stays inline without waking the pool");
    }
    expect(latest.canonical_bytes() == canonical, "parallel presentation never writes the snapshot or its hash input");
}

} // namespace

int main() {
    test_interpolation();
    test_map_prop_fog_visibility();
    test_wind_disturbance_behavior();
    test_roll();
    test_reveal();
    test_no_fog_flag();
    test_snapshot_index_budget();
    test_stealth_visibility();
    test_script_view_lists();
    test_script_mesh_hide();
    test_live_pose_lookup();
    test_launch_slot_index();
    test_slot_release();
    test_tick_memo();
    test_pose_worker_budget();
    test_pose_block_matching();
    test_requested_poses();
    test_fading_entities();
    test_spinning();
    if (failures != 0) {
        std::cerr << failures << " live unit check(s) failed\n";
        return 1;
    }
    std::cout << "live unit presentation contracts passed\n";
    return 0;
}
