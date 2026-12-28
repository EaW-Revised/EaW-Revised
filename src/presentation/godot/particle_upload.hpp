#pragma once

#include "eawr/presentation/particles/render.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>

namespace eawr::presentation::godot_backend::detail {

// Only the scalar opaque shader without fog has this fast path. It has no vertex
// stage that could expand a point. Use the actual quad, never its alpha or size key.
[[nodiscard]] inline bool collapsed_opaque_quad(const particles::EmitterRenderPlan& plan,
                                                const particles::VertexStream& stream) noexcept {
    if (plan.blend != particles::Blend::opaque || plan.triangles || plan.kite_geometry
        || (plan.family != particles::RenderFamily::billboard && plan.family != particles::RenderFamily::xy_aligned)
        || stream.quads != 1 || stream.triangles != 0 || !stream.rows.empty() || stream.instanced_rows != 0
        || stream.vertices.size() != 4 || stream.indices.size() != 6 || !stream.bounds_valid) return false;
    constexpr std::array<std::uint32_t, 6> quad{0, 1, 2, 2, 1, 3};
    if (!std::equal(quad.begin(), quad.end(), stream.indices.begin())) return false;
    const auto& p = stream.vertices.front().position;
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
    for (const auto& vertex : stream.vertices) {
        const auto& q = vertex.position;
        if (p.x != q.x || p.y != q.y || p.z != q.z) return false;
    }
    return true;
}

// Worker preparation can be superseded. Only commit may hide the retained
// geometry, and a visibility request must never expose it while collapsed.
class ParticleQuadState final {
public:
    void activate(const particles::EmitterRenderPlan& plan, const std::string_view program,
                  const bool fog, const bool diagnostic) noexcept {
        allowed_ = plan.blend == particles::Blend::opaque && !fog && !diagnostic
            && !program.empty() && program.find("void vertex") == std::string_view::npos;
    }
    [[nodiscard]] bool prepare(const particles::EmitterRenderPlan& plan, const particles::VertexStream& stream,
                               const bool census) noexcept {
        prepared_collapsed_ = allowed_ && !census && collapsed_opaque_quad(plan, stream);
        return prepared_collapsed_;
    }
    [[nodiscard]] bool commit_and_check_resume() noexcept {
        const bool resume = collapsed_ && !prepared_collapsed_;
        collapsed_ = prepared_collapsed_;
        return resume;
    }
    [[nodiscard]] bool collapsed() const noexcept { return collapsed_; }
    [[nodiscard]] bool visible(const bool requested) const noexcept { return requested && !collapsed_; }
private:
    bool allowed_{}, prepared_collapsed_{}, collapsed_{};
};

// The uncompressed RenderingServer particle surface: float3 positions, RGBA8 colour
// followed by float2 UV. Offsets/strides come from the pinned engine's format queries.
inline void pack_particle_vertex(const particles::ParticleVertex& vertex,
    std::uint8_t* position, std::uint8_t* colour, std::uint8_t* uv) {
    const std::array<float, 3> converted{vertex.position.x, vertex.position.z, -vertex.position.y};
    std::memcpy(position, converted.data(), sizeof(converted));
    const std::array<float, 4> rgba{vertex.color.x, vertex.color.y, vertex.color.z, vertex.color.w};
    for (std::size_t channel = 0; channel < rgba.size(); ++channel) {
        // Match the public array upload's double-precision scaling and truncation.
        colour[channel] = static_cast<std::uint8_t>(std::clamp(static_cast<double>(rgba[channel]) * 255.0, 0.0, 255.0));
    }
    const std::array<float, 2> coordinates{vertex.u, vertex.v};
    std::memcpy(uv, coordinates.data(), sizeof(coordinates));
}

struct ParticleSurfaceShape final {
    std::size_t vertices{};
    std::size_t indices{};

    [[nodiscard]] bool matches(const particles::VertexStream& stream) const noexcept {
        return vertices != 0 && vertices >= stream.vertices.size() && indices >= stream.indices.size();
    }
    // A retired emitter's surface serves a new stream when it holds it, and is not so much larger that the
    // draw would mostly process degenerate triangles.
    [[nodiscard]] bool reusable_for(const particles::VertexStream& stream) const noexcept {
        constexpr std::size_t small = 384;
        return matches(stream) && (indices <= small || indices / 4 <= stream.indices.size());
    }
    void assign(const particles::VertexStream& stream) noexcept {
        // Grow only from observed demand, with at most 50% spare storage. Unused
        // index slots are degenerate triangles; particle count changes need no new surface.
        const auto grow = [](const std::size_t demand) {
            const auto extra = demand / 2;
            return extra <= std::numeric_limits<std::size_t>::max() - demand ? demand + extra : demand;
        };
        vertices = grow(stream.vertices.size());
        indices = grow(stream.indices.size());
        indices -= indices % 3;
    }
};

} // namespace eawr::presentation::godot_backend::detail
