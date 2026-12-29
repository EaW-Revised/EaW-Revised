#pragma once

#include "eawr/presentation/space/environment_scene.hpp"
#include "eawr/scene/space_population.hpp"

namespace eawr::presentation::godot_backend {

// BP-75: FoC draws its background scene first and then clears depth, so the whole world draws over a backdrop planet, wherever it
// stands. Everything is one scene here, so the depth has three bands that never meet (reverse Z: 0 is the far plane): the sky, the
// background objects of the map with their effects and the sun, the world. An object writes and tests its depth times the factor of its
// band, so within a band the real order stays, as fine as before, because the depth buffer holds floating point numbers. A factor lies
// below the depth of anything that is a thousandth of a unit or more before the far plane.
inline constexpr float backdrop_depth_scale = 1.0e-12F;
inline constexpr float sky_depth_scale = 1.0e-24F;

// Whether a map object is drawn in the background band: a planet or nebula whose type is In_Background. Anything else that is
// In_Background keeps its real depth, and so do its effects.
[[nodiscard]] inline bool in_backdrop_band(const scene::SpaceObjectTags& tags, const assets::Model& model) {
    return tags.background && !tags.marker && space::environment_family(model) != space::EnvironmentFamily::none;
}

} // namespace eawr::presentation::godot_backend
