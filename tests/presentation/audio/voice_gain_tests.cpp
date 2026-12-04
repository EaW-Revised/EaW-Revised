// presentation::audio::voice_gain: the voices -> dB curve (no gain up to the retail 32, the log law above it, the
// floor), and the attack/release smoothing.

#include "eawr/presentation/audio/voice_gain.hpp"

#include <cmath>
#include <iostream>
#include <string>

namespace {

namespace vg = eawr::presentation::audio::voice_gain;

int failures = 0;

void expect(const bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

bool near(const double a, const double b, const double tolerance = 1.0e-9) { return std::abs(a - b) <= tolerance; }

} // namespace

int main() {
    expect(vg::target_db(0.0) == 0.0, "no voices: no gain");
    expect(vg::target_db(1.0) == 0.0, "one voice: no gain");
    expect(vg::target_db(32.0) == 0.0, "the retail 32 voices: no gain");
    expect(near(vg::target_db(64.0), -vg::coefficient_db_per_decade * std::log10(2.0)), "64 voices: the log law");
    expect(near(vg::target_db(128.0), -vg::coefficient_db_per_decade * std::log10(4.0)), "128 voices: the log law");
    expect(vg::target_db(128.0) < vg::target_db(64.0) && vg::target_db(64.0) < vg::target_db(33.0), "monotonic");
    expect(vg::target_db(33.0) < 0.0, "just above the reference is already below 0 dB");
    expect(vg::target_db(128.0) > vg::floor_db, "the default pool at full demand stays above the floor");
    expect(vg::target_db(1.0e9) == vg::floor_db, "the floor holds");
    expect(vg::target_db(256.0) >= vg::floor_db, "never below the floor");

    // Smoothing: attack when the target is lower, release when higher, no change for dt <= 0, converges.
    expect(vg::smooth_db(0.0, -3.0, 0.0) == 0.0, "dt 0 holds");
    expect(vg::smooth_db(0.0, -3.0, -1.0) == 0.0, "negative dt holds");
    const double attack = vg::smooth_db(0.0, -3.0, 0.1);
    expect(near(attack, -3.0 * (1.0 - std::exp(-1.0))), "attack: one time constant reaches 63%");
    const double release = vg::smooth_db(-3.0, 0.0, 0.1);
    expect(near(release, -3.0 + 3.0 * (1.0 - std::exp(-0.2))), "release: slower than the attack");
    expect(-attack > (release + 3.0), "the attack moves faster than the release over the same time");
    double gain = 0.0;
    for (int i = 0; i < 100; ++i) gain = vg::smooth_db(gain, -3.0, 0.05);
    expect(near(gain, -3.0, 1.0e-6), "converges to the target");
    expect(vg::smooth_db(-2.0, -2.0, 0.5) == -2.0, "at the target it stays");

    if (failures != 0) return 1;
    std::cout << "voice_gain: ok\n";
    return 0;
}
