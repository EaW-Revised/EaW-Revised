#include "movie_convert.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace eawr::presentation::godot_backend {
namespace {
// The colour sums carry 16 times the sample value, so luma is scaled by 16 as well; 16 more bits hold the factors.
constexpr int shift = 20;
constexpr std::int32_t half = 1 << (shift - 1);
constexpr std::int32_t luma_factor = 76309;    // 255 / 219
constexpr std::int32_t red_factor = 104597;    // 1.402 * 255 / 224
constexpr std::int32_t green_red = 53279;      // 0.714136 * 255 / 224
constexpr std::int32_t green_blue = 25675;     // 0.344136 * 255 / 224
constexpr std::int32_t blue_factor = 132201;   // 1.772 * 255 / 224

std::uint8_t level(const std::int32_t value) {
    return static_cast<std::uint8_t>(std::clamp(value >> shift, 0, 255));
}

// One picture row of a colour plane, as 16 times the sample minus 128.
void enlarge(const std::uint8_t* near_row, const std::uint8_t* far_row, const std::size_t width, std::int32_t* out) {
    const std::size_t samples = (width + 1) / 2;
    const auto column = [&](const std::size_t x) { return 3 * near_row[x] + far_row[x]; };
    for (std::size_t x = 0; x < samples; ++x) {
        const std::int32_t here = 3 * column(x);
        out[2 * x] = here + column(x == 0 ? 0 : x - 1) - 2048;
        if (2 * x + 1 < width) out[2 * x + 1] = here + column(std::min(x + 1, samples - 1)) - 2048;
    }
}
} // namespace

void movie_rgba(const MoviePlanes& planes, const std::uint32_t width, const std::uint32_t height, std::vector<std::uint8_t>& out) {
    const std::size_t columns = width, rows = height, colour_rows = (rows + 1) / 2;
    out.resize(columns * rows * 4);
    std::vector<std::int32_t> blue(columns), red(columns);
    const auto row_of = [](const std::uint8_t* plane, const std::int32_t stride, const std::size_t row) {
        return plane + static_cast<std::ptrdiff_t>(stride) * static_cast<std::ptrdiff_t>(row);
    };
    for (std::size_t y = 0; y < rows; ++y) {
        const std::size_t near_row = y / 2;
        const std::size_t far_row = (y & 1U) != 0 ? std::min(near_row + 1, colour_rows - 1) : (near_row == 0 ? 0 : near_row - 1);
        enlarge(row_of(planes.blue, planes.blue_stride, near_row), row_of(planes.blue, planes.blue_stride, far_row), columns, blue.data());
        enlarge(row_of(planes.red, planes.red_stride, near_row), row_of(planes.red, planes.red_stride, far_row), columns, red.data());
        const std::uint8_t* luma = row_of(planes.luma, planes.luma_stride, y);
        std::uint8_t* to = out.data() + y * columns * 4;
        for (std::size_t x = 0; x < columns; ++x, to += 4) {
            const std::int32_t light = luma_factor * 16 * (luma[x] - 16) + half;
            to[0] = level(light + red_factor * red[x]);
            to[1] = level(light - green_blue * blue[x] - green_red * red[x]);
            to[2] = level(light + blue_factor * blue[x]);
            to[3] = 255;
        }
        if (planes.alpha != nullptr) {
            const std::uint8_t* alpha = row_of(planes.alpha, planes.alpha_stride, y);
            to = out.data() + y * columns * 4;
            for (std::size_t x = 0; x < columns; ++x) to[4 * x + 3] = alpha[x];
        }
    }
}

void movie_pcm16(const std::span<const float> samples, std::vector<std::int16_t>& out) {
    out.resize(samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const float scaled = samples[i] * 32768.0F;
        if (std::isnan(scaled)) out[i] = 0;
        else out[i] = static_cast<std::int16_t>(std::lround(std::clamp(scaled, -32768.0F, 32767.0F)));
    }
}
} // namespace eawr::presentation::godot_backend
