#pragma once

#include "galactic/galaxy_view.hpp"

#include <cstdint>
#include <map>
#include <span>
#include <string_view>
#include <vector>

namespace eawr::viewer::galactic {

// WGP-18 (#9821): the sound a started hyperspace jump plays. The GUI event name is the engine's own fixed string in the move
// function (debug build); its samples and volume are the mod's data (stock sfxeventsgui.xml), so a mod that does not author
// the event plays nothing, as in retail.
inline constexpr std::string_view hyperspace_jump_event = "Galactic_Fleet_Hyperspace";

// Retail plays the event once per accepted jump when the fleet's owner is the local player, the local player is the
// tutorial player, or the travelling-fleet visibility predicate (WGUI-30/31) shows it to the local player. The
// predicate needs the fleet in transit, so a fleet that is not the local player's waits for the first presentation that
// draws it travelling. The wait is a presentation choice of ours (a jump that never becomes visible plays nothing and the
// entry is dropped after `patience` presentations); nothing here reads or changes simulation state.
class JumpSoundGate final {
public:
    static constexpr std::uint32_t patience = 8;

    // A published departure. True: play now (local owner or tutorial). False: the fleet is held for `observe`.
    [[nodiscard]] bool depart(const ObjectId fleet, const bool local_or_tutorial) {
        if (!fleet) return false;
        if (local_or_tutorial) { pending_.erase(fleet); return true; }
        pending_[fleet] = patience;
        return false;
    }

    // One presentation of the galaxy view: how many held jumps became visible travelling fleets in it.
    [[nodiscard]] std::size_t observe(const std::span<const FleetMarker> markers) {
        std::size_t visible = 0;
        for (auto at = pending_.begin(); at != pending_.end();) {
            bool seen = false;
            for (const auto& marker : markers)
                if (marker.transit && marker.fleet == at->first) { seen = true; break; }
            if (seen) { ++visible; at = pending_.erase(at); continue; }
            if (at->second == 0 || --at->second == 0) at = pending_.erase(at);
            else ++at;
        }
        return visible;
    }

    [[nodiscard]] std::size_t held() const noexcept { return pending_.size(); }
    void clear() noexcept { pending_.clear(); }

private:
    std::map<ObjectId, std::uint32_t> pending_;
};

// The wiring the viewer uses, kept here so a headless test can drive it with a recording sink (the real call sites pass
// `audio->ui_sound`). `own_or_tutorial` is the local-owner/tutorial half of the retail rule.
template <class Owner, class Player>
[[nodiscard]] constexpr bool jump_heard_at_once(const Owner& fleet_owner, const Player& viewer_player, const bool tutorial) {
    return fleet_owner == viewer_player || tutorial;
}

// A published departure: play now when the local player owns it (or is the tutorial player), else hold it.
template <class Play>
void announce_jump_departure(JumpSoundGate& gate, const ObjectId fleet, const bool own_or_tutorial, Play&& play) {
    if (gate.depart(fleet, own_or_tutorial)) play(hyperspace_jump_event);
}

// One presentation of the galaxy view: play each held jump whose fleet is now drawn travelling.
template <class Play>
void announce_visible_jumps(JumpSoundGate& gate, const std::span<const FleetMarker> markers, Play&& play) {
    for (std::size_t heard = gate.observe(markers); heard > 0; --heard) play(hyperspace_jump_event);
}

} // namespace eawr::viewer::galactic
