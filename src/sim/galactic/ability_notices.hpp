#pragma once

#include "eawr/sim/galactic/events.hpp"
#include "eawr/sim/galactic/observer_types.hpp"
#include "eawr/sim/galactic/session.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>

namespace eawr::sim::galactic {

// WGP-204, WGCH-77/135: the original starts the cue of a carried-out sabotage or super weapon hack without asking whose it is, so
// every human hears the acting player's faction cue, the planet's owner included. `revealed_only` (a computer player's sabotage)
// keeps it to the humans who have discovered the planet, as its map effect is. Runtime delivery only: never saved or hashed.
inline void voice_to_every_human(const GalacticSession::FeedbackNoticeHandler& handler, const std::optional<ObserverSetup>& observer,
    const GalacticFeedbackNotice::Kind kind, const PlayerId acting_player, const PlanetId planet, const std::size_t preceding_events,
    const bool revealed_only) {
    if (!handler || !observer) return;
    for (const auto human : observer->human_observers) {
        if (revealed_only && std::none_of(observer->records.begin(), observer->records.end(), [&](const auto& row) {
            return row.player == human && row.planet == planet && row.discovered; })) continue;
        GalacticFeedbackNotice notice{}; notice.kind = kind; notice.player = human; notice.planet = planet;
        notice.preceding_events = preceding_events; notice.acting_player = acting_player;
        handler(notice);
    }
}

} // namespace eawr::sim::galactic
