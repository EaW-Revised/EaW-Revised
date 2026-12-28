#pragma once

#include "eawr/sim/galactic/events.hpp"
#include "eawr/sim/galactic/snapshot.hpp"
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace eawr::viewer::galactic {

// HCB-73: how the clock panel's pause button is drawn. While the player's pause lasts it is lit (its selected art) and its
// authored flash art pulses over it, as on the tactical time panel (TM-08, WBF-52). A button that takes no press does not flash.
struct PauseButtonLook final {
    bool lit{};
    bool flashing{};
    friend bool operator==(const PauseButtonLook&, const PauseButtonLook&) = default;
};
[[nodiscard]] constexpr PauseButtonLook pause_button_look(const bool player_paused, const bool enabled) noexcept {
    return {player_paused, player_paused && enabled};
}

// A seat's pause/resume request in flight. Pause is nested in a solo session, so a second toggle waits for the first
// command's published state; in a LAN match the commands are absolute and idempotent, so a press on what the button
// shows (the request in flight, else the agreed state) may reverse the request. The latch never outlives its answer:
// it ends when the agreed state equals the request, when this seat's request is refused (the adapter's debounce or a
// dropped order), or after one answer window of session ticks. A seat that asked for a pause can always ask for the
// resume (and the reverse) itself; it never has to wait for another seat to flip the agreed state (#7973).
// Presentation only: it never reaches the simulation.
class PauseToggleGuard final {
public:
    static constexpr std::uint64_t release_ticks = 60; // two debounce windows; a request answers in a handful of ticks

    // What the pause button shows and what its next press acts on: the request in flight, else the agreed state.
    [[nodiscard]] bool shown(bool paused) const noexcept { return pending_ ? pending_->target : paused; }
    [[nodiscard]] bool begin(bool paused, bool target, std::uint64_t tick = 0) {
        expire(tick);
        if (shown(paused) == target) return false;
        pending_ = Pending{target, tick};
        return true;
    }
    void observe(bool paused, sim::SeatId seat, std::span<const sim::galactic::GalacticEvent> events, std::uint64_t tick = 0) {
        if (!pending_) return;
        if (paused == pending_->target) { pending_.reset(); return; }
        for (const auto& event : events) {
            using Kind = sim::galactic::GalacticEventKind;
            using Reason = sim::galactic::GalacticRejectReason;
            if (event.kind == Kind::command_rejected && event.producer == seat
                && (event.reason == Reason::inactive_seat || (!pending_->target && event.reason == Reason::not_paused))) {
                pending_.reset();
                return;
            }
        }
        expire(tick);
    }
    // The adapter refused this seat's pause (the debounce): nothing is in flight.
    void reset() noexcept { pending_.reset(); }
    [[nodiscard]] std::optional<bool> target() const noexcept {
        return pending_ ? std::optional{pending_->target} : std::nullopt;
    }
private:
    void expire(std::uint64_t tick) noexcept {
        if (pending_ && tick >= pending_->since + release_ticks) pending_.reset();
    }
    struct Pending { bool target{}; std::uint64_t since{}; };
    std::optional<Pending> pending_;
};

// #10260: what the paused publication `latest` shows differently from `shown`; empty means the presenter keeps what it
// drew. The pause latch hears that publication all the same: its answer window runs on published session ticks, and a
// latch left over an unanswered request would swallow the next press (#7973).
[[nodiscard]] inline std::string_view paused_publication_change(PauseToggleGuard& guard,
    const sim::galactic::GalacticSnapshot& latest, const sim::galactic::GalacticSnapshot& shown, sim::SeatId seat,
    std::uint64_t tick) {
    const auto change = latest.display_change_since(shown);
    if (change.empty()) guard.observe(latest.clock().pause_depth != 0, seat, latest.events(), tick);
    return change;
}

// #5355: in a LAN match the shared speed budget is small (2 changes per 10 session seconds), and the agreed snapshot
// shows a request only after the input delay. One strategic speed request is in flight per seat: further presses wait
// until the published speed equals the request, this seat's speed event for that request or a sim refusal of its
// SetSpeed is published, the adapter's budget refusal arrives (reset()), or one speed window of session ticks has
// passed (never stuck).
// Speeds are Q24 raw factors; ticks are agreed session ticks. A request back to normal (1x) is never held behind a
// faster one in flight: it replaces it, so the seat that asked for fast forward can always end it with its own button
// (owner online test 2026-11-17). The replaced request still lands first, and until it does the published 1x is the old
// speed, not the answer (#7544); so the 1x is answered only after that request landed, was refused or never came.
// Presentation only.
class SpeedToggleGuard final {
public:
    static constexpr std::uint64_t release_ticks = 300; // one ClockThrottle window
    static constexpr std::uint64_t replaced_ticks = PauseToggleGuard::release_ticks; // a request lands in a handful of ticks
    static constexpr std::int64_t normal = std::int64_t{1} << 24; // 1x as a Q24 raw factor

    [[nodiscard]] bool begin(std::int64_t current, std::int64_t target, std::uint64_t tick) {
        if (pending_) {
            if (target != normal || pending_->request.target == target) return false;
        } else if (current == target) {
            return false;
        }
        const auto replaced = pending_ ? std::optional{pending_->request} : std::nullopt;
        pending_ = Pending{{target, tick}, replaced};
        return true;
    }
    // What the button shows and what its next press acts on: the request in flight, else the current speed.
    [[nodiscard]] std::int64_t shown(std::int64_t current) const noexcept { return pending_ ? pending_->request.target : current; }
    void observe(std::int64_t current, sim::SeatId seat, std::span<const sim::galactic::GalacticEvent> events, std::uint64_t tick) {
        if (!pending_) return;
        const auto [target, since] = pending_->request;
        if (tick >= since + release_ticks) { pending_.reset(); return; }
        auto& replaced = pending_->replaced;
        if (replaced && (current == replaced->target || tick >= replaced->since + replaced_ticks)) replaced.reset();
        for (const auto& event : events) {
            using Kind = sim::galactic::GalacticEventKind;
            using Reason = sim::galactic::GalacticRejectReason;
            if (event.producer != seat) continue;
            const bool speed = event.kind == Kind::speed_changed && event.subject == 0U;
            const bool refused = event.kind == Kind::command_rejected
                && (event.reason == Reason::not_authorized || event.reason == Reason::inactive_seat);
            // Requests are answered in order, so a refusal or the replaced speed answers the replaced request first.
            if (replaced && event.tick >= replaced->since
                && (refused || (speed && event.value == static_cast<std::uint64_t>(replaced->target)))) {
                replaced.reset();
                continue;
            }
            // Only events executed at or after the press answer it; an older published event belongs to an earlier request.
            if (event.tick >= since && (refused || (speed && event.value == static_cast<std::uint64_t>(target)))) {
                pending_.reset();
                return;
            }
        }
        if (!replaced && current == target) pending_.reset();
    }
    void reset() noexcept { pending_.reset(); }
    // The requested factor while a request is in flight; the button shows it until the agreed state answers.
    [[nodiscard]] std::optional<std::int64_t> target() const noexcept {
        return pending_ ? std::optional{pending_->request.target} : std::nullopt;
    }
private:
    struct Request { std::int64_t target{}; std::uint64_t since{}; };
    struct Pending { Request request; std::optional<Request> replaced; }; // `replaced`: the faster request a 1x overtook, still in flight
    std::optional<Pending> pending_;
};

} // namespace eawr::viewer::galactic
