#include "lan_match_internal.hpp"

namespace eawr::presentation::godot_backend::lan_detail {

std::optional<DriverResult> TcpLanMatch::drive_commit(const tactical::TacticalSetup& setup, platform::LiveStepContext& context, std::uint64_t now) {
        if (lobby_ && !lobby_result_) {
            lobby_clock_ = std::max(lobby_clock_, now);
            // Ordinary pumps between due ticks also disallow advancement. Remember the first
            // release, but never start a deadline relative to who finished loading first.
            skirmish_loaded_ |= context.advance_allowed;
            auto pumped = lobby_->pump(lobby_clock_); // Steady-clock milliseconds, independent of sim ticks.
            const bool host = view().host;
            const auto elapsed = lobby_clock_ - skirmish_load_started_.value_or(lobby_clock_);
            const auto budget = static_cast<std::uint64_t>(setup_timeout_.count());
            // Drain accepts and any authoritative cancellation first. Only the host ends the
            // room. Let the terminal drain flush the notice before closing any individual edge.
            if (pumped && host && elapsed >= budget && lobby_->snapshot().phase == net::LobbyPhase::starting)
                pumped = lobby_->expire_skirmish_load(skirmish_loaded_);
            if (lobby_->snapshot().phase == net::LobbyPhase::closed && lobby_->notice()
                && lobby_->notice()->reason == net::LobbyReason::load_timeout) {
                const auto& names = lobby_->notice()->message;
                const auto message = lan_load_timeout_message(names, !skirmish_loaded_);
                { const std::lock_guard lock(mutex_); view_.peer_name = names; }
                return DriverResult::failure(diagnostic("EAWR-NET-0306", message));
            }
            flush_lobby_closes();
            if (lobby_->snapshot().phase == net::LobbyPhase::staging || lobby_->snapshot().phase == net::LobbyPhase::closed) {
                io_->monitor.reset(); gate_.reset(); lobby_stream_ = nullptr;
                const auto reason = lobby_->notice() ? lobby_->notice()->reason : net::LobbyReason::setup_failed;
                const auto message = reason == net::LobbyReason::kicked ? "TEXT_INTERNET_PLAYER_KICKED"
                    : reason == net::LobbyReason::host_closed ? "The host left while the battle was loading."
                    : lobby_->notice() && !lobby_->notice()->message.empty() ? lobby_->notice()->message
                    : "The room ended before Start was committed.";
                return lobby_fail<bool>(reason, message);
            }
            if (!pumped) return DriverResult::failure(pumped.error());
            // Only a missing host decision needs a guest fallback. A commitment without
            // the matching Start is still incomplete. Leave time for the host notice in flight.
            constexpr std::uint64_t notice_grace_ms = 15'000;
            if (!host && elapsed >= budget + notice_grace_ms && !lobby_->result_ready()) {
                const auto name = seat_name(0);
                { const std::lock_guard lock(mutex_); view_.peer_name = name; }
                return DriverResult::failure(diagnostic("EAWR-NET-0306", "The host " + name + " did not confirm the battle start in time."));
            }
            if (!view().host && !lobby_setup_accepted_ && lobby_->setup_phase() == net::SetupPhase::reviewing_offer) {
                auto accepted = lobby_->accept_setup(); if (!accepted) return DriverResult::failure(accepted.error());
                lobby_setup_accepted_ = true;
            }
            if (lobby_->snapshot().phase != net::LobbyPhase::committed || !context.advance_allowed)
                return DriverResult::success(false);
            // Validated host commitment freezes native formation immediately;
            // the independent TLS roster push need not have reached this guest.
            if (!lobby_room_committed_) {
                auto committed = io_->transport.tcp->commit_room();
                if (!committed) return DriverResult::failure(committed.error());
                lobby_room_committed_ = true;
            }
            // The host commits on its own readiness, which does not prove this guest holds every peer's tick-zero
            // summary yet. Wait for the local barrier (bounded by the setup timeout); never take the result early (#3929).
            if (!lobby_->result_ready()) return DriverResult::success(false);
            auto ready = lobby_->take_result(); if (!ready) return DriverResult::failure(ready.error());
            lobby_result_ = std::make_shared<net::LobbyResult>(std::move(ready).value());
            io_->room_lifetime = lobby_result_; io_->application_stream = lobby_stream_;
            io_->transport.start_match();
            { const std::lock_guard lock(mutex_); view_.phase = LanPhase::running; view_.input_delay = monitor_delay_; }
            attach_stage_observer();
            attach_chat(context, now);
            if (setup.departure_policy) core_session().enable_departures([this](sim::SeatCommandKey key) {
                const auto* bound = static_cast<const LiveAdapter&>(core_session().active_adapter()).binding(key.seat);
                if (!bound) return fail<Bytes>("Unbound departure seat.");
                return net::encode_tactical_input(key, *bound, {{}, tactical::QuitPayload{}});
            });
        }
        if (!runtime_ && !lobby_result_) {
            // Adapter creation can occur in this pump, so refresh its context in the provider.
            if (context.advance_allowed && accepted_ && setup_session_->phase() == net::SetupPhase::reviewing_offer) {
                auto accepted = setup_session_->accept();
                if (!accepted) { set_failure(accepted.error()); return DriverResult::failure(accepted.error()); }
            }
            auto pumped = setup_session_->pump(now);
            if (!pumped) { set_failure(pumped.error()); return DriverResult::failure(pumped.error()); }
            // In a direct match the host cannot distinguish human review from a guest
            // still building its scene. The guest owns the clock from its Accept handoff
            // and sends the existing typed setup refusal to the host on expiry.
            if (!view().host && accepted_) {
                if (!skirmish_load_started_) skirmish_load_started_ = now;
                if (now >= *skirmish_load_started_ && now - *skirmish_load_started_ >= static_cast<std::uint64_t>(setup_timeout_.count())
                    && setup_session_->phase() != net::SetupPhase::ready)
                    return DriverResult::failure(setup_session_->expire_load().error());
            }
            if (io_->transport.credential_error) {
                const auto error = *io_->transport.credential_error; refuse_credentials(error);
                return DriverResult::failure(error);
            }
            // A guest acknowledges its credentials before it accepts, on the same ordered stream. When every guest has accepted
            // and an acknowledgement still does not count, none will come: refuse now, not at the setup timeout.
            if (view().host && default_credentials_ && retained_offer_.recovery.reconnect && !credential_state_->delivered()) {
                bool accepted = true;
                for (net::PeerIndex peer = 1; peer < io_->transport.peer_count(); ++peer) accepted = accepted && setup_session_->accepted(peer);
                if (accepted) {
                    const auto error = diagnostic("EAWR-NET-1024", "Invalid reconnect credential acknowledgement.");
                    refuse_credentials(error);
                    return DriverResult::failure(error);
                }
            }
            if (setup_session_->phase() != net::SetupPhase::ready || !context.advance_allowed) return DriverResult::success({});
            {
                const std::lock_guard lock(mutex_);
                if (abort_requested_) return DriverResult::success(false);
                auto ready = setup_session_->take_result();
                if (!ready) return DriverResult::failure(ready.error());
                runtime_.emplace(std::move(ready).value());
                if (setup_result().offer().input_delay != monitor_delay_)
                    return fail<bool>("Monitor delay differs from the ready session.");
                io_->transport.start_match();
                view_.phase = LanPhase::running; view_.input_delay = monitor_delay_;
            }
            attach_stage_observer();
            attach_chat(context, now);
            if (setup.departure_policy) core_session().enable_departures([this](sim::SeatCommandKey key) {
                const auto* bound = static_cast<const LiveAdapter&>(core_session().active_adapter()).binding(key.seat);
                if (!bound) return fail<Bytes>("Unbound departure seat.");
                return net::encode_tactical_input(key, *bound, {{}, tactical::QuitPayload{}});
            });
        }

        return std::nullopt;
}

} // namespace eawr::presentation::godot_backend::lan_detail
