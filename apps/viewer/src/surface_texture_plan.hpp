#pragma once

#include "eawr/scene/scene.hpp"
#include "shield_shell.hpp"

#include <cstdint>
#include <set>
#include <string>
#include <tuple>

namespace eawr::presentation::godot_backend {

// GM-03: the ordinary and planet upload caches share this key across placements
// and team colours. Only the first eligible upload asks for the surface's pixels.
class SurfaceTexturePlan final {
public:
    [[nodiscard]] bool needs_textures(const std::string& model, const scene::Surface& surface, bool cloak_ship) {
        if (surface.effect_missing || (cloak_ship && cloak_shell_surface(surface.mesh_name, surface.shader))) return false;
        return seen_.emplace(model, surface.mesh_index, surface.submesh_index).second;
    }
    void clear() { seen_.clear(); }

private:
    std::set<std::tuple<std::string, std::uint32_t, std::uint32_t>> seen_;
};

} // namespace eawr::presentation::godot_backend
