#include "lan_match_internal.hpp"
#include "galactic_lan_match.hpp"
#include "galactic_lobby_backend.hpp"
#include "eawr/net/galactic_adapter.hpp"
#include "eawr/core/ascii.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/text.hpp"
#include <array>

namespace eawr::presentation::godot_backend::lan_detail {

namespace {
std::uint32_t admitted_seats(const net::LobbySnapshot& snapshot) {
    std::uint32_t active{};
    for (const auto& seat : snapshot.seats) active |= 1U << seat.peer;
    return active;
}
}

bool TcpLanMatch::lobby_enabled() const  { return static_cast<bool>(lobby_builder_); }

void TcpLanMatch::configure_skirmish_content(std::function<core::Result<core::PreparedContentIdentity>()> builder) {
    if (admission_content_ || admission_content_job_.valid()) return;
    admission_content_builder_ = builder;
    auto work = std::make_shared<std::packaged_task<core::Result<core::PreparedContentIdentity>()>>(std::move(builder));
    admission_content_job_ = work->get_future();
    drain_workers().start(std::function<void()>([work] { (*work)(); }));
}

void TcpLanMatch::configure_lobby(std::string name, std::uint32_t colour, std::vector<skirmish::SetupMap> maps, LanLobbyBuilder builder)  {
        // This staging slice has no recovery provisioning; preserve explicit caller policies for typed refusal.
        if (default_credentials_) set_recovery_policy({});
        lobby_name_ = net::sanitize_lobby_text(name, name.size()); lobby_colour_ = colour; lobby_maps_ = std::move(maps); lobby_builder_ = std::move(builder);
    }

void TcpLanMatch::set_lobby_autofire(bool autofire) { lobby_autofire_ = autofire; }

bool TcpLanMatch::identity_pending(const net::LobbySelection& choice) const {
    return choice.name != lobby_name_ || choice.autofire != lobby_autofire_;
}

bool TcpLanMatch::lobby_select(net::LobbySelection selection)  {
        if (!lobby_mutable()) return false;
        selection.autofire = lobby_autofire_;
        selection.name = net::sanitize_lobby_text(selection.name, selection.name.size());
        const auto local = std::find_if(lobby_->snapshot().seats.begin(), lobby_->snapshot().seats.end(), [&](const auto& seat) { return seat.peer == io_->transport.self(); });
        if (local != lobby_->snapshot().seats.end() && selection.slot != local->selection.slot && galactic_room()) {
            // GC: a seat's faction and side follow the faction row it picks.
            auto options = net::decode_galactic_lobby_game(lobby_->snapshot().game); if (!options) return false;
            const auto side = net::galactic_lobby_side(options.value(), selection.slot);
            const auto row = std::find_if(options.value().rows.begin(), options.value().rows.end(), [&](const auto& value) { return value.player == selection.slot; });
            if (row == options.value().rows.end()) return false;
            // A row that is not planned for a player has no side yet (#6134): the host plans it when the seat takes it and sets the side.
            selection.faction = row->faction; selection.team = side ? *side : 0; selection.colour = 0;
        } else if (local != lobby_->snapshot().seats.end() && selection.slot != local->selection.slot) {
            auto options = decode_lan_lobby_game(lobby_->snapshot()); if (!options) return false;
            if (lan_seat_kind(options.value(), selection.slot) != LanSeatKind::open) return false;
            const auto* map = lobby_map(*options.value().map);
            if (!map) return false;
            skirmish::SetupSelection defaults; defaults.map = *options.value().map; defaults.slots = *options.value().slots;
            if (!append_lan_ai_row(defaults, *map, selection.slot, skirmish::multiplayer_colour_count, true)) return false;
            const auto row = std::find_if(defaults.slots.begin(), defaults.slots.end(), [&](const auto& value) { return value.slot == selection.slot; });
            selection.faction = row->faction; selection.team = row->team; selection.colour = row->colour_index.value_or(row->slot - 1);
        }
        if (local != lobby_->snapshot().seats.end() && selection.name == local->selection.name && selection.name != lobby_name_) selection.name = lobby_name_;
        const auto requested_name = selection.name;
        auto applied = lobby_->request(net::LobbyAction::select, lobby_->snapshot().revision, std::move(selection));
        if (applied) lobby_name_ = requested_name;
        return lobby_feedback(std::move(applied));
    }

bool TcpLanMatch::lobby_assign(net::PeerIndex peer, net::LobbySelection selection)  {
        // AB-45: the host moves a seat, never its owner's preference.
        if (lobby_) for (const auto& seat : lobby_->snapshot().seats)
            if (seat.peer == peer) selection.autofire = seat.selection.autofire;
        return lobby_mutable() && lobby_feedback(lobby_->assign(peer, selection, selection.slot, lobby_->snapshot().revision));
    }

bool TcpLanMatch::lobby_game(const skirmish::FixtureOptions& options)  {
        if (!lobby_mutable() || !view().host || galactic_room()) return false; // a GC room edits through lobby_galactic_game
        auto configured = options;
        auto encoded = encode_lan_lobby_game(configured, input_delay_);
        if (!encoded) return lobby_feedback(core::Result<void>::failure(encoded.error()));
        auto assignments = lobby_->snapshot().seats;
        for (auto& seat : assignments) {
            const auto row = std::find_if(options.slots->begin(), options.slots->end(), [&](const auto& slot) { return slot.slot == seat.selection.slot; });
            // #4041: a row holding a human (host or guest) keeps its control; the host removes a guest with the kick action.
            if (row == options.slots->end() || !row->human)
                return lobby_feedback(lobby_fail<void>(net::LobbyReason::invalid_choice, "A slot held by a human cannot be switched to AI, Closed or Open; kick the player first."));
            seat.selection.faction = row->faction; seat.selection.team = row->team;
            seat.selection.colour = row->colour_index.value_or(row->slot - 1); seat.player = row->slot;
        }
        return lobby_feedback(lobby_->configure_game(std::move(encoded).value(), std::move(assignments), lobby_->snapshot().revision));
    }

bool TcpLanMatch::lobby_ready(bool ready)  {
        if (!lobby_mutable()) return false;
        const auto current = lobby_state();
        if (!current) return false;
        if (ready && current->identity_pending) return lobby_feedback(lobby_fail<void>(net::LobbyReason::not_ready, "TEXT_WAITING"));
        if (current->saved_game_restored) return true; // the host counts this guest as ready
        if (!ready) return lobby_feedback(lobby_->request(net::LobbyAction::unready, lobby_->snapshot().revision));
        if (auto valid = validate_lobby(lobby_->snapshot(), true); !valid) return lobby_feedback(std::move(valid));
        // GC has nothing to prepare at Ready: the offer is built from the frozen revision at Start.
        if (!galactic_room()) {
            // Skirmish: the Ready signal goes out now; the match setup is prepared on a worker meanwhile and gates
            // Start (the host's offer and every guest's own expected offer wait for it), never the Ready itself.
            // A click after a failed prepare tries the same choices again.
            prepare_failed_game_.reset();
            if (auto prepared = ensure_lobby_prepare(lobby_->snapshot()); !prepared) return lobby_feedback(std::move(prepared));
        }
        return lobby_feedback(lobby_->request(net::LobbyAction::ready, lobby_->snapshot().revision));
    }

void TcpLanMatch::adopt_lobby_prepare() {
        if (!preparing_.valid() || preparing_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        auto prepared = preparing_.get();
        const bool abandoned = std::exchange(prepare_abandoned_, false);
        if (prepared) {
            // A result for choices that changed meanwhile is dropped by the staging check in pump_lobby.
            prepared_setup_ = std::move(prepared).value(); prepared_game_ = preparing_game_;
            return;
        }
        if (abandoned) return; // A ready seat starts its own prepare on the next pump.
        prepare_failed_game_ = preparing_game_;
        prepare_failure_ = "Could not prepare the match setup: " + prepared.error().message;
        if (!lobby_) return;
        // The failure belongs to these choices only; Ready for them is withdrawn with the reason, so Start never
        // waits on (or runs with) a seat that cannot build the match.
        const auto& snapshot = lobby_->snapshot();
        const auto local = std::find_if(snapshot.seats.begin(), snapshot.seats.end(), [&](const auto& seat) { return seat.peer == lobby_self_; });
        auto options = decode_lan_lobby_game(snapshot);
        auto canonical = options ? encode_lan_lobby_game(options.value()) : core::Result<net::LobbyGame>::failure(options.error());
        if (snapshot.phase == net::LobbyPhase::staging && local != snapshot.seats.end() && local->ready
            && canonical && canonical.value() == preparing_game_)
            (void)lobby_->request(net::LobbyAction::unready, snapshot.revision);
        (void)lobby_feedback(lobby_fail<void>(net::LobbyReason::setup_failed, prepare_failure_));
    }

core::Result<void> TcpLanMatch::ensure_lobby_prepare(const net::LobbySnapshot& state) {
        auto options = decode_lan_lobby_game(state);
        if (!options) return core::Result<void>::failure(options.error());
        auto canonical = encode_lan_lobby_game(options.value());
        if (!canonical) return core::Result<void>::failure(canonical.error());
        if (prepared_setup_ && canonical.value() == prepared_game_) return core::Result<void>::success();
        if (prepare_failed_game_ && *prepare_failed_game_ == canonical.value())
            return lobby_fail<void>(net::LobbyReason::setup_failed, prepare_failure_);
        // One prepare at a time; a stale one finishes, is dropped, and the next pump starts the current choices.
        if (preparing_.valid()) return core::Result<void>::success();
        prepare_failed_game_.reset();
        preparing_game_ = std::move(canonical).value();
        auto work = std::make_shared<std::packaged_task<core::Result<tactical::TacticalSetup>()>>(
            [builder = lobby_builder_, selected = std::move(options).value()] { return builder(selected); });
        preparing_ = work->get_future();
        drain_workers().start(std::function<void()>([work] { (*work)(); }));
        return core::Result<void>::success();
    }

bool TcpLanMatch::lobby_chat(std::string text)  {
        return lobby_mutable() && lobby_feedback(lobby_->chat(std::move(text)));
    }

bool TcpLanMatch::lobby_kick(net::PeerIndex peer)  {
        return lobby_mutable() && lobby_feedback(lobby_->kick(peer, lobby_->snapshot().revision));
    }

void TcpLanMatch::configure_galactic(std::shared_ptr<GalacticLobbyBackend> backend) {
    galactic_ = std::move(backend);
    // #6178 follow-up: the staging checkpoint transfer reports its progress to the lobby log, one line per event.
    if (galactic_) galactic_->set_checkpoint_trace([diagnostics = diagnostics_](std::string_view event, const std::string& detail) {
        diagnostics->emit("checkpoint-transfer", event, diagnostics->seat, detail);
    });
    if (galactic_ && !galactic_->can_start()) {
        auto executor = std::make_shared<sim::InlineExecutor>();
        galactic_->set_adapter_factory([executor](const net::SetupOffer& offer, const campaign::MpAgreement& agreement)
            -> core::Result<std::unique_ptr<net::SessionAdapter>> {
            net::GalacticAdapterOptions options; options.clock_policy = net::GalacticClockPolicy::limited;
            if (!offer.seats.empty()) options.host_seat = offer.seats.front().seat;
            auto adapter = std::make_unique<net::GalacticSessionAdapter>(*agreement.session, *executor, options);
            if (agreement.resume && !agreement.resume->network_state.empty()) {
                auto restored = adapter->restore_network_state(agreement.resume->network_state);
                if (!restored) return core::Result<std::unique_ptr<net::SessionAdapter>>::failure(restored.error());
            }
            return core::Result<std::unique_ptr<net::SessionAdapter>>::success(std::move(adapter));
        });
    }
}

bool TcpLanMatch::set_galactic_game(net::GalacticLobbyOptions options) {
        // The room's mode is fixed when it opens: only before the lobby exists, and only with content to check it against.
        if (lobby_ || !galactic_ || !net::encode_galactic_lobby_game(options)) return false;
        const auto human = std::find_if(options.rows.begin(), options.rows.end(), [](const auto& row) { return row.human; });
        if (human == options.rows.end()) return false;
        galactic_pick_ = options.campaign;
        galactic_host_game_ = std::move(options);
        return true;
    }

bool TcpLanMatch::lobby_galactic_game(const net::GalacticLobbyOptions& requested) {
        if (!lobby_mutable() || !view().host || !galactic_room() || !galactic_) return false;
        auto options = requested;
        auto assignments = lobby_->snapshot().seats;
        const auto previous = net::decode_galactic_lobby_game(lobby_->snapshot().game);
        const bool changing_campaign = previous && previous.value().campaign != options.campaign;
        if (changing_campaign) {
            // D8 (#8071): a newly chosen campaign has other factions. The host takes the first planned row; every guest keeps a row of its
            // own, claiming the next playable AI faction (the room plans it) while the human rows allow, and shares the emptiest planned
            // row (a co-op seat) only when no row is left or the campaign is a co-op one.
            const sim::galactic::MpLobbyCampaign* campaign = nullptr;
            for (const auto& candidate : galactic_->campaigns()) if (candidate.name == options.campaign) campaign = &candidate;
            if (campaign == nullptr)
                return lobby_feedback(lobby_fail<void>(net::LobbyReason::invalid_choice, "This room does not list that campaign."));
            // The room starts with the humans present, so a campaign with fewer playable factions than the room has seats is fine
            // (#8130): every guest keeps a row of its own or shares one.
            auto reseated = net::galactic_lobby_reseat(options, *campaign, lobby_->snapshot(), galactic_->dialog_rows());
            if (!reseated)
                return lobby_feedback(lobby_fail<void>(net::LobbyReason::invalid_choice, "The campaign has no row left for every player."));
            options = std::move(reseated->options);
            for (std::size_t index = 0; index < assignments.size() && index < reseated->slots.size(); ++index)
                assignments[index].selection.slot = reseated->slots[index];
        }
        auto encoded = net::encode_galactic_lobby_game(options);
        if (!encoded) return lobby_feedback(core::Result<void>::failure(encoded.error()));
        for (auto& seat : assignments) {
            const auto side = net::galactic_lobby_side(options, seat.selection.slot);
            const auto row = std::find_if(options.rows.begin(), options.rows.end(), [&](const auto& value) { return value.player == seat.selection.slot; });
            // A row holding a human keeps its control; the host removes a guest with the kick action.
            if (!side || row == options.rows.end())
                return lobby_feedback(lobby_fail<void>(net::LobbyReason::invalid_choice, "A faction held by a player cannot be switched to AI; kick the player first."));
            seat.selection.faction = row->faction; seat.selection.team = *side; seat.selection.colour = 0; seat.player = row->player;
        }
        // Validate the whole proposed revision against the installed campaign catalog.
        auto proposed = lobby_->snapshot();
        proposed.game = encoded.value(); proposed.seats = assignments;
        if (auto valid = net::validate_galactic_lobby(proposed, false, galactic_->campaigns(), galactic_->dialog_rows()); !valid)
            return lobby_feedback(std::move(valid));
        const bool configured = lobby_feedback(lobby_->configure_game(std::move(encoded).value(), std::move(assignments), lobby_->snapshot().revision));
        if (configured) galactic_pick_ = options.campaign;
        return configured;
    }

bool TcpLanMatch::lobby_galactic_checkpoint(const net::GalacticLobbyOptions& options,
    const std::vector<net::SetupSeat>& bindings) {
    if (!lobby_mutable() || !view().host || !galactic_room() || !galactic_) return false;
    for (const auto& seat : lobby_->snapshot().seats) {
        if (seat.peer == lobby_->snapshot().host) continue;
        const auto found = mod_review_edges_.find(seat.peer);
        if (found == mod_review_edges_.end() || found->second != room_edge(seat.peer))
            return lobby_feedback(lobby_fail<void>(net::LobbyReason::not_ready, "Waiting for players to review the host's mods."));
    }
    auto encoded = net::encode_galactic_lobby_game(options);
    if (!encoded) return lobby_feedback(core::Result<void>::failure(encoded.error()));
    auto assignments = lobby_->snapshot().seats;
    if (bindings.size() != assignments.size()) return false;
    for (std::size_t i = 0; i < assignments.size(); ++i) {
        const auto& binding = bindings[i];
        const auto side = net::galactic_lobby_side(options, binding.player);
        const auto row = std::find_if(options.rows.begin(), options.rows.end(),
            [&](const auto& value) { return value.player == binding.player; });
        if (binding.peer != i || !side || row == options.rows.end()) return false;
        auto& seat = assignments[i];
        seat.player = binding.player; seat.selection.slot = binding.player;
        seat.selection.faction = row->faction; seat.selection.team = *side;
    }
    // Another game than the one the players accepted, also when its settings happen to equal the room's.
    return lobby_feedback(lobby_->configure_game(std::move(encoded).value(), std::move(assignments), lobby_->snapshot().revision,
        net::LobbyReadyEffect::reset));
}

bool TcpLanMatch::galactic_room() const {
        if (lobby_) return net::lobby_game_mode(lobby_->snapshot().game) == net::LobbyGameMode::galactic;
        return galactic_host_game_.has_value();
    }

std::optional<GalacticLobbyStart> TcpLanMatch::galactic_start() const { return galactic_start_; }

void TcpLanMatch::lobby_leave()  {
        if (!lobby_mutable()) return;
        (void)(view().host ? lobby_->close() : lobby_->request(net::LobbyAction::leave, lobby_->snapshot().revision));
        // One nonblocking pump flushes ordered notice/leave before cancellation.
        (void)io_->transport.tcp->poll();
    }

std::optional<LanLobbyState> TcpLanMatch::lobby_state() const  {
        if (handed_over_) return last_lobby_state_;
        if (!lobby_ || view().mod_review_pending) return {};
        LanLobbyState state; state.snapshot = lobby_->snapshot(); state.chat = lobby_->chat_history(); state.notice = lobby_->notice() ? lobby_->notice() : lobby_notice_;
        state.preparing = preparing_.valid();
        const auto local = std::find_if(state.snapshot.seats.begin(), state.snapshot.seats.end(), [&](const auto& seat) { return seat.peer == lobby_self_; });
        state.local_ready = local != state.snapshot.seats.end() && local->ready;
        state.identity_pending = local != state.snapshot.seats.end() && identity_pending(local->selection);
        const auto valid = validate_lobby(state.snapshot, true);
        if (!valid) state.ready_reason = valid.error().message;
        const bool hosting = view().host;
        // This player's Start is its acceptance (a campaign host, #8887): it has no Accept, and Start waits for the others only.
        const bool start_accepts = hosting && net::lobby_ready_rules(net::lobby_game_mode(state.snapshot.game)).host_always_ready;
        // Every PRESENT seat is linked; a room opened for more than joined starts with the humans there (#8130). Unclaimed rows stay AI.
        const bool mesh_complete = !io_->transport.tcp || io_->transport.tcp->mesh_complete(admitted_seats(state.snapshot));
        const bool all_ready = std::all_of(state.snapshot.seats.begin(), state.snapshot.seats.end(), [](const auto& seat) { return seat.ready; });
        state.connections_pending = hosting && online_options_.has_value() && !mesh_complete;
        // Who has finished checking the host's mods. The host knows every guest's acknowledgement; a guest knows its own (it is past
        // its own review here, lobby_state() is empty before) and what the host last reported for the others.
        if (galactic_room()) {
            const auto shown = view();
            state.mod_checks_known = hosting || shown.mod_review_state_known;
            for (const auto& seat : state.snapshot.seats) {
                bool done = seat.peer == state.snapshot.host || seat.peer == lobby_self_, prompt_open = false;
                if (!done && hosting && io_->transport.tcp) {
                    const auto found = mod_review_edges_.find(seat.peer);
                    done = found != mod_review_edges_.end() && found->second == room_edge(seat.peer);
                    const auto prompt = mod_prompt_edges_.find(seat.peer);
                    prompt_open = !done && prompt != mod_prompt_edges_.end() && prompt->second == room_edge(seat.peer);
                } else if (!done) {
                    done = std::find(shown.mod_review_done_peers.begin(), shown.mod_review_done_peers.end(), seat.peer)
                        != shown.mod_review_done_peers.end();
                }
                state.mod_checks.push_back({seat.peer, done, prompt_open});
            }
        }
        if (!hosting && galactic_room() && galactic_ && galactic_->checkpoint_view()) {
            const auto progress = galactic_->checkpoint_progress();
            state.saved_game_restored = progress.restored && !progress.refusal && valid;
            if (state.saved_game_restored) state.ready_reason = "The saved game is restored. Waiting for the host to start it.";
        }
        state.start_reason = state.ready_reason;
        // #6468: the host's mod digests are still being computed and its refresh has not gone out yet; Start waits for it.
        const bool refresh_owed = hosting && host_mod_refresh_owed_;
        if (state.start_reason.empty() && refresh_owed) {
            state.start_reason = "Checking mod files. Start waits until the other players have the host's final mod list.";
            const std::lock_guard lock(host_mod_status_mutex_);   // #8914: say how far it is, and when it is stuck
            if (!host_mod_refresh_status_.empty()) state.start_reason += " " + host_mod_refresh_status_;
        }
        // GC: Start needs the galactic lockstep driver (GCMP-03) to install its adapter; until then Start stays off with a reason.
        const bool match_startable = net::lobby_game_mode(state.snapshot.game) != net::LobbyGameMode::galactic || (galactic_ && galactic_->can_start());
        if (state.start_reason.empty() && !match_startable)
            state.start_reason = "Starting a campaign match needs the galactic lockstep driver, which this build does not have yet.";
        else if (state.start_reason.empty() && state.connections_pending) {
            state.start_reason = lobby_connections_waiting;
        }
        else if (state.start_reason.empty() && start_accepts && state.snapshot.seats.size() < 2) state.start_reason = "Waiting for another player to join.";
        else if (state.start_reason.empty() && !all_ready) state.start_reason = start_accepts
            ? "Waiting for every other player to accept the current setup." : "Waiting for every player to accept the current setup.";
        const bool start_pending = lobby_->start_pending();
        state.start_preparing = hosting && start_pending;
        state.prepare_status = galactic_prepare_status();
        if (start_pending && state.start_reason.empty())
            state.start_reason = galactic_room() ? "The campaign is being prepared; the room is locked until it is done or cancelled."
                : "The match is being prepared; the room is locked until it is done or cancelled.";
        state.ready_enabled = !start_accepts && !state.saved_game_restored && !state.identity_pending && local != state.snapshot.seats.end() && !start_pending
            && state.snapshot.phase == net::LobbyPhase::staging && (state.local_ready || valid);
        // An online room starts only complete: every seat present and every pair verified (docs/net-online-npeer.md, section 3).
        state.start_enabled = hosting && state.snapshot.seats.size() >= 2 && state.snapshot.phase == net::LobbyPhase::staging
            && !start_pending && valid && match_startable && !refresh_owed
            && mesh_complete && all_ready;
        return state;
    }

void TcpLanMatch::send_mod_review_state(net::MessageTransport& transport, const net::LobbySnapshot& snapshot) {
    std::vector<std::uint8_t> frame{net::lobby_mod_review_state_kind, static_cast<std::uint8_t>(0)};
    std::size_t count = 0;
    for (const auto& seat : snapshot.seats) {
        if (seat.peer > 0xFEU || count >= 0xFFU) continue;
        const auto found = mod_review_edges_.find(seat.peer);
        const bool done = seat.peer == snapshot.host || (found != mod_review_edges_.end() && found->second == room_edge(seat.peer));
        frame.push_back(static_cast<std::uint8_t>(seat.peer)); frame.push_back(done ? 1U : 0U); ++count;
    }
    frame[1] = static_cast<std::uint8_t>(count);
    for (const auto& seat : snapshot.seats) {
        if (seat.peer == snapshot.host || transport.link(seat.peer) != net::LinkState::open) continue;
        const auto edge = room_edge(seat.peer);
        const auto sent = mod_review_state_sent_.find(seat.peer);
        if (sent != mod_review_state_sent_.end() && sent->second.first == edge && sent->second.second == frame) continue;
        if (transport.send(seat.peer, frame)) mod_review_state_sent_[seat.peer] = {edge, frame};
    }
    for (auto it = mod_review_state_sent_.begin(); it != mod_review_state_sent_.end();) {
        const bool held = std::any_of(snapshot.seats.begin(), snapshot.seats.end(), [&](const auto& seat) { return seat.peer == it->first; });
        it = held ? std::next(it) : mod_review_state_sent_.erase(it);
    }
}

void TcpLanMatch::accept_mod_review() {
    if (!view().mod_review_pending || !io_->transport.tcp) return;
    const std::array<std::uint8_t, 1> frame{net::lobby_mod_review_ack_kind};
    if (auto sent = io_->transport.send(0, frame); !sent) {
        { const std::lock_guard lock(mutex_); view_.mod_review_pending = false; view_.host_mod_description.clear(); }
        set_failure(sent.error()); return;
    }
    const std::lock_guard lock(mutex_);
    view_.mod_review_pending = false;
    view_.host_mod_description.clear();
}

void TcpLanMatch::report_mod_prompt(const bool open) {
    if (!view().mod_review_pending || !io_->transport.tcp || mod_prompt_reported_ == open) return;
    // Display only: a failed send is tried again on the next call; the review itself never depends on it.
    const std::array<std::uint8_t, 2> frame{net::lobby_mod_prompt_kind, static_cast<std::uint8_t>(open ? 1 : 0)};
    if (io_->transport.send(0, frame)) mod_prompt_reported_ = open;
}

bool TcpLanMatch::refresh_host_mod_description(std::vector<std::uint8_t> description) {
    if (!view().host || !galactic_ || !galactic_host_game_ || !net::valid_lobby_mod_description(description)) return false;
    // Before the room opens, the new bytes simply open it; afterwards they go to the guests as a refresh (staging only).
    if (!lobby_) { galactic_->set_mounted_mods(std::move(description)); host_mod_refresh_owed_ = false; return true; }
    const bool sent = static_cast<bool>(lobby_->refresh_mounted_mods(std::move(description)));
    if (sent) host_mod_refresh_owed_ = false;
    return sent;
}

void TcpLanMatch::expect_host_mod_refresh(const bool expected) { host_mod_refresh_owed_ = expected; }

void TcpLanMatch::set_host_mod_refresh_status(std::string status) {
    const std::lock_guard lock(host_mod_status_mutex_);
    host_mod_refresh_status_ = std::move(status);
}

bool TcpLanMatch::lobby_mutable() const { return !handed_over_ && view().phase != LanPhase::ended && lobby_ && io_->transport.tcp; }

void TcpLanMatch::flush_lobby_closes() {
        if (io_->transport.tcp) for (const auto peer : closing_peers_) {
            // A room mesh has no per-peer stream to close: the host frees the seat in the room, which closes its pairs.
            if (io_->transport.tcp->mesh()) { if (const auto room = online_endpoint_.lock(); room && view().host) (void)room->release(peer); }
            else (void)io_->transport.tcp->close_peer(peer);
        }
        closing_peers_.clear();
    }

// #7533: what the lobby shows in red also goes to the log with its code. A refusal that repeats every pump is written once per room revision.
void TcpLanMatch::log_lobby_refusal(const core::Diagnostic& diagnostic, const std::uint64_t revision, std::string& logged) {
        auto key = std::to_string(revision) + ' ' + diagnostic.code + ' ' + diagnostic.message;
        if (key == logged) return;
        logged = std::move(key);
        const auto detail = lobby_refusal_log_detail(diagnostic);
        diagnostics_->emit("lobby-refused", diagnostic.code, diagnostics_->seat,
            "revision=" + std::to_string(revision) + (detail.empty() ? "" : " " + detail));
    }

bool TcpLanMatch::lobby_feedback(core::Result<void> result) {
        if (!result && lobby_) {
            log_lobby_refusal(result.error(), lobby_->snapshot().revision, logged_refusal_);
            const auto reason = lan_lobby_reason(result.error());
            lobby_notice_ = net::LobbyNotice{lobby_->snapshot().room, lobby_->snapshot().revision, reason, result.error().message};
        }
        return static_cast<bool>(result);
    }

core::Result<void> TcpLanMatch::validate_galactic_lobby(const net::LobbySnapshot& state, bool starting) const {
        if (!galactic_) return lobby_fail<void>(net::LobbyReason::invalid_choice, "This build has no campaign content for this Galactic Conquest room.");
        for (const auto& seat : state.seats) {
            // A restored campaign skips guest Ready. Never accept a frozen admission default in its place.
            if (starting && seat.peer == lobby_self_ && seat.selection.autofire != lobby_autofire_)
                return lobby_fail<void>(net::LobbyReason::not_ready, "Waiting for the room to confirm the autofire setting.");
            if (seat.selection.name.size() > presentation::ui::lan_name_max)
                return lobby_fail<void>(net::LobbyReason::invalid_choice, "Invalid or duplicate player choice.");
        }
        return galactic_->validate(state, starting);
    }

core::Result<void> TcpLanMatch::validate_lobby(const net::LobbySnapshot& state, bool starting) const {
        // Recheck the directory's host build at Ready and immediately before
        // freeze. GNS also verifies the actual peer identity on every connection.
        if (online_options_ && !online_host_build_.empty()) {
            auto compatible = net::validate_online_build(online_host_build_, online_options_->build_identity);
            if (!compatible) return compatible;
        }
        if (net::lobby_game_mode(state.game) == net::LobbyGameMode::galactic) return validate_galactic_lobby(state, starting);
        auto options = decode_lan_lobby_game(state);
        if (!options) return core::Result<void>::failure(options.error());
        const auto* map = lobby_map(state.game.map);
        if (!map || !map->unavailable.empty()) return core::Result<void>::failure(net::lobby_missing_map_diagnostic(state.game.map));
        // WSS-17/18 gate Ready/Start, not intermediate edits or staging snapshots.
        if (auto slots = skirmish::validate_setup_slots(*options.value().slots, map->metadata, false, starting); !slots)
            return lobby_fail<void>(net::LobbyReason::invalid_choice, slots.error().message);
        auto planned_state = state; planned_state.seats.clear();
        auto planned = decode_lan_lobby_game(planned_state);
        if (!planned) return core::Result<void>::failure(planned.error());
        const auto owner_rows = skirmish::setup_row_count(*map, false);
        for (const auto& row : *planned.value().slots) if (row.slot > owner_rows)
            return lobby_fail<void>(net::LobbyReason::invalid_choice, "An owner row is outside the loaded map capacity.");
        for (const auto slot : planned.value().open_slots) if (slot > owner_rows)
            return lobby_fail<void>(net::LobbyReason::invalid_choice, "An Open row is outside the loaded map capacity.");
        std::set<std::uint32_t> colours;
        for (const auto& slot : *options.value().slots) {
            const auto colour = slot.colour_index.value_or(slot.slot - 1);
            if (colour >= skirmish::multiplayer_colour_count || !colours.insert(colour).second)
                return lobby_fail<void>(net::LobbyReason::invalid_choice, "Choose distinct colours from the authored multiplayer palette.");
        }
        std::set<std::string> names;
        std::set<sim::tactical::PlayerId> human_rows;
        for (const auto& seat : state.seats) {
            std::string name = seat.selection.name;
            for (auto& c : name) c = static_cast<char>(core::ascii_lower(static_cast<unsigned char>(c)));
            if (name.empty() || name.size() > presentation::ui::lan_name_max || !names.insert(name).second
                || seat.selection.colour >= skirmish::multiplayer_colour_count || seat.selection.slot == 0 || std::none_of(options.value().slots->begin(), options.value().slots->end(), [&](const auto& row) { return row.slot == seat.selection.slot; }))
                return lobby_fail<void>(net::LobbyReason::invalid_choice, "Invalid or duplicate player choice.");
            if (lan_seat_kind(planned.value(), seat.selection.slot) != LanSeatKind::open
                && lan_seat_kind(planned.value(), seat.selection.slot) != LanSeatKind::human)
                return lobby_fail<void>(net::LobbyReason::invalid_choice, "This owner row is reserved for AI by the host.");
            // Defense in depth: the host roster already limits its planned human rows.
            if (!human_rows.insert(seat.selection.slot).second)
                return lobby_fail<void>(net::LobbyReason::invalid_choice, "Each human needs a separate owner row.");
            if (human_rows.size() > sim::max_match_human_sides)
                return lobby_fail<void>(net::LobbyReason::invalid_choice, "Too many human owner rows.");
            const auto team = std::find_if(map->teams.begin(), map->teams.end(), [&](const auto& value) { return value.team == seat.selection.team; });
            // Loaded station candidates contain only canonical playable catalog factions.
            if (team == map->teams.end() || std::none_of(team->factions.begin(), team->factions.end(),
                    [&](const auto& faction) { return core::iequals(faction, seat.selection.faction); }))
                return lobby_fail<void>(net::LobbyReason::invalid_choice,
                    "Project limit: this map has no starting station for " + seat.selection.faction + " on this team.");
            if (starting && seat.player != seat.selection.slot) return lobby_fail<void>(net::LobbyReason::invalid_choice, "Owner assignment is not committed.");
        }
        if (starting && view().host && (online_options_ || (io_->transport.tcp && io_->transport.tcp->staging_capacity()))) for (const auto& seat : state.seats) {
            if (seat.peer == state.host) continue;
            const auto edge = known_edges_.find(seat.peer);
            if (edge == known_edges_.end() || edge->second != room_edge(seat.peer))
                return lobby_fail<void>(net::LobbyReason::invalid_choice, "Start raced a player replacement. Wait for the player list and accept again.");
        }
        if (starting) {
            skirmish::SetupSelection selected; selected.map = *options.value().map; selected.slots = *options.value().slots; selected.match = options.value().match;
            auto built = validated_lan_options(selected, lobby_maps_);
            if (!built) return lobby_fail<void>(net::LobbyReason::invalid_choice, built.error().message);
        }
        return core::Result<void>::success();
    }

void TcpLanMatch::clear_mesh_repair_material() {
        mesh_repair_auth_.reset(); mesh_material_revision_.reset(); mesh_retired_ = 0;
        if (io_->transport.tcp) io_->transport.tcp->learn_room_id({}); // a cancelled attempt's room ID goes with its keys
        credential_state_->clear();
    }

bool TcpLanMatch::current_mesh_credentials(const net::Received& frame) {
        if (!lobby_) return true;
        const auto revision = lobby_->snapshot().revision;
        if (frame.frame.front() == net::lan_credentials_kind && frame.from == 0 && io_->transport.self() != 0) {
            // Host snapshots and credentials share one ordered pair stream. The
            // preceding Ready snapshot supplies this frozen attempt's revision.
            if (mesh_material_revision_ && *mesh_material_revision_ != revision) clear_mesh_repair_material();
            mesh_material_revision_ = revision;
        } else if (frame.frame.front() == net::lan_credentials_ack_kind && io_->transport.self() == 0) {
            if (mesh_material_revision_ && lobby_->snapshot().phase == net::LobbyPhase::staging
                && *mesh_material_revision_ != revision) clear_mesh_repair_material();
            // A new Start requires every guest's fresh Ready on this same ordered
            // stream, so an old attempt's ACK cannot overtake that Ready barrier.
            if (!mesh_material_revision_) return false; // Late ACK from an already cancelled attempt.
        }
        return true;
    }

core::Result<void> TcpLanMatch::provision_mesh_repair(const net::SetupOffer& offer, std::uint64_t revision) {
        const bool galactic = offer.domain == net::galactic_setup_domain;
        if (!galactic && (!online_options_ || offer.seats.size() < 3)) return core::Result<void>::success();
        if (mesh_material_revision_ && *mesh_material_revision_ != revision) clear_mesh_repair_material();
        std::vector<net::PeerIndex> native_peers;
        if (galactic && lobby_) for (const auto& seat : lobby_->snapshot().seats) native_peers.push_back(seat.peer);
        // Online the host hands the members the room ID with their keys: a member who joined by room code needs it to reattach.
        const auto room = io_->transport.tcp ? io_->transport.tcp->room_id() : std::string{};
        auto keys = galactic ? credential_state_->provide_galactic_recovery(offer, io_->transport, native_peers, room)
            : credential_state_->provide_mesh_repair(offer, io_->transport, room);
        if (!keys) return core::Result<void>::failure(keys.error());
        auto encoded = net::encode_setup_offer(offer);
        if (!encoded) return core::Result<void>::failure(encoded.error());
        net::TcpRejoinAuth auth;
        auth.match_identity = core::sha256(encoded.value()); auth.seat_tokens = std::move(keys).value();
        if (io_->transport.tcp && !credential_state_->room_id().empty()) io_->transport.tcp->learn_room_id(credential_state_->room_id());
        mesh_repair_auth_ = std::move(auth); mesh_material_revision_ = revision;
        return core::Result<void>::success();
    }

net::LobbyHooks TcpLanMatch::lobby_hooks() {
        net::LobbyHooks hooks;
        // A guest cannot accept before loading. The host can collect accepts while its scene
        // loads, but its own load still gates Start below. The outer lobby always pumps.
        hooks.setup_pump_ready = [this] { return galactic_room() || (gate_.monitor && (skirmish_loaded_ || view().host)); };
        if (!galactic_host_game_) hooks.admission_content = admission_content_;
        hooks.setup_difference = [this](std::string summary) {
            diagnostics_->emit("offer-compare", "refused", io_->transport.self(), summary);
            const std::lock_guard lock(mutex_); view_.setup_difference = std::move(summary);
        };
        hooks.preparation_inputs = [this](const net::LobbySnapshot& state, const std::vector<net::SetupSeat>& seats)
            -> core::Result<std::vector<sim::IdentityDomain>> {
            if (net::lobby_game_mode(state.game) != net::LobbyGameMode::galactic)
                return core::Result<std::vector<sim::IdentityDomain>>::success({});
            if (!galactic_) return lobby_fail<std::vector<sim::IdentityDomain>>(net::LobbyReason::setup_failed, "Campaign content is unavailable.");
            auto inputs = galactic_->preparation_inputs(state, seats);
            if (!inputs || inputs.value().empty()) return inputs; // Checkpoint Start keeps all existing offer checks.
            if (recovery_policy_.reconnect || recovery_policy_.resync)
                return lobby_fail<std::vector<sim::IdentityDomain>>(net::LobbyReason::recovery_unavailable, "Recovery provisioning for staging is unavailable.");
            if (state.host != io_->transport.self() && state.start_attempt != net::LobbyDigest{})
                core::gc_load::trace.begin("mp_guest", true);
            return inputs;
        };
        hooks.preparation_names = [this](const net::LobbySnapshot& state, const std::vector<net::SetupSeat>& seats)
            -> core::Result<std::vector<net::LobbyPreparedName>> {
            if (!galactic_ || net::lobby_game_mode(state.game) != net::LobbyGameMode::galactic)
                return core::Result<std::vector<net::LobbyPreparedName>>::success({});
            return galactic_->preparation_names(state, seats);
        };
        hooks.accept_preparation_names = [this](const net::LobbySnapshot& state, const std::vector<net::LobbyPreparedName>& names)
            -> core::Result<void> {
            if (!galactic_ || net::lobby_game_mode(state.game) != net::LobbyGameMode::galactic) return core::Result<void>::success();
            return galactic_->accept_preparation_names(state, names);
        };
        hooks.preparation_domains = [this](const net::SetupOffer& offer) {
            return galactic_->preparation_domains(offer);
        };
        hooks.preparation_mounts = [this](const net::LobbySnapshot& snapshot, const net::SetupOffer* offer) {
            return galactic_->preparation_mounts(snapshot, offer);
        };
        hooks.discard_preparation = [this] { if (galactic_) galactic_->abandon_prepare(); };
        if (galactic_ && galactic_host_game_) hooks.mounted_mods = galactic_->mounted_mods();
        hooks.bind_setup_seats = [this](const auto& snapshot, const auto& ordinary) {
            return galactic_ && net::lobby_game_mode(snapshot.game) == net::LobbyGameMode::galactic
                ? galactic_->bind_setup_seats(snapshot, ordinary)
                : core::Result<std::vector<net::SetupSeat>>::success(ordinary);
        };
        hooks.application_frame = [this](auto& transport, const auto& snapshot, const auto& frame, auto now) {
            if (!frame.frame.empty() && frame.frame.front() == net::lobby_mod_review_state_kind) {
                // The host's report of who has finished checking its mods; display only (a malformed one is ignored).
                if (!view().host && frame.from == snapshot.host && frame.frame.size() >= 2
                    && frame.frame.size() == 2U + 2U * static_cast<std::size_t>(frame.frame[1])) {
                    std::vector<net::PeerIndex> done;
                    for (std::size_t i = 0; i < frame.frame[1]; ++i)
                        if (frame.frame[3U + 2U * i] != 0) done.push_back(frame.frame[2U + 2U * i]);
                    const std::lock_guard lock(mutex_);
                    view_.mod_review_done_peers = std::move(done); view_.mod_review_state_known = true;
                }
                return true;
            }
            if (frame.frame.size() == 1 && frame.frame.front() == net::lobby_mod_review_ack_kind) {
                if (view().host && net::lobby_game_mode(snapshot.game) == net::LobbyGameMode::galactic
                    && frame.from != snapshot.host && std::any_of(snapshot.seats.begin(), snapshot.seats.end(),
                        [&](const auto& seat) { return seat.peer == frame.from; }))
                    if (const auto edge = room_edge(frame.from); edge != 0) { mod_review_edges_[frame.from] = edge; mod_prompt_edges_.erase(frame.from); }
                return true;
            }
            if (!frame.frame.empty() && frame.frame.front() == net::lobby_mod_prompt_kind) {
                // #9009: a guest's mod prompt opened or closed; display only (a malformed one is ignored).
                if (view().host && net::lobby_game_mode(snapshot.game) == net::LobbyGameMode::galactic && frame.from != snapshot.host
                    && frame.frame.size() == 2 && frame.frame[1] <= 1 && std::any_of(snapshot.seats.begin(), snapshot.seats.end(),
                        [&](const auto& seat) { return seat.peer == frame.from; })) {
                    const auto edge = room_edge(frame.from);
                    if (frame.frame[1] == 1 && edge != 0) mod_prompt_edges_[frame.from] = edge;
                    else mod_prompt_edges_.erase(frame.from);
                }
                return true;
            }
            if (!galactic_ || !net::GalacticCheckpointTransfer::handles(frame.frame)) return false;
            if (net::lobby_game_mode(snapshot.game) == net::LobbyGameMode::galactic && snapshot.phase == net::LobbyPhase::staging)
                galactic_->receive_transfer(transport, snapshot, frame, now);
            log_checkpoint_transfer();
            return true;
        };
        hooks.application_pump = [this](auto& transport, const auto& snapshot, auto now) {
            if (!galactic_ || net::lobby_game_mode(snapshot.game) != net::LobbyGameMode::galactic
                || snapshot.phase != net::LobbyPhase::staging) return false;
            if (view().host) send_mod_review_state(transport, snapshot);
            if (view().host) for (const auto& seat : snapshot.seats) {
                if (seat.peer == snapshot.host) continue;
                const auto found = mod_review_edges_.find(seat.peer);
                if (found == mod_review_edges_.end() || found->second != room_edge(seat.peer)) {
                    // The transfer waits for every guest's mod review: say so once per guest and reason, not every frame. The host
                    // knows of an open prompt; without one the guest still hashes, compares or loads, and its message is what is missing.
                    const auto prompt = mod_prompt_edges_.find(seat.peer);
                    const bool prompt_open = prompt != mod_prompt_edges_.end() && prompt->second == room_edge(seat.peer);
                    if (transfer_blocked_peer_ != static_cast<std::int64_t>(seat.peer) || transfer_blocked_prompt_ != prompt_open) {
                        transfer_blocked_peer_ = seat.peer; transfer_blocked_prompt_ = prompt_open;
                        diagnostics_->emit("checkpoint-transfer", "blocked-mod-review", transport.self(),
                            "now=" + std::to_string(now) + " peer=" + std::to_string(seat.peer)
                            + (found == mod_review_edges_.end() ? " ack=missing" : " ack=stale-edge")
                            + (prompt_open ? " waiting_for=prompt-answer" : " waiting_for=guest-message"));
                    }
                    return false;
                }
            }
            if (transfer_blocked_peer_ >= 0) {
                diagnostics_->emit("checkpoint-transfer", "unblocked", transport.self(), "now=" + std::to_string(now));
                transfer_blocked_peer_ = -1;
            }
            galactic_->pump_transfer(transport, snapshot, now);
            log_checkpoint_transfer();
            const auto epoch = galactic_->selection_epoch();
            const bool changed = epoch != galactic_selection_epoch_;
            galactic_selection_epoch_ = epoch;
            return changed;
        };
        hooks.acceptance_settled = [this](const net::LobbySnapshot& state) {
            return galactic_ && net::lobby_game_mode(state.game) == net::LobbyGameMode::galactic && galactic_->checkpoint_settled();
        };
        hooks.validate = [this](const net::LobbySnapshot& state, bool starting) { return validate_lobby(state, starting); };
        // #6134, D8 (#8071): a guest who picks a free playable faction (or is seated on one when it joins) takes its row with it, up
        // to the human side ceiling. A seat that leaves gives its row back to the AI when nobody else holds it. Not while a saved
        // game is selected: that room's rows belong to the save.
        hooks.follow_choice = [this](const net::LobbySnapshot& before, net::LobbySnapshot& candidate, net::PeerIndex peer) {
            if (!galactic_ || galactic_->checkpoint_view()) return core::Result<void>::success();
            return net::follow_galactic_choice(before, candidate, peer, galactic_->campaigns(), galactic_->dialog_rows());
        };
        hooks.follow_departure = [this](const net::LobbySnapshot& before, net::LobbySnapshot& after, net::PeerIndex peer) {
            if (!galactic_ || galactic_->checkpoint_view()) return;
            net::follow_galactic_departure(before, after, peer, galactic_->campaigns());
        };
        hooks.offer = [this](const net::LobbySnapshot& state, const std::vector<net::SetupSeat>& seats) -> core::Result<net::SetupOffer> {
            if (net::lobby_game_mode(state.game) == net::LobbyGameMode::galactic) {
                // GC: seal the roster from the agreed choices and local content, and publish the galactic-campaign-v1 offer.
                if (!galactic_) return lobby_fail<net::SetupOffer>(net::LobbyReason::setup_failed, "This build has no campaign content for this room.");
                // The derivation runs on a worker thread; the room keeps pumping and answers "pending" until it is done (#6045).
                auto built = GalacticLobbyBackend::offer_async(galactic_, state, seats);
                if (!built) return built;
                // The host's offer, or the guest's own derivation of the same choices: equal digests mean the peers agree.
                diagnostics_->emit("campaign-start", "offer", io_->transport.self(),
                    galactic_->start_summary(built.value(), state.host == io_->transport.self()));
                if (recovery_policy_.reconnect || recovery_policy_.resync) return lobby_fail<net::SetupOffer>(net::LobbyReason::recovery_unavailable, "Recovery provisioning for staging is unavailable.");
                // Concurrent preparation exchanges only claims here. Credentials are still provisioned from the
                // final offer by configure_session, after unanimous claims and before setup can send Start.
                if (state.start_attempt != net::LobbyDigest{}) return built;
                if (auto provisioned = provision_mesh_repair(built.value(), state.frozen_revision); !provisioned)
                    return core::Result<net::SetupOffer>::failure(provisioned.error());
                return built;
            }
            // Re-read effective inputs before this exact revision freezes. Workshop updates during staging
            // must produce the named layer refusal too, rather than the later byte-for-byte offer refusal.
            if (admission_content_builder_ && (admission_recheck_revision_ != state.frozen_revision || admission_recheck_job_.valid())) {
                if (admission_recheck_revision_ != state.frozen_revision || !admission_recheck_job_.valid()) {
                    auto work = std::make_shared<std::packaged_task<core::Result<core::PreparedContentIdentity>()>>(admission_content_builder_);
                    admission_recheck_job_ = work->get_future();
                    admission_recheck_revision_ = state.frozen_revision;
                    drain_workers().start(std::function<void()>([work] { (*work)(); }));
                }
                if (admission_recheck_job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                    return core::Result<net::SetupOffer>::failure(net::start_pending_diagnostic("Checking mod content before Start."));
                auto current = admission_recheck_job_.get();
                admission_recheck_revision_ = 0;
                if (!current) return core::Result<net::SetupOffer>::failure(current.error());
                if (!state.content) return lobby_fail<net::SetupOffer>(net::LobbyReason::setup_failed, "Room content identity is unavailable.");
                if (auto valid = net::validate_lobby_content(*state.content, current.value()); !valid)
                    return core::Result<net::SetupOffer>::failure(valid.error());
                admission_recheck_revision_ = state.frozen_revision;
            }
            std::uint64_t delay{};
            auto selected = decode_lan_lobby_game(state, &delay);
            auto canonical = selected ? encode_lan_lobby_game(selected.value()) : core::Result<net::LobbyGame>::failure(selected.error());
            // The default LAN lobby does not provision confidential recovery. Existing legacy setup retains that path.
            if (recovery_policy_.reconnect || recovery_policy_.resync) return lobby_fail<net::SetupOffer>(net::LobbyReason::recovery_unavailable, "Recovery provisioning for staging is unavailable.");
            // Ready went out before this seat's setup was prepared. Start (the host's offer, and each guest's own
            // expected offer before it accepts) waits here, pumping, until the prepare for the frozen choices is done.
            adopt_lobby_prepare();
            if (canonical && !(prepared_setup_ && canonical.value() == prepared_game_)) {
                if (auto prepared = ensure_lobby_prepare(state); !prepared) return core::Result<net::SetupOffer>::failure(prepared.error());
                if (preparing_.valid()) return core::Result<net::SetupOffer>::failure(net::start_pending_diagnostic("Preparing the match setup."));
            }
            if (!prepared_setup_ || !prepared_setup_->match_identity || !canonical || canonical.value() != prepared_game_) return lobby_fail<net::SetupOffer>(net::LobbyReason::setup_failed, "Current staging choices have not been prepared.");
            auto bytes = net::encode_skirmish_setup(*prepared_setup_); if (!bytes) return core::Result<net::SetupOffer>::failure(bytes.error());
            net::SetupOffer offer; offer.setup = std::move(bytes).value(); offer.seed = prepared_setup_->seed;
            offer.identity = {std::string(core::build_identity()), *prepared_setup_->match_identity}; offer.seats = seats; offer.input_delay = delay;
            if (auto provisioned = provision_mesh_repair(offer, state.frozen_revision); !provisioned)
                return core::Result<net::SetupOffer>::failure(provisioned.error());
            return core::Result<net::SetupOffer>::success(std::move(offer));
        };
        hooks.setup = [this](net::MessageTransport& stream, const net::LobbySnapshot& staged) -> core::Result<net::LobbySetupContext> {
            if (io_->transport.tcp) io_->transport.tcp->stop_checkpoint();
            // Start before the frozen-offer derivation inside this pump, not after it returns to the UI.
            if (!view().host && net::lobby_game_mode(staged.game) == net::LobbyGameMode::galactic
                && staged.start_attempt == net::LobbyDigest{})
                core::gc_load::trace.begin("mp_guest", true);
            lobby_stream_ = &stream;
            net::LobbySetupContext context; context.options.auto_accept = false; context.options.auto_start = false;
            context.options.timeout_ms = static_cast<std::uint64_t>(setup_timeout_.count()); context.options.session.keep_admission_tick_open = true;
            // Three or more seats share one room mesh: a lost pair is decided by one seat, not by each end (N4). A galactic match of two
            // has it as well: the host holds the game for the guest and decides (#11358).
            const bool galactic_room = net::lobby_game_mode(staged.game) == net::LobbyGameMode::galactic;
            if (online_options_ && (staged.seats.size() >= 3 || (galactic_room && staged.seats.size() == 2))) {
                // The setup
                // stream is dense (host first, roster order); the pair diagnostics belong to the transport slots.
                net::MeshIncidentOptions mesh;
                const auto slots = std::make_shared<std::vector<net::PeerIndex>>(); // a match that takes a newcomer adds a row
                for (const auto& seat : staged.seats) slots->push_back(seat.peer);
                mesh_slots_ = slots;
                mesh.relay_failed = [this, slots](net::PeerIndex dense) {
                    return dense >= slots->size() || !io_->transport.tcp || io_->transport.tcp->pair((*slots)[dense]).relay_failed;
                };
                mesh.relay_holds = [this, slots](net::PeerIndex dense) {
                    return dense < slots->size() && io_->transport.tcp && io_->transport.tcp->seat_kept((*slots)[dense]);
                };
                mesh.relay_released = [this, slots](net::PeerIndex dense) {
                    return dense < slots->size() && io_->transport.tcp && io_->transport.tcp->seat_released((*slots)[dense]);
                };
                mesh.repair_open = [this] { return io_->transport.tcp && io_->transport.tcp->repair_open(); };
                // #12145, #12368: a removal counts only with the pair-key seals of a majority, whoever delivers it.
                mesh.seal = [this, slots](net::PeerIndex by, net::PeerIndex to, std::uint64_t incident,
                    std::span<const std::uint8_t> statement) -> std::optional<net::MeshSeal> {
                    if (!mesh_repair_auth_ || by >= slots->size() || to >= slots->size()) return std::nullopt;
                    const auto self = io_->transport.self(), other = (*slots)[by] == self ? (*slots)[to] : (*slots)[by];
                    if (((*slots)[by] != self && (*slots)[to] != self) || other == self || other >= mesh_repair_auth_->seat_tokens.size()) return std::nullopt;
                    return net::mesh_seal(mesh_repair_auth_->seat_tokens[other], mesh_repair_auth_->match_identity, by, to, incident, statement);
                };
                context.options.session.mesh = online_room_mesh(std::move(mesh), galactic_room);
                context.providers.configure_session = [this, revision = staged.frozen_revision](net::SessionOptions&, const net::SetupOffer& offer) {
                    return provision_mesh_repair(offer, revision);
                };
            }
            context.options.session.pending_input_epoch = [this] { return pending_input_epoch(); };
            configure_input_timing(context.options.session, online_options_.has_value(), net::lobby_game_mode(staged.game));
            context.options.untimed_preview_wait = true;
            if (galactic_room) {
                context.providers.configure_session = [this, revision = staged.frozen_revision](net::SessionOptions&, const net::SetupOffer& offer) {
                    return provision_mesh_repair(offer, revision);
                };
                context.providers.credentials_delivered = [this] { return credential_state_->delivered(); };
                if (galactic_) context.options.session.final_tick_count = galactic_->final_tick_count();
                auto options = net::decode_galactic_lobby_game(staged.game);
                if (!options) return core::Result<net::LobbySetupContext>::failure(options.error());
                net::DesyncOptions monitor_options;
                monitor_options.input_delay = options.value().input_delay;
                monitor_options.exchange_every = net::default_hash_exchange_every;
                monitor_options.initial_tick = galactic_ ? galactic_->initial_tick() : 0;
                if (galactic_) monitor_options.final_tick = galactic_->final_tick_count();
                context.options.session.initial_tick = monitor_options.initial_tick;
                if (galactic_) context.options.session.producer_sequences = galactic_->producer_sequences();
                io_->monitor = std::make_unique<net::DesyncMonitor>(stream, monitor_options);
                auto bound = gate_.bind(*io_->monitor);
                if (!bound) return core::Result<net::LobbySetupContext>::failure(bound.error());
                gate_.advance_allowed = false;
                context.options.session.unconfirmed_departure = net::UnconfirmedDeparture::host_continues;
                // GC: every peer derives the identities and the tick-zero session from its own content; the adapter is GCMP-03's.
                context.providers.identify = [this](const net::SetupOffer& offer) -> core::Result<sim::MatchAgreement> {
                    if (!galactic_) return lobby_fail<sim::MatchAgreement>(net::LobbyReason::setup_failed, "Local campaign content is unavailable.");
                    auto identified = while_pumping<sim::MatchAgreement>(io_->transport, [&] { return galactic_->identify(offer); });
                    diagnostics_->emit("campaign-start", identified ? "identity-ok" : "identity-refused", io_->transport.self(),
                        galactic_->start_summary(offer, io_->transport.self() == 0));
                    return identified;
                };
                context.providers.build = [this](const net::SetupOffer& offer) -> core::Result<std::unique_ptr<net::SessionAdapter>> {
                    if (!galactic_) return lobby_fail<std::unique_ptr<net::SessionAdapter>>(net::LobbyReason::setup_failed, "Local campaign content is unavailable.");
                    return while_pumping<std::unique_ptr<net::SessionAdapter>>(io_->transport, [&] { return galactic_->build(offer); });
                };
            } else {
                // Start the clock at the frozen announcement, before scene loading. The room
                // deadline replaces the setup preview timer so a refusal cannot race the notice.
                skirmish_load_started_ = lobby_clock_;
                context.providers.credentials_delivered = [this, needs_credentials = online_options_ && staged.seats.size() >= 3] {
                    return skirmish_loaded_ && (!needs_credentials || credential_state_->delivered());
                };
                context.providers.identify = [this](const net::SetupOffer&) {
                    if (!prepared_setup_ || !prepared_setup_->match_identity) return lobby_fail<sim::MatchAgreement>(net::LobbyReason::setup_failed, "Local staging match identity is unavailable.");
                    return core::Result<sim::MatchAgreement>::success({std::string(core::build_identity()), *prepared_setup_->match_identity});
                };
                context.providers.build = [this](const net::SetupOffer& offer) -> core::Result<std::unique_ptr<net::SessionAdapter>> {
                    if (!view().host) return deferred_providers_.build(offer);
                    auto adapter = std::make_unique<LiveAdapter>(*prepared_setup_, offer.seats, trace_);
                    adapter_ = adapter.get();
                    return core::Result<std::unique_ptr<net::SessionAdapter>>::success(std::move(adapter));
                };
            }
            context.providers.monitor = &gate_;
            context.providers.tick_zero_agreed = [this] { return io_->monitor && io_->monitor->setup_agreed(); };
            context.providers.tick_zero_mismatch = [this]() -> std::optional<net::TickZeroMismatch> {
                if (!io_->monitor || !io_->monitor->report()) return {};
                const auto& report = *io_->monitor->report();
                if (report.first_divergent_tick != (galactic_ ? galactic_->initial_tick() : 0)) return {};
                return net::TickZeroMismatch{report.local_hash, report.remote_hash, report.channel};
            };
            return core::Result<net::LobbySetupContext>::success(std::move(context));
        };
        hooks.remove_peer = [this](net::PeerIndex peer, net::LobbyReason) { closing_peers_.insert(peer); removed_peers_.insert(peer); };
        if (online_options_ || (io_->transport.tcp && io_->transport.tcp->staging_capacity())) {
            hooks.lock_at_start = io_->transport.tcp && io_->transport.tcp->staging_capacity();
            // A campaign's preparation is long and cancels back to staging: it freezes the roster after the preparation, before the
            // setup (which needs the staged mesh open between every pair), not at Start (#8130).
            hooks.lock_after_preparation = galactic_room();
            hooks.mesh_complete = [this]() -> core::Result<void> {
                if (io_->transport.tcp && io_->transport.tcp->mesh_complete(admitted_seats(lobby_->snapshot()))) return core::Result<void>::success();
                return lobby_fail<void>(net::LobbyReason::mesh_incomplete, "The room mesh is incomplete.");
            };
            hooks.lock_room_progress = [this]() -> core::Result<bool> {
                if (!io_->transport.tcp) return lobby_fail<bool>(net::LobbyReason::mesh_incomplete, "The room mesh is gone.");
                if (!galactic_room())
                    if (auto valid = validate_lobby(lobby_->snapshot(), true); !valid)
                        return core::Result<bool>::failure(valid.error());
                return io_->transport.tcp->lock_roster(admitted_seats(lobby_->snapshot()));
            };
        }
        return hooks;
    }

void TcpLanMatch::reset_lobby() {
        skirmish_load_started_.reset();
        skirmish_loaded_ = false;
        if (io_->transport.tcp) io_->transport.tcp->stop_checkpoint();
        gate_.reset();
        if (const auto& kept = battle_preparation()) kept->drop();
        lobby_.reset(); lobby_result_.reset(); lobby_stream_ = nullptr; prepared_setup_.reset(); prepare_failed_game_.reset(); prepare_failure_.clear();
        prepare_abandoned_ = preparing_.valid(); lobby_setup_accepted_ = false; lobby_room_committed_ = false;
        removed_peers_.clear(); known_edges_.clear(); mod_review_edges_.clear(); mod_prompt_edges_.clear(); mod_prompt_reported_ = false; transfer_blocked_peer_ = -1; mod_review_state_sent_.clear(); closing_peers_.clear(); lobby_notice_.reset(); logged_refusal_.clear(); logged_notice_.clear(); last_lobby_state_.reset(); identity_retry_at_ms_ = 0;
        galactic_host_game_.reset(); galactic_pick_.clear(); galactic_start_.reset(); galactic_flush_started_.reset(); galactic_pending_start_.reset();
        if (galactic_) galactic_->release_prepare();
    }

std::string TcpLanMatch::galactic_prepare_status() const {
    if (!galactic_ || !lobby_) return {};
    const bool host_waits = view().host && lobby_->start_pending();
    const bool guest_waits = !view().host && lobby_->setup_pending();
    if (!host_waits && !guest_waits) return {};
    const auto progress = galactic_->prepare_progress();
    const auto seconds = progress.elapsed.count() > 0 ? static_cast<std::uint64_t>(progress.elapsed.count()) : std::uint64_t{0};
    if (progress.state == GalacticLobbyBackend::PrepareProgress::State::waiting_for_earlier)
        return "Waiting for an earlier campaign preparation to finish (" + std::to_string(seconds) + " s).";
    return net::galactic_prepare_wait_text(host_waits, seconds);
}

// #6130: one line per seat when the staging checkpoint has fully arrived (host: every guest restored; guest: its own
// restore done). Times use the transfer worker's steady clock; pump_ms is its mean service interval.
void TcpLanMatch::log_checkpoint_transfer() {
    if (!galactic_) return;
    const auto progress = galactic_->checkpoint_progress();
    const bool done = view().host ? progress.agreed : progress.restored;
    if (!done || progress.refusal || progress.epoch == 0 || progress.epoch == galactic_transfer_logged_epoch_) return;
    galactic_transfer_logged_epoch_ = progress.epoch;
    const auto elapsed = progress.restored_ms >= progress.first_chunk_ms ? progress.restored_ms - progress.first_chunk_ms : 0;
    std::ostringstream detail;
    detail << "role=" << (view().host ? "host" : "guest") << " bytes=" << progress.total << " chunks=" << progress.chunks
           << " wire_ms=" << (progress.last_chunk_ms >= progress.first_chunk_ms ? progress.last_chunk_ms - progress.first_chunk_ms : 0)
           << " restore_ms=" << (view().host ? (progress.restored_ms >= progress.last_chunk_ms ? progress.restored_ms - progress.last_chunk_ms : 0)
                                              : progress.restore_wall_ms)
           << " pumps=" << progress.pumps << " pump_ms=" << (progress.pumps ? elapsed / progress.pumps : 0);
    diagnostics_->emit("checkpoint-transfer", view().host ? "agreed" : "restored", io_->transport.self(), detail.str());
    // #8912: where a guest's restore went, phase by phase (the host's own restore is logged by the lobby screen).
    if (!view().host)
        if (const auto phases = core::gc_load::trace.finish(core::build_identity()))
            diagnostics_->emit("checkpoint-transfer", "restore-phases", io_->transport.self(), *phases);
}
void TcpLanMatch::cancel_galactic_start() {
    if (!lobby_ || !view().host || !lobby_->start_pending()) return;
    (void)lobby_feedback(lobby_->cancel_start());
    galactic_pending_start_.reset();
    if (galactic_) galactic_->abandon_prepare();
}

void TcpLanMatch::finish_galactic_start(net::GalacticLobbyOptions options) {
    auto raw = io_->transport.tcp->poll();
    if (raw) { io_->transport.pending_bytes += raw->frame.size(); io_->transport.pending.push_back(std::move(*raw)); }
    last_lobby_state_ = lobby_state();
    galactic_start_ = GalacticLobbyStart{std::move(options), lobby_, galactic_};
}

// Called after every room pump: a pending Start has either been published (the derivation finished) or cancelled.
void TcpLanMatch::settle_galactic_start() {
    if (!galactic_pending_start_ || lobby_->start_pending()) return;
    auto options = std::move(*galactic_pending_start_);
    galactic_pending_start_.reset();
    if (lobby_->snapshot().phase == net::LobbyPhase::starting) { finish_galactic_start(std::move(options)); return; }
    if (galactic_) galactic_->abandon_prepare(); // cancelled by the room: the notice says why
}

void TcpLanMatch::start_galactic_lobby() {
        const auto state = lobby_state();
        if (!state || !state->start_enabled || handed_over_ || !galactic_) return;
        auto options = net::decode_galactic_lobby_game(state->snapshot.game);
        if (!options) { (void)lobby_feedback(core::Result<void>::failure(options.error())); return; }
        core::gc_load::trace.begin("mp_host", true);
        // The frozen revision builds the galactic-campaign-v1 offer in the offer hook (GalacticLobbyBackend::offer).
        auto started = lobby_->start(state->snapshot.revision);
        if (!started) {
            if (online_options_) handle_online_start_failure(started.error(),
                [this](const core::Diagnostic& error) { (void)lobby_feedback(core::Result<void>::failure(error)); },
                [this](const core::Diagnostic& error) { set_failure(error); });
            else (void)lobby_feedback(started);
            return;
        }
        if (lobby_->start_pending()) { galactic_pending_start_ = std::move(options).value(); return; } // published by settle_galactic_start
        if (lobby_->snapshot().phase != net::LobbyPhase::starting) return; // A synchronous preparation refusal returned to staging.
        finish_galactic_start(std::move(options).value());
    }

void TcpLanMatch::start_lobby() {
        if (galactic_room()) { start_galactic_lobby(); return; }
        const auto state = lobby_state();
        // The host's own setup may still be preparing: the offer hook keeps this Start pending until it is done.
        if (!state || !state->start_enabled || handed_over_) return;
        // A cancelled attempt can retry the same room revision after the files changed.
        admission_recheck_job_ = {}; admission_recheck_revision_ = 0;
        auto started = lobby_->start(state->snapshot.revision);
        if (!started) {
            if (online_options_) handle_online_start_failure(started.error(),
                [this](const core::Diagnostic& error) { (void)lobby_feedback(core::Result<void>::failure(error)); },
                [this](const core::Diagnostic& error) { set_failure(error); });
            else (void)lobby_feedback(started);
            return;
        }
        // An asynchronous content recheck has not created setup or frozen the room yet.
        // Keep staging ownership until its resumed Start publishes the actual setup.
        if (lobby_->snapshot().phase != net::LobbyPhase::starting) {
            last_lobby_state_ = lobby_state(); return;
        }
        auto raw = io_->transport.tcp->poll();
        if (raw) { io_->transport.pending_bytes += raw->frame.size(); io_->transport.pending.push_back(std::move(*raw)); }
        last_lobby_state_ = lobby_state();
        auto options = decode_lan_lobby_game(lobby_->snapshot());
        if (options) {
            if (!io_->transport.tcp->staging_capacity() || io_->transport.tcp->staging_mesh_ready())
                pending_ = std::move(options).value();
            if (online_options_) {
                // Start closes admission even when the roster is below transport
                // capacity. A return to staging restores the code in pump_lobby.
                const std::lock_guard lock(mutex_);
                view_.invitation_code.clear(); view_.invitation_consumed = true;
            }
        }
    }

void TcpLanMatch::pump_lobby(const skirmish::FixtureOptions& selected) {
        if (handed_over_ || !io_->transport.tcp || view().phase == LanPhase::ended) return;
        if (admission_content_job_.valid()) {
            if (admission_content_job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                // Keep native admission/ICE serviced while the content worker reads files.
                if (auto raw = io_->transport.poll_socket()) {
                    constexpr std::size_t limit = 8U * 1024U * 1024U;
                    if (io_->transport.pending.size() >= 256 || raw->frame.size() > limit - std::min(limit, io_->transport.pending_bytes)) {
                        set_failure(net::lobby_diagnostic(net::LobbyReason::resource_limit, "Too much room traffic while checking content.")); return;
                    }
                    io_->transport.pending_bytes += raw->frame.size(); io_->transport.pending.push_back(std::move(*raw));
                }
                return;
            }
            auto content = admission_content_job_.get();
            if (!content) { set_failure(content.error()); return; }
            admission_content_ = std::move(content).value();
        }
        if (view().mod_review_pending) {
            if (auto raw = io_->transport.poll_socket()) {
                constexpr std::size_t limit = 8U * 1024U * 1024U;
                if (io_->transport.pending.size() >= 256 || io_->transport.pending_bytes > limit
                    || raw->frame.size() > limit - io_->transport.pending_bytes) {
                    { const std::lock_guard lock(mutex_); view_.mod_review_pending = false; view_.host_mod_description.clear(); }
                    set_failure(net::lobby_diagnostic(net::LobbyReason::resource_limit, "Too much room traffic while reviewing mods."));
                    return;
                }
                io_->transport.pending_bytes += raw->frame.size(); io_->transport.pending.push_back(std::move(*raw));
            }
            // The raw socket state: frames parked for the review keep the buffered link() open until they are consumed,
            // and nothing consumes them while the prompt is up.
            if (io_->transport.tcp->link(0) == net::LinkState::closed) {
                { const std::lock_guard lock(mutex_); view_.mod_review_pending = false; view_.host_mod_description.clear(); }
                set_failure(net::lobby_diagnostic(net::LobbyReason::host_closed, "The host left while mods were being reviewed."));
            }
            return;
        }
        if (galactic_ && galactic_room() && lobby_ && lobby_->snapshot().phase == net::LobbyPhase::staging) {
            // #9795: before the worker takes frames, so a new room's first manifest is never judged by an earlier room's epochs.
            galactic_->enter_room(lobby_->snapshot().room);
            io_->transport.tcp->start_checkpoint(galactic_->checkpoint_worker());
        }
        else io_->transport.tcp->stop_checkpoint();
        if (galactic_ && galactic_room()) {
            if (const auto error = galactic_->checkpoint_worker()->failure()) { set_failure(*error); return; }
        }
        if (galactic_room()) {
            // GC provisions pair credentials on ordinary LAN and two-seat
            // online rooms too. Receive them before pumping the frozen setup.
            io_->transport.credentials = credential_state_;
            io_->transport.credential_filter = [this](const net::Received& frame) { return current_mesh_credentials(frame); };
        }
        lobby_clock_ = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        if (online_options_ && !drain_mesh_events()) return;
        sample_online_route();
        // A campaign Start prepares for a long time before its roster freezes (at setup-ready): a staged host refuses new attachments
        // meanwhile, so the freeze cannot be raced by a stray join; a cancel back to staging reopens joins (#8130).
        if (lobby_ && view().host && galactic_room() && io_->transport.tcp)
            io_->transport.tcp->hold_staging_joins(lobby_->start_pending() || lobby_->snapshot().phase == net::LobbyPhase::starting);
        if (galactic_start_) { pump_galactic_start(); return; }
        if (lobby_ && lobby_->snapshot().phase == net::LobbyPhase::starting
            && !lobby_->start_pending() && !lobby_->setup_pending()
            && (!galactic_room() || lobby_->setup_phase().has_value())
            && (view().host || io_->transport.tcp->staging_capacity())) {
            auto raw = io_->transport.tcp->poll();
            if (raw) {
                constexpr auto max_pending_bytes = 8U * 1024U * 1024U;
                if (io_->transport.pending.size() >= 256 || io_->transport.pending_bytes > max_pending_bytes
                    || raw->frame.size() > max_pending_bytes - io_->transport.pending_bytes) {
                    set_failure(net::lobby_diagnostic(net::LobbyReason::resource_limit, "Ordered setup input exceeds the staging handover budget."));
                    return;
                }
                io_->transport.pending_bytes += raw->frame.size(); io_->transport.pending.push_back(std::move(*raw));
            }
            if (io_->transport.tcp->staging_capacity()) {
                if (const auto& error = io_->transport.tcp->diagnostic()) {
                    // Freeze already closed admission: a formation failure is
                    // terminal and cannot leave a stale scene handover pending.
                    static_cast<void>(lobby_->pump(lobby_clock_));
                    pending_.reset(); set_failure(*error); return;
                }
            }
            if (view().host && !pending_ && (!io_->transport.tcp->staging_capacity() || io_->transport.tcp->staging_mesh_ready())) {
                auto options = decode_lan_lobby_game(lobby_->snapshot());
                if (!options) { set_failure(options.error()); return; }
                pending_ = std::move(options).value();
            }
            return; // No core pump or tick-zero publication before live bind.
        }
        if (!lobby_) {
            if (view().host && galactic_host_game_) {
                // GC room (GCMP-07): the host's faction row, its side and the campaign options open the room.
                auto game = net::encode_galactic_lobby_game(*galactic_host_game_);
                const auto& rows = galactic_host_game_->rows;
                const auto row = std::find_if(rows.begin(), rows.end(), [](const auto& value) { return value.human; });
                const auto side = row == rows.end() ? std::nullopt : net::galactic_lobby_side(*galactic_host_game_, row->player);
                if (!galactic_ || !game || !side) {
                    set_failure(game ? diagnostic("EAWR-NET-1535", "Galactic Conquest staging needs campaign content and a player faction.") : game.error());
                    return;
                }
                const auto room_seed = lobby_name_ + std::to_string(lobby_clock_);
                const Bytes room_bytes(room_seed.begin(), room_seed.end());
                auto created = net::LobbySession::host(io_->transport, "lan-" + core::sha256_hex(room_bytes).substr(0, 60),
                    static_cast<std::uint32_t>(owners_.size()), {lobby_name_, row->faction, 0, *side, row->player, lobby_autofire_}, row->player,
                    std::move(game).value(), lobby_hooks());
                if (!created) { set_failure(created.error()); return; }
                lobby_ = std::make_shared<net::LobbySession>(std::move(created).value()); io_->room_lifetime = lobby_; lobby_self_ = io_->transport.self();
            } else if (view().host) {
                auto game = encode_lan_lobby_game(selected, input_delay_);
                if (!game || !selected.slots || selected.slots->empty()) {
                    if (online_options_) set_failure(diagnostic("EAWR-NET-1535", "Online staging requires valid game options and player slots."));
                    return;
                }
                auto configured = selected;
                configured.slots->front().colour_index = lobby_colour_;
                std::set<std::uint32_t> used_colours{lobby_colour_};
                for (auto& slot : *configured.slots) {
                    if (slot.slot == configured.slots->front().slot) continue;
                    auto colour = slot.colour_index.value_or(slot.slot - 1);
                    if (used_colours.contains(colour)) {
                        colour = 0;
                        while (colour < skirmish::multiplayer_colour_count && used_colours.contains(colour)) ++colour;
                    }
                    slot.colour_index = colour; used_colours.insert(colour);
                }
                game = encode_lan_lobby_game(configured, input_delay_);
                if (!game) {
                    if (online_options_) set_failure(diagnostic("EAWR-NET-1535", "Online staging options could not be encoded."));
                    return;
                }
                const auto& row = configured.slots->front();
                const auto room_seed = lobby_name_ + std::to_string(lobby_clock_);
                const Bytes room_bytes(room_seed.begin(), room_seed.end());
                auto created = net::LobbySession::host(io_->transport, "lan-" + core::sha256_hex(room_bytes).substr(0, 60),
                    static_cast<std::uint32_t>(owners_.size()), {lobby_name_, row.faction, lobby_colour_, row.team, row.slot, lobby_autofire_}, row.slot, std::move(game).value(), lobby_hooks());
                if (!created) { set_failure(created.error()); return; }
                lobby_ = std::make_shared<net::LobbySession>(std::move(created).value()); io_->room_lifetime = lobby_; lobby_self_ = io_->transport.self();
            } else {
                auto raw = io_->transport.poll();
                if (!raw) {
                    // #4534: with nothing left to read, a transport refusal (a started room, a refused port, another build) ends a LAN
                    // join here; there is no LobbySession yet to report it. The online page takes it right after this call.
                    if (const auto& refused = io_->transport.tcp->diagnostic(); refused && !online_options_) { set_failure(*refused); return; }
                    // The wait for the host's first snapshot starts once the host pair is verified: ICE has its own deadline.
                    if (!online_snapshot_deadline_ && online_options_ && io_->transport.link(0) == net::LinkState::open)
                        online_snapshot_deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                    if (online_snapshot_deadline_ && std::chrono::steady_clock::now() >= *online_snapshot_deadline_)
                        set_failure(diagnostic("EAWR-NET-1536", "Online staging snapshot timed out."));
                    return;
                }
                auto decoded = net::decode_lobby_frame(raw->frame);
                const auto* snapshot = decoded ? std::get_if<net::LobbySnapshot>(&decoded.value()) : nullptr;
                if (raw->from == 0 && decoded) if (const auto* refused = std::get_if<net::LobbyRejected>(&decoded.value())) {
                    set_failure(net::lobby_diagnostic(refused->reason, refused->message)); return;
                }
                // A host that already left its lobby sends match traffic only (the rejoin proof, lockstep frames): say so in words.
                if (raw->from == 0 && lan_host_match_running(raw->frame)) {
                    set_failure(net::lobby_diagnostic(net::LobbyReason::frozen, lan_match_running_refusal)); return;
                }
                if (raw->from == 0 && !decoded) { set_failure(decoded.error()); return; }
                if (!snapshot || raw->from != 0) { set_failure(net::lobby_diagnostic(net::LobbyReason::malformed, "Missing authoritative admission snapshot.")); return; }
                auto created = net::LobbySession::join(io_->transport, snapshot->room, 0, lobby_hooks());
                if (!created) { set_failure(created.error()); return; }
                lobby_ = std::make_shared<net::LobbySession>(std::move(created).value()); io_->room_lifetime = lobby_; lobby_self_ = io_->transport.self();
                online_snapshot_deadline_.reset();
                // Back to the front: later revisions may already be queued behind it (they arrived while this guest read its content),
                // and the room refuses an older revision after a newer one (#11179).
                io_->transport.pending_bytes += raw->frame.size(); io_->transport.pending.push_front(std::move(*raw));
                if (net::lobby_game_mode(snapshot->game) == net::LobbyGameMode::galactic) {
                    const std::lock_guard lock(mutex_);
                    view_.host_mod_description = snapshot->mounted_mods;
                    view_.mod_review_pending = true;
                    mod_prompt_reported_ = false;
                    return;
                }
            }
        }
        // Closing is deferred until the core has queued its typed notice.
        flush_lobby_closes();
        if (view().host) {
            if (io_->transport.peer_count() == 2 && !io_->transport.tcp->staging_capacity() && lobby_->snapshot().phase == net::LobbyPhase::staging && lobby_->snapshot().seats.size() == 1)
                (void)lobby_feedback(io_->transport.tcp->reopen_staging_listener());
            // Polling advances admission even when there is no application frame.
            auto frame = io_->transport.tcp->poll();
            if (frame) { io_->transport.pending_bytes += frame->frame.size(); io_->transport.pending.push_back(std::move(*frame)); }
            const auto& snapshot = lobby_->snapshot();
            const bool galactic = net::lobby_game_mode(snapshot.game) == net::LobbyGameMode::galactic;
            std::optional<net::GalacticLobbyOptions> galactic_options;
            core::Result<skirmish::FixtureOptions> options = core::Result<skirmish::FixtureOptions>::success({});
            if (galactic) {
                auto decoded = net::decode_galactic_lobby_game(snapshot.game);
                if (!decoded) { set_failure(decoded.error()); return; }
                galactic_options = std::move(decoded).value();
            } else {
                options = decode_lan_lobby_game(snapshot);
                if (!options) { set_failure(options.error()); return; }
            }
            for (net::PeerIndex peer = 1; peer < io_->transport.peer_count(); ++peer) {
                if (io_->transport.link(peer) != net::LinkState::open) {
                    // A room slot keeps its roster identity when its occupant returns, so a removal cannot outlive the closed pair
                    // (a leave, a refusal or a retry would otherwise be answered "removed from the room"). The service's own
                    // denylist covers a kicked player.
                    if (io_->transport.tcp->mesh()) { removed_peers_.erase(peer); known_edges_.erase(peer); mod_review_edges_.erase(peer); mod_prompt_edges_.erase(peer); mod_review_state_sent_.erase(peer); }
                    continue;
                }
                if (std::any_of(lobby_->snapshot().seats.begin(), lobby_->snapshot().seats.end(), [&](const auto& seat) { return seat.peer == peer; })) continue;
                const auto edge = room_edge(peer);
                if (known_edges_[peer] != edge) { known_edges_[peer] = edge; removed_peers_.erase(peer); }
                if (removed_peers_.contains(peer)) {
                    auto rejected = net::encode_lobby_frame(net::LobbyRejected{{lobby_->snapshot().room, lobby_->snapshot().revision, net::LobbyReason::denied, "This connection was removed from the room."}});
                    if (rejected) (void)io_->transport.send(peer, rejected.value());
                    closing_peers_.insert(peer); continue;
                }
                if (galactic_options) {
                    // An earlier newcomer of this pass may have claimed a row: read the rows as the room holds them now.
                    if (auto current = net::decode_galactic_lobby_game(lobby_->snapshot().game)) galactic_options = std::move(current).value();
                    // GC (D8): a new peer is seated on a planned row nobody holds, else it claims the first playable row that is still an
                    // AI faction (the room plans it with the seat), else it joins the planned row with the fewest seats (a co-op seat; a
                    // saved game's rows belong to the save, so there it never claims). It edits its own pick after.
                    const net::GalacticLobbyRow* best = nullptr;
                    const sim::galactic::MpLobbyCampaign* campaign = nullptr;
                    if (galactic_ && !galactic_->checkpoint_view())
                        for (const auto& candidate : galactic_->campaigns())
                            if (candidate.name == galactic_options->campaign) campaign = &candidate;
                    // A LAN room reserves transport peers for the catalog maximum, so the selected campaign (or, for a saved game, the host's
                    // picked campaign: what the room list shows) bounds admission. An online room's transport is sized as before and bounds itself.
                    const bool staged = !online_options_ && io_->transport.tcp && io_->transport.tcp->staging_capacity();
                    if (campaign) {
                        const auto row = net::galactic_lobby_admission_row(*galactic_options, *campaign, lobby_->snapshot(), staged, galactic_->dialog_rows());
                        if (row) for (const auto& candidate : galactic_options->rows) if (candidate.player == *row) best = &candidate;
                    } else {
                        const std::vector<sim::galactic::MpLobbyCampaign> none;
                        const auto row = net::galactic_lobby_saved_admission_row(*galactic_options, galactic_ ? galactic_->campaigns() : none,
                            galactic_pick_, lobby_->snapshot(), staged && galactic_);
                        if (row) for (const auto& candidate : galactic_options->rows) if (candidate.player == *row) best = &candidate;
                    }
                    // A row that is still an AI faction has no side yet: the room plans it when the seat is admitted.
                    const auto side = best ? net::galactic_lobby_side(*galactic_options, best->player) : std::nullopt;
                    if (!best) {
                        if (online_options_) { set_failure(diagnostic("EAWR-NET-1535", "Online staging has no player faction for this seat.")); return; }
                        auto rejected = net::encode_lobby_frame(net::LobbyRejected{{lobby_->snapshot().room, lobby_->snapshot().revision,
                            net::LobbyReason::full, "This campaign has no room for another player."}});
                        if (rejected) (void)io_->transport.send(peer, rejected.value());
                        closing_peers_.insert(peer); removed_peers_.insert(peer); continue;
                    }
                    auto admitted = lobby_->admit(peer, admission_identity(peer, edge),
                        {lan_admission_name(lobby_->snapshot(), peer), best->faction, 0, side ? *side : 0U, best->player}, best->player, lobby_->snapshot().revision);
                    if (!admitted) {
                        const auto reason = lan_lobby_reason(admitted.error());
                        auto rejected = net::encode_lobby_frame(net::LobbyRejected{{lobby_->snapshot().room, lobby_->snapshot().revision, reason, admitted.error().message}});
                        if (rejected) (void)io_->transport.send(peer, rejected.value());
                        closing_peers_.insert(peer); removed_peers_.insert(peer);
                        (void)lobby_feedback(std::move(admitted));
                    }
                    continue;
                }
                if (options.value().open_slots.empty()) {
                    auto rejected = net::encode_lobby_frame(net::LobbyRejected{{lobby_->snapshot().room, lobby_->snapshot().revision,
                        net::LobbyReason::full, "This lobby has no Open player row. Ask the host to open a row."}});
                    if (rejected) (void)io_->transport.send(peer, rejected.value());
                    closing_peers_.insert(peer); removed_peers_.insert(peer); continue;
                }
                const auto slot = options.value().open_slots.front();
                const auto* map = lobby_map(*options.value().map);
                skirmish::SetupSelection defaults; defaults.map = *options.value().map; defaults.slots = *options.value().slots;
                auto added = !map ? lobby_fail<void>(net::LobbyReason::invalid_choice, "TEXT_MAP_NOT_AVAILABLE_TO_PLAY")
                    : append_lan_ai_row(defaults, *map, slot, skirmish::multiplayer_colour_count, true);
                if (!added) { (void)lobby_feedback(std::move(added)); continue; }
                const auto row = std::find_if(defaults.slots.begin(), defaults.slots.end(), [&](const auto& value) { return value.slot == slot; });
                auto admitted = lobby_->admit(peer, admission_identity(peer, edge),
                    {lan_admission_name(lobby_->snapshot(), peer), row->faction, row->colour_index.value_or(row->slot - 1), row->team, row->slot}, row->slot, lobby_->snapshot().revision);
                if (!admitted) {
                    const auto reason = lan_lobby_reason(admitted.error());
                    auto rejected = net::encode_lobby_frame(net::LobbyRejected{{lobby_->snapshot().room, lobby_->snapshot().revision, reason, admitted.error().message}});
                    if (rejected) (void)io_->transport.send(peer, rejected.value());
                    closing_peers_.insert(peer); removed_peers_.insert(peer);
                    (void)lobby_feedback(std::move(admitted));
                } else {
                    options = decode_lan_lobby_game(lobby_->snapshot());
                    if (!options) { set_failure(options.error()); return; }
                }
            }
        }
        auto pumped = lobby_->pump(lobby_clock_); flush_lobby_closes(); if (!pumped) { set_failure(pumped.error()); return; }
        if (!view().host && lobby_->mounted_mods_refreshes() != view().host_mod_refreshes) {
            const std::lock_guard lock(mutex_);
            view_.host_mod_refresh = lobby_->snapshot().mounted_mods; view_.host_mod_refreshes = lobby_->mounted_mods_refreshes();
        }
        settle_galactic_start();
        if (online_options_ && mesh_material_revision_ && lobby_->snapshot().phase == net::LobbyPhase::staging
            && *mesh_material_revision_ != lobby_->snapshot().revision) clear_mesh_repair_material();
        if (!view().host && lobby_->snapshot().phase == net::LobbyPhase::staging && lobby_clock_ >= identity_retry_at_ms_) {
            const auto local = std::find_if(lobby_->snapshot().seats.begin(), lobby_->snapshot().seats.end(), [&](const auto& seat) { return seat.peer == io_->transport.self(); });
            if (local != lobby_->snapshot().seats.end() && identity_pending(local->selection)) {
                auto choice = local->selection; choice.name = lobby_name_;
                const bool shared = std::any_of(lobby_->snapshot().seats.begin(), lobby_->snapshot().seats.end(), [&](const auto& other) { return other.peer != local->peer && other.selection.slot == local->selection.slot; });
                if (local->selection.name != lobby_name_ && !shared && lobby_colour_ < skirmish::multiplayer_colour_count) {
                    const auto choices = decode_lan_lobby_game(lobby_->snapshot());
                    if (choices && std::none_of(choices.value().slots->begin(), choices.value().slots->end(), [&](const auto& row) {
                        return row.slot != choice.slot && row.colour_index.value_or(row.slot - 1) == lobby_colour_;
                    })) choice.colour = lobby_colour_;
                }
                // lobby_select includes autofire. Send one edit after pumping so a second stale selection cannot undo it.
                // Retry against fresh authoritative choices at most once per core request-budget window.
                identity_retry_at_ms_ = lobby_clock_ + net::LobbyLimits{}.chat_window_ms;
                (void)lobby_select(std::move(choice));
            }
        }
        if (view().host && lobby_->snapshot().phase == net::LobbyPhase::staging) {
            // Commit requested owner mapping after the core validates the player's own slot request.
            const auto seats = lobby_->snapshot().seats;
            for (const auto& seat : seats) if (seat.player != seat.selection.slot)
                (void)lobby_feedback(lobby_->assign(seat.peer, seat.selection, seat.selection.slot, lobby_->snapshot().revision));
        }
        adopt_lobby_prepare();
        std::uint64_t delay{};
        auto options = decode_lan_lobby_game(lobby_->snapshot(), &delay);
        if (options) {
            offered_delay_ = delay;
            auto canonical = encode_lan_lobby_game(options.value());
            if (prepared_setup_ && (!canonical || canonical.value() != prepared_game_)) prepared_setup_.reset();
            offered_ = std::move(options).value();
        }
        if (!galactic_room() && lobby_->snapshot().phase == net::LobbyPhase::staging) {
            // A ready seat keeps its setup prepared for the current choices (a stale prepare ends first, then the next starts).
            const auto& seats = lobby_->snapshot().seats;
            const auto self = std::find_if(seats.begin(), seats.end(), [&](const auto& seat) { return seat.peer == lobby_self_; });
            if (self != seats.end() && self->ready) (void)ensure_lobby_prepare(lobby_->snapshot());
        }
        if (const auto& notice = lobby_->notice())
            log_lobby_refusal(net::lobby_diagnostic(notice->reason, notice->message), notice->revision, logged_notice_);
        const auto state = lobby_state();
        if (!state) return;
        last_lobby_state_ = state;
        const auto local = std::find_if(state->snapshot.seats.begin(), state->snapshot.seats.end(), [&](const auto& seat) { return seat.peer == io_->transport.self(); });
        { const std::lock_guard lock(mutex_);
            view_.seat = io_->transport.self(); if (local != state->snapshot.seats.end()) view_.player = local->player;
            view_.connected_seats = static_cast<std::uint32_t>(state->snapshot.seats.size()); view_.connected = state->snapshot.seats.size() > 1;
            if (online_options_ && view_.connected && (view_.message == "Player connecting..." || view_.message == "Waiting for a player to join...")) view_.message.clear();
            if (online_options_ && view_.host) {
                // The room code stays on show while a slot is free; a full room has no use for it.
                const bool full = state->snapshot.seats.size() >= state->snapshot.capacity;
                view_.invitation_code = full ? std::string{} : online_alias_; view_.invitation_consumed = full;
            }
            view_.human_owners.clear(); for (const auto& seat : state->snapshot.seats) view_.human_owners.push_back(seat.player);
            view_.phase = LanPhase::setup; view_.start_enabled = state->start_enabled; view_.accept_enabled = state->ready_enabled;
            if (state->snapshot.phase == net::LobbyPhase::closed) {
                view_.phase = LanPhase::ended; view_.reason = LanReason::peer_left;
                if (state->notice) view_.message = state->notice->message;
            }
        }
        if (state->snapshot.phase == net::LobbyPhase::closed) {
            // A guest can still be preparing the offer on the staging screen when the
            // host expires the room. It needs the same notice as a live driver.
            if (state->notice && state->notice->reason == net::LobbyReason::load_timeout) {
                { const std::lock_guard lock(mutex_); view_.peer_name = state->notice->message; }
                set_failure(diagnostic("EAWR-NET-0306", lan_load_timeout_message(state->notice->message, true)));
                return;
            }
            if (state->notice && state->notice->reason == net::LobbyReason::pair_unreachable) {
                set_failure(net::lobby_diagnostic(state->notice->reason, state->notice->message)); return;
            }
            erase_credentials();
            io_->transport.tcp->close(); (void)io_->transport.tcp->poll();
        }
        if (state->snapshot.phase == net::LobbyPhase::starting && !view().host && offered_
            && !lobby_->setup_pending() && lobby_->setup_phase().has_value()) { accepted_ = true; pending_ = offered_; }
        if (state->snapshot.phase == net::LobbyPhase::starting && !view().host && !galactic_start_ && galactic_room() && galactic_
            && !lobby_->setup_pending() && lobby_->setup_phase().has_value()) {
            // GC guest: the host started the room; the galactic driver (GCMP-03) finishes the barrier from here.
            auto agreed = net::decode_galactic_lobby_game(state->snapshot.game);
            if (agreed) galactic_start_ = GalacticLobbyStart{std::move(agreed).value(), lobby_, galactic_};
        }
        if (const auto& error = io_->transport.tcp->diagnostic(); error && !view().connected) {
            // A two-seat LAN guest can leave before accepting the mod review.
            // The room has already removed its seat; reopen the listener before
            // treating the ordinary disconnected edge as a terminal failure.
            if (view().host && state->snapshot.phase == net::LobbyPhase::staging
                && state->snapshot.seats.size() == 1 && io_->transport.peer_count() == 2
                && !io_->transport.tcp->staging_capacity() && error->code == "EAWR-NET-0206") {
                if (auto reopened = io_->transport.tcp->reopen_staging_listener(); !reopened) set_failure(reopened.error());
                return;
            }
            set_failure(*error);
        }
    }

} // namespace eawr::presentation::godot_backend::lan_detail
