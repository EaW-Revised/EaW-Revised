"""Run the production UnitEmitters::pose_on_idle_clip against stand-ins for the clip and the emitters.

A model projectile's emitters ride their bones on its idle clip (the Krayt ion shot's three rings orbit its axis):
this checks which emitters move, where, and how the clip's clock and start frame follow the flight.
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
from native_cpp_fixture import compile_fixture, select_toolchain

# Stand-ins: a bone's model frame carries the sampled clip step in its first cell, so the fixture can read which
# step each emitter was moved to; the start frame is the flight's hashed identity length.
STANDINS = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sim::math { struct Mat3x4 { double cell{}; std::uint32_t bone{}; }; }
namespace scene { inline double fixed_from_binary32(float value) { return value; } }
namespace animation {
struct IdlePlayback { bool loop{}; };
struct BonePose { std::vector<double> model_asset; };
struct Pose { std::vector<BonePose> bones; };
struct Player { std::uint32_t frames{}; std::uint32_t playable_frames() const { return frames; } };
struct Sampled { bool ok{}; explicit operator bool() const { return ok; } };
std::uint64_t last_step{}, last_rate{};
std::uint32_t last_start{};
bool fail_next{};
inline std::uint32_t idle_start_frame(std::string_view identity, std::uint32_t frames) {
    return static_cast<std::uint32_t>(identity.size()) % frames;
}
inline Sampled sample_idle(const Player&, const IdlePlayback&, std::uint32_t start, std::uint64_t step, std::uint32_t rate,
                           Pose& output) {
    last_step = step; last_rate = rate; last_start = start;
    if (fail_next) return {};
    output.bones.clear();
    for (std::uint32_t bone = 0; bone < 4; ++bone) output.bones.push_back({{static_cast<double>(step), double(bone)}});
    return {true};
}
}
namespace particles {
constexpr std::uint32_t map_owner_ticks_per_second = 30;
template <class Convert>
std::optional<sim::math::Mat3x4> fixed_model_frame(const std::vector<double>& matrix, Convert) {
    return sim::math::Mat3x4{matrix[0], static_cast<std::uint32_t>(matrix[1])};
}
}

__CONSTANT__

struct UnitEmitters {
    struct Running { std::optional<std::uint32_t> idle_bone; sim::math::Mat3x4 local{}; };
    struct Ship {
        std::vector<Running> running;
        std::uint64_t projectile_generation{};
        const animation::Player* idle_clip{};
        animation::IdlePlayback idle_playback{};
        std::uint32_t idle_start_frame{};
        std::optional<std::uint64_t> idle_start_generation;
    };
    std::uint64_t projectile_idle_failures_{}, projectile_idle_poses_{};
    animation::Pose idle_pose_;
    void pose_on_idle_clip(Ship& ship, std::string_view object_id, double age_ticks);
};

__FUNCTION__

int main() {
    UnitEmitters emitters;
    const animation::Player clip{1000};
    UnitEmitters::Ship ship;
    ship.running.push_back({2U, {-1.0, 99}});          // rides bone 2 of the clip
    ship.running.push_back({std::nullopt, {-1.0, 99}});  // an attached model's emitter keeps its bind frame

    // No clip: nothing moves and nothing is sampled.
    emitters.pose_on_idle_clip(ship, "Proj", 3.0);
    assert(ship.running[0].local.cell == -1.0 && emitters.projectile_idle_poses_ == 0);

    ship.idle_clip = &clip;
    ship.projectile_generation = 7;
    // 2.5 session ticks after creation, on a clock __STEPS__ times finer than the session's.
    emitters.pose_on_idle_clip(ship, "Proj", 2.5);
    assert(animation::last_step == static_cast<std::uint64_t>(2.5 * __STEPS__));
    assert(animation::last_rate == particles::map_owner_ticks_per_second * __STEPS__);
    assert(ship.running[0].local.cell == static_cast<double>(animation::last_step) && ship.running[0].local.bone == 2);
    assert(ship.running[1].local.cell == -1.0 && ship.running[1].local.bone == 99);
    assert(emitters.projectile_idle_poses_ == 1);

    // The start frame is the flight's: kept through it, drawn again for the next flight of the same slot.
    const std::uint32_t first_start = animation::last_start;
    assert(first_start == std::string("Proj#7").size());
    emitters.pose_on_idle_clip(ship, "Proj", 4.0);
    assert(animation::last_start == first_start);
    ship.projectile_generation = 12;
    emitters.pose_on_idle_clip(ship, "Proj", 0.0);
    assert(animation::last_start == std::string("Proj#12").size() && animation::last_step == 0);

    // A pose before creation (a sample older than the birth) is the clip's start.
    emitters.pose_on_idle_clip(ship, "Proj", -3.0);
    assert(animation::last_step == 0);

    // A pose that does not sample leaves the emitters where they stood, and is counted.
    ship.running[0].local.cell = 42.0;
    animation::fail_next = true;
    emitters.pose_on_idle_clip(ship, "Proj", 9.0);
    assert(ship.running[0].local.cell == 42.0 && emitters.projectile_idle_failures_ == 1);
    animation::fail_next = false;

    // A bone the pose does not have leaves that emitter where it stood, and is counted.
    ship.running[0].idle_bone = 9U;
    emitters.pose_on_idle_clip(ship, "Proj", 9.0);
    assert(ship.running[0].local.cell == 42.0 && emitters.projectile_idle_failures_ == 2);

    // With no emitter riding the clip, the clip is not sampled.
    ship.running[0].idle_bone.reset();
    const std::uint64_t poses_before = emitters.projectile_idle_poses_;
    emitters.pose_on_idle_clip(ship, "Proj", 10.0);
    assert(emitters.projectile_idle_poses_ == poses_before);
    return 0;
}
'''


def extract_function(source: str, signature: str) -> str:
    start = source.index(signature)
    return source[start:source.index('\n}', source.index('{', start)) + 2]


class ProjectileIdleEmitters(unittest.TestCase):
    def test_projectile_emitters_ride_their_idle_clip_bones(self) -> None:
        toolchain = select_toolchain()
        if toolchain is None:
            if os.name == 'nt':
                self.fail('Windows contract requires the native MSVC fixture toolchain')
            self.skipTest('requires C++ compiler')
        source = (ROOT / 'apps/viewer/src/unit_emitters_frame.cpp').read_text()
        constant = re.search(r'constexpr std::uint32_t idle_clip_steps_per_tick = (\d+);', source)
        self.assertIsNotNone(constant, 'idle_clip_steps_per_tick is no longer a named constant')
        harness = (STANDINS.replace('__CONSTANT__', constant.group(0))
                   .replace('__STEPS__', constant.group(1))
                   .replace('__FUNCTION__', extract_function(source, 'void UnitEmitters::pose_on_idle_clip(')))
        with tempfile.TemporaryDirectory(prefix='eawr-projectile-idle-') as temporary:
            directory = Path(temporary)
            cpp = directory / 'projectile_idle.cpp'
            exe = directory / ('projectile_idle.exe' if os.name == 'nt' else 'projectile_idle')
            cpp.write_text(harness)
            compile_fixture(toolchain, cpp, exe)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_idle_clip_is_wired_into_both_placement_paths(self) -> None:
        frame = (ROOT / 'apps/viewer/src/unit_emitters_frame.cpp').read_text()
        prepare = (ROOT / 'apps/viewer/src/unit_emitters_prepare.cpp').read_text()
        # The worker-side prepare stage places emitters at their bind frames, so a shot on a clip must skip it.
        self.assertIn('if (prep.noop && !ship.running.empty() && ship.idle_clip == nullptr) {', frame)
        # Each path poses the emitters on the clip before it places them.
        historical = re.search(r'pose_on_idle_clip\(ship, [^;]*tick - birth->first\);\s*\}\s*place\(index, \*pose\);', frame)
        self.assertIsNotNone(historical, 'the historical projectile path no longer poses before place()')
        committed = re.search(r'pose_on_idle_clip\(ship, [^;]*presented_tick - projectile_birth->first\);'
                              r'\s*place\(index, \*view->model_to_world\);', frame)
        self.assertIsNotNone(committed, 'the committed path no longer poses before place()')
        # Only the projectile's own model rides the clip; attached models keep their bind frames.
        self.assertIn('const bool rides_idle_clip = ship.idle_clip != nullptr && proxy_base == 0;', prepare)
        # The clip is loaded with the other emitter assets, so a first shot reads no file on the frame path.
        self.assertIn('if (view->projectile) static_cast<void>(projectile_idle_clip(*view));', prepare)
        # The clip is bound per (model, clip), so two models sharing a clip path each get their own player.
        self.assertIn('std::make_pair(placement.model_path, placement.idle_animation)', prepare)


if __name__ == '__main__':
    unittest.main()
