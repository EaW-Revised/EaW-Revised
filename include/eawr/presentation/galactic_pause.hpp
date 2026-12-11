#pragma once

#include "eawr/sim/galactic/snapshot.hpp"

namespace eawr::presentation {

enum class GalacticPausedAction { fleet_management, surface_deploy, fleet_move, ability };

// UI-07 / WGM-07: preview the published pause policy; command admission remains authoritative.
[[nodiscard]] bool galactic_pause_allows(const sim::galactic::GalacticSnapshot&,
    sim::galactic::SeatId, GalacticPausedAction, bool system_hold) noexcept;

// The order a release on a planet's action or raid slot sends.
enum class GalacticSlotOrder { deploy_here, move, launch };

// WGCH-221: a slot is drawn whether or not the galaxy is paused; only the order is gated. A move to another planet follows
// the movement entry of the pause policy (a launch from the surface also the surface entry, a dragged stack also fleet
// management). A deployment on the planet the hero already stands at is refused while paused.
[[nodiscard]] bool galactic_slot_release_allows(const sim::galactic::GalacticSnapshot&,
    sim::galactic::SeatId, GalacticSlotOrder, bool stacked, bool system_hold) noexcept;

// A paused departure has not begun translating along its first hop (WGM-28/29).
[[nodiscard]] bool galactic_departure_ready(const sim::galactic::GalacticSnapshot&,
    const sim::galactic::Fleet&) noexcept;

} // namespace eawr::presentation
