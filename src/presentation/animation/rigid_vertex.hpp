#pragma once

#include "eawr/presentation/animation/animation.hpp"

namespace eawr::presentation::animation::detail {

// Rigid vertices of one surface share their bone's bind transform and cofactors.
class RigidBasis final {
    using Vec3 = assets::Vec3f;

public:
    explicit RigidBasis(const Matrix& m) noexcept
        : x{m[0], m[1], m[2]}, y{m[4], m[5], m[6]}, z{m[8], m[9], m[10]},
          origin{m[12], m[13], m[14]}, cx(cross(y, z)), cy(cross(z, x)), cz(cross(x, y)),
          sign(x.x * cx.x + x.y * cx.y + x.z * cx.z < 0.0F ? -1.0F : 1.0F) {}

    [[nodiscard]] Vec3 point(Vec3 p) const noexcept {
        const Vec3 value = direction(p);
        return {value.x + origin.x, value.y + origin.y, value.z + origin.z};
    }

    [[nodiscard]] Vec3 direction(Vec3 value) const noexcept {
        return {x.x * value.x + y.x * value.y + z.x * value.z,
                x.y * value.x + y.y * value.y + z.y * value.z,
                x.z * value.x + y.z * value.y + z.z * value.z};
    }

    // Undo the sign of the cofactor matrix so mirrored normals still face out.
    [[nodiscard]] Vec3 normal(Vec3 n) const noexcept {
        return {sign * (cx.x * n.x + cy.x * n.y + cz.x * n.z),
                sign * (cx.y * n.x + cy.y * n.y + cz.y * n.z),
                sign * (cx.z * n.x + cy.z * n.y + cz.z * n.z)};
    }

private:
    [[nodiscard]] static Vec3 cross(Vec3 a, Vec3 b) noexcept {
        return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
    }

    Vec3 x, y, z, origin, cx, cy, cz;
    float sign;
};

} // namespace eawr::presentation::animation::detail
