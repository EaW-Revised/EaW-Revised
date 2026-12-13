#include "galactic/jump_sound.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <string_view>
#include <vector>

using namespace eawr::viewer::galactic;


namespace {
eawr::viewer::galactic::FleetMarker marker(const eawr::viewer::galactic::ObjectId fleet, const bool transit) {
    eawr::viewer::galactic::FleetMarker row;
    row.fleet = fleet;
    row.transit = transit;
    return row;
}
} // namespace

int case_galactic_jump_sound_tests() {
    static_assert(hyperspace_jump_event == "Galactic_Fleet_Hyperspace");
    {
        // The local owner (or the tutorial player) hears the jump at once and nothing is held.
        JumpSoundGate gate;
        assert(gate.depart(7, true));
        assert(gate.held() == 0);
        assert(gate.observe(std::vector{marker(7, true)}) == 0);
    }
    {
        // A foreign jump waits for the first presentation that draws the fleet travelling; an orbit marker does not count.
        JumpSoundGate gate;
        assert(!gate.depart(9, false));
        assert(gate.held() == 1);
        assert(gate.observe(std::vector{marker(9, false)}) == 0 && gate.held() == 1);
        assert(gate.observe(std::vector{marker(9, true)}) == 1 && gate.held() == 0);
        assert(gate.observe(std::vector{marker(9, true)}) == 0); // once only
    }
    {
        // A jump that is never shown travelling is dropped after the patience window and plays nothing.
        JumpSoundGate gate;
        assert(!gate.depart(11, false));
        for (std::uint32_t i = 0; i < JumpSoundGate::patience; ++i) assert(gate.observe({}) == 0);
        assert(gate.held() == 0);
        assert(gate.observe(std::vector{marker(11, true)}) == 0);
    }
    {
        // Two held jumps are answered independently; an absent fleet id never plays.
        JumpSoundGate gate;
        assert(!gate.depart(1, false) && !gate.depart(2, false) && !gate.depart(0, false));
        assert(gate.held() == 2);
        assert(gate.observe(std::vector{marker(2, true), marker(5, true)}) == 1 && gate.held() == 1);
        assert(gate.observe(std::vector{marker(1, true)}) == 1 && gate.held() == 0);
    }
    {
        // The viewer wiring with a recording sink: the local owner and the tutorial player hear a departure at once, a
        // foreign owner does not (the rule's `own` expression is not inverted), and the sink is really called.
        assert(jump_heard_at_once(3, 3, false) && jump_heard_at_once(4, 3, true) && !jump_heard_at_once(4, 3, false));
        std::vector<std::string_view> played;
        const auto record = [&](const std::string_view name) { played.push_back(name); };
        JumpSoundGate gate;
        announce_jump_departure(gate, 7, jump_heard_at_once(3, 3, false), record);
        assert(played.size() == 1 && played.front() == "Galactic_Fleet_Hyperspace");
        announce_jump_departure(gate, 8, jump_heard_at_once(4, 3, false), record);
        assert(played.size() == 1 && gate.held() == 1); // held, not played
        announce_visible_jumps(gate, std::vector{marker(8, false)}, record);
        assert(played.size() == 1 && gate.held() == 1);
        announce_visible_jumps(gate, std::vector{marker(8, true)}, record);
        assert(played.size() == 2 && played.back() == "Galactic_Fleet_Hyperspace" && gate.held() == 0);
        announce_visible_jumps(gate, std::vector{marker(8, true)}, record);
        assert(played.size() == 2); // once only
    }
    {
        // A load clears the held jumps: a reused fleet id of the new timeline must not play the old jump.
        JumpSoundGate gate;
        assert(!gate.depart(9, false) && gate.held() == 1);
        gate.clear();
        std::size_t plays = 0;
        announce_visible_jumps(gate, std::vector{marker(9, true)}, [&](std::string_view) { ++plays; });
        assert(plays == 0 && gate.held() == 0);
    }
    return 0;
}
