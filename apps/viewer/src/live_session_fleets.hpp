#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace eawr::presentation::godot_backend::live_session {
// Tracks only fleets inherited from the space fixture; caller-supplied fleets stay authored.
struct FixtureFleetOrigins {
    std::vector<std::uint32_t> implicit;
    void reset() { implicit.clear(); }
    void inherit(std::uint32_t slot) { implicit.push_back(slot); }
    void authored(std::uint32_t slot) { std::erase(implicit, slot); }
    template<class Slots> void clear_implicit(Slots& slots) const {
        for (auto& slot : slots)
            if (std::find(implicit.begin(), implicit.end(), slot.slot) != implicit.end()) slot.fleet.clear();
    }
};
}
