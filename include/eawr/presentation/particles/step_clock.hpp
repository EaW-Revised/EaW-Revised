#pragma once

// PS-42, docs/behaviour/walks/particles.md: the original steps particles by the clock of the drawn scene, like the waves, the clouds
// and the wind, FD-74. It gains 0.03 s for each game frame, not the 1/30 s that the poses of units and the lifetime of an effect
// object count with. In the same number of frames a particle ages a tenth less.
namespace eawr::presentation::particles::step_clock {

inline constexpr float seconds_per_frame = 0.03F;
// The campaign map counts real seconds. At its normal speed 30 game frames pass in one.
inline constexpr double per_real_second = 0.9;
// How many frames a hidden effect saves up before it steps; PS-38 says at 0.1 s.
inline constexpr unsigned hidden_frames = 4;

} // namespace eawr::presentation::particles::step_clock
