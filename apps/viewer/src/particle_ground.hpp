#pragma once

#include "eawr/presentation/particles/particles.hpp"
#include "eawr/sim/tactical/land_terrain.hpp"

#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

namespace eawr::presentation::godot_backend {

// PS-48: the terrain of a land battle as the ground bouncing particles meet; water does not stop them.
// The terrain never changes, so the particle workers may all ask it at once.
class ParticleGround final : public particles::GroundTrace {
public:
    explicit ParticleGround(std::shared_ptr<const sim::tactical::LandTerrain> terrain) : terrain_(std::move(terrain)) {}

    [[nodiscard]] std::optional<particles::GroundContact> contact(
        const particles::Vec3& from, const particles::Vec3& to) const override {
        if (!terrain_ || !inside(from) || !inside(to)) return std::nullopt;
        const auto met = terrain_->segment_intersection(fixed(from), fixed(to), {.water_admitted = false});
        if (met.status != sim::tactical::LandSegmentStatus::hit || !met.point) return std::nullopt;
        return particles::GroundContact{real(*met.point), real(met.normal)};
    }

private:
    using Fixed = sim::math::Fixed;
    // Far outside every map, far inside the fixed-point range. Not true for a value that is no number.
    static bool inside(const particles::Vec3& at) {
        constexpr float limit = 1.0e6F;
        return std::abs(at.x) < limit && std::abs(at.y) < limit && std::abs(at.z) < limit;
    }
    static Fixed fixed(const float value) {
        return Fixed::from_raw(static_cast<std::int64_t>(static_cast<double>(value) * static_cast<double>(Fixed::scale)));
    }
    static sim::math::Vec3 fixed(const particles::Vec3& at) { return {fixed(at.x), fixed(at.y), fixed(at.z)}; }
    static float real(const Fixed value) {
        return static_cast<float>(static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale));
    }
    static particles::Vec3 real(const sim::math::Vec3& at) { return {real(at.x), real(at.y), real(at.z)}; }

    std::shared_ptr<const sim::tactical::LandTerrain> terrain_;
};

} // namespace eawr::presentation::godot_backend
