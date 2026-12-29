#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/ui/selection.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace eawr::viewer {

// The triangles of a model's collidable meshes in model space, each placed by its bone (column-major matrices of the model's
// reference pose). A mesh under a hidden bone takes no part (FD-10). A model that authors no collidable mesh has none.
[[nodiscard]] inline presentation::ui::PickMesh model_pick_mesh(const assets::Model& model,
    const std::span<const std::array<float, 16>> bones) {
    std::vector<std::array<presentation::ui::Vec3f, 3>> triangles;
    for (const auto& mesh : model.meshes) {
        if (!mesh.collidable) continue;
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

} // namespace eawr::viewer
