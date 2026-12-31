"""FD-74: committed admission drives the shared tactical render clock."""

import os
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from native_cpp_fixture import compile_fixture, select_toolchain
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from viewer_mode_sources import source_text  # noqa: E402


class RenderClockContract(unittest.TestCase):
    def test_pause_admission_speed_and_skipped_display_frames(self):
        toolchain = select_toolchain()
        self.assertIsNotNone(toolchain, "the CPU contract requires a native C++ toolchain")
        # Compile the production clock, time controls and TIME conversion. The
        # fixture supplies only the admitted-frame producer, not a shader clock.
        projectiles = (ROOT / "apps/viewer/src/battle_effects_projectiles.cpp").read_text()
        lightning = projectiles.split("bool BattleEffects::draw_lightning(", 1)[1]
        bolt_time = lightning.split("const double now = ", 1)[1].split(";", 1)[0]
        space_header = (ROOT / "include/eawr/presentation/space/space.hpp").read_text()
        constants = "\n".join(re.findall(r"inline constexpr (?:double|std::uint64_t) effect_clock_.*?;", space_header))
        conversion = (ROOT / "src/presentation/space/space_effects.cpp").read_text()
        conversion = conversion.split("float environment_effect_time(", 1)[1].split("\n}", 1)[0]
        conversion = "float environment_effect_time(" + conversion + "\n}"
        source = r'''
#include "__CLOCK__"
#include "__CONTROLS__"
#include <cassert>
#include <cmath>
#include <iostream>
__CONSTANTS__
__CONVERSION__
using eawr::presentation::RenderClock;
using eawr::presentation::ui::TimeControls;
namespace space { using ::effect_clock_seconds_per_tick; }
double bolt_time(double healing_presented_tick_) { return __BOLT_TIME__; }
double effect_time(const RenderClock& clock) { return environment_effect_time(clock.sample()); }
int main() {
    RenderClock clock;
    TimeControls time;
    std::uint64_t admitted = 0;
    for (int frame = 0; frame < 30; ++frame) {
        clock.observe(++admitted);
        assert(std::abs(effect_time(clock) - admitted * 0.03) < 0.00001);
    }
    assert(time.press_pause(admitted));
    const auto paused = effect_time(clock);
    for (int redraw = 0; redraw < 240; ++redraw) {
        if (time.running()) ++admitted;
        clock.observe(admitted);
        assert(effect_time(clock) == paused);
        assert(std::abs(bolt_time(clock.sample()) - paused) < 0.00001);
    }
    assert(time.resume(admitted));
    // TM-02's whole-millisecond pacing: targets 30/60 admit 30/62
    // frames in this one-second producer. TIME scales with those actual
    // counts rather than an independently accumulated wall-time delta.
    RenderClock normal, fast;
    const auto normal_count = 1000U / (1000U / time.target_rate());
    time.set_speed_step(4, admitted);
    const auto fast_count = 1000U / (1000U / time.target_rate());
    normal.observe(normal_count);
    fast.observe(fast_count);
    const double ratio = effect_time(fast) / effect_time(normal);
    assert(ratio > 1.9 && ratio < 2.2);
    // Slow display: a batch of admissions and per-frame observations agree.
    RenderClock batched;
    batched.observe(admitted);
    clock.observe(admitted + 17);
    batched.observe(admitted + 17);
    assert(effect_time(clock) == effect_time(batched));
    batched.observe(admitted); // An older snapshot cannot rewind the clock.
    assert(batched.admitted_frames() == admitted + 17);
    assert(environment_effect_time(effect_clock_wrap_ticks) == 0.0F);
    const double born = bolt_time(effect_clock_wrap_ticks - 2);
    const double age = bolt_time(effect_clock_wrap_ticks + 1) - born;
    assert(std::abs(age - 0.09) < 0.00001); // A 0.095 s bolt still lives after three steps.
    std::cout << "paused=" << paused << " normal=" << effect_time(normal)
              << " fast=" << effect_time(fast) << " ratio=" << ratio << '\n';
}
'''
        replacements = {
            "__CLOCK__": (ROOT / "include/eawr/presentation/render_clock.hpp").as_posix(),
            "__CONTROLS__": (ROOT / "src/presentation/ui/time_controls.cpp").as_posix(),
            "__CONSTANTS__": constants, "__CONVERSION__": conversion, "__BOLT_TIME__": bolt_time,
        }
        for old, new in replacements.items():
            source = source.replace(old, new)
        variable = "INCLUDE" if toolchain.msvc else "CPLUS_INCLUDE_PATH"
        toolchain.environment[variable] = str(ROOT / "include") + os.pathsep + toolchain.environment.get(variable, "")
        with tempfile.TemporaryDirectory(prefix="eawr-render-clock-cpu-") as temporary:
            directory = pathlib.Path(temporary)
            cpp = directory / "clock.cpp"
            executable = directory / ("clock.exe" if os.name == "nt" else "clock")
            cpp.write_text(source, encoding="utf-8")
            compile_fixture(toolchain, cpp, executable)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            print(result.stdout.strip())

    def test_every_fixed_tactical_consumer_reads_the_same_admission(self):
        frame = source_text("apps/viewer/src/live_session_frame.cpp")
        observe = frame.index("render_clock_.observe(latest->completed_tick())")
        sample = frame.index("population.defer_unit_sample(render_clock_.sample())")
        pose = frame.index("population.pose_pending_units(renderer, pose_workers_)")
        self.assertLess(observe, sample)
        self.assertLess(sample, pose)
        environment = (ROOT / "apps/viewer/src/space_environment_view.cpp").read_text()
        live = environment.index("populate_result_->live(*renderer_, delta, camera_)")
        sample = environment.index("tick = populate_result_->render_clock->sample()")
        effects = environment.index("advance_attached()", sample)
        self.assertLess(live, sample)
        self.assertLess(sample, effects)
        self.assertLess(effects, environment.index("advance_effects(tick)", effects))
        binding = (ROOT / "apps/viewer/src/map_mode_ready_population.cpp").read_text()
        self.assertIn('if (!map_state->options.attract) result.render_clock = &live_session->render_clock()', binding)
        self.assertIn('if (!live_session::is_attract(options_)) population.defer_unit_sample', frame)

    def test_the_shield_of_a_ship_reads_the_clock_of_every_other_effect(self):
        # BP-23: compile the production update of a battle's surface clocks with the production TIME conversion.
        toolchain = select_toolchain()
        self.assertIsNotNone(toolchain, "the CPU contract requires a native C++ toolchain")
        header = (ROOT / "include/eawr/presentation/space/space.hpp").read_text(encoding="utf-8")
        constants = "\n".join(re.findall(r"inline constexpr (?:double|std::uint64_t) effect_clock_.*?;", header))
        conversion = (ROOT / "src/presentation/space/space_effects.cpp").read_text(encoding="utf-8")
        conversion = "float environment_effect_time(" + conversion.split("float environment_effect_time(", 1)[1].split("\n}", 1)[0] + "\n}"
        source = source_text("apps/viewer/src/space_populate_animation.cpp")
        update = source.split("void SpacePopulation::pose_units(", 1)[1]
        update = update[update.index("const std::uint32_t held_sample"):update.index("if (idle_placements_.empty()")]
        shield = source.split("void SpacePopulation::set_shield_time(", 1)[1]
        shield = shield[shield.index("{") + 1:shield.index("\n}\n")]
        fixture = r'''
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>
namespace space {
__CONSTANTS__
__CONVERSION__
}
namespace sim { using AssetId = int; }
namespace core { std::string format_diagnostic(int) { return "failed"; } }
constexpr std::string_view meshshield_time_binding = "shield clock";
struct Result { bool good{true}; bool operator!() const { return !good; } int error() const { return 1; } };
struct GodotRenderer {
    bool translation{};
    std::vector<float> translated, shield, others, second; // `second`: a shield that may be translated
    std::set<int> by_translation;
    bool translated_asset(int asset) const { return by_translation.contains(asset); }
    bool shader_translation_enabled() const { return translation; }
    void set_effect_clock(const void*, float time) { translated.push_back(time); }
    Result set_material_scalar(int asset, std::string_view binding, float time) {
        if (by_translation.contains(asset)) return {false}; // it has no value of that name
        if (asset == 7 && binding == meshshield_time_binding) shield.push_back(time);
        else if (asset == 10 && binding == meshshield_time_binding) second.push_back(time);
        else if (asset == 8 && binding == "eawr_effect_time") others.push_back(time);
        else return {false};
        return {};
    }
};
struct Population {
    struct { bool live_clock{true}; std::uint32_t animation_frames{1}, idle_offset{}; } options_;
    std::vector<int> effect_clock_assets_, shield_assets_{7, 9}, uploaded_{7, 8}; // 9 has no material yet
    std::vector<std::string> upload_failures_;
    std::optional<std::uint32_t> effect_sample_;
    void set_shield_time(GodotRenderer& renderer, const float seconds) { __SHIELD__ }
    void pose(GodotRenderer& renderer, const std::uint32_t sample) { __UPDATE__ }
};
bool near(const std::vector<float>& seen, const std::vector<double>& wanted) {
    if (seen.size() != wanted.size()) return false;
    for (std::size_t index = 0; index < seen.size(); ++index) if (std::abs(seen[index] - wanted[index]) > 1.0e-4) return false;
    return true;
}
int main() {
    // Only shields, the translator off: they still get the clock, 0.03 s for each admitted frame (S-36).
    GodotRenderer own;
    Population battle;
    for (const std::uint32_t frame : {0U, 30U, 30U, 30U, 90U}) battle.pose(own, frame); // the same frame again, as in a pause
    if (!near(own.shield, {0.0, 0.9, 2.7}) || !battle.upload_failures_.empty()) return 1;
    // A ship that arrives in a pause gets the time of the others.
    battle.effect_sample_.reset();
    battle.pose(own, 90U);
    if (!near(own.shield, {0.0, 0.9, 2.7, 2.7})) return 2;
    // Beside other moving surfaces and the translated ones: one value for all.
    GodotRenderer all;
    all.translation = true;
    Population mixed;
    mixed.effect_clock_assets_ = {8};
    for (const std::uint32_t frame : {1U, 60U, 100000U}) mixed.pose(all, frame);
    if (all.shield.size() != 3 || all.shield != all.translated || all.shield != all.others) return 3;
    // A shield that is translated has the time already: our own value is only for the ones that our shader draws.
    GodotRenderer both;
    both.translation = true;
    both.by_translation = {10};
    Population fleet;
    fleet.shield_assets_ = {7, 10};
    fleet.uploaded_ = {7, 10};
    for (const std::uint32_t frame : {0U, 30U}) fleet.pose(both, frame);
    if (!fleet.upload_failures_.empty()) return 4;
    if (!near(both.shield, {0.0, 0.9}) || !both.second.empty()) return 5;
    // Once our shader draws it, it gets the time too.
    both.by_translation.clear();
    fleet.pose(both, 60U);
    if (!near(both.second, {1.8}) || !near(both.shield, {0.0, 0.9, 1.8}) || !fleet.upload_failures_.empty()) return 6;
    return 0;
}
'''
        for old, new in {"__CONSTANTS__": constants, "__CONVERSION__": conversion, "__SHIELD__": shield, "__UPDATE__": update}.items():
            fixture = fixture.replace(old, new)
        with tempfile.TemporaryDirectory(prefix="eawr-shield-clock-") as directory:
            cpp = pathlib.Path(directory) / "clock.cpp"
            exe = cpp.with_suffix(".exe" if os.name == "nt" else "")
            cpp.write_text(fixture, encoding="utf-8")
            compile_fixture(toolchain, cpp, exe)
            result = subprocess.run([str(exe)], timeout=15, check=False)
            self.assertEqual(result.returncode, 0, "1: 0.03 s per frame, still in a pause; 2: an arrival; 3: one clock for all; "
                             "4: a translated shield is a failure; 5: who gets the time; 6: a shield that our shader draws again")
        # Nothing else gives the shields a time of its own.
        self.assertNotIn("set_shield_time", source_text("apps/viewer/src/live_session_frame.cpp"))
        self.assertNotIn("set_shield_time", (ROOT / "apps/viewer/src/battle_scene.hpp").read_text(encoding="utf-8"))

    def test_translated_land_clock_and_legacy_scalar_stay_separate(self):
        # Exercise the production subscription and update, including the case where the
        # last legacy asset disappears. A translated material has no eawr_effect_time.
        subscribe = next(line for line in source_text("apps/viewer/src/map_mode_placements.cpp").splitlines()
                         if "effect_clock_assets.push_back(" in line)
        pose = source_text("apps/viewer/src/map_mode_units.cpp").split("void MapMode::State::pose_units", 1)[1]
        update = pose[pose.index("const std::uint32_t effect_tick"):pose.index("if (idle_placements.empty()")]
        # W-09: grass and trees of our own shaders read the same time, in every kind of view.
        wind = source_text("apps/viewer/src/map_mode_units.cpp").split("void MapMode::State::advance_wind(", 1)[1]
        wind = wind[wind.index("{") + 1:wind.index("advance_clouds();")]
        fixture = r'''
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
namespace assets { struct Vec3f { float x{}, y{}, z{}; }; }
struct WindState { std::vector<float> wind; float scene_time{}; };
namespace sim { using AssetId = int; }
namespace space { float environment_effect_time(std::uint64_t t) { return static_cast<float>(t) / 30.0F; } }
namespace legacy { bool reads_effect_time(bool moving) { return moving; } }
namespace core { std::string format_diagnostic(int) { return "missing scalar"; } }
struct Renderer {
    struct Result { bool ok; explicit operator bool() const { return ok; } int error() const { return 1; } };
    std::vector<float> translated, stock;
    bool translated_asset(int asset) const { return asset == 720; }
    bool shader_translation_enabled() const { return true; }
    void set_effect_clock(const void*, float time) { translated.push_back(time); }
    std::vector<float> plants;
    void set_wind(const WindState& state) { plants.push_back(state.scene_time); }
    Result set_material_scalar(int asset, const std::string& binding, float time) {
        if (asset != 721 || binding != "eawr_effect_time") return {false};
        stock.push_back(time);
        return {true};
    }
};
struct Session { Session& render_clock() { return *this; } unsigned sample() const { return 99; } };
struct Map {
    Renderer* renderer{};
    Session* live_session{};
    struct { bool attract{}; } options;
    bool land_population{};
    std::optional<unsigned> effect_sample, idle_offset;
    std::vector<int> effect_clock_assets;
    std::string first_surface_failure;
    void subscribe(int asset, bool material) {
        struct { int renderer_asset; } upload{asset};
        __SUBSCRIBE__
    }
    struct Wind { assets::Vec3f vector; };
    std::optional<Wind> wind{Wind{{5.0F, 0.0F, 0.0F}}};
    float wind_clock_seconds{};
    void blow(std::uint32_t sample) { __WIND__ }
    void tick(std::uint32_t sample) { __UPDATE__ blow(sample); }
};
int main() {
    Renderer renderer;
    Map map;
    map.renderer = &renderer;
    map.subscribe(720, true);
    map.tick(0);
    map.subscribe(721, true);
    map.tick(30);
    map.tick(30);
    map.tick(60);
    if (renderer.translated != std::vector<float>{0, 1, 2} || renderer.stock != std::vector<float>{1, 2}) return 1;
    if (renderer.plants != std::vector<float>{0, 1, 1, 2}) return 4;
    // In a live battle the population already supplies the shared clock.
    Session battle;
    map.live_session = &battle;
    map.land_population = true;
    map.tick(90);
    if (renderer.translated.size() != 3 || renderer.stock.size() != 3 || renderer.stock.back() != 99.0F / 30.0F) return 2;
    if (renderer.plants.back() != 99.0F / 30.0F) return 5;
    // A second picture of the same battle frame, as in a pause: the plants stand still, whatever time passes outside.
    map.tick(95);
    if (renderer.plants.back() != 99.0F / 30.0F) return 6;
    // A picture with an idle offset.
    map.live_session = nullptr;
    map.land_population = false;
    map.idle_offset = 45U;
    map.tick(59);
    if (renderer.translated.back() != 104.0F / 30.0F || renderer.plants.back() != renderer.translated.back()) return 7;
    return map.first_surface_failure.empty() ? 0 : 3;
}
'''
        toolchain = select_toolchain()
        self.assertIsNotNone(toolchain)
        with tempfile.TemporaryDirectory(prefix="eawr-land-clock-") as directory:
            cpp = pathlib.Path(directory) / "clock.cpp"
            exe = cpp.with_suffix(".exe" if os.name == "nt" else "")
            cpp.write_text(fixture.replace("__SUBSCRIBE__", subscribe).replace("__UPDATE__", update).replace("__WIND__", wind), encoding="utf-8")
            compile_fixture(toolchain, cpp, exe)
            subprocess.run([str(exe)], timeout=15, check=True)

    def test_rivers_roads_and_shore_waves_stand_still_in_a_pause(self):
        """TT-10, LWD-08: the tracks and the open water get the admitted frames of the battle and nothing else."""
        advance = source_text("apps/viewer/src/map_mode_units.cpp").split("void MapMode::State::advance_clouds() {", 1)[1]
        advance = advance[:advance.index("\n}\n")]
        fixture = r'''
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>
namespace sim { using AssetId = int; }
namespace space { float environment_effect_time(std::uint64_t t) { return static_cast<float>(t) * 0.03F; } }
namespace lighting {
int cloud_coordinates(int, float) { return 0; }
namespace wind { float advance_clock(float clock, float step) { return clock + step; } }
}
struct Renderer {
    std::map<std::pair<int, std::string>, float> times;
    void set_cloud_coordinates(int) {}
    float water{-1.0F};
    void set_water_time(float time) { water = time; }
    bool set_material_scalar(int asset, const std::string& name, float time) { times[{asset, name}] = time; return true; }
};
struct Session {
    std::uint64_t frames{};
    Session& render_clock() { return *this; }
    std::uint64_t admitted_frames() const { return frames; }
};
struct Map {
    Renderer* renderer{};
    Session* live_session{};
    struct { bool attract{}; } options;
    std::optional<int> cloud_layer;
    struct { bool moving{}; std::vector<int> track_clock_assets; } water;
    float water_capture_time{}, wind_clock_seconds{}, cloud_clock_seconds{};
    std::uint64_t cloud_clock_frames{};
    void advance() { __ADVANCE__ }
};
int main() {
    Renderer renderer;
    Session battle;
    Map map;
    map.renderer = &renderer;
    map.live_session = &battle;
    map.water.track_clock_assets = {4, 5}; // no open water and no clouds on this map
    const auto at = [&](int asset, const char* name, float wanted) {
        const auto found = renderer.times.find({asset, name});
        return found != renderer.times.end() && std::abs(found->second - wanted) < 1.0e-4F;
    };
    battle.frames = 30;
    map.advance();
    if (!at(4, "eawr_track_time", 0.9F) || !at(5, "eawr_track_time", 0.9F)) return 1;
    for (int picture = 0; picture < 100; ++picture) {
        map.wind_clock_seconds += 0.5F; // time passes outside
        map.advance();
    }
    if (!at(4, "eawr_track_time", 0.9F) || renderer.water != -1.0F) return 2;
    battle.frames = 60;
    map.water.moving = true;
    map.advance();
    if (!at(4, "eawr_track_time", 1.8F) || std::abs(renderer.water - 1.8F) > 1.0e-4F) return 3;
    // Without a battle the view's own held or running clock, on top of the time a capture asks for.
    map.live_session = nullptr;
    map.wind_clock_seconds = 2.0F;
    map.water_capture_time = 10.0F;
    map.advance();
    return at(5, "eawr_track_time", 12.0F) && std::abs(renderer.water - 12.0F) < 1.0e-4F ? 0 : 4;
}
'''
        toolchain = select_toolchain()
        self.assertIsNotNone(toolchain)
        with tempfile.TemporaryDirectory(prefix="eawr-track-clock-") as directory:
            cpp = pathlib.Path(directory) / "clock.cpp"
            exe = cpp.with_suffix(".exe" if os.name == "nt" else "")
            cpp.write_text(fixture.replace("__ADVANCE__", advance), encoding="utf-8")
            compile_fixture(toolchain, cpp, exe)
            result = subprocess.run([str(exe)], timeout=15, check=False)
            self.assertEqual(result.returncode, 0, "1: 0.03 s per frame; 2: still in a pause; 3: one clock with the open water; 4: outside a battle")
        # No program of the land reads the engine's own time, and every moving track is handed over.
        shaders = (ROOT / "apps/viewer/src/land_look_shaders.hpp").read_text(encoding="utf-8")
        self.assertNotRegex(shaders, r"\bTIME\b")
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        self.assertIn("if (river.flow != 0.0F || river.cross_flow != 0.0F) result.track_clock_assets.push_back(asset);", look)

    def test_the_surface_effects_of_a_land_battle_read_the_same_admission(self):
        pose = source_text("apps/viewer/src/map_mode_units.cpp").split("void MapMode::State::pose_units", 1)[1]
        choice = pose.index("live_session && !options.attract ? live_session->render_clock().sample() : sample")
        clock = pose.index("space::environment_effect_time(static_cast<std::uint64_t>(effect_tick)")
        self.assertLess(choice, clock)
        self.assertLess(clock, pose.index('"eawr_effect_time", time'))
        # The session has presented its frame before the map frame reads the clock.
        land = source_text("apps/viewer/src/map_mode_land_live.cpp")
        self.assertLess(land.index("live_session->frame(*land_population"), land.index("draw_map_frame(delta))"))


if __name__ == "__main__":
    unittest.main()
