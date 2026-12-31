#pragma once

#include "eawr/sim/galactic/snapshot.hpp"

#include <cstdint>
#include <optional>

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

// WST-109: who holds the galaxy, as far as it matters to a speech or a command-bar movie that plays in it.
struct GalacticSpeechPause {
    std::uint32_t depth{}; // the galaxy's pause counter
    std::uint32_t story{}; // the levels of it that a story took (PAUSE_GALACTIC)
    bool mission_page{};   // the open mission page's own level (WST-137)
    bool menu{};           // the Escape menu, or the options opened from it, holds the galaxy
};
// The player's pause, a menu and a battle hold both; that a battle does is this viewer's choice, the original's battle prompt and
// report do not by their pause level alone. A story's own pause and an open mission page hold neither, so a plot that
// pauses and waits for its line goes on by itself. In a match one shared level can stand for several seats: there a menu
// over a story's pause takes no level of its own, and holds this seat's speech all the same.
[[nodiscard]] constexpr bool galactic_speech_held(const GalacticSpeechPause& pause) noexcept {
    if (pause.depth == 0) return false;
    const std::uint32_t others = pause.depth - (pause.story < pause.depth ? pause.story : pause.depth);
    return pause.menu || others > (pause.mission_page ? 1U : 0U);
}

// HCB-73 / WST-96: what the pause button and the "Game Paused" banner show in a solo game. The mission log and the Escape
// menu hold the galaxy with a pause level of their own, which is not the player's pause: opening one neither lights the
// button nor shows the banner, and closing it leaves both as they were. The level comes and goes a few ticks after the
// window does, so the value from before the window stays until the released level is gone (or an answer window has passed).
// Presentation only: it never reaches the simulation.
class PlayerPauseView final {
public:
    static constexpr std::uint64_t release_ticks = 60; // as the pause button's own latch: a request answers in a few ticks

    bool observe(const std::uint32_t total, const bool window_holds, const std::uint64_t tick,
        const std::uint32_t story = 0) noexcept {
        // Count only non-story levels when tracking a window release. A plot can unpause before the window does.
        const auto depth = total > story ? total - story : 0U;
        if (window_holds) {
            held_ = true;
            release_.reset();
        } else if (held_) {
            held_ = false;
            release_ = Release{depth, tick};
        }
        if (release_ && (depth < release_->depth || tick >= release_->tick + release_ticks)) release_.reset();
        if (!depth) shown_ = false;
        else if (!held_ && !release_) shown_ = true;
        return shown_;
    }
    [[nodiscard]] bool shown() const noexcept { return shown_; }

private:
    struct Release { std::uint32_t depth{}; std::uint64_t tick{}; };
    std::optional<Release> release_;
    bool held_{}, shown_{};
};

} // namespace eawr::presentation
