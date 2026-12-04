#pragma once

#include "eawr/scene/mesh_levels.hpp"

#include <string_view>

namespace eawr::viewer::galactic {

// Upload every alternate for the selected LOD; the active alternate can change later.
[[nodiscard]] inline bool surface_uploaded(std::string_view mesh, int selected_lod) noexcept {
    return scene::mesh_lod_selected(scene::mesh_levels(mesh), selected_lod);
}

} // namespace eawr::viewer::galactic
