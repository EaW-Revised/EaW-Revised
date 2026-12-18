#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace eawr::presentation::godot_backend {

// One decoded picture as the movie decoder library delivers it: luma and alpha at full size, the two
// colour planes at half size, rounded up. `alpha` is null for an opaque movie.
struct MoviePlanes {
    const std::uint8_t* luma{};
    const std::uint8_t* blue{};
    const std::uint8_t* red{};
    const std::uint8_t* alpha{};
    std::int32_t luma_stride{}, blue_stride{}, red_stride{}, alpha_stride{};
};

// HMV-01: limited-range BT.601 to RGBA. Each colour sample is the mean of the four nearest, weighted 9:3:3:1
// (the colour samples lie centred between the pixels); outside the picture the edge sample repeats.
void movie_rgba(const MoviePlanes& planes, std::uint32_t width, std::uint32_t height, std::vector<std::uint8_t>& out);

// HMV-02: -1..1 to 16 bit, rounded to the nearest step and held inside the range; not a number is silence.
void movie_pcm16(std::span<const float> samples, std::vector<std::int16_t>& out);

} // namespace eawr::presentation::godot_backend
