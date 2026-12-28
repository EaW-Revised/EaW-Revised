#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/presentation/ui/selection.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// GHUD-S101: hovering the zoomed planet view's station model opens that station's encyclopedia card.
namespace eawr::viewer::galactic {

// The object type the card describes. The original builds the name itself (debug build): the owner's side name and the
// station level for the three GameConstants sides, one pirate base type for every other owner.
[[nodiscard]] inline std::string station_card_type(const std::string_view owner_faction,
    const presentation::ui::SideNames& sides, const std::int64_t level) {
    if (owner_faction.empty() || level < 1) return {};
    const auto side = presentation::ui::allegiance_emblem_index(owner_faction, sides);
    if (side >= 3) return "Pirate_Asteroid_Base";
    // The level count comes from the mod's station chain (#10319); a level the chain lacks resolves no type.
    const auto& name = side == 0 ? sides.good : side == 1 ? sides.evil : sides.corrupt;
    return name + "_Star_Base_" + std::to_string(level);
}

// The type whose card the drawn station opens, or 0. The original's own name comes first. When no loaded type carries that
// name, the original has no display model and draws no station there; ours draws the planet's real station (GHUD-S78), so
// its card describes that station (DEV-57).
[[nodiscard]] inline sim::galactic::TypeId station_card(const std::map<sim::galactic::TypeId, std::string>& types,
    const std::string_view name, const sim::galactic::TypeId drawn) {
    if (!name.empty()) for (const auto& [type, loaded] : types)
        if (core::iequals(loaded, name)) return type;
    return types.contains(drawn) ? drawn : 0;
}

// The station's pick volume in model space: the triangles of its collidable meshes, each placed by its bone (column-major
// matrices of the model's reference pose). A mesh under a hidden bone takes no part (FD-10). A model that authors no
// collidable mesh has an empty volume and is never picked.
[[nodiscard]] inline presentation::ui::PickMesh station_pick_mesh(const assets::Model& model,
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

// Whether the station is the model under the pointer: the ray (source coordinates, Z up) meets the station's pick volume,
// turned by `rotation` about +Z at `position`, before it meets the planet's body sphere.
[[nodiscard]] inline bool station_under_ray(const presentation::ui::PickRay& ray, const presentation::ui::PickMesh& mesh,
    const presentation::ui::Vec3f& position, const float rotation, const presentation::ui::Vec3f& planet,
    const float planet_radius) {
    if (mesh.triangles.empty()) return false;
    const float cosine = std::cos(rotation), sine = std::sin(rotation);
    presentation::ui::BattleUnit unit;
    unit.box.model_to_world = {cosine, -sine, 0.0F, position[0], sine, cosine, 0.0F, position[1],
        0.0F, 0.0F, 1.0F, position[2]};
    unit.mesh = &mesh;
    unit.position = position;
    const auto contact = presentation::ui::pick_contact(ray, unit);
    if (!contact) return false;
    if (!(planet_radius > 0.0F)) return true;
    float along = 0.0F, length = 0.0F, offset = 0.0F, station = 0.0F;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const float to_planet = planet[axis] - ray.origin[axis];
        along += to_planet * ray.direction[axis];
        offset += to_planet * to_planet;
        station += ((*contact)[axis] - ray.origin[axis]) * ray.direction[axis];
        length += ray.direction[axis] * ray.direction[axis];
    }
    if (!(length > 0.0F)) return false;
    // |t * direction - to_planet| = radius; the smaller root is where the ray enters the body.
    const float discriminant = along * along - length * (offset - planet_radius * planet_radius);
    if (discriminant < 0.0F) return true;
    const float entry = (along - std::sqrt(discriminant)) / length;
    return entry < 0.0F || station / length < entry;
}

} // namespace eawr::viewer::galactic
