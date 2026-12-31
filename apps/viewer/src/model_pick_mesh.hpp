#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/ui/selection.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace eawr::viewer {

// The triangles of a model's collidable meshes in model space, each placed by its bone (column-major matrices of the model's
// reference pose). A mesh under a hidden bone takes no part (FD-10). A model that authors no collidable mesh has none.
[[nodiscard]] inline presentation::ui::PickMesh model_pick_mesh(const assets::Model& model,
    const std::span<const std::array<float, 16>> bones, const bool land_pointer = false) {
    std::vector<std::array<presentation::ui::Vec3f, 3>> triangles;
    for (const auto& mesh : model.meshes) {
        if (!mesh.collidable || (land_pointer && core::iequals(mesh.name, "shield"))) continue;
        bool shown = true;
        auto bone = mesh.bone;
        for (std::size_t visited = 0; visited < model.bones.size() && bone >= 0
            && static_cast<std::size_t>(bone) < model.bones.size(); ++visited) {
            shown = shown && model.bones[static_cast<std::size_t>(bone)].visible;
            bone = model.bones[static_cast<std::size_t>(bone)].parent;
        }
        if (!shown) continue;
        for (const auto& submesh : mesh.submeshes) {
            const auto place = [&](const assets::Vertex& vertex) {
                std::int64_t index = mesh.bone;
                if (!submesh.skin_bones.empty() && vertex.bone_indices[0] < submesh.skin_bones.size())
                    index = static_cast<std::int64_t>(submesh.skin_bones[vertex.bone_indices[0]]);
                const auto& p = vertex.position;
                if (index < 0 || static_cast<std::size_t>(index) >= bones.size())
                    return presentation::ui::Vec3f{p.x, p.y, p.z};
                const auto& m = bones[static_cast<std::size_t>(index)];
                return presentation::ui::Vec3f{m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
                    m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13], m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
            };
            for (std::size_t first = 0; first + 2 < submesh.indices.size(); first += 3) {
                const std::array<std::size_t, 3> at{submesh.indices[first], submesh.indices[first + 1],
                    submesh.indices[first + 2]};
                if (std::any_of(at.begin(), at.end(), [&](const auto i) { return i >= submesh.vertices.size(); })) continue;
                triangles.push_back({place(submesh.vertices[at[0]]), place(submesh.vertices[at[1]]),
                    place(submesh.vertices[at[2]])});
            }
        }
    }
    return presentation::ui::make_pick_mesh(std::move(triangles));
}

// WSU-11, FD-10. A named collision box replaces the triangles. Otherwise a unit
// already has triangles (including attachments) in the tables. Static models
// without a unit row need their own, even when the only collider is invisible.
[[nodiscard]] inline std::optional<presentation::ui::PickMesh> land_model_pick(
    const assets::Model& model, const bool has_unit_geometry) {
    const auto box = std::find_if(model.meshes.begin(), model.meshes.end(),
        [](const auto& mesh) { return core::iequals(mesh.name, "COLLISIONBOX"); });
    if (box == model.meshes.end() && has_unit_geometry) return std::nullopt;
    std::vector<std::array<float, 16>> bones;
    if (!model.bones.empty()) {
        auto player = presentation::animation::Player::create(model);
        if (!player) return presentation::ui::PickMesh{};
        auto pose = player.value().sample({});
        if (!pose) return presentation::ui::PickMesh{};
        for (const auto& bone : pose.value().bones) bones.push_back(bone.model_asset);
    }
    if (box == model.meshes.end()) return model_pick_mesh(model, bones, true);

    presentation::ui::PickMesh result;
    result.authored_box = true;
    const auto& lo = box->bounds_min;
    const auto& hi = box->bounds_max;
    result.low = {lo.x, lo.y, lo.z};
    result.high = {hi.x, hi.y, hi.z};
    if (box->bone < 0 || static_cast<std::size_t>(box->bone) >= bones.size()) return result;
    const auto& m = bones[static_cast<std::size_t>(box->bone)];
    const auto local_low = result.low, local_high = result.high;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        float low = m[12 + axis], high = low;
        for (std::size_t i = 0; i < 3; ++i) {
            const float a = m[i * 4 + axis] * local_low[i], b = m[i * 4 + axis] * local_high[i];
            low += std::min(a, b);
            high += std::max(a, b);
        }
        result.low[axis] = low;
        result.high[axis] = high;
    }
    return result;
}

} // namespace eawr::viewer
