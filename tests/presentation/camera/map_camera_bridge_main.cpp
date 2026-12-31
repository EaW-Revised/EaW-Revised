#include "../../support/runtime_path.hpp"
// CPU contracts for the viewer's MapCameraBridge in land and space context.
//
// The tactical XML below is synthetic test data from
// tests/assets/fixtures/camera_fixture.py. The committed map configs are
// project-authored FoC map pins and bounds; these tests make no claims about
// original camera constants.

#include "../../support/check.hpp"
#include "map_camera.hpp"
#include "space_camera_fade.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "map_camera_test_support.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace eawr_map_camera_test {

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAILED: ");
}
void close(const float actual, const float expected, const std::string_view message,
           const float tolerance) {
    expect(std::abs(actual - expected) <= tolerance, message);
}

void orbit_about_focus(const camera::TacticalFrame& before, const camera::TacticalFrame& after,
                       const std::string_view label) {
    for (std::size_t axis = 0; axis < 3; ++axis) {
        close(after.target[axis], before.target[axis], label, 1e-3F);
    }
    const auto radius = [](const camera::TacticalFrame& frame) {
        return std::hypot(frame.eye[0] - frame.target[0],
                          frame.eye[1] - frame.target[1], frame.eye[2] - frame.target[2]);
    };
    close(radius(after), radius(before), label, 1e-2F);
    expect(after.eye != before.eye, label);
}

[[nodiscard]] std::span<const std::byte> bytes(const std::string_view text) {
    return {reinterpret_cast<const std::byte*>(text.data()), text.size()};
}

[[nodiscard]] std::optional<camera::LoadedConstants> load(const camera::Mode mode,
                                                           const std::string_view tactical) {
    auto loaded = camera::load_constants(
        {bytes(tactical), "data/xml/tacticalcameras.xml", "tactical-sha"},
        {bytes(constants_xml), "data/xml/gameconstants.xml", "constants-sha"}, mode);
    if (!loaded) return std::nullopt;
    return std::move(loaded.value());
}

[[nodiscard]] std::string read(const std::string_view name) {
    std::ifstream file((eawr::testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "apps/viewer/project/config", EAWR_VIEWER_CONFIG_DIR) / std::string(name)).string(), std::ios::binary);
    expect(static_cast<bool>(file), "committed config fixture is readable");
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

[[nodiscard]] std::string replaced(std::string text, const std::string_view from, const std::string_view to) {
    const auto at = text.find(from);
    expect(at != std::string::npos, "fixture substitution anchor exists");
    if (at != std::string::npos) text.replace(at, from.size(), to);
    return text;
}

[[nodiscard]] std::optional<MapCameraConfig> space_config(const std::string& xml) {
    auto parsed = eawr::viewer::parse_map_camera_config(xml, space_map, space_sha, camera::Mode::space);
    if (!parsed) return std::nullopt;
    return parsed.value();
}

input::RawEvent key(const std::string_view name, const bool pressed) {
    input::RawEvent event;
    event.kind = input::RawKind::key;
    event.code = input::key_code(name).value_or(0U);
    event.pressed = pressed;
    return event;
}
input::RawEvent wheel(const bool down) {
    input::RawEvent event;
    event.kind = input::RawKind::mouse_wheel;
    event.code = down ? input::mouse_code::wheel_down : input::mouse_code::wheel_up;
    event.pressed = true;
    return event;
}
input::RawEvent middle(const bool pressed) {
    input::RawEvent event;
    event.kind = input::RawKind::mouse_button;
    event.code = input::mouse_code::middle;
    event.pressed = pressed;
    // No position: these drags inject relative motion at a fixed point, which a
    // held pointer (#5990, position-based) would read as no motion at all. The
    // hold itself is covered in camera_bindings_tests.
    return event;
}
input::RawEvent motion(const float x, const float y, const float relative_x) {
    input::RawEvent event;
    event.kind = input::RawKind::mouse_motion;
    event.position_x = x;
    event.position_y = y;
    event.relative_x = relative_x;
    event.has_position = true;
    return event;
}

void activate(Space& space, const std::string& config_xml,
              const std::optional<camera::TacticalFrame> fixed) {
    const auto config = space_config(config_xml);
    const auto constants = load(camera::Mode::space);
    expect(config.has_value() && constants.has_value(), "space config and constants load");
    if (!config || !constants) return;
    auto active = space.bridge.activate(*config, constants->constants,
        read("space-map-camera-bindings.json"), 1280, 720, fixed);
    expect(active.has_value(), "space bridge activates");
    space.ok = active.has_value();
}

[[nodiscard]] bool handled(MapCameraBridge& bridge, const input::RawEvent& event) {
    return bridge.handle(event).has_value();
}

[[nodiscard]] float pan_speed(const float zoom) {
    const auto constants = load(camera::Mode::space);
    auto solved = camera::solve(constants->constants, zoom);
    return solved ? solved.value().pan_speed : std::numeric_limits<float>::quiet_NaN();
}

[[nodiscard]] std::string with_overrides(const std::string& config_xml, const std::string_view block) {
    return replaced(config_xml, "</map_camera>", std::string(block) + "\n</map_camera>");
}

[[nodiscard]] std::optional<MapCameraConfig> land_config(const std::string& xml) {
    auto parsed = eawr::viewer::parse_map_camera_config(xml, land_map, land_sha);
    if (!parsed) return std::nullopt;
    return parsed.value();
}

[[nodiscard]] eawr::core::Result<camera::LoadedConstants> resolve(
    const MapCameraConfig& config, const camera::Mode mode) {
    auto xml = load(mode);
    expect(xml.has_value(), "override base constants load");
    return eawr::viewer::resolve_map_constants(config, *xml, "map-camera.xml", config_sha);
}

void activate_land(Land& land, const std::string_view overrides,
                   const std::optional<camera::TacticalFrame> fixed) {
    const std::string xml = overrides.empty() ? read("map-camera.xml")
                                              : with_overrides(read("map-camera.xml"), overrides);
    const auto config = land_config(xml);
    expect(config.has_value(), "land override config parses");
    if (!config) return;
    auto resolved = resolve(*config, camera::Mode::land);
    expect(resolved.has_value(), "land override layer resolves");
    if (!resolved) return;
    land.constants = resolved.value();
    auto active = land.bridge.activate(*config, resolved.value().constants,
        read("map-camera-bindings.json"), 1280, 720, fixed);
    expect(active.has_value(), "land bridge activates with overrides");
    land.ok = active.has_value();
}

} // namespace eawr_map_camera_test

int main() {
    using namespace eawr_map_camera_test;
    {
        const auto xml = replaced(std::string(tactical_xml), R"(<TacticalCamera Name="Space_Mode">)",
            R"(<TacticalCamera Name="Unlocked">
                <Object_Fade_Begin>4</Object_Fade_Begin><Object_Fade_End>6</Object_Fade_End>)");
        const auto loaded = load(camera::Mode::unlocked, xml);
        expect(loaded.has_value(), "synthetic Unlocked fade loads");
        if (loaded) {
            using eawr::viewer::SpaceCameraFade;
            SpaceCameraFade fade(loaded->constants);
            // Render eye (1, 3, -2) is source (1, 2, 3). The object is five units away in 3D.
            const std::array<float, 3> eye{1, 3, -2};
            int visits = 0;
            const auto draw = [&](const SpaceCameraFade& frame) {
                ++visits;
                close(frame.opacity({1, 2, 7}, false), 1, "full at the authored begin");
                close(frame.opacity({4, 2, 7}, false), visits == 1 ? 0.5F : 1.0F, "linear fade and camera exit");
                close(frame.opacity({1, 2, 9}, false), visits == 1 ? 0.0F : 1.0F, "gone at the authored end");
                close(frame.opacity({1, 2, 30}, true), 1, "background stays visible");
            };
            fade.update(false, eye, draw);
            expect(visits == 0, "ordinary battle skips the population");
            fade.update(true, eye, draw);
            expect(visits == 1, "free camera fades the population");
            fade.update(false, eye, draw);
            fade.update(false, eye, draw);
            expect(visits == 2, "leaving the camera restores opacity once");
            SpaceCameraFade absent(camera::Constants{});
            absent.update(true, eye, draw);
            expect(visits == 2, "missing range leaves objects alone");
        }
    }
    {
        const auto config = space_config(read("space-map-camera.xml"));
        const auto constants = load(camera::Mode::space);
        expect(config.has_value() && constants.has_value(), "battlecam bridge fixture loads");
        if (config && constants) {
            Space space;
            const auto bindings = read("space-live-camera-bindings.json");
            auto active = space.bridge.activate(*config, constants->constants, bindings, 1280, 720, std::nullopt);
            expect(active.has_value(), "battlecam bridge activates");
            if (active) {
                using Action = eawr::viewer::camera_input::Action;
                expect(space.bridge.cinematic_key(key("Space", true), Action::battlecam)
                    && space.bridge.cinematic_key(key("Space", false), Action::battlecam),
                    "committed Space binding reaches the bridge on press and release");
                expect(!space.bridge.cinematic_key(key("C", true), Action::battlecam), "preview key does not trigger battlecam");
                expect(space.bridge.cinematic_key(key("C", true), Action::unit_preview), "committed C binding reaches preview");
            }
            Space remapped;
            const auto changed = replaced(bindings, "\"control\": \"Space\"", "\"control\": \"B\"");
            active = remapped.bridge.activate(*config, constants->constants, changed, 1280, 720, std::nullopt);
            expect(active.has_value()
                && remapped.bridge.cinematic_key(key("B", true), eawr::viewer::camera_input::Action::battlecam)
                && !remapped.bridge.cinematic_key(key("Space", true), eawr::viewer::camera_input::Action::battlecam),
                "bridge respects a remapped battlecam key");
        }
    }
    {
        eawr::assets::Map map;
        map.declared_extents = eawr::assets::DeclaredExtents{0x10, 10000, 0x11, 8000, 0, 0};
        eawr::battle::BattleStart start;
        start.map = "synthetic.ted";
        const auto whole = [](const std::int64_t v) { return eawr::sim::math::Fixed::from_raw(v * eawr::sim::math::Fixed::scale); };
        start.markers.push_back({42, "Team_01_Spawn_Point_Marker", 2, eawr::battle::MarkerUse::spawn,
            {whole(1000), whole(-2000), {}}, {}});
        auto config = eawr::viewer::skirmish_camera_config(map, start, 2);
        expect(config && config.value().bounds.min_x == -5000 && config.value().bounds.max_y == 4000
               && config.value().target_x == 1000 && config.value().target_y == -2000,
               "auto camera uses rectangular extents and the selected player's spawn");
        eawr::battle::StartUnit unit;
        unit.state.owner = 2;
        unit.record = 42;
        unit.role = eawr::battle::UnitRole::fleet;
        unit.state.position = {whole(1400), whole(-2300), whole(999)};
        start.units.push_back(unit);
        unit.state.position = {whole(1800), whole(-2500), {}};
        start.units.push_back(unit);
        unit.state.owner = 1;
        start.units.push_back(unit);
        config = eawr::viewer::skirmish_camera_config(map, start, 2);
        expect(config && config.value().target_x == 1600 && config.value().target_y == -2400
               && config.value().target_height == 0, "auto camera centres the local placed fleet on the battle plane");
        eawr::battle::StartPlayer guest;
        guest.player.player_id = 3; guest.player.team_id = 1; guest.start_side = "Team_01";
        guest.lobby = guest.human = true;
        start.players.push_back(guest);
        start.markers.push_back({43, "team_01_spawn_point_marker", 0, eawr::battle::MarkerUse::spawn_unused,
            {whole(3000), whole(-1000), {}}, {}});
        start.markers.push_back({44, "Team_00_Spawn_Point_Marker", 1, eawr::battle::MarkerUse::spawn,
            {whole(-4000), whole(3000), {}}, {}});
        config = eawr::viewer::skirmish_camera_config(map, start, 3);
        expect(config && config.value().target_x == 2000 && config.value().target_y == -1500,
            "project camera for a LAN overflow seat uses its team's complete spawn centroid");
        start.markers.erase(start.markers.begin(), start.markers.begin() + 2);
        start.markers.push_back({45, "Team_01_Space_Station", 2, eawr::battle::MarkerUse::station,
            {whole(4200), whole(3200), {}}, {}});
        config = eawr::viewer::skirmish_camera_config(map, start, 3);
        expect(config && config.value().target_x == 4200 && config.value().target_y == 3200,
            "project overflow camera uses the team station when there are no team spawns");
        start.markers.pop_back();
        config = eawr::viewer::skirmish_camera_config(map, start, 3);
        expect(config && config.value().target_x == 0 && config.value().target_y == 0,
            "project overflow camera uses the extents centre when the team has no markers");
        expect(!eawr::viewer::skirmish_camera_config(map, start, 4), "auto camera refuses an unknown local player");
        map.declared_extents.reset();
        expect(!eawr::viewer::skirmish_camera_config(map, start, 2), "auto camera refuses missing extents");
    }
    test_space_activation_and_provenance();
    test_incompatible_configs_and_bindings_reject();
    test_pan_basis_and_clamp();
    test_bad_step_never_ends_the_battle();
    test_zoom_yaw_and_reset();
    test_lifecycle_clears_stale_input();
    test_failures_do_not_partially_mutate();
    test_bounded_trace();
    test_committed_configs_carry_no_overrides();
    test_config_override_parsing_rejects();
    test_overrides_drive_the_bridge_through_lifecycle();
    test_fixed_capture_outranks_overrides();
    test_report_members();
    test_resolve_dry_runs_the_controller();
    test_override_effect_markers();
    test_terrain_ground_sampling();
    test_bridge_uses_motion_constants();
    test_alt_drag_is_frame_rate_independent();
    test_terrain_following();
    test_committed_tables_carry_the_feel_check();
    test_land_pan_is_halved_space_is_not();
    test_ctrl_orbit_through_the_bridge();
    test_plain_middle_drag_translates();
    test_middle_drag_is_frame_rate_independent();
    test_middle_click_resets_the_view();
    test_restored_view_keeps_the_opening_for_resets();
    test_host_and_free_tables_keep_pixel_units();
    test_land_click_reset_keeps_the_target_height();
    test_ctrl_rotate_is_resolution_independent();
    test_orbit_keeps_terrain_clearance();
    test_orbit_during_pan_coast_follows_terrain();
    test_ctrl_orbit_is_frame_rate_independent();
    test_orbit_cancellation_in_the_bridge();
    test_space_close_zoom_and_depth_floor();
    test_middle_button_law_in_every_map_table();
    test_committed_m1_configs_parse();
    test_owner_deviations_follow_the_data();
    if (failures == 0) std::cout << "map camera bridge contracts passed\n";
    return failures == 0 ? 0 : 1;
}
