#pragma once

// The vertices of the laser kites, the beam pills and the lightning ribbons (docs/behaviour/battle-presentation.md
// BP-02 to BP-08, docs/behaviour/tractor-beam.md TBF-09). Pure arithmetic: the caller supplies the screen axes and
// the depth-scaled width, and adds the colour.

#include "eawr/presentation/particles/particles.hpp"
#include "eawr/presentation/particles/render.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace eawr::presentation::live {

struct LaserVertex final {
    particles::Vec3 position{};
    float u{}, v{};
    friend bool operator==(const LaserVertex& a, const LaserVertex& b) noexcept {
        return a.position.x == b.position.x && a.position.y == b.position.y && a.position.z == b.position.z
            && a.u == b.u && a.v == b.v;
    }
};

namespace laser_quads_detail {
[[nodiscard]] inline particles::Vec3 moved(const particles::Vec3 from, const particles::Vec3 along, const float by) noexcept {
    return {from.x + along.x * by, from.y + along.y * by, from.z + along.z * by};
}
[[nodiscard]] inline particles::Vec3 back(const particles::Vec3 from, const particles::Vec3 along, const float by) noexcept {
    return {from.x - along.x * by, from.y - along.y * by, from.z - along.z * by};
}
} // namespace laser_quads_detail

// BP-03/BP-04: the diamond about `centre`: one side point, the long trailing point (`reach` widths along `along`,
// which runs towards the back of the shot), the other side point and the short leading one. `slot` is the
// shot's own cell of the 8 x 8 atlas; its (0,0) corner is on the trailing point.
inline constexpr std::array<std::uint32_t, 6> kite_indices{0U, 1U, 2U, 0U, 2U, 3U};
inline constexpr std::size_t kite_tail = 1, kite_head = 3;
template<class Slot>
[[nodiscard]] std::array<LaserVertex, 4> kite_quad(const particles::Vec3 centre, const particles::Vec3 along,
                                                   const particles::Vec3 side, const float width, const float reach,
                                                   const Slot& slot) noexcept {
    using namespace laser_quads_detail;
    const float u = slot[0] / 8.0F;
    const float v = slot[1] / 8.0F;
    return {{{moved(centre, side, width), u, v + 0.125F},
             {moved(centre, along, width * reach), u, v},
             {back(centre, side, width), u + 0.125F, v},
             {back(centre, along, width), u + 0.125F, v + 0.125F}}};
}

// BP-06/BP-07: the six-point pill from B1 (the front end) to B2, with a point beyond each end. `slot` is the cell of
// the 4 x 4 atlas; the laser runs along the cell's diagonal.
inline constexpr std::array<std::uint32_t, 12> beam_indices{0U, 1U, 2U, 1U, 3U, 2U, 2U, 3U, 4U, 3U, 5U, 4U};
template<class Slot>
[[nodiscard]] std::array<LaserVertex, 6> beam_pill(const particles::Vec3 b1, const particles::Vec3 b2,
                                                   const particles::Vec3 along, const particles::Vec3 side,
                                                   const float width, const Slot& slot) noexcept {
    using namespace laser_quads_detail;
    const float u = slot[0] / 4.0F;
    const float v = slot[1] / 4.0F;
    return {{{back(b1, along, width), u + 0.25F, v},
             {moved(b1, side, width), u + 0.125F, v},
             {back(b1, side, width), u + 0.25F, v + 0.125F},
             {moved(b2, side, width), u, v + 0.125F},
             {back(b2, side, width), u + 0.125F, v + 0.25F},
             {moved(b2, along, width), u, v + 0.25F}}};
}

// TBF-09: the texture coordinates of a lightning ribbon at `fraction` of the bolt: U along it, V at its two edges.
struct RibbonUv final {
    float u{}, v_near{}, v_far{1.0F};
};
[[nodiscard]] inline RibbonUv lightning_uv(const float fraction, const float length, const float repeat,
                                           const float scroll, const float age) noexcept {
    const float offset = scroll * age;
    return {repeat == 0.0F ? fraction : fraction * length / repeat, offset, 1.0F + offset};
}

// TBF-07: how far a lightning path point moves outward, as a factor on its offset (y, z) from the beam: `radius` at the
// far end, nothing at the source. Only a winding path (nonzero cycle rate) has it; a point on the beam stays there.
[[nodiscard]] inline float lightning_spread(const float y, const float z, const float fraction, const float radius,
                                            const float cycles) noexcept {
    const float offset = std::sqrt(y * y + z * z);
    if (offset <= 0.0F || std::abs(cycles) <= 0.0001F) return 1.0F;
    return 1.0F + radius * std::abs(fraction) / offset;
}

// Appends one vertex and keeps the stream's exact bounds, so the backend takes them instead of measuring every vertex
// (#8471). They stay exact only while this is the stream's one vertex writer.
inline void push_vertex(particles::VertexStream& stream, const particles::Vec3 position, const particles::Color colour,
                        const float u, const float v) {
    stream.vertices.push_back({position, colour, u, v});
    stream.bounds_valid = true;
    if (stream.vertices.size() == 1) {
        stream.bounds_min = stream.bounds_max = position;
        return;
    }
    auto& low = stream.bounds_min;
    auto& high = stream.bounds_max;
    low = {std::min(low.x, position.x), std::min(low.y, position.y), std::min(low.z, position.z)};
    high = {std::max(high.x, position.x), std::max(high.y, position.y), std::max(high.z, position.z)};
}

} // namespace eawr::presentation::live
