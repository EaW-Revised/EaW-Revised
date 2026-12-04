#pragma once

// The battle SFX bus's voice-count gain: a Revised mix rule, NOT a retail value (docs/behaviour/battle-audio.md,
// BA-94). The original plays at most 32 3D voices; the Revised default pool is 128 (BA-91), which makes a busy
// battle about 0.9 dB louder than retail. The SFX bus therefore loses gain as the 3D voices in use rise above the
// retail count, so a whole battle lands near the 32-voice loudness while keeping the sounds a 32-voice pool refuses.
// Pure functions; presentation only.

#include <algorithm>
#include <cmath>

namespace eawr::presentation::audio::voice_gain {

// The voice count at and below which no gain is taken: the original's 3D pool (BA-90).
inline constexpr double reference_voices = 32.0;
// dB removed per decade of voices over the reference (target = -coefficient * log10(voices / reference)).
// Measured on the 12-03 raw-late-fleet60 battle: the constant-power value (10) overshot by 2 dB; this one is tuned
// so the whole battle lands within ~0.3 dB of the 32-voice loudness (out/sk/loudness-1204).
inline constexpr double coefficient_db_per_decade = 4.3;
// The deepest cut ever applied (only a 256-voice pool at full demand gets near it).
inline constexpr double floor_db = -4.0;
// Smoothing time constants: the gain falls quickly when voices rise, and recovers slowly.
inline constexpr double attack_seconds = 0.1;
inline constexpr double release_seconds = 0.5;

// voices in use -> the gain in dB (<= 0).
[[nodiscard]] inline double target_db(const double voices) {
    const double over = std::max(1.0, voices / reference_voices);
    return std::max(floor_db, -coefficient_db_per_decade * std::log10(over));
}

// One smoothing step of `dt` seconds from `current` towards `target` (attack when the target is lower).
[[nodiscard]] inline double smooth_db(const double current, const double target, const double dt) {
    if (!(dt > 0.0)) return current;
    const double seconds = target < current ? attack_seconds : release_seconds;
    return current + (target - current) * (1.0 - std::exp(-dt / seconds));
}

} // namespace eawr::presentation::audio::voice_gain
