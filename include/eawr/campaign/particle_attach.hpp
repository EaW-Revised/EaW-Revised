#pragma once

#include "eawr/sim/galactic/types.hpp"

#include <cstdint>
#include <string>

namespace eawr::campaign {

// GOL-21: a story script's particle object on a planet or object, with the galaxy frame it was made at.
struct GameParticleAttach {
    sim::EntityId object{};
    std::string type; // upper-case game object type name
    std::uint64_t galactic_frame{};
};

} // namespace eawr::campaign
