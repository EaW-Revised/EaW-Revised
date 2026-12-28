#include "lan_match_internal.hpp"
#include <string_view>

namespace eawr::presentation::godot_backend::lan_detail {

DriverResult TcpLanMatch::drive_session(const tactical::TacticalSetup& setup, platform::LiveStepContext& context, std::uint64_t now) {
        auto& session = core_session();
        // Close presentation admission before synchronous replay can begin.
        { const std::lock_guard lock(mutex_);
          if (session.resyncing()) { view_.phase = LanPhase::resyncing; view_.recovery = LanRecovery::resyncing; }
          else if (session.reconnect_status().phase != net::ReconnectPhase::playing)
              { view_.phase = LanPhase::reconnecting; view_.recovery = LanRecovery::held; }
          else if (io_->monitor->frozen()) view_.recovery = LanRecovery::desync; }
        diagnostics_->view(view());
        gate_.advance_allowed = context.advance_allowed && adapter_->control_due(now);
        auto pumped = session.pump(now);
        if (!pumped) {
            if (online_options_ && pumped.error().code == net::mesh_errors::left) mesh_left_text_ = removed_seat_text(session);
            if (pumped.error().code.starts_with("EAWR-NET-102")) refuse_credentials(pumped.error());
            else set_failure(pumped.error());
            return DriverResult::failure(pumped.error());
        }
        // Chat (#9181): queued presentation posts leave, the catch-up retry runs, the window's snapshot refreshes. Out of sim.
        if (chat_) { chat_refresh(context); chat_->pump(now); }
        // Say once which input-delay mode this match runs, then every agreed change and every vote that outlived its deadline.
        if (const auto delay = session.input_delay(); delay != logged_delay_) {
            diagnostics_->emit(logged_delay_ == 0 ? "timing-mode" : "input-delay-change", session.adaptive_timing_enabled() ? "adaptive" : "fixed",
                diagnostics_->seat, "delay=" + std::to_string(delay));
            logged_delay_ = delay;
        }
        if (const auto deferrals = session.timing_deferrals(); deferrals != logged_deferrals_) {
            diagnostics_->emit("timing-agreement-deferred", "keeping-delay", diagnostics_->seat,
                "delay=" + std::to_string(session.input_delay()) + " deferrals=" + std::to_string(deferrals));
            logged_deferrals_ = deferrals;
        }
        // Core detection occurs inside pump. Arm before the next native poll,
        // with the agreed incident epoch; pair failures remain N4 decision evidence.
        if (auto armed = arm_mesh_repair(session); !armed) {
            set_failure(armed.error()); return DriverResult::failure(armed.error());
        }
        if (online_options_) for (const auto& result : session.mesh_results()) {
            if (result.kind != net::MeshIncidentResult::Kind::departure) continue;
            for (net::PeerIndex peer = 0; peer < net::max_match_seats; ++peer) if (result.removed & net::mesh_seat(peer)) {
                if (auto retired = retire_mesh_seat(peer); !retired) {
                    set_failure(retired.error()); return DriverResult::failure(retired.error());
                }
            }
        }
        if (const auto status = session.reconnect_status(); status.phase == net::ReconnectPhase::proving
            || status.phase == net::ReconnectPhase::playing) {
            // Prefix restoration made these immutable future batches admissible.
            // Their bytes stayed charged against the same recovery receive budget.
            while (!retained_rejoin_frames_.empty()) {
                io_->transport.pending.push_front(std::move(retained_rejoin_frames_.back()));
                retained_rejoin_frames_.pop_back();
            }
        }
        if (&session.active_adapter() != adapter_ || adapter_->staging) {
            auto* published = const_cast<LiveAdapter*>(dynamic_cast<const LiveAdapter*>(&session.active_adapter()));
            if (!published) return fail<bool>("Published recovery adapter has the wrong mode.");
            auto activated = activate_adapter(*published); if (!activated) return DriverResult::failure(activated.error());
        }
        if (pumped.value().completed) adapter_->completed_at(now);
        const auto& completeness = session.waiting_for();
        const auto wait_kind = session.wait_kind(gate_.advance_allowed, pumped.value().completed.has_value());
        const bool waiting = wait_kind != net::SessionWaitKind::none;
        const auto missing = completeness && !completeness->peers.empty() ? completeness->peers : io_->monitor->waiting_for_peers();
        if (diagnostics_->stall(waiting, now, missing)) input_progress("stall-start");
        diagnostics_->ledger.observe(now, waiting, missing.empty() ? 0 : missing.front(),
            waiting ? static_cast<presentation::ui::NetWaitKind>(wait_kind) : presentation::ui::NetWaitKind::batch);
        if (!waiting) waiting_since_.reset();
        else {
            if (!waiting_since_) waiting_since_ = now;
            if (completeness && !completeness->peers.empty()) waiting_since_ = std::min(*waiting_since_, completeness->since_ms);
        }
        {
            const std::lock_guard lock(mutex_);
            view_.peer_confirmed_tick = io_->monitor->peer_confirmed_tick();
            if (view_.peer_confirmed_tick) view_.peer_confirmed_tick = adapter_->world_boundary(*view_.peer_confirmed_tick);
            if (view_.clock_paused != adapter_->clock.paused && adapter_->clock.actor)
                diagnostics_->emit("pause-applied", "agreed", diagnostics_->seat, std::string("state=") + (adapter_->clock.paused ? "paused" : "running")
                    + " session_tick=" + std::to_string(adapter_->clock.changed_at) + " actor_seat=" + std::to_string(adapter_->clock.actor->value));
            for (const auto& [seat, dropped] : adapter_->orders_dropped)
                if (adapter_->drops_logged.insert(seat).second)
                    diagnostics_->emit("orders-dropped", "seat-share", diagnostics_->seat, "actor_seat=" + std::to_string(seat.value)
                        + " count=" + std::to_string(dropped) + " session_tick=" + std::to_string(adapter_->clock.completed));
            view_.clock_paused = adapter_->clock.paused;
            view_.session_tick = adapter_->clock.completed; view_.world_tick = context.completed_tick();
            view_.pause_actor = adapter_->clock.actor; view_.pause_change_tick = adapter_->clock.changed_at;
            const auto seat_name = [&](sim::SeatId actor) {
                const auto& seats = setup_result().offer().seats;
                const auto at = std::find_if(seats.begin(), seats.end(), [&](const auto& seat) { return seat.seat == actor; });
                // The actor's own peer decides the label; a lobby row below overrides it with the chosen name.
                std::string name = at == seats.end() ? "Player" : at->peer == view_.seat ? "You" : "Player " + std::to_string(at->peer + 1);
                if (lobby_ && at != seats.end()) for (const auto& row : lobby_->snapshot().seats)
                    if (row.peer == at->peer) name = row.selection.name;
                return name;
            };
            if (view_.pause_actor) view_.pause_name = seat_name(*view_.pause_actor);
            // #5355: the shared speed's last changer, for every peer's notice.
            if (adapter_->options_actor && (view_.options_actor != adapter_->options_actor
                    || view_.options_change_tick != adapter_->options_changed_at)) {
                view_.options_actor = adapter_->options_actor; view_.options_change_tick = adapter_->options_changed_at;
                view_.options_name = seat_name(*adapter_->options_actor);
                diagnostics_->emit("speed-applied", "agreed", diagnostics_->seat, "step=" + std::to_string(view_.options.tactical_speed)
                    + " session_tick=" + std::to_string(adapter_->options_changed_at) + " actor_seat=" + std::to_string(adapter_->options_actor->value));
            }
            if (pumped.value().completed) {
                // Only the pause notice is owned here; other input feedback (a cancelled reservation) must survive.
                static constexpr std::string_view refused = "Pause repeated too quickly; try again in a second. Resume is always available.";
                static constexpr std::string_view waiting_text = "Waiting for the shared pause control.";
                // The agreed pause (or resume) is the answer to the request; so is any pause input of ours that changed nothing.
                const auto own_seat = setup_result().offer().seats[view_.seat].seat;
                if (view_.input_feedback == waiting_text && adapter_->pause_answered(own_seat)) view_.input_feedback.clear();
                if (adapter_->clock_refused && *adapter_->clock_refused == own_seat)
                    view_.input_feedback = refused;
                else if (view_.input_feedback == refused) view_.input_feedback.clear();
                for (auto& [seat, reason] : adapter_->console_refused)
                    if (seat == own_seat) console_refusals_.push_back(std::move(reason));
                adapter_->console_refused.clear();
            }
            view_.link_stats.reset();
            view_.net_peers.clear();
            view_.net_input_delay = session.input_delay();
            view_.net_lead_ticks = session.next_seal() > adapter_->completed_tick() ? session.next_seal() - adapter_->completed_tick() : 0;
            const auto self = lobby_stream_ ? lobby_stream_->self() : io_->transport.self();
            view_.net_local_tick_ms = diagnostics_->input_tick_ms(self, adapter_->completed_tick(), now);
            view_.net_poll_gap_ms = session.max_poll_gap_ms();
            view_.net_tick_ms = 1000.0 / static_cast<double>(presentation::ui::speed_step_rates[
                std::min<std::size_t>(view_.options.tactical_speed, presentation::ui::speed_step_rates.size() - 1)]);
            // The ledger scan is bounded but the driver polls far more often than the overlay redraws.
            if (!net_stall_at_ || now < *net_stall_at_ || now - *net_stall_at_ >= 100) {
                view_.net_stall = diagnostics_->ledger.snapshot(now);
                net_stall_at_ = now;
            }
            for (net::PeerIndex peer = 0; peer < setup_result().offer().seats.size(); ++peer)
                if (peer != self) {
                    const auto native = lobby_result_ ? lobby_result_->snapshot().seats[peer].peer : peer;
                    const auto stats = io_->transport.link_stats(native);
                    if (stats && (!view_.link_stats || stats->smoothed_rtt > view_.link_stats->smoothed_rtt)) view_.link_stats = stats;
                    constexpr double per_ms = 1.0 / 1000.0;
                    const auto route = io_->transport.tcp ? net_route_of(io_->transport.tcp->pair(native)) : presentation::ui::NetRouteInfo{};
                    diagnostics_->route(peer, route, stats ? stats->loss_pct : 0.0);
                    view_.net_peers.push_back(stats
                        ? presentation::ui::NetPeerLink{peer, true, static_cast<double>(stats->smoothed_rtt.count()) * per_ms,
                                                        static_cast<double>(stats->jitter.count()) * per_ms, stats->loss_pct, route.route, route.lossy}
                        : presentation::ui::NetPeerLink{peer, false, 0.0, 0.0, 0.0, route.route, route.lossy});
                    auto& projected = view_.net_peers.back();
                    projected.input_tick_ms = diagnostics_->input_tick_ms(peer, session.received_through(peer), now);
                    LanDiagnostics::receipts(projected, session, peer);
                }
            {
                // Per-seat roster for the in-match strip: names/choices from the room lobby, link state from the loop above.
                const auto& offered = setup_result().offer().seats;
                view_.roster.clear();
                for (net::PeerIndex peer = 0; peer < offered.size(); ++peer) {
                    LanRosterSeat row;
                    row.player = offered[peer].player;
                    row.local = peer == view_.seat;
                    row.departed = std::find(departed_seats_.begin(), departed_seats_.end(), offered[peer].seat) != departed_seats_.end();
                    if (lobby_) for (const auto& lobby_row : lobby_->snapshot().seats)
                        if (lobby_row.peer == offered[peer].peer) {
                            row.name = lobby_row.selection.name; row.faction = lobby_row.selection.faction;
                            row.colour = lobby_row.selection.colour; row.team = lobby_row.selection.team;
                        }
                    for (const auto& link : view_.net_peers)
                        if (link.peer == peer && link.measured) row.rtt_ms = link.rtt_ms;
                    view_.roster.push_back(std::move(row));
                }
            }
            if (view_.phase != LanPhase::ended) {
                view_.message.clear(); view_.diagnostic_code.clear();
                const auto reconnect = session.reconnect_status();
                view_.reconnect_enabled = session.reconnect_available();
                view_.rejoin_enabled = session.reconnect_available() && reconnect.phase == net::ReconnectPhase::held;
                if (reconnect.epoch) { view_.recovery_epoch = reconnect.epoch; view_.reconnect_seat = reconnect.peer; }
                view_.phase = session.resyncing() ? LanPhase::resyncing
                    : reconnect.phase != net::ReconnectPhase::playing ? LanPhase::reconnecting : LanPhase::running;
                view_.grace_ms = retained_offer_.recovery.grace_ms;
                view_.progress_timeout_ms = retained_offer_.recovery.progress_timeout_ms;
                view_.hard_cap_ms = retained_offer_.recovery.hard_cap_ms;
                view_.resync_timeout_ms = retained_offer_.recovery.resync_timeout_ms;
                view_.grace_remaining_ms = session.reconnect_grace_remaining_ms();
                const auto previous_recovery = view_.recovery;
                if (session.resyncing()) view_.recovery = LanRecovery::resyncing;
                else if (io_->monitor->frozen()) view_.recovery = LanRecovery::desync;
                else switch (reconnect.phase) {
                case net::ReconnectPhase::agreeing:
                case net::ReconnectPhase::held: view_.recovery = LanRecovery::held; break;
                case net::ReconnectPhase::catching_up: view_.recovery = LanRecovery::catching_up; break;
                case net::ReconnectPhase::proving: view_.recovery = LanRecovery::proving; break;
                case net::ReconnectPhase::playing:
                    view_.recovery = previous_recovery == LanRecovery::held || previous_recovery == LanRecovery::catching_up
                        || previous_recovery == LanRecovery::proving || previous_recovery == LanRecovery::resyncing
                        || previous_recovery == LanRecovery::desync || previous_recovery == LanRecovery::recovered
                        ? LanRecovery::recovered : LanRecovery::none;
                    break;
                }
                if (online_options_ && session.mesh_running()) {
                    view_.phase = LanPhase::reconnecting; view_.recovery = LanRecovery::held;
                    view_.recovery_epoch = session.mesh_incident_id(); view_.rejoin_enabled = false;
                    view_.message = mesh_repair_message();
                }
                if (io_->monitor->report()) capture_diagnostic(*io_->monitor->report());
                else if (io_->monitor->recovered_report()) capture_diagnostic(*io_->monitor->recovered_report());
                if (reconnect.phase == net::ReconnectPhase::playing) repair_notice_.reset();
                if (repair_notice_) {
                    view_.diagnostic_code = repair_notice_->code;
                    view_.message.clear(); // Curated recovery text; raw transport details stay local.
                }
                else if (session.reconnect_notice()) {
                    if (session.reconnect_notice()->code != net::reconnect_errors::unavailable) view_.diagnostic_code = session.reconnect_notice()->code;
                    if (session.reconnect_notice()->code == net::reconnect_errors::unavailable)
                        view_.reconnect_warning = "Reconnect is unavailable for this match. Play can continue.";
                }
            }
            if (online_options_) {
                const auto& results = session.mesh_results();
                while (mesh_seen_ < results.size()) append_mesh_notice(results[mesh_seen_++], now);
                view_.mesh_notice = mesh_notices_.text(now);
            }
            view_.service_notice.clear();
            if (view_.phase != LanPhase::ended) {
                if (const auto endpoint = online_endpoint_.lock()) {
                    const auto notice_now = std::chrono::steady_clock::now();
                    const auto status = endpoint->status();
                    const auto renewal_failure = endpoint->renewal_failure();
                    if (renewal_failure.first != last_renewal_failure_) {
                        if (renewal_failure.first) diagnostics_->emit("relay-renewal-failure", renewal_failure.second, diagnostics_->seat,
                            "failure_count=" + std::to_string(renewal_failure.first));
                        last_renewal_failure_ = renewal_failure.first;
                    }
                    const auto lease_error = status ? std::string{} : status.error().code;
                    if (lease_error != last_lease_error_) {
                        if (!lease_error.empty()) diagnostics_->emit("relay-lease-failure", lease_error, diagnostics_->seat);
                        last_lease_error_ = lease_error;
                    }
                    // The room lease is renewed by any attached member; only its end is visible here.
                    net::GnsSessionLease lease; lease.ends = lease.hard_ends = endpoint->lease().expires;
                    view_.service_notice = online_lease_notice(lease, notice_now, status ? "" : status.error().code);
                    const auto credentials = online_credential_notice(endpoint->turn_credentials(), online_paired_at_, notice_now);
                    if (!credentials.empty()) view_.service_notice += (view_.service_notice.empty() ? "" : "\n") + credentials;
                }
                if (online_options_ && adapter_) {
                    const auto length = match_length_notice(adapter_->completed_tick(), retained_offer_.final_tick_count);
                    if (!length.empty()) view_.service_notice += (view_.service_notice.empty() ? "" : "\n") + length;
                }
            }
            if (view_.phase == LanPhase::running && waiting_since_ && now > *waiting_since_ && now - *waiting_since_ > 3000) {
                // MP-33: completeness wait is a UI message, never a pause or elapsed sim time.
                view_.recovery = LanRecovery::waiting;
                view_.message = view_.human_owners.size() > 2 || view_.human_owners[0] == view_.human_owners[1]
                    ? "Waiting for human seats..." : "Waiting for " + view_.peer_name + "...";
            }
            if (io_->monitor->frozen() && !session.resyncing() && !retained_options_.resync) {
                view_.phase = LanPhase::ended; view_.reason = LanReason::desync; view_.recovery = LanRecovery::failed;
                if (const auto& report = io_->monitor->report()) { capture_diagnostic(*report); }
            }
        }
        for (const auto& event : pumped.value().departure_events) {
            constexpr std::array departure_reasons{"quit", "disconnect", "timeout", "pair-loss"};
            const auto reason_index = static_cast<std::size_t>(event.reason);
            diagnostics_->emit("departure-applied", reason_index < departure_reasons.size() ? departure_reasons[reason_index] : "unknown",
                diagnostic_peer(event.key.seat), "command_tick=" + std::to_string(event.key.tick));
            if (online_options_) for (net::PeerIndex peer = 0; peer < setup_result().offer().seats.size(); ++peer)
                if (setup_result().offer().seats[peer].seat == event.key.seat) {
                    if (auto retired = retire_mesh_seat(peer); !retired) {
                        set_failure(retired.error()); return DriverResult::failure(retired.error());
                    }
                }
            { const std::lock_guard lock(mutex_);
              if (std::find(departed_seats_.begin(), departed_seats_.end(), event.key.seat) == departed_seats_.end())
                  departed_seats_.push_back(event.key.seat); }
            for (net::PeerIndex peer = 0; peer < setup_result().offer().seats.size(); ++peer)
                if (setup_result().offer().seats[peer].seat == event.key.seat) chat_departed(peer);
            const auto* bound = adapter_->binding(event.key.seat);
            if (!bound) continue;
            net::DepartureOutcome departure{event, bound->player, bound->player, net::DepartureState::continues};
            if (context.departures) for (const auto& control : context.departures())
                if (control.player == bound->player && control.tick == event.key.tick) {
                    departure.controller = control.controller;
                    departure.state = control.basic_ai ? net::DepartureState::continues_with_ai : net::DepartureState::continues;
                }
            if (const auto& outcome = context.snapshot()->outcome(); outcome && outcome->condition == tactical::VictoryCondition::intentional_quit) {
                const auto local = std::find_if(setup.players.begin(), setup.players.end(),
                    [&](const auto& player) { return player.player_id == local_player(); });
                departure.state = local != setup.players.end() && local->team_id == outcome->winner_team
                    ? net::DepartureState::won_by_departure : net::DepartureState::match_ended;
            }
            const std::lock_guard lock(mutex_); view_.departure = departure;
            if (event.key.seat == setup_result().offer().seats[lobby_stream_ ? lobby_stream_->self() : io_->transport.self()].seat) {
                view_.phase = LanPhase::ended; view_.reason = LanReason::peer_left;
                view_.message = "You left the match.";
            }
        }
        if (adapter_->advanced && context.snapshot()->outcome()) {
            const auto& outcome = *context.snapshot()->outcome();
            { const std::lock_guard lock(mutex_);
              if (context.completed_tick() >= outcome.end_tick) view_.phase = LanPhase::ended;
              const auto local = std::find_if(setup.players.begin(), setup.players.end(),
                  [&](const auto& player) { return player.player_id == local_player_unlocked(); });
              view_.victory = local != setup.players.end() && local->team_id == outcome.winner_team;
              if (outcome.condition == tactical::VictoryCondition::intentional_quit) {
                  view_.reason = LanReason::peer_left;
                  view_.message = *view_.victory ? "Victory - opponent left." : "Defeat - you left the match.";
              }
            }
            if (context.completed_tick() >= outcome.end_tick) {
                auto ended = io_->monitor->finish(context.canonical_state(), context.state_hash());
                if (!ended) { set_failure(ended.error()); return DriverResult::failure(ended.error()); }
            }
        }
        if (view().phase == LanPhase::ended) {
            erase_credentials();
            auto closed = pump_close();
            if (!closed) return DriverResult::failure(closed.error());
        }
        return DriverResult::success(std::exchange(adapter_->advanced, false));
}

} // namespace eawr::presentation::godot_backend::lan_detail
