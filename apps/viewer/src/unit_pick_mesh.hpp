#pragma once

#include "eawr/presentation/ui/selection.hpp"
#include "eawr/units/unit_tables.hpp"

#include <array>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

namespace eawr::viewer {

// The collidable triangles the unit tables keep for a type (WSU-11), its hardpoints' models included, in model space before
// Scale_Factor. model_pick_mesh.hpp reads the same from a model.
[[nodiscard]] inline presentation::ui::PickMesh unit_pick_mesh(const std::span<const units::CollisionMesh> meshes) {
    std::size_t count = 0;
    for (const units::CollisionMesh& mesh : meshes) count += mesh.triangles.size();
    const auto real = [](const sim::math::Fixed value) {
        return static_cast<float>(static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale));
    };
    std::vector<std::array<presentation::ui::Vec3f, 3>> triangles;
    triangles.reserve(count);
    for (const units::CollisionMesh& mesh : meshes) {
        for (const auto triangle : mesh.triangles) {
            std::array<presentation::ui::Vec3f, 3> corners{};
            for (std::size_t corner = 0; corner < 3; ++corner)
                corners[corner] = {real(triangle[corner].x), real(triangle[corner].y), real(triangle[corner].z)};
            triangles.push_back(corners);
        }
    }
    return presentation::ui::make_pick_mesh(std::move(triangles));
}

} // namespace eawr::viewer
