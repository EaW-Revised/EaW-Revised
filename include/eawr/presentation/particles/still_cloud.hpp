#pragma once

// SKY-12388: a sky model may carry a particle point beside its meshes (the bright stars with rays of the stock star skies).
// Its emitter is frozen a moment after the start, so the effect is a cloud of sprites that never moves or ages. A sky is
// centred on the eye, so that cloud needs no particle system in the frame: it becomes plain geometry once, one quad per
// particle, turned to the centre.

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/particles/render.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace eawr::presentation::particles {

struct StillCloud final {
    std::string emitter;
    std::string texture;
    std::size_t particles{};
    assets::Model geometry;  // one mesh, one submesh, no bones, in the space of `frame`'s parent
};
struct StillClouds final {
    std::vector<StillCloud> clouds;
    std::vector<std::string> left_out;  // "<emitter>: <why>", one per emitter that is not such a cloud
};

// The frozen state of every additive, camera-facing emitter of `system` whose freeze time passes. `frame` places the
// emitter; the quads face the origin of the space it is in. The same seed gives the same cloud.
[[nodiscard]] StillClouds still_clouds(const SystemDefinition& system, std::uint32_t seed, const EmitterFrame& frame = {});

} // namespace eawr::presentation::particles
