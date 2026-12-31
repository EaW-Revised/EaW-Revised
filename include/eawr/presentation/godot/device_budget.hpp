#pragma once

#include <cstddef>
#include <cstdint>

namespace eawr::presentation {

// Leave the established device-memory slack for allocations in flight and drivers.
inline constexpr std::uint64_t device_budget_usable_numerator = 9;
inline constexpr std::uint64_t device_budget_usable_denominator = 10;

[[nodiscard]] constexpr std::uint64_t usable_device_budget_bytes(const std::uint64_t bytes) noexcept {
    return bytes / device_budget_usable_denominator * device_budget_usable_numerator;
}

// Estimated device bytes of one uploaded surface: position (12), packed
// normal and tangent (4 + 4), uv (8), colour (4), optional custom0 binormal
// (12), skin bones and weights (8 + 8), optional second uv (8), 16- or 32-bit indices.
[[nodiscard]] constexpr std::uint64_t surface_gpu_bytes(const std::size_t vertices, const std::size_t indices,
                                                     const bool skinned, const bool binormals, const bool second_uv = false) noexcept {
    const std::uint64_t stride = 32U + (binormals ? 12U : 0U) + (skinned ? 16U : 0U) + (second_uv ? 8U : 0U);
    return stride * vertices + indices * (vertices > 65535U ? 4U : 2U);
}

} // namespace eawr::presentation
