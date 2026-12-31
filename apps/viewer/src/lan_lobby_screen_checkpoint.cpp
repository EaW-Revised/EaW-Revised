#include "lan_lobby_screen_internal.hpp"

#include "checkpoint_lobby_model.hpp"
#include "coop_campaign_tab.hpp"
#include "saved_games.hpp"
#include <godot_cpp/classes/scroll_container.hpp>
#include "eawr/presentation/ui/message_box.hpp"
#include "viewer_mounted_mods.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/net/lan_directory.hpp"

namespace eawr::presentation::godot_backend {
namespace {
using viewer::checkpoint_work;
// Owner 2026-11-19: every step of loading a saved campaign into a room leaves a line in the log (never a payload, address or path).
void lobby_line(const std::string& text) {
    const auto line = "EAWR lobby: " + text;
    UtilityFunctions::print(String::utf8(line.data(), static_cast<std::int64_t>(line.size())));
}
// Keeps a panel button inside its rectangle: a caption wider than the column would widen the button past it (its minimum width is
// the caption plus its margins), so the whole button is scaled down, as the lobby rows are. Call it with the button in the tree.
void fit_panel_button(EawrUiButton& button, const Rect2& rect) {
    const Vector2 needed = button.get_combined_minimum_size();
    float scale = 1.0F;
    if (needed.x > rect.size.x) scale = rect.size.x / needed.x;
    if (needed.y * scale > rect.size.y) scale = rect.size.y / needed.y;
    button.set_scale(Vector2(scale, scale));
    button.set_position(rect.position);
    button.set_size(rect.size / scale);
}
// #11367: the closed box of a saved-seat row shows its choice with the player's name cut when the line is too long, so the seat and
// the faction stay readable; the whole line is the tooltip and the drop-down entry. Call it with the combo in the tree.
void fit_seat_choice(EawrUiCombo& combo, const std::string& name, const std::vector<std::string>& notes) {
    const Ref<Font> font = combo.get_theme_font("font");
    const Ref<StyleBox> box = combo.get_theme_stylebox("normal");
    if (font.is_null() || box.is_null() || notes.empty()) return;
    const int font_size = combo.get_theme_font_size("font_size");
    const float room = combo.get_size().x - box->get_margin(SIDE_LEFT) - box->get_margin(SIDE_RIGHT);
    combo.set_tooltip_text(text(name + notes.front()));
    combo.set_text(text(model::fit_name_and_note(name, notes, room, [&](const std::string& value) {
        return font->get_string_size(text(value), HORIZONTAL_ALIGNMENT_LEFT, -1.0F, font_size).x;
    }).text));
}
std::string seconds_text(const std::chrono::steady_clock::duration elapsed) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    return std::to_string(ms / 1000) + "." + std::to_string((ms % 1000) / 100) + " s";
}
// How many times in a row a restore ended by a real room change is applied again without the host pressing Apply (#7878).
constexpr unsigned max_checkpoint_reapplies = 3;
// What the recovery dropped, in plain words (the chat notice and the log line).
std::string old_battle_history_notice(const checkpoint::RecoveredCheckpoint& recovered) {
    const auto count = recovered.battles.size();
    return std::to_string(count) + (count == 1 ? " finished battle" : " finished battles")
        + " from an older build was dropped from this save (" + (count == 1 ? "its" : "their") + " replay record"
        + (recovered.latest_summary_dropped ? " and the last-battle summary" : "")
        + "). Planets, fleets, heroes, credits and the AI are unchanged.";
}
sim::galactic::MpRoster display_roster(const GalacticLobbyBackend::CheckpointCandidate& candidate) {
    auto roster = candidate.original_roster;
    roster.seats = candidate.saved.seats;
    return roster;
}
// #9796: the lobby names of the room's players, by place in the room, and the names the save recorded for its seats.
template<class Room>
std::vector<std::string> lobby_names_of(const Room& room) {
    std::vector<std::string> names;
    for (const auto& seat : room.snapshot.seats) names.push_back(seat.selection.name);
    return names;
}
viewer::SavedSeatNames saved_names_of(const GalacticLobbyBackend::CheckpointCandidate& candidate) {
    viewer::SavedSeatNames names;
    for (const auto& row : candidate.saved.seat_names) names.emplace_back(row.seat, row.name);
    return names;
}
// #7869: the factions a human may join in the loaded save: every faction that has saved humans, and the playable factions the
// campaign data lets a human take over.
std::vector<sim::galactic::MpRosterPlayer> join_choices(const GalacticLobbyBackend& backend, const sim::galactic::MpRoster& roster) {
    const auto& list = backend.campaigns();
    const auto campaign = std::find_if(list.begin(), list.end(), [&](const auto& entry) { return entry.name == roster.campaign; });
    return viewer::checkpoint_join_choices(roster, [&](const sim::galactic::MpRosterPlayer& player) {
        return campaign != list.end() && std::any_of(campaign->factions.begin(), campaign->factions.end(), [&](const auto& faction) {
            return faction.player == player.player && faction.playable; });
    });
}
} // namespace

void EawrLanLobby::checkpoint_closed() { close_checkpoint_list(); }

void EawrLanLobby::close_checkpoint_list() {
    Impl& impl = *impl_;
    // A list that closed itself (Cancel, a chosen save) is already queued for freeing; any other exit frees it here.
    if (auto* list = impl.list(); list != nullptr && !list->is_queued_for_deletion()) list->queue_free();
    impl.checkpoint_list = nullptr; impl.checkpoint_list_instance = 0; impl.checkpoint_store.reset();
    // The list screen shares the lobby's layer while it is open (it is the lobby's child); the lobby steps down so the
    // two never tie, and steps back up here.
    set_layer(screen_layer);
}

void EawrLanLobby::open_checkpoint_list() {
    Impl& impl = *impl_;
    const auto room = match_->lobby_state();
    if (!impl.host || !room || room->snapshot.phase != net::LobbyPhase::staging
        || !impl.galactic_backend || impl.checkpoint_list || impl.checkpoint_read.valid() || impl.checkpoint_listing.valid()) return;
    impl.checkpoint_list_note.clear();
    LoadGameContext context;
    context.boxes = MessageBoxContext{&*resources_->dialogs, &*resources_->theme_model,
        resources_->text ? &*resources_->text : nullptr, resources_->theme, resources_->theme_size};
    auto directory = options_.save_directory.empty()
        ? ViewerPath{utf8(OS::get_singleton()->get_user_data_dir())}.native() / "saves" : options_.save_directory;
    if (options_.save_directory.empty()) {
        const auto arguments = OS::get_singleton()->get_cmdline_user_args();
        for (int64_t i = 0; i + 1 < arguments.size(); ++i)
            if (arguments[i] == "--eawr-save-dir") directory = ViewerPath{utf8(arguments[i + 1])}.native();
    }
    if (!impl.checkpoint_store) {
        impl.checkpoint_listing_request = ++impl.checkpoint_request;
        impl.checkpoint_listing_started = std::chrono::steady_clock::now();
        auto source = std::make_shared<viewer::DirectorySavedGameStore>(directory,
            viewer::local_saved_game_clock(), viewer::SavedGameFilter::multiplayer);
        impl.checkpoint_listing = checkpoint_work([source, backend = impl.galactic_backend, hang = options_.fault_listing_hang] {
            // Fixture fault: the worker never returns, as a save folder that blocks forever would (the lobby gives up on it).
            while (hang) std::this_thread::sleep_for(std::chrono::hours(1));
            std::map<std::string, std::optional<mods::ModDescription>> details;
            auto listing = viewer::checked_saved_game_listing(*source, [backend](const checkpoint::Checkpoint& saved) {
                const auto inspected = backend->inspect_checkpoint(saved);
                return inspected ? std::string{} : inspected.error().message;
            }, [&details](std::string_view name, const checkpoint::Checkpoint& saved) {
                details.emplace(name, viewer::saved_game_mod_description(saved));
            });
            return std::make_shared<viewer::SnapshotSavedGameStore>(source, std::move(listing), std::move(details));
        });
        return;
    }
    context.saves = impl.checkpoint_store;
    context.save_details = [store = impl.checkpoint_store](std::string_view name) {
        return store->details(name, mounted_mod_description().value_or(mods::ModDescription{}), installed_mod_name);
    };
    context.launcher = [this](const model::SavedGameRequest& request) -> std::string {
        Impl& current = *impl_;
        const auto state = match_->lobby_state();
        if (!current.host || !state || state->snapshot.phase != net::LobbyPhase::staging)
            return "Only the staging host can select a saved game.";
        lobby_line("saved game chosen in the room (" + std::to_string(state->snapshot.seats.size()) + " players present); any earlier selection is cleared");
        current.galactic_backend->clear_checkpoint();
        current.checkpoint_applied = false; current.checkpoint_candidate.reset();
        current.checkpoint_bytes.reset(); current.checkpoint_bindings.clear();
        current.checkpoint_recoverable = false; current.checkpoint_recover = {};
        current.checkpoint_description = request.name; current.checkpoint_date.clear();
        current.checkpoint_status = "Reading saved game";
        current.checkpoint_request_active = ++current.checkpoint_request;
        if (current.list() != nullptr) {
            const auto* row = current.list()->model().selected_entry();
            if (row && row->file_name == request.name) {
                current.checkpoint_date = row->date_text;
                current.checkpoint_description = row->text;
            }
        }
        current.checkpoint_read = checkpoint_work([request, backend = current.galactic_backend] {
            using Result = core::Result<Impl::CheckpointRead>;
            auto read = platform::read_saved_game_file(ViewerPath::utf8(request.directory), request.name);
            if (!read) return Result::failure(read.error());
            auto bytes = std::make_shared<const std::vector<std::uint8_t>>(std::move(read).value());
            auto candidate = backend->inspect_checkpoint(*bytes);
            if (!candidate) return Result::failure(candidate.error());
            return Result::success(Impl::CheckpointRead{std::move(bytes), std::move(candidate).value()});
        });
        return {};
    };
    auto* screen = memnew(EawrLoadGameScreen);
    if (!screen->open(*this, context)) {
        note_chat(model::ChatKind::error, screen->failure()); memdelete(screen); return;
    }
    impl.checkpoint_list = screen;
    impl.checkpoint_list_instance = static_cast<std::uint64_t>(screen->get_instance_id());
    // This shared screen normally sits under the lobby; raise its existing modal over staging. It is a child canvas layer
    // of the lobby, and two canvas layers with the same index draw and hit-test in an order nobody chose (#5512): the
    // lobby steps below the list for as long as the list is open, so the dialog is always the one on top.
    set_layer(screen_layer - 2);
    screen->set_layer(screen_layer);
    // The lobby's 1920x1080 reference space is letterboxed into the window; the list is built for that space too, so it
    // takes the same scale and offset as the lobby's message boxes (#5512: it was drawn off-screen at 1280x720).
    layout_page();
    screen->connect("closed", callable_mp(this, &EawrLanLobby::checkpoint_closed));
    screen->connect("save_chosen", callable_mp(this, &EawrLanLobby::checkpoint_chosen));
    if (auto* recordings = screen->gadget("IDC_CHECK_RECORDINGS")) recordings->hide();
}

void EawrLanLobby::checkpoint_chosen(String, String) { checkpoint_closed(); }

void EawrLanLobby::report_checkpoint_refusal(const std::string& code, const std::string& message, const bool popup) {
    Impl& impl = *impl_;
    if (viewer::checkpoint_refusal_is_cancel(message)) return;   // the host's own Cancel restore is not a failure to explain
    const std::string key = code + "|" + message;
    if (impl.checkpoint_refusal_announced == key) return;
    impl.checkpoint_refusal_announced = key;
    const auto lookup = [this](const std::string_view text_key) { return utf8(resolved(resources_->text, std::string(text_key))); };
    const auto text = viewer::checkpoint_refusal_text(code, lookup);
    const auto code_label = lookup("TEXT_EAWR_CKP_REFUSED_CODE");
    // Everyone in the room reads it in their own chat (each viewer adds the line from the refusal it holds).
    for (const auto& line : text.chat_lines(code_label)) note_chat(model::ChatKind::notice, line);
    // #9795: the log line always carries a cause.
    const std::string cause = message.empty() ? std::string("no reason was reported") : message;
    lobby_line("saved game refused" + (code.empty() ? std::string{} : " (" + code + ")") + ": " + cause);
    if (!popup) return;
    // The host's popup: what failed, what to do next, and the code in the last (small) line.
    model::MessageBoxRequest request;
    request.lines[0] = text.headline;
    request.lines[1] = text.reason + " " + text.next;
    request.lines[2] = (code.empty() ? std::string{} : code_label + " " + code + ". ") + lookup("TEXT_EAWR_CKP_REFUSED_LOG");
    for (auto& literal : request.literal_lines) literal = true;
    const std::string everything = request.lines[0] + "\n" + request.lines[1] + "\n" + request.lines[2];
    lobby_line("refusal popup: " + request.lines[0] + " | " + request.lines[1] + " | " + request.lines[2]);
    open_failure_box(std::move(request), everything);
}

void EawrLanLobby::process_checkpoint_read() {
    Impl& impl = *impl_;
    finish_old_battle_history_recovery();
    if (impl.checkpoint_prepare.active()) {
        const auto room = match_->lobby_state();
        const auto* snapshot = impl.host && room && match_->galactic_room() ? &room->snapshot : nullptr;
        auto polled = impl.checkpoint_prepare.poll(impl.checkpoint_request, snapshot, std::chrono::steady_clock::now());
        using State = viewer::CheckpointRestoreState;
        if (polled.state == State::ready) {
            auto prepared = std::move(*polled.value);
            if (prepared && prepared.value().manifest.epoch <= impl.galactic_backend->selection_epoch()) {
                impl.checkpoint_problem = "The saved game selection changed while the save was restoring. Apply the saved seats again.";
                lobby_line("saved game restore finished but its selection was replaced meanwhile; it is dropped");
                (void)checkpoint_work([discard = std::move(prepared).value()] { static_cast<void>(discard); });
            } else {
                if (prepared) {
                    prepared.value().manifest.description = net::sanitize_lan_menu_text(impl.checkpoint_description, net::save_description_limit);
                    prepared.value().manifest.date = net::sanitize_lan_menu_text(impl.checkpoint_date, net::save_date_limit);
                }
                const bool was_prepared = static_cast<bool>(prepared);   // read before the move below
                // Only a refusal for finished-battle records of another build offers "Load without old battle history".
                impl.checkpoint_recoverable = !prepared && prepared.error().code == checkpoint::diagnostic_codes::other_build_battle_record;
                auto result = prepared ? impl.galactic_backend->commit_checkpoint(std::move(prepared).value(), *snapshot)
                                       : core::Result<void>::failure(prepared.error());
                impl.checkpoint_applied = static_cast<bool>(result);
                if (!result) impl.galactic_backend->abandon_early_offer(result.error().code + ": " + result.error().message);   // #8912: the guests were already restoring from the early offer; #9659: they get the cause (seat, faction, rows)
                impl.checkpoint_problem = result ? std::string{} : viewer::checkpoint_failure_text(result.error());   // #8911 + #8912 texts
                lobby_line(std::string("saved game restore finished after ") + seconds_text(std::chrono::steady_clock::now() - impl.checkpoint_prepare.started())
                    + (result ? ": selected, the transfer to the other players starts" : ": refused (" + result.error().message + ")"));
                impl.checkpoint_wait_started = std::chrono::steady_clock::now();   // the guests' restores are waited for from here
                if (const auto phases = core::gc_load::trace.finish(core::build_identity()))
                    UtilityFunctions::print(String::utf8(phases->data(), static_cast<std::int64_t>(phases->size())));
                // The refusal shows in the panel; the log gets it too, in full (the panel row is cut at the screen edge).
                if (!result) {
                    const auto line = std::string("EAWR checkpoint refused: ") + (was_prepared ? "commit: " : "restore: ")
                        + result.error().code + " " + result.error().message;
                    UtilityFunctions::print(String::utf8(line.data(), static_cast<std::int64_t>(line.size())));
                    impl.checkpoint_problem_code = result.error().code; impl.checkpoint_problem_code_for = impl.checkpoint_problem;
                    report_checkpoint_refusal(result.error().code, impl.checkpoint_problem, true);
                }
            }
            impl.rows_signature.clear(); impl.checkpoint_signature.clear();
        } else if (polled.state == State::room_changed) {
            impl.galactic_backend->abandon_early_offer();
            // #7878: only a real change (players, seats, settings) gets here. Say what it was; re-apply by itself while the
            // assignment can still be fitted to the room, and stop after a few rounds so a room that keeps changing is not
            // restored forever.
            const auto* before = impl.checkpoint_prepare.submitted_room();
            impl.checkpoint_room_change = before && snapshot ? GalacticLobbyBackend::describe_checkpoint_room_change(*before, *snapshot) : std::string{};
            lobby_line("saved game restore ended because the room changed: " + (impl.checkpoint_room_change.empty() ? std::string("a seat or setting changed") : impl.checkpoint_room_change));
            if (impl.checkpoint_request != impl.checkpoint_auto_request) impl.checkpoint_reapplies = 0;
            const std::string change = impl.checkpoint_room_change.empty() ? std::string("The room changed while the save was restoring.")
                                                                           : impl.checkpoint_room_change;
            if (snapshot && impl.checkpoint_reapplies < max_checkpoint_reapplies) {
                ++impl.checkpoint_reapplies;
                impl.checkpoint_reapply_request = impl.checkpoint_request;
                note_chat(model::ChatKind::notice, change + " The saved game is being restored again.");
            } else {
                // The seat assignment is fitted to the new room in the next lobby refresh, which clears the panel line; the
                // sentence is kept there (checkpoint_kept_problem) so the host still sees what changed.
                impl.checkpoint_problem = change + " Apply the saved seats again.";
                impl.checkpoint_kept_problem = impl.checkpoint_problem;
                note_chat(model::ChatKind::notice, impl.checkpoint_problem);
            }
            impl.checkpoint_signature.clear();
        } else if (polled.state == State::failed) {
            impl.galactic_backend->abandon_early_offer();
            impl.checkpoint_problem = "The saved game could not be restored.";
            lobby_line("saved game restore failed");
            impl.checkpoint_problem_code.clear(); impl.checkpoint_problem_code_for = impl.checkpoint_problem;
            report_checkpoint_refusal({}, impl.checkpoint_problem, true);
            impl.checkpoint_signature.clear();
        } else if (polled.state == State::stale) {
            impl.checkpoint_signature.clear();
        }
    }
    // A list screen the engine freed without telling the lobby must not leave Load Game dead.
    if (impl.checkpoint_list != nullptr && impl.list() == nullptr) checkpoint_closed();
    if (impl.checkpoint_listing.valid()) {
        const bool current = impl.checkpoint_listing_request == impl.checkpoint_request && impl.host && match_->galactic_room();
        if (impl.checkpoint_listing.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                auto store = impl.checkpoint_listing.get();
                if (current) {
                    impl.checkpoint_store = std::move(store);
                    open_checkpoint_list();
                } else if (impl.host) {
                    impl.checkpoint_list_note = "The room changed while the saved games were listed. Press Load Game again.";
                }
            } catch (...) {
                if (current) impl.checkpoint_list_note = "Saved games could not be listed.";
            }
            impl.checkpoint_signature.clear();
        } else if (viewer::checkpoint_listing_expired(impl.checkpoint_listing_started, std::chrono::steady_clock::now(),
                       options_.listing_timeout_ms > 0 ? std::chrono::milliseconds(options_.listing_timeout_ms) : viewer::checkpoint_listing_limit)) {
            // The worker keeps its own copy of everything; dropping the future never waits for it.
            impl.checkpoint_listing = {};
            if (current) impl.checkpoint_list_note = "Checking the saved games took too long. Press Load Game to try again.";
            impl.checkpoint_signature.clear();
        }
    }
    if (!impl.checkpoint_read.valid()
        || impl.checkpoint_read.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    core::Result<Impl::CheckpointRead> read = [&]() {
        try { return impl.checkpoint_read.get(); }
        catch (...) {
            core::Diagnostic error; error.message = "The saved game could not be read.";
            return core::Result<Impl::CheckpointRead>::failure(std::move(error));
        }
    }();
    if (impl.checkpoint_request_active != impl.checkpoint_request || !impl.host || !match_->galactic_room()) return;
    if (!read) {
        impl.checkpoint_problem = read.error().message; impl.checkpoint_status.clear();
        impl.checkpoint_problem_code = read.error().code; impl.checkpoint_problem_code_for = impl.checkpoint_problem;
        report_checkpoint_refusal(read.error().code, impl.checkpoint_problem, true);
        return;
    }
    auto result = std::move(read).value();
    impl.checkpoint_candidate = std::move(result.candidate); impl.checkpoint_bytes = std::move(result.bytes);
    impl.checkpoint_problem.clear(); impl.checkpoint_status.clear(); impl.checkpoint_bindings.clear();
    impl.checkpoint_signature.clear(); impl.rows_signature.clear();
    const auto room = match_->lobby_state();
    impl.checkpoint_bound_peers.clear();
    if (room) {
        for (const auto& seat : room->snapshot.seats) impl.checkpoint_bound_peers.push_back(seat.peer);
        impl.checkpoint_bindings = viewer::reconcile_checkpoint_bindings(
            display_roster(*impl.checkpoint_candidate), {}, {}, impl.checkpoint_bound_peers, lobby_names_of(*room), saved_names_of(*impl.checkpoint_candidate));
    }
}

void EawrLanLobby::new_campaign() {
    Impl& impl = *impl_;
    const auto room = match_->lobby_state();
    if (!impl.host || !room || room->snapshot.phase != net::LobbyPhase::staging || !impl.galactic_backend) return;
    lobby_line("New Campaign chosen: the saved game selection is cleared");
    ++impl.checkpoint_request; impl.checkpoint_store.reset();
    impl.checkpoint_recoverable = false; impl.checkpoint_recover = {};
    impl.galactic_backend->clear_checkpoint(); impl.checkpoint_candidate.reset(); impl.checkpoint_bytes.reset();
    impl.checkpoint_bindings.clear(); impl.checkpoint_problem.clear(); impl.checkpoint_status.clear(); impl.checkpoint_description.clear();
    impl.checkpoint_date.clear(); impl.checkpoint_applied = false; impl.checkpoint_signature.clear(); impl.rows_signature.clear();
    // #10305 / RF-07: the new game takes the host's file value for the story-event rule again, not the cleared save's.
    if (impl.galactic_options) {
        auto edited = *impl.galactic_options;
        edited.untagged_story_events = ActiveSettings::features().session_value(model::RevisedFeature::untagged_story_events_mp) != 0;
        edited.space_fleet_grouping = local_fleet_grouping();
        edited.auto_resolve_selection = new_room_auto_resolve_rules(); // #14110: likewise, so a mod's lock holds again
        if ((edited.untagged_story_events != impl.galactic_options->untagged_story_events
            || edited.auto_resolve_selection != impl.galactic_options->auto_resolve_selection
            || edited.space_fleet_grouping != impl.galactic_options->space_fleet_grouping) && !match_->lobby_galactic_game(edited))
            if (const auto lobby = match_->lobby_state(); lobby && lobby->notice) note_chat(model::ChatKind::error, lobby->notice->message);
    }
}

// #7858: the host stops waiting for a restore that is taking long. The room and the chosen save stay; the guests see the restore was
// cancelled, and Apply saved seats starts it again.
void EawrLanLobby::cancel_checkpoint_restore() {
    Impl& impl = *impl_;
    const auto room = match_->lobby_state();
    if (!impl.host || !room || room->snapshot.phase != net::LobbyPhase::staging || !impl.galactic_backend || !impl.checkpoint_candidate) return;
    ++impl.checkpoint_request;
    lobby_line("the host cancelled the saved game restore");
    impl.checkpoint_prepare.cancel();
    impl.galactic_backend->clear_checkpoint(); impl.checkpoint_applied = false;
    impl.checkpoint_problem.clear();
    impl.checkpoint_status = "Restore cancelled. Apply the saved seats to try again.";
    impl.checkpoint_signature.clear(); impl.rows_signature.clear();
}

// Fixture for the GPU test (--eawr-lan-do restore_fixture:<seconds>): a host with a one-human save chosen and a restore that has
// already run for <seconds> and never ends by itself, so the waiting state (busy line, slow mark, Cancel restore) can be looked at
// without a campaign that takes minutes to load. Cancel restore and Apply then run the real code.
bool EawrLanLobby::restore_fixture(const int seconds) {
    Impl& impl = *impl_;
    const auto room = match_->lobby_state();
    if (!impl.host || !room || room->snapshot.phase != net::LobbyPhase::staging || !impl.galactic_backend || impl.checkpoint_prepare.active()) return false;
    GalacticLobbyBackend::CheckpointCandidate candidate;
    candidate.original_roster.campaign = "Fixture campaign"; candidate.original_roster.difficulty = "Normal";
    sim::galactic::MpRosterPlayer player; player.player = {1}; player.faction = "REBEL";
    candidate.original_roster.players.push_back(player);
    sim::galactic::Seat seat; seat.seat_id = {1}; seat.player = {1}; seat.human_side_id = {1};
    candidate.saved.seats.push_back(seat); candidate.saved.completed_tick = 3600;
    impl.checkpoint_candidate = std::move(candidate);
    impl.checkpoint_bytes = std::make_shared<const std::vector<std::uint8_t>>(std::vector<std::uint8_t>{1});
    impl.checkpoint_description = "Fixture save"; impl.checkpoint_date = "2026-11-18";
    impl.checkpoint_bound_peers.clear();
    for (const auto& held : room->snapshot.seats) impl.checkpoint_bound_peers.push_back(held.peer);
    impl.checkpoint_bindings = viewer::reconcile_checkpoint_bindings(display_roster(*impl.checkpoint_candidate), {}, {}, impl.checkpoint_bound_peers, lobby_names_of(*room), saved_names_of(*impl.checkpoint_candidate));
    impl.checkpoint_applied = false; impl.checkpoint_problem.clear(); impl.checkpoint_status.clear();
    const auto request = ++impl.checkpoint_request;
    auto never = std::make_shared<std::promise<void>>();   // the worker waits on it for good (the process ends first)
    auto gate = never->get_future().share();
    using Result = core::Result<GalacticLobbyBackend::PreparedCheckpoint>;
    (void)impl.checkpoint_prepare.submit(request, room->snapshot, std::chrono::steady_clock::now() - std::chrono::seconds(seconds),
        [gate, never](const std::atomic<bool>& cancel) mutable {
            while (!cancel.load(std::memory_order_acquire) && gate.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {}
            core::Diagnostic stop; stop.message = "fixture"; return Result::failure(std::move(stop)); });
    impl.rows_signature.clear(); impl.checkpoint_signature.clear();
    return true;
}

// The Cancel restore button as a click reaches it (the panel's own button, the real signal path).
bool EawrLanLobby::press_cancel_restore() {
    auto* panel = EAWR_CONTROL(Control, "EAWR_GC_CHECKPOINT");
    if (panel == nullptr) return false;
    for (int i = 0; i < panel->get_child_count(); ++i) {
        auto* button = Object::cast_to<EawrUiButton>(panel->get_child(i));
        if (button != nullptr && utf8(button->get_text()) == "Cancel restore" && !button->is_disabled()) { button->emit_signal("pressed"); return true; }
    }
    return false;
}

// The host asked to load the save without the finished-battle records an older build wrote. The conversion runs off the UI
// thread (it restores the galaxy twice); the converted file then replaces the selected bytes and the saved seats are applied
// again, so every guest receives and restores exactly the converted file.
void EawrLanLobby::load_without_old_battle_history() {
    Impl& impl = *impl_;
    const auto room = match_->lobby_state();
    if (!impl.host || !room || room->snapshot.phase != net::LobbyPhase::staging || !impl.galactic_backend || !impl.checkpoint_candidate
        || !impl.checkpoint_bytes || !impl.checkpoint_recoverable || impl.checkpoint_recover.valid()
        || impl.checkpoint_prepare.active() || impl.checkpoint_prepare.finishing()) return;
    impl.checkpoint_problem.clear(); impl.checkpoint_recoverable = false;
    impl.checkpoint_status = "Loading without the old battle history";
    impl.checkpoint_recover_request = ++impl.checkpoint_request;
    if (impl.checkpoint_recover_fixture != 0) {
        // The layout fixture: a conversion that takes two seconds and drops the asked number of battles.
        impl.checkpoint_recover = checkpoint_work([battles = impl.checkpoint_recover_fixture] {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            checkpoint::RecoveredCheckpoint converted; converted.bytes = {2}; converted.latest_summary_dropped = true;
            for (unsigned i = 0; i < battles; ++i) converted.battles.push_back(191630117U + i);
            return core::Result<checkpoint::RecoveredCheckpoint>::success(std::move(converted));
        });
    } else {
        impl.checkpoint_recover = checkpoint_work([backend = impl.galactic_backend, seed = impl.checkpoint_candidate->seed,
            roster = impl.checkpoint_candidate->original_roster, bytes = impl.checkpoint_bytes] {
            return backend->recover_checkpoint_history(seed, roster, bytes);
        });
    }
    impl.rows_signature.clear(); impl.checkpoint_signature.clear();
}

void EawrLanLobby::finish_old_battle_history_recovery() {
    Impl& impl = *impl_;
    if (!impl.checkpoint_recover.valid() || impl.checkpoint_recover.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    core::Result<checkpoint::RecoveredCheckpoint> recovered = [&]() {
        try { return impl.checkpoint_recover.get(); }
        catch (...) {
            core::Diagnostic error; error.message = "The saved game could not be converted.";
            return core::Result<checkpoint::RecoveredCheckpoint>::failure(std::move(error));
        }
    }();
    impl.checkpoint_recover = {};
    // A newer selection, Cancel or New Campaign made this answer stale: it is dropped.
    if (impl.checkpoint_recover_request != impl.checkpoint_request || !impl.host || !match_->galactic_room()) return;
    impl.checkpoint_status.clear(); impl.checkpoint_signature.clear(); impl.rows_signature.clear();
    if (!recovered) {
        impl.checkpoint_problem = recovered.error().message;
        const auto line = std::string("EAWR checkpoint refused: history recovery: ") + recovered.error().code + " " + recovered.error().message;
        UtilityFunctions::print(String::utf8(line.data(), static_cast<std::int64_t>(line.size())));
        impl.checkpoint_problem_code = recovered.error().code; impl.checkpoint_problem_code_for = impl.checkpoint_problem;
        report_checkpoint_refusal(recovered.error().code, impl.checkpoint_problem, true);
        return;
    }
    const auto notice = old_battle_history_notice(recovered.value());
    impl.checkpoint_bytes = std::make_shared<const std::vector<std::uint8_t>>(std::move(recovered.value().bytes));
    note_chat(model::ChatKind::notice, notice);
    apply_checkpoint_selection();
}

// Fixture for the GPU case (--eawr-lan-do recover_fixture:<battles>): a host with a one-human save chosen whose restore was
// refused because <battles> finished-battle records came from an older build, as the owner's older saves were. Load without
// old battle history then runs a canned two-second conversion and the real chat notice and panel states follow.
bool EawrLanLobby::recover_fixture(const unsigned battles) {
    Impl& impl = *impl_;
    const auto room = match_->lobby_state();
    if (!impl.host || !room || room->snapshot.phase != net::LobbyPhase::staging || !impl.galactic_backend || impl.checkpoint_prepare.active()
        || battles == 0) return false;
    GalacticLobbyBackend::CheckpointCandidate candidate;
    candidate.original_roster.campaign = "Fixture campaign"; candidate.original_roster.difficulty = "Normal";
    sim::galactic::MpRosterPlayer player; player.player = {1}; player.faction = "REBEL";
    candidate.original_roster.players.push_back(player);
    sim::galactic::Seat seat; seat.seat_id = {1}; seat.player = {1}; seat.human_side_id = {1};
    candidate.saved.seats.push_back(seat); candidate.saved.completed_tick = 39324;
    impl.checkpoint_candidate = std::move(candidate);
    impl.checkpoint_bytes = std::make_shared<const std::vector<std::uint8_t>>(std::vector<std::uint8_t>{1});
    impl.checkpoint_description = "Older campaign"; impl.checkpoint_date = "2026-11-18";
    impl.checkpoint_bound_peers.clear();
    for (const auto& held : room->snapshot.seats) impl.checkpoint_bound_peers.push_back(held.peer);
    impl.checkpoint_bindings = viewer::reconcile_checkpoint_bindings(display_roster(*impl.checkpoint_candidate), {}, {}, impl.checkpoint_bound_peers, lobby_names_of(*room), saved_names_of(*impl.checkpoint_candidate));
    impl.checkpoint_applied = false; impl.checkpoint_status.clear();
    impl.checkpoint_problem = "section conflicts: battle record 191630117 on planet 15 was written by another build: campaign setup version 6 "
                              "was written by an older build (this build reads 7 and 8)";
    impl.checkpoint_recoverable = true; impl.checkpoint_recover_fixture = battles;
    ++impl.checkpoint_request;
    impl.rows_signature.clear(); impl.checkpoint_signature.clear();
    return true;
}

// Fixture for the GPU case (--eawr-lan-do sides_fixture:<sides>): a host with a chosen save of the room's own campaign in which one human
// plays each of the first <sides> playable factions and the AI the others. The seat list is then the real one, from the real campaign data.
bool EawrLanLobby::sides_fixture(const unsigned sides) {
    Impl& impl = *impl_;
    const auto room = match_->lobby_state();
    if (!impl.host || !room || room->snapshot.phase != net::LobbyPhase::staging || !impl.galactic_backend || !impl.galactic_options
        || impl.checkpoint_prepare.active() || sides == 0) return false;
    const auto& campaigns = impl.galactic_backend->campaigns();
    const auto campaign = std::find_if(campaigns.begin(), campaigns.end(), [&](const auto& entry) { return entry.name == impl.galactic_options->campaign; });
    if (campaign == campaigns.end()) return false;
    GalacticLobbyBackend::CheckpointCandidate candidate;
    candidate.original_roster.campaign = campaign->name; candidate.original_roster.difficulty = "Normal";
    std::uint32_t next{};
    for (const auto& faction : campaign->factions) {
        sim::galactic::MpRosterPlayer player; player.player = faction.player; player.faction_id = faction.faction_id;
        player.flags = faction.flags; player.faction = faction.name;
        candidate.original_roster.players.push_back(player);
        if (!faction.playable || next == sides) continue;
        sim::galactic::Seat seat; seat.seat_id = {++next}; seat.player = faction.player; seat.human_side_id = next;
        candidate.saved.seats.push_back(seat);
    }
    if (next != sides) return false;
    candidate.saved.completed_tick = 3600;
    impl.checkpoint_candidate = std::move(candidate);
    impl.checkpoint_bytes = std::make_shared<const std::vector<std::uint8_t>>(std::vector<std::uint8_t>{1});
    impl.checkpoint_description = "Fixture save"; impl.checkpoint_date = "2026-12-25";
    impl.checkpoint_bound_peers.clear();
    for (const auto& held : room->snapshot.seats) impl.checkpoint_bound_peers.push_back(held.peer);
    impl.checkpoint_bindings = viewer::reconcile_checkpoint_bindings(display_roster(*impl.checkpoint_candidate), {}, {}, impl.checkpoint_bound_peers,
        lobby_names_of(*room), saved_names_of(*impl.checkpoint_candidate));
    impl.checkpoint_applied = false; impl.checkpoint_problem.clear(); impl.checkpoint_status.clear();
    ++impl.checkpoint_request;
    impl.rows_signature.clear(); impl.checkpoint_signature.clear();
    return true;
}

// The first player's saved-seat list, opened as a click would.
bool EawrLanLobby::open_saved_seat_choices() {
    auto* panel = EAWR_CONTROL(Control, "EAWR_GC_CHECKPOINT");
    if (panel == nullptr) return false;
    const auto combos = panel->find_children("*", "OptionButton", true, false);
    if (combos.is_empty()) return false;
    Object* child = combos[0];
    auto* combo = Object::cast_to<OptionButton>(child);
    if (combo == nullptr || combo->is_disabled()) return false;
    combo->show_popup();
    return true;
}

bool EawrLanLobby::refuse_fixture(const std::string& code) {
    Impl& impl = *impl_;
    const auto room = match_->lobby_state();
    if (!room || room->snapshot.phase != net::LobbyPhase::staging || !impl.galactic_backend) return false;
    const std::string message = "reconstructed section differs: galactic-ai@1234 (fixture)";
    if (impl.host) {
        impl.checkpoint_problem = message; impl.checkpoint_problem_code = code; impl.checkpoint_problem_code_for = message;
        impl.checkpoint_applied = false; impl.checkpoint_status.clear();
    }
    report_checkpoint_refusal(code, message, impl.host);
    impl.rows_signature.clear(); impl.checkpoint_signature.clear();
    return true;
}

bool EawrLanLobby::press_load_without_old_battle_history() {
    auto* panel = EAWR_CONTROL(Control, "EAWR_GC_CHECKPOINT");
    if (panel == nullptr) return false;
    for (int i = 0; i < panel->get_child_count(); ++i) {
        auto* button = Object::cast_to<EawrUiButton>(panel->get_child(i));
        if (button != nullptr && utf8(button->get_text()) == "Load without old battle history" && !button->is_disabled()) {
            button->emit_signal("pressed"); return true;
        }
    }
    return false;
}

void EawrLanLobby::select_checkpoint_seat(const int64_t index, const int64_t peer) {
    Impl& impl = *impl_;
    const auto room = match_->lobby_state();
    if (!impl.host || !room || room->snapshot.phase != net::LobbyPhase::staging || !impl.checkpoint_candidate
        || impl.checkpoint_recover.valid() || index < 0 || peer < 0 || static_cast<std::size_t>(peer) >= impl.checkpoint_bindings.size()) return;
    const auto roster = display_roster(*impl.checkpoint_candidate);
    auto humans = viewer::checkpoint_humans(roster);
    for (const auto& seat : viewer::checkpoint_departed(roster)) humans.push_back(seat); // #7876: departed seats follow the active ones
    const auto joins = join_choices(*impl.galactic_backend, roster);
    auto& binding = impl.checkpoint_bindings[static_cast<std::size_t>(peer)];
    // Entries 0..humans-1 are the saved seats (active, then departed); the entries after them are the factions to join (#7869).
    if (static_cast<std::size_t>(index) >= humans.size() + joins.size()) return;
    if (static_cast<std::size_t>(index) >= humans.size()) {
        const auto& join = joins[static_cast<std::size_t>(index) - humans.size()];
        if (binding.seat.value == 0 && binding.player == join.player) return;
        binding.seat = sim::SeatId{}; binding.player = join.player;
    } else {
        const auto& saved = humans[static_cast<std::size_t>(index)];
        if (binding.seat == saved.seat_id) return;
        binding.seat = saved.seat_id; binding.player = saved.player;
    }
    lobby_line("a saved seat was reassigned by the host: the saved game must be applied again");
    ++impl.checkpoint_request;
    impl.galactic_backend->clear_checkpoint(); impl.checkpoint_applied = false;
    impl.checkpoint_problem.clear(); impl.checkpoint_status.clear(); impl.checkpoint_signature.clear();
}

void EawrLanLobby::apply_checkpoint_selection() {
    Impl& impl = *impl_;
    const auto room = match_->lobby_state();
    if (!impl.host || !room || room->snapshot.phase != net::LobbyPhase::staging
        || !impl.checkpoint_candidate || !impl.checkpoint_bytes || !impl.galactic_options || impl.checkpoint_prepare.active() || impl.checkpoint_prepare.finishing()
        || impl.checkpoint_recover.valid()) {
        lobby_line(std::string("Apply saved seats pressed, nothing started: ")
            + (!impl.host || !room || room->snapshot.phase != net::LobbyPhase::staging ? "the room is not in staging"
               : !impl.checkpoint_candidate || !impl.checkpoint_bytes ? "no saved game is chosen or it is still being read"
               : !impl.galactic_options ? "the campaign settings are not loaded yet"
               : impl.checkpoint_recover.valid() ? "the old battle history is being removed"
               : "a restore is already running"));
        return;
    }
    lobby_line("Apply saved seats pressed (" + std::to_string(room->snapshot.seats.size()) + " players in the room)");
    const auto& candidate = *impl.checkpoint_candidate;
    const auto& roster = candidate.original_roster;
    const auto saved_roster = display_roster(candidate);
    const auto humans = viewer::checkpoint_humans(saved_roster);
    const auto departed = viewer::checkpoint_departed(saved_roster);
    const auto joins = join_choices(*impl.galactic_backend, saved_roster);
    impl.checkpoint_problem.clear(); impl.checkpoint_status.clear(); impl.checkpoint_recoverable = false;
    // A peer without a saved seat joins the save (#7869). With fewer peers than saved humans (#8890) the unclaimed saved seats are
    // played by the computer from the load (a deliberate deviation from retail, which hides such a save); the host is always present.
    if (room->snapshot.seats.empty()) {
        impl.checkpoint_problem = "checkpoint: missing_human_seat";
        lobby_line("saved seats refused: the room has no players");
        return;
    }
    // #9796: an assignment that does not fit the save (another player count, a seat two players hold, a seat or faction the save
    // cannot take) is fitted again, never refused: every fitting entry stays, the others take a free saved seat or join.
    {
        const auto fitted = viewer::normalize_checkpoint_bindings(saved_roster, impl.checkpoint_bindings, room->snapshot.seats.size(), joins);
        if (fitted != impl.checkpoint_bindings) {
            lobby_line("the saved seats did not fit the " + std::to_string(room->snapshot.seats.size())
                + " players in the room: every player now has a seat of the save or joins it");
            impl.checkpoint_bindings = fitted;
        }
    }
    std::set<sim::SeatId> assigned;
    std::set<sim::galactic::PlayerId> joined;
    std::size_t active_mapped = 0;
    for (const auto& binding : impl.checkpoint_bindings) {
        if (binding.seat.value == 0) {
            if (std::none_of(joins.begin(), joins.end(), [&](const auto& join) { return join.player == binding.player; })) {
                impl.checkpoint_problem = "checkpoint: extra_seat_faction_unknown";
                lobby_line("saved seats refused: " + impl.checkpoint_problem);
                return;
            }
            joined.insert(binding.player);
            continue;
        }
        if (!assigned.insert(binding.seat).second) {
            impl.checkpoint_problem = "checkpoint: duplicate_saved_seat"; lobby_line("saved seats refused: two players were given the same saved seat"); return;
        }
        if (std::any_of(departed.begin(), departed.end(), [&](const auto& seat) { return seat.seat_id == binding.seat && seat.player == binding.player; })) {
            joined.insert(binding.player); // a departed seat taken back (#7876): its faction has a human again
            continue;
        }
        if (std::none_of(humans.begin(), humans.end(), [&](const auto& seat) {
            return seat.seat_id == binding.seat && seat.player == binding.player;
        })) { impl.checkpoint_problem = "checkpoint: unknown_saved_human_seat"; lobby_line("saved seats refused: a player was given a seat that is not a saved human seat"); return; }
        ++active_mapped;
    }
    if (active_mapped > humans.size()) {
        impl.checkpoint_problem = "checkpoint: duplicate_saved_seat";
        lobby_line("saved seats refused: more players than saved human seats were mapped");
        return;
    }
    if (active_mapped < humans.size())
        lobby_line("Humans present " + std::to_string(active_mapped) + " of " + std::to_string(humans.size()) + "; the AI takes the other saved human seats");
    // The save's settings and faction rows over the room's options: one helper, shared with the GC acceptance mode's reload.
    const auto options = viewer::checkpoint_room_options(*impl.galactic_options, roster, humans, candidate.seed, assigned, joined);
    // The options and every faction owner change together, before the backend captures the exact room.
    if (!match_->lobby_galactic_checkpoint(options, impl.checkpoint_bindings)) {
        const auto current = match_->lobby_state();
        impl.checkpoint_problem = current && current->notice ? current->notice->message : "Saved faction assignment refused";
        lobby_line("saved seats refused by the room: " + impl.checkpoint_problem);
        return;
    }
    const auto configured = match_->lobby_state();
    if (!configured) return;
    // Restore refusal retains these visible room choices for Apply/Retry. The pending
    // candidate keeps Start disabled until successful selection or explicit New Campaign.
    impl.checkpoint_applied = false;
    // The restore line itself (with the elapsed time) comes from the running job; nothing refuses a restore that is still running.
    const auto request = ++impl.checkpoint_request;
    lobby_line("saved seats accepted (" + std::to_string(active_mapped) + " saved humans, " + std::to_string(joined.size()) + " joining); the saved game is being restored");
    core::gc_load::trace.begin("mp_restore_host", true); // #8912: finished with the 'restore finished' line below
    impl.checkpoint_restore_epoch = impl.galactic_backend->selection_epoch() + 1;
    (void)impl.checkpoint_prepare.submit(request, configured->snapshot, std::chrono::steady_clock::now(),
        [backend = impl.galactic_backend, snapshot = configured->snapshot,
        roster, bindings = impl.checkpoint_bindings, bytes = impl.checkpoint_bytes,
        display = GalacticLobbyBackend::DisplayText{impl.checkpoint_description, impl.checkpoint_date},   // #11140: the guests keep the early offer
        epoch = impl.checkpoint_restore_epoch](const std::atomic<bool>& cancel) mutable {
        // #8912: the offer goes out as soon as the saved game's identity is known, so the other players restore while this host does.
        return backend->prepare_checkpoint(snapshot, std::move(roster), std::move(bindings), std::move(bytes), epoch, &cancel,
            [backend](GalacticLobbyBackend::EarlyOffer offer) { backend->stage_early_offer(std::move(offer)); },
            std::move(display));
    }, &GalacticLobbyBackend::same_checkpoint_room);
    impl.rows_signature.clear(); impl.checkpoint_signature.clear();
}

void EawrLanLobby::refresh_checkpoint_staging() {
    Impl& impl = *impl_;
    auto room = match_->lobby_state();
    if (!room || !state_->dialog || !impl.galactic_backend) return;
    if (options_.fixture_waiting_banner && impl.host) {
        room->connections_pending = true;
        room->start_enabled = false;
        room->start_reason = lobby_connections_waiting;
    }
    const bool staging = room->snapshot.phase == net::LobbyPhase::staging;
    // #6121: a guest who joins, leaves or leaves and rejoins after Load Game changes which peers hold the room's seats. The assignment
    // is fitted to the room again, keeping the host's choices, so every human has a saved seat and the combo, Apply and Retry all
    // work; a restore already applied is void (the backend refuses a changed room) and Apply is needed again. A duplicate the host
    // picks on purpose is left alone: Apply names it.
    std::vector<net::PeerIndex> room_peers;
    for (const auto& seat : room->snapshot.seats) room_peers.push_back(seat.peer);
    if (impl.host && staging && impl.checkpoint_candidate && !impl.checkpoint_prepare.active()
        && (impl.checkpoint_bindings.size() != room_peers.size() || impl.checkpoint_bound_peers != room_peers)) {
        impl.checkpoint_bindings = viewer::reconcile_checkpoint_bindings(display_roster(*impl.checkpoint_candidate),
            impl.checkpoint_bindings, impl.checkpoint_bound_peers, room_peers, lobby_names_of(*room), saved_names_of(*impl.checkpoint_candidate));
        impl.checkpoint_bound_peers = std::move(room_peers);
        lobby_line("the players in the room changed (" + std::to_string(impl.checkpoint_bound_peers.size()) + " now): the saved seats are fitted again and the saved game must be applied again");
        impl.galactic_backend->clear_checkpoint(); impl.checkpoint_applied = false;
        impl.checkpoint_problem.clear(); impl.checkpoint_status.clear(); impl.checkpoint_signature.clear(); impl.rows_signature.clear();
    }
    // #7878: the restore ended because the room really changed: apply the saved seats again, now fitted to the new room. When
    // they no longer fit (a human is missing or extra) the refusal names the change and what is needed.
    if (impl.checkpoint_reapply_request != 0) {
        const bool current = impl.checkpoint_reapply_request == impl.checkpoint_request;
        impl.checkpoint_reapply_request = 0;
        if (current && impl.host && staging && impl.checkpoint_candidate && impl.checkpoint_bytes && !impl.checkpoint_prepare.active()) {
            const auto before = impl.checkpoint_problem;
            apply_checkpoint_selection();
            const std::string change = impl.checkpoint_room_change.empty() ? std::string("The room changed while the save was restoring.")
                                                                           : impl.checkpoint_room_change;
            if (impl.checkpoint_prepare.active()) impl.checkpoint_auto_request = impl.checkpoint_request;
            else if (impl.checkpoint_problem == before) impl.checkpoint_problem = change + " Apply the saved seats again.";
            else if (!impl.checkpoint_problem.empty())
                impl.checkpoint_problem = change + " The saved seats no longer fit the room (" + impl.checkpoint_problem + ").";
            impl.checkpoint_signature.clear();
        }
    }
    // The reconcile above clears the panel line; a room-change sentence that was not re-applied survives it (#7878).
    if (!impl.checkpoint_kept_problem.empty()) {
        if (impl.checkpoint_candidate && impl.checkpoint_problem.empty() && !impl.checkpoint_prepare.active())
            impl.checkpoint_problem = impl.checkpoint_kept_problem;
        impl.checkpoint_kept_problem.clear(); impl.checkpoint_signature.clear();
    }
    auto button = [&](const char* id, const char* caption, const char* anchor) {
        auto* found = EAWR_CONTROL(EawrUiButton, id);
        if (!found) {
            const auto* area = find_gadget(*state_->dialog, anchor);
            if (!area) return;
            found = memnew(EawrUiButton); found->set_text(caption); found->set_fit_to_rect(true);
            const auto rect = local_rect(*state_->dialog, *area);
            found->set_position(rect.position); found->set_size(rect.size);
            state_->dialog->frame->add_child(found); state_->controls[id] = found;
            found->connect("pressed", callable_mp(this, &EawrLanLobby::on_pressed).bind(String(id)));
        }
        found->set_visible(impl.host);
        found->set_disabled(!staging || (std::string_view(id) == "EAWR_GC_LOAD_GAME"
            && (impl.checkpoint_read.valid() || impl.checkpoint_listing.valid())));
    };
    button("EAWR_GC_LOAD_GAME", "Load Game", "IDC_SELECT_OFFICIAL_MAPS");
    button("EAWR_GC_NEW_CAMPAIGN", "New Campaign", "IDC_SELECT_CUSTOM_MAPS");
    // Keep the campaign tabs within the list's own rectangle, leaving the save controls in place.
    const auto* list_area = find_gadget(*state_->dialog, "IDC_STAGING_MAP_LIST");
    if (auto* list = EAWR_CONTROL(EawrUiList, "IDC_STAGING_MAP_LIST"); list && impl.host && list_area) {
        // The list's authored rectangle: the tabs take its top strip, a small gap follows, the list gets the rest.
        const Rect2 rect = local_rect(*state_->dialog, *list_area);
        constexpr float tab_height = 28.0F;
        // The saved-game panel takes the whole list rectangle, tab strip included: no tab shows through it.
        const bool panel_up = impl.checkpoint_candidate.has_value() || impl.galactic_backend->checkpoint_view().has_value();
        EawrUiButton* tabs[2]{};
        for (int i = 0; i != 2; ++i) {
            const char* id = i == 0 ? "EAWR_GC_TAB_MP" : "EAWR_GC_TAB_COOP";
            auto* tab = EAWR_CONTROL(EawrUiButton, id);
            if (!tab) {
                tab = memnew(EawrUiButton);
                tab->set_fit_to_rect(true);
                state_->dialog->frame->add_child(tab);
                state_->controls[id] = tab;
                tab->connect("pressed", callable_mp(this, &EawrLanLobby::on_pressed).bind(String(id)));
            }
            const char* key = i == 0 ? "TEXT_MULTIPLAYER" : "TEXT_COOP";
            tab->set_text(resources_->text && resources_->text->contains(key)
                ? resolved(resources_->text, key) : String(i == 0 ? "Multiplayer" : "Co-op"));
            tab->set_visible(!panel_up && (i == 0 ? impl.tab_multiplayer_shown : impl.tab_coop_shown));
            tab->set_disabled(!staging || panel_up);
            tabs[i] = tab;
        }
        // Each caption gets the width it needs, so a long one ("MULTIPLAYER") is not cut at the tab's edge.
        auto widths = viewer::campaign_tab_widths(rect.size.x, tabs[0]->get_combined_minimum_size().x, tabs[1]->get_combined_minimum_size().x);
        if (!impl.tab_multiplayer_shown) widths = {0.0F, rect.size.x};
        else if (!impl.tab_coop_shown) widths = {rect.size.x, 0.0F};
        tabs[0]->set_position(rect.position);
        tabs[0]->set_size(Vector2(widths.multiplayer, tab_height));
        tabs[1]->set_position(rect.position + Vector2(widths.multiplayer, 0));
        tabs[1]->set_size(Vector2(widths.coop, tab_height));
        const float header = tab_height + viewer::campaign_tab_gap;
        list->set_position(rect.position + Vector2(0, header));
        list->set_size(rect.size - Vector2(0, header));
    }

    const auto checkpoint = impl.galactic_backend->checkpoint_view();
    const auto transfer = impl.galactic_backend->checkpoint_progress();
    std::vector<std::pair<std::uint32_t, std::string>> room_names;
    if (const auto room = match_->lobby_state()) for (const auto& seat : room->snapshot.seats) room_names.emplace_back(seat.peer, seat.selection.name);
    // #8950: a guest refused the save this host is still restoring: the refusal becomes the host's own problem line and the restore
    // stops at its next phase boundary, as with Cancel restore. Apply saved seats starts a new one.
    if (impl.host && viewer::checkpoint_refusal_ends_host_restore(impl.checkpoint_prepare.active(), impl.checkpoint_restore_epoch, transfer)) {
        lobby_line("a player refused the saved game: the host's own restore is stopped");
        ++impl.checkpoint_request;
        impl.checkpoint_prepare.cancel();
        impl.galactic_backend->clear_checkpoint(transfer.refusal->message); impl.checkpoint_applied = false;
        impl.checkpoint_problem = viewer::checkpoint_transfer_problem(transfer.refusal, room_names);
        impl.checkpoint_problem_code = transfer.refusal->code; impl.checkpoint_problem_code_for = impl.checkpoint_problem;
        impl.checkpoint_status.clear(); impl.checkpoint_signature.clear(); impl.rows_signature.clear();
    }
    std::string problem = impl.host ? impl.checkpoint_problem : viewer::checkpoint_transfer_problem(transfer.refusal, room_names);
    // #9795: the host reads its own restore problem first; a refusal that only the transfer holds (a guest that went silent) is the
    // cause shown when it has none, never an empty one.
    bool transfer_cause = false;
    if (impl.host && problem.empty()) {
        problem = viewer::checkpoint_transfer_problem(transfer.refusal, room_names);
        transfer_cause = !problem.empty();
    }
    // #8952: a refused restore reads as a plain sentence in the panel and the header (the host's own refusal, a guest's refusal as the
    // host sees it, the host's refusal as a guest sees it), and is announced once as a chat line (the host also gets the popup).
    std::string refused_plain;
    {
        std::string code;
        bool restore_refusal = false;
        if (impl.host && !problem.empty() && !transfer_cause) {
            restore_refusal = impl.checkpoint_problem_code_for == problem;
            if (restore_refusal) code = impl.checkpoint_problem_code;
        } else if (transfer.refusal && !viewer::checkpoint_refusal_is_cancel(transfer.refusal->message)) {
            restore_refusal = true;
            code = transfer.refusal->code;
        }
        if (restore_refusal) {
            report_checkpoint_refusal(code, problem, impl.host);
            const auto lookup = [this](const std::string_view text_key) { return utf8(resolved(resources_->text, std::string(text_key))); };
            const auto refusal = viewer::checkpoint_refusal_text(code, lookup);
            refused_plain = refusal.wait;   // the header and the wait line: one short line
            problem = refusal.sentence();   // the panel row: the plain reason and what to do
        } else if (problem.empty()) {
            impl.checkpoint_refusal_announced.clear();   // the next refusal is announced again
        }
    }
    // #7858: a restore in progress is a busy line with its elapsed time, on the host (own restore, then the guests') and on a guest.
    const auto now = std::chrono::steady_clock::now();
    std::string status = impl.host ? impl.checkpoint_status : std::string{};
    std::chrono::steady_clock::duration restoring{};
    bool restoring_now = false;
    const auto own_step = impl.galactic_backend->restore_step();
    if (impl.host && impl.checkpoint_prepare.active()) {
        restoring = now - impl.checkpoint_prepare.started(); restoring_now = true;
        status = viewer::checkpoint_restoring_text(restoring, false, own_step.first, own_step.second);
    } else if (impl.host && impl.checkpoint_prepare.finishing()) {
        // The cancelled worker is still ending: no new restore starts beside it (#7858).
        status = viewer::checkpoint_finishing_text();
    } else if (impl.host && checkpoint && impl.checkpoint_applied && !transfer.agreed && !transfer.refusal) {
        restoring = now - impl.checkpoint_wait_started; restoring_now = true;
        // The slowest guest's step (the host's own restore is over here).
        std::uint32_t slowest = own_step.second, steps = 0;
        for (const auto& row : transfer.restoring) { steps = row.steps; slowest = std::min(slowest, row.step); }
        status = viewer::checkpoint_restoring_text(restoring, true, steps ? slowest : 0, steps);
    } else if (!impl.host && !transfer.restored && !transfer.refusal) {
        if (const auto elapsed = impl.galactic_backend->restore_elapsed()) {
            restoring = *elapsed; restoring_now = true;
            status = viewer::checkpoint_restoring_text(restoring, false, own_step.first, own_step.second);
        } else if (impl.galactic_backend->restore_finishing()) {
            status = viewer::checkpoint_finishing_text();
        }
    }
    // Past the slow mark the host may stop waiting: the Apply button turns into Cancel restore.
    const bool cancel_offered = impl.host && restoring_now && restoring >= viewer::checkpoint_restore_slow_after;
    const bool pending = impl.checkpoint_read.valid() || !problem.empty() || !status.empty()
        || (impl.checkpoint_candidate && !impl.checkpoint_applied);
    // Owner 2026-11-19: nothing stays silently greyed. The header line always says what the room waits for: this player's restore,
    // the content still loading, who still checks the host's mods, which guest still loads the saved game.
    const auto player_name = [&room](const net::PeerIndex peer) {
        for (const auto& seat : room->snapshot.seats) if (seat.peer == peer) return seat.selection.name;
        return std::string{};
    };
    {
        // One log line whenever a player's ready or mod-check state changes (what the owner needs to see why Start stays off).
        std::string players;
        for (const auto& seat : room->snapshot.seats) {
            const auto check = std::find_if(room->mod_checks.begin(), room->mod_checks.end(), [&](const auto& row) { return row.peer == seat.peer; });
            players += (players.empty() ? "" : "; ") + seat.selection.name + (seat.ready ? ": ready" : ": not ready")
                + (!room->mod_checks_known || check == room->mod_checks.end() ? "" : check->done ? ", mods checked"
                    : check->prompt_open ? ", mod prompt open" : ", still checking mods");
        }
        if (players != impl.logged_room_players) { impl.logged_room_players = players; lobby_line("players: " + players); }
    }
    model::LobbyWaitInput waiting;
    if (impl.host && impl.checkpoint_prepare.active()) waiting.restoring = status;
    else if (!impl.host && restoring_now) waiting.restoring = status;
    else if (impl.host && ((impl.checkpoint_prepare.finishing() && refused_plain.empty()) || (checkpoint && impl.checkpoint_applied && !transfer.agreed && !transfer.refusal)))
        waiting.restoring = status;
    waiting.restore_refused = refused_plain;   // #8952: never an idle "Waiting for every player ..." after a refusal
    if (impl.host) waiting.content_loading = impl.pending_text;
    if (room->mod_checks_known)
        for (const auto& check : room->mod_checks) if (!check.done) (check.prompt_open ? waiting.answering_mods : waiting.checking_mods).push_back(player_name(check.peer));
    if (impl.host && checkpoint && impl.checkpoint_applied && !transfer.agreed && !transfer.refusal)
        for (const auto peer : impl.galactic_backend->checkpoint_unrestored_peers()) waiting.loading_saved_game.push_back(player_name(peer));
    if (impl.host && staging) waiting.start_off = room->start_reason;
    // A guest whose save is restored has a greyed button and nothing to do: its header says what it waits for, too.
    if (!impl.host && staging && room->saved_game_restored) waiting.start_off = room->ready_reason;
    const auto wait_line = model::lobby_wait_line(waiting);
    if (auto* label = EAWR_CONTROL(EawrUiLabel, "IDC_INTERNET_DIALOG_HEADER")) {
        const auto title = utf8(resolved(resources_->text, impl.host ? "TEXT_INTERNET_HOST_GAME_TITLE" : "TEXT_INTERNET_JOIN_GAME_TITLE"));
        auto header_status = impl.checkpoint_listing.valid() && impl.checkpoint_listing_request == impl.checkpoint_request
            ? std::string("Checking saved games")
            : !checkpoint && !impl.checkpoint_candidate ? (!refused_plain.empty() ? refused_plain : !problem.empty() ? problem : !status.empty() ? status : impl.checkpoint_list_note) : std::string{};
        if (header_status.empty()) header_status = wait_line;
        label->set_text(text(viewer::checkpoint_staging_title(title, header_status)));
    }
    if (!checkpoint && !impl.checkpoint_candidate) {
        if (auto* panel = EAWR_CONTROL(Control, "EAWR_GC_CHECKPOINT")) panel->hide();
    } else {
        const auto roster = checkpoint ? checkpoint->roster : display_roster(*impl.checkpoint_candidate);
        const auto tick = checkpoint ? checkpoint->completed_tick : impl.checkpoint_candidate->saved.completed_tick;
        const auto& bindings = impl.host ? impl.checkpoint_bindings : checkpoint->bindings;
        std::vector<net::PeerIndex> peers;
        if (checkpoint) peers = checkpoint->peers;
        else for (const auto& seat : room->snapshot.seats) peers.push_back(seat.peer);
        const auto manifest = impl.galactic_backend->checkpoint_manifest();
        const auto description = impl.host ? net::sanitize_lan_menu_text(impl.checkpoint_description, net::save_description_limit)
            : manifest ? manifest->description : std::string{};
        const auto date = impl.host ? net::sanitize_lan_menu_text(impl.checkpoint_date, net::save_date_limit)
            : manifest ? manifest->date : std::string{};
        const auto faction_name = [this](const std::string& faction) {
            return resources_->text ? model::faction_display_name(*resources_->content->catalog, &*resources_->text, faction) : faction;
        };
        const auto model = viewer::checkpoint_lobby_model(impl.host, staging, roster, tick, bindings, peers,
            match_->view().seat, transfer, description, date,
            problem, faction_name, status, [this](const std::string& key) { return utf8(resolved(resources_->text, key)); });
        if (auto* maps = EAWR_CONTROL(Control, "IDC_STAGING_MAP_LIST")) maps->hide();
        auto* panel = EAWR_CONTROL(Control, "EAWR_GC_CHECKPOINT");
        const auto* area = find_gadget(*state_->dialog, "IDC_STAGING_MAP_LIST");
        if (!area) return;
        const auto rect = local_rect(*state_->dialog, *area);
        if (!panel) {
            panel = memnew(Control); panel->set_position(rect.position); panel->set_size(rect.size);
            state_->dialog->frame->add_child(panel); state_->controls["EAWR_GC_CHECKPOINT"] = panel;
        }
        panel->show();
        std::string signature = impl.host ? "host" : "joiner";
        signature += roster.campaign + std::to_string(tick);
        signature += staging ? "S" : "F";
        signature += cancel_offered ? "X" : "-";   // the bottom button's job (Apply or Cancel restore) changes with it
        const bool recover_offered = impl.host && impl.checkpoint_recoverable && !cancel_offered && !impl.checkpoint_recover.valid();
        signature += recover_offered ? "R" : "-";  // the extra row for Load without old battle history
        // Rebuild controls when their enabled state changes, even if the roster is unchanged.
        signature += model.can_assign ? "A" : "-";
        signature += impl.checkpoint_bytes ? "B" : "-";
        signature += impl.checkpoint_prepare.active() ? "P" : "-";
        signature += impl.checkpoint_prepare.finishing() ? "F" : "-";
        signature += impl.checkpoint_recover.valid() ? "C" : "-";
        for (const auto& seat : room->snapshot.seats) signature += "|" + std::to_string(seat.peer) + seat.selection.name;
        for (const auto& binding : bindings) signature += ":" + std::to_string(binding.seat.value) + "/" + std::to_string(binding.player);
        if (signature != impl.checkpoint_signature) {
            impl.checkpoint_signature = signature;
            while (panel->get_child_count()) { auto* child = panel->get_child(0); panel->remove_child(child); memdelete(child); }
            auto* summary = memnew(EawrUiList);
            summary->set_name("CheckpointSummary");
            // #11138: the seat rows keep a fixed area (at most 3 rows) and scroll; the summary above and the buttons below never move or overlap.
            const std::size_t visible_rows = std::min<std::size_t>(room->snapshot.seats.size(), 3U);
            const float row_height = std::min(30.0F, rect.size.y / static_cast<float>(visible_rows + 3U));
            const float summary_height = impl.host ? std::max(row_height, rect.size.y - row_height * static_cast<float>(visible_rows + (recover_offered ? 2U : 1U))) : rect.size.y;
            summary->set_size(Vector2(rect.size.x, summary_height)); panel->add_child(summary);
            impl.checkpoint_status_signature.clear();
            if (impl.host) {
                auto humans = viewer::checkpoint_humans(roster);
                const auto active_humans = humans.size();
                for (const auto& seat : viewer::checkpoint_departed(roster)) humans.push_back(seat); // #7876
                const auto joins = join_choices(*impl.galactic_backend, roster);
                auto* seat_scroll = memnew(ScrollContainer);
                seat_scroll->set_name("CheckpointSeatScroll");
                seat_scroll->set_horizontal_scroll_mode(ScrollContainer::SCROLL_MODE_DISABLED);
                seat_scroll->set_position(Vector2(0, summary_height));
                seat_scroll->set_size(Vector2(rect.size.x, row_height * static_cast<float>(visible_rows)));
                panel->add_child(seat_scroll);
                auto* seat_rows = memnew(Control);
                seat_rows->set_custom_minimum_size(Vector2(rect.size.x, row_height * static_cast<float>(room->snapshot.seats.size())));
                seat_scroll->add_child(seat_rows);
                for (std::size_t i = 0; i < room->snapshot.seats.size(); ++i) {
                    auto* combo = memnew(EawrUiCombo); combo->set_fit_to_longest_item(false); combo->set_clip_text(true);
                    combo->set_position(Vector2(0, row_height * static_cast<float>(i)));
                    combo->set_size(Vector2(rect.size.x, row_height)); seat_rows->add_child(combo);
                    combo->set_text_overrun_behavior(TextServer::OVERRUN_TRIM_ELLIPSIS);
                    const std::string& name = room->snapshot.seats[i].selection.name;
                    std::vector<std::string> chosen; // the selected entry behind the name: the full note, then the short one
                    const auto add_choice = [&](const std::string& assignment, const std::string& remark, const bool selected) {
                        combo->add_item(text(name + assignment + remark));
                        if (!selected) return;
                        combo->select(combo->get_item_count() - 1);
                        chosen = {assignment + remark, assignment};
                    };
                    for (std::size_t j = 0; j < humans.size(); ++j) {
                        const auto& saved = humans[j];
                        const auto player = std::find_if(roster.players.begin(), roster.players.end(), [&](const auto& row) { return row.player == saved.player; });
                        add_choice(" -> seat " + std::to_string(saved.seat_id.value)
                                + " / " + (player == roster.players.end() ? "unknown" : faction_name(player->faction)),
                            j >= active_humans ? " (left, take it back)" : "", i < bindings.size() && bindings[i].seat == saved.seat_id);
                    }
                    // #7869: a peer beyond the save's humans joins the save: after the saved seats the combo offers "Join <faction>" for every
                    // faction it may play (a shared seat beside the saved players, or an AI faction it takes over), never a refusal.
                    for (std::size_t j = 0; j < joins.size(); ++j) {
                        const bool held = std::any_of(roster.seats.begin(), roster.seats.end(), [&](const auto& seat) {
                            return seat.kind == sim::SeatKind::human && seat.player == joins[j].player; });
                        add_choice(" -> Join " + faction_name(joins[j].faction), held ? " (shared)" : " (takes over the AI)",
                            i < bindings.size() && bindings[i].seat.value == 0 && bindings[i].player == joins[j].player);
                    }
                    fit_seat_choice(*combo, name, chosen);
                    combo->set_disabled(!model.can_assign || impl.checkpoint_prepare.active() || impl.checkpoint_prepare.finishing() || impl.checkpoint_recover.valid());
                    combo->connect("item_selected", callable_mp(this, &EawrLanLobby::select_checkpoint_seat).bind(static_cast<int64_t>(i)));
                }
                auto* apply = memnew(EawrUiButton); apply->set_text(cancel_offered ? "Cancel restore" : "Apply saved seats / Retry"); apply->set_fit_to_rect(true);
                apply->set_disabled(!model.can_assign || (!cancel_offered && (!impl.checkpoint_bytes || impl.checkpoint_prepare.active() || impl.checkpoint_prepare.finishing() || impl.checkpoint_recover.valid()))); panel->add_child(apply);
                fit_panel_button(*apply, Rect2(0, rect.size.y - row_height, rect.size.x, row_height));
                apply->connect("pressed", callable_mp(this, cancel_offered ? &EawrLanLobby::cancel_checkpoint_restore : &EawrLanLobby::apply_checkpoint_selection));
                if (recover_offered) {
                    auto* recover = memnew(EawrUiButton); recover->set_text("Load without old battle history"); recover->set_fit_to_rect(true);
                    recover->set_name("LoadWithoutOldBattleHistory");
                    recover->set_tooltip_text("Drops the finished-battle records an older build wrote. Planets, fleets, heroes, credits and the AI stay exactly as saved.");
                    panel->add_child(recover);
                    fit_panel_button(*recover, Rect2(0, rect.size.y - row_height * 2.0F, rect.size.x, row_height));
                    recover->connect("pressed", callable_mp(this, &EawrLanLobby::load_without_old_battle_history));
                }
            }
        }
        std::string status_signature;
        for (const auto& line : model.rows) status_signature += "|" + line;
        if (impl.checkpoint_status_signature != status_signature) {
            impl.checkpoint_status_signature = std::move(status_signature);
            auto* summary = Object::cast_to<EawrUiList>(panel->get_child(0));
            if (summary) {
                summary->clear();
                for (const auto& line : model.rows) summary->add_item(text(line), Ref<Texture2D>(), false);
            }
        }
    }
    if (!checkpoint && !impl.checkpoint_candidate) {
        if (auto* maps = EAWR_CONTROL(Control, "IDC_STAGING_MAP_LIST")) maps->show();
    }
    // The host waits for every guest's restore (`agreed`); a guest only for its own (#6128: `agreed` is never set on a guest).
    const bool blocked = viewer::checkpoint_start_blocked(impl.host, pending, transfer.refusal.has_value(), checkpoint.has_value(), transfer);
    if (blocked) {
        impl.start_enabled = false;
        if (auto* accept = EAWR_CONTROL(EawrUiButton, "IDC_LAN_START_GAME_BUTTON")) {
            accept->set_disabled(true); accept->set_tooltip_text("Apply the saved seats and wait for every private restore to agree.");
        }
    }
}
} // namespace eawr::presentation::godot_backend
