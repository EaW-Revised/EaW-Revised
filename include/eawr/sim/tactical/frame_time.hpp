#pragma once

#include "eawr/sim/tactical/types.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>

namespace eawr::sim::tactical {

namespace frame_time_detail {

// Keep the 24 leading bits of a binary32 significand, ties to even.
// Inputs are bounded so that rounding up cannot overflow.
[[nodiscard]] constexpr std::uint64_t single(const std::uint64_t value) noexcept {
    const auto bits = std::bit_width(value);
    if (bits <= 24) return value;
    const auto shift = bits - 24;
    const auto kept = value >> shift;
    const auto rest = value - (kept << shift);
    const auto half = std::uint64_t{1} << (shift - 1);
    return (kept + (rest > half || (rest == half && (kept & 1U) != 0) ? 1U : 0U)) << shift;
}

} // namespace frame_time_detail

// TC-05: truncate the binary32 product. Keep a wide count for loaders that
// distinguish overflow from a valid timer at the upper limit.
[[nodiscard]] constexpr std::uint64_t truncated_frames(const math::Fixed seconds) noexcept {
    if (seconds.raw() <= 0) return 0;
    const auto raw = static_cast<std::uint64_t>(seconds.raw());
    constexpr auto scale = static_cast<std::uint64_t>(math::Fixed::scale);
    // Below half a second a binary32 value holds more binary places than Q24 kept (0.2 s is stored just low), so half a Q24
    // step is given back before the truncation; 0.2 s is 6 frames and 0.4 s is 12.
    if (raw < scale / 2) {
        constexpr std::uint64_t rate = logical_frames_per_second;
        return (raw * rate + rate / 2) / scale;
    }
    using frame_time_detail::single;
    // Above 2^58 the rounded input ends in at least 35 zero bits. Drop five
    // of them on both sides so even the largest Q24 input can be multiplied.
    const auto shift = raw >= (std::uint64_t{1} << 58) ? 5 : 0;
    return single((single(raw) >> shift) * logical_frames_per_second) / (scale >> shift);
}

[[nodiscard]] constexpr std::uint32_t truncated_frames(const math::Fixed seconds, const std::uint32_t limit) noexcept {
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(truncated_frames(seconds), limit));
}

// WST-03, WAB-11: round both inputs, the scaled seconds and the frame product
// separately. Keep the binary point through both multiplies, even below one second.
[[nodiscard]] constexpr std::uint64_t scaled_ability_frames(const math::Fixed seconds, const math::Fixed factor) noexcept {
    if (seconds.raw() <= 0 || factor.raw() <= 0) return 0;
    if (factor.raw() == math::Fixed::scale) return truncated_frames(seconds);
    using frame_time_detail::single;
    const auto time = single(static_cast<std::uint64_t>(seconds.raw()));
    const auto bonus = single(static_cast<std::uint64_t>(factor.raw()));
    // Drop only trailing zeroes. Two 24-bit significands and the frame rate
    // fit in 53 bits. Bounded profiles (3600 s, factor < 2^14) drop at most 26 bits.
    const auto shift = [](std::uint64_t value) { return std::max(0, static_cast<int>(std::bit_width(value)) - 24); };
    const auto a = shift(time), b = shift(bonus);
    const auto scaled = single((time >> a) * (bonus >> b));
    return single(scaled * logical_frames_per_second) >> (2 * math::Fixed::fractional_bits - a - b);
}

} // namespace eawr::sim::tactical
