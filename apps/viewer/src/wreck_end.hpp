#pragma once

#include "eawr/sim/tactical/types.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace eawr::presentation::godot_backend {

// UA-17: a wreck left the battle. Its type's Death_Explosions_End and Death_SFXEvent_End_Die start where it lay.
struct WreckEnd final {
    std::uint64_t sequence{};  // counts up over the battle, for consumers that read each one once
    sim::EntityId unit{};      // the destroyed unit
    std::string type;          // the wreck's object type
    double presented_tick{};   // when it left
    std::array<double, 3> position{};
    double yaw_degrees{}, roll_degrees{}, pitch_degrees{};
};

} // namespace eawr::presentation::godot_backend
