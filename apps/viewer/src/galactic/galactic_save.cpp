#include "galactic_save.hpp"
#include "auto_summary_hint.hpp"
#include "galactic_save_hints.hpp"
#include "save_input.hpp"
#include "options_screen.hpp"
#include "galactic_mode_internal.hpp"
#include "battle_seat_view.hpp"
#include "galactic_error_log.hpp"
#include "ui/kit.hpp"
#include "ui/battle_overlay.hpp"
#include "viewer_path.hpp"
#include "viewer_mounted_mods.hpp"
#include "saved_games.hpp"
#include "settings_store.hpp"
#include "../key_map_input.hpp"
#include "ui/input_routing.hpp"
#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/platform/saved_games.hpp"
#include <godot_cpp/classes/base_button.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/item_list.hpp>
#include <godot_cpp/classes/line_edit.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/text_server.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <chrono>
#include <mutex>
#include <thread>
#include <algorithm>
#include <filesystem>
#include <sstream>
#include <limits>
#include <map>
#include <utility>

using namespace godot;
namespace eawr::presentation::godot_backend {
namespace {
std::string utf8(const String& text) { return std::string(text.utf8().get_data()); }
using galactic_view::ViewHints;
using galactic_view::view_hints;
std::int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}
std::filesystem::path save_directory(const GalacticMode::Options& options) {
    if (options.restore_save && !options.restore_save->directory.empty()) return options.restore_save->directory;
    if (!options.save_directory.empty()) return options.save_directory;
    return ViewerPath{utf8(OS::get_singleton()->get_user_data_dir())}.native() / "saves";
}
void configure_save_repository(platform::LiveGameSession::Options& live, const GalacticMode::Options& options) {
    if (live.saves.directory.empty()) live.saves.directory = ViewerPath::utf8(save_directory(options));
    // The CLI mount path does not convey launcher record identities. Do not
    // derive a portable identity or a display string from the local path.
    if (options.mounted_mods) live.saves.mounted_mods = *options.mounted_mods;
    else {
        live.saves.mounted_mods_snapshot = [] { return mounted_mod_description().value_or(mods::ModDescription{}); };
        live.saves.mounted_mods = live.saves.mounted_mods_snapshot();
    }
}
struct GalacticSaveControls::PendingErase {
    std::mutex mutex;
    std::optional<std::string> result;
};
GalacticSaveControls::GalacticSaveControls(GalacticMode::State& state) : state_(state) {}
GalacticSaveControls::~GalacticSaveControls() {
    // Async readers retain the old live pointer until they finish; join before its teardown.
    listing_.reset();
    if (loading_.valid()) loading_.wait();
    if (mod_check_.valid()) mod_check_.wait();
    if (options_ != nullptr && UtilityFunctions::is_instance_id_valid(options_id_)) {
        if (Node* parent = options_->get_parent()) parent->remove_child(options_);
        memdelete(options_);
    }
    if (layer_) { layer_->queue_free(); layer_ = nullptr; root_ = nullptr; }
}
bool GalacticSaveControls::visible() const noexcept { return root_ && root_->is_visible(); }
void GalacticSaveControls::message(std::string text) {
    text_ = std::move(text);
}
void GalacticSaveControls::open() {
    if (visible()) return;
    if (!state_.game || !state_.galaxy || (state_.loading && state_.loading->shown()) || state_.battle_load_closes_input()) return;
    if (!build_widgets() || !admission().open) return;
    centre_dialogs();
    state_.held.clear(); state_.orbiting = false;
    menu_selection_ = state_.map_input.selected;
    const auto frame = state_.game->frame(sim::SeatId{state_.galaxy->local.seat});
    if (frame.conflict) {
        paused_child_ = frame.conflict->id; child_was_paused_ = state_.game->battle_paused(paused_child_);
        if (auto feed = state_.game->battle_feed(paused_child_, sim::SeatId{state_.galaxy->local.seat})) feed->set_paused(true);
    } else {
        // One nested token, including when a player or conflict already owns a pause.
        state_.game->submit(platform::LiveGameOrder{sim::SeatId{state_.galaxy->local.seat}, sim::galactic::PauseGalaxy{}, {}});
        galaxy_pause_ = true;
    }
    root_->show(); show_screen(Screen::escape);
}
void GalacticSaveControls::close() {
    if (!visible() || token_ || loading_.valid() || pending_loaded_child_
        || modal_ == Modal::progress_save || modal_ == Modal::progress_load) return;
    observe_world_selection();
    if (galaxy_pause_ && state_.game && state_.galaxy)
        state_.game->submit(platform::LiveGameOrder{sim::SeatId{state_.galaxy->local.seat}, sim::galactic::ResumeGalaxy{}, {}});
    if (paused_child_ && state_.game && state_.galaxy)
        if (auto feed = state_.game->battle_feed(paused_child_, sim::SeatId{state_.galaxy->local.seat})) feed->set_paused(child_was_paused_);
    listing_.reset();
    galaxy_pause_ = false; paused_child_ = 0; root_->hide();
    pending_quick_load_ = false; modal_ = Modal::none; modal_root_->hide(); quick_route_ = false;
}
// WGS-59: quick load with no quick-save file does nothing, and must not open the menu or check mods.
static bool quick_save_exists(const GalacticMode::Options& options) {
    std::error_code error;
    return std::filesystem::exists(save_directory(options) / "Quick Save.eawrsave", error);
}
bool GalacticSaveControls::input(const Ref<InputEvent>& event) {
    if (event.is_null()) return false;
    if (const auto* key = Object::cast_to<InputEventKey>(event.ptr()); key && key->is_pressed() && !key->is_echo()
        && key->get_keycode() == KEY_ESCAPE) {
        if (!visible()) open();
        else if (modal_ != Modal::none) dismiss_modal();
        else if (screen_ != Screen::escape) show_screen(Screen::escape);
        else close();
        return true;
    }
    if (const auto* key = Object::cast_to<InputEventKey>(event.ptr())) {
        static const presentation::ui::PlayerSettings defaults{};
        const auto* saved = ActiveSettings::get();
        const auto bound = [&](const std::string_view command) {
            const auto chord = presentation::ui::effective_key(saved ? *saved : defaults, command);
            return chord ? presentation::ui::format_key_chord(*chord) : std::string{};
        };
        const auto save_key = bound("QUICK_SAVE");
        const auto load_key = bound("QUICK_LOAD");
        const auto pressed_chord = key_map_chord(*key);
        auto action = viewer::galactic::save_input_action({save_key, load_key},
            pressed_chord.key.empty() ? std::string{} : presentation::ui::format_key_chord(pressed_chord), key->is_pressed(),
            key->is_echo(), key->is_meta_pressed());
        // A rebound letter or digit must not fire while the player types in a name or chat box (F5 and F6 still do).
        const bool types = pressed_chord.key.size() == 1 && !pressed_chord.ctrl && !pressed_chord.alt;
        if (types && action != viewer::galactic::SaveInputAction::none && state_.host
            && input_focus(*state_.host->get_viewport()).text_focus)
            action = viewer::galactic::SaveInputAction::none;
        if (action != viewer::galactic::SaveInputAction::none) {
            if (token_ || loading_.valid() || pending_loaded_child_ || pending_quick_load_ || modal_ != Modal::none) {
                // Project busy-input policy: retain one F5 intent until the
                // current modal/result is dismissed; runtime parity is WGS-U04.
                if (action == viewer::galactic::SaveInputAction::quick_load) queued_quick_load_ = true;
                return true;
            }
            if (action == viewer::galactic::SaveInputAction::quick_load && !quick_save_exists(state_.options)) return true;
            const bool was_visible = visible(); open();
            if (!visible()) return true;
            quick_route_ = !was_visible;
            if (action == viewer::galactic::SaveInputAction::quick_save) save(true);
            else { pending_quick_load_ = true; list(); } // Wait for any list reader before replacing its retained owner.
            return true;
        }
    }
    return visible();
}
void GalacticSaveControls::list() {
    if (loading_.valid() || pending_loaded_child_ || !state_.game) return;
    listing_ = std::make_unique<viewer::ProgressiveSaveList>(save_directory(state_.options));
    const auto rows = listing_->snapshot(listing_version_);
    listed_.clear(); listing_pending_.clear();
    for (const auto& row : rows) { listed_.push_back(row.slot); listing_pending_.push_back(row.pending); }
    if (!listing_->problem().empty()) show_modal(Modal::acknowledgement, listing_->problem());
    else populate_slots();
}
std::string GalacticSaveControls::selected() const {
    if (selected_index_ < 0 || static_cast<std::size_t>(selected_index_) >= rows_.size()) return {};
    const auto index = rows_[static_cast<std::size_t>(selected_index_)];
    return index < listed_.size() ? listed_[index].name : std::string{};
}
void GalacticSaveControls::save(bool quick) {
    if (!state_.game || token_ || loading_.valid() || deleting_ || pending_loaded_child_ || modal_ != Modal::none) return;
    if (!quick && (!admission().save || screen_ != Screen::save)) return;
    auto name = quick ? std::string("Quick Save") : utf8(name_->get_text());
    if (name.empty()) return; // WGS-157: ordinary button does not submit empty edits.
    if (!quick && (viewer::galactic::reserved_save_name(name) || name == "Quick Save" || name == "Auto Save")) {
        // Native reserved filenames differ from FoC; keep them out of manual entry.
        name_->clear(); return;
    }
    std::string description;
    if (selected_index_ >= 0 && static_cast<std::size_t>(selected_index_) < rows_.size()) {
        const auto index = rows_[static_cast<std::size_t>(selected_index_)];
        if (index < listed_.size()) description = listed_[index].description;
    }
    if (!quick && viewer::galactic::selected_save_overwrite(name, description)) {
        pending_name_ = name; show_modal(Modal::overwrite, localized("TEXT_SAVE_CONFIRM")); return;
    }
    begin_progress(true, std::move(name), quick, quick);
}
void GalacticSaveControls::publish_save() {
    // WGS-157: the outer Save button ignores an empty edit, but the inner
    // submission boundary still owns its explicit empty-name acknowledgement.
    if (pending_name_.empty()) {
        show_modal(Modal::acknowledgement, localized("TEXT_ENTER_SAVE_NAME")); return;
    }
    platform::LiveSaveRequest request; request.seat = sim::SeatId{state_.galaxy->local.seat};
    request.name = pending_name_; request.overwrite = pending_overwrite_; request.quick = pending_quick_;
    request.autosave = pending_autosave_quit_;
    ViewHints hints{state_.acknowledged_battle_summary, state_.map_input.selected,
        state_.briefing_conflict, state_.briefing_done, state_.fleet_order_for_save(), {}, state_.story_gui_for_save()};
    const auto frame = state_.battle_dialog_frame();
    if (frame.auto_resolve_outcome
        && (frame.auto_resolve_outcome->invader == state_.galaxy->local.player || frame.auto_resolve_outcome->defender == state_.galaxy->local.player)
        && !hints.acknowledgement.contains(frame.auto_resolve_outcome->result.conflict)) {
        const auto planet = std::find_if(state_.metadata.planets.begin(), state_.metadata.planets.end(),
            [&](const auto& row) { return row.id == frame.auto_resolve_outcome->planet; });
        if (planet == state_.metadata.planets.end()) {
            show_modal(Modal::acknowledgement, "The battle summary's planet is unavailable."); return;
        }
        auto encoded = viewer::galactic::encode_auto_summary_hint(*frame.auto_resolve_outcome, planet->name);
        if (!encoded) { show_modal(Modal::acknowledgement, core::format_diagnostic(encoded.error())); return; }
        hints.automatic_summary = std::move(encoded).value();
    }
    if (state_.tactical) hints.battle = viewer::galactic::SavedBattleView{state_.conflict, request.seat, state_.tactical->save_view()};
    hints.build_tab = {request.seat, state_.production_tabs.space()};
    request.presentation_hints = view_hints(std::move(hints));
    token_ = state_.game->request_save(std::move(request));
    save_wait_.start(steady_ms(), state_.game->completed_tick());
    save_dialog_->frame->hide(); screen_ = Screen::escape;
    if (!state_.interactive) state_.game->advance_to(state_.game->completed_tick() + 1);
}
void GalacticSaveControls::load(std::string name) {
    if (!state_.game || token_ || loading_.valid() || mod_check_.valid() || deleting_ || pending_loaded_child_ || modal_ != Modal::none) return;
    if (name.empty()) {
        if (!admission().load || screen_ != Screen::load) return;
        name = selected();
    }
    if (name.empty()) return;
    if (listing_) {
        const auto found = std::find_if(listed_.begin(), listed_.end(), [&](const auto& slot) { return slot.name == name; });
        if (found != listed_.end()) {
            const auto index = static_cast<std::size_t>(found - listed_.begin());
            if (listing_pending_[index]) { listing_->prioritize(name); return; }
            if (found->diagnostic) { show_modal(Modal::acknowledgement, core::format_diagnostic(*found->diagnostic)); return; }
        }
    }
    begin_progress(false, std::move(name));
}
void GalacticSaveControls::erase() {
    if (!state_.game || token_ || loading_.valid() || deleting_ || modal_ != Modal::none) return;
    const auto name = selected(); if (name.empty()) return;
    pending_name_ = name; show_modal(Modal::erase, localized("TEXT_DELETE_CONFIRM"));
}
void GalacticSaveControls::begin_erase() {
    if (deleting_) return;
    deleting_ = std::make_shared<PendingErase>();
    const auto state = deleting_; const auto directory = save_directory(state_.options); const auto name = pending_name_;
    std::thread([state, directory, name] {
        const auto removed = platform::delete_saved_game(directory, name);
        if (removed) viewer::ProgressiveSaveList::notify_deleted(directory, name);
        const std::lock_guard lock(state->mutex);
        state->result = removed ? std::string{} : removed.error().message;
    }).detach();
}
bool GalacticSaveControls::refuse_load(std::string text, const bool at_start) {
    if (at_start) state_.failure = std::move(text);
    else show_modal(Modal::acknowledgement, std::move(text));
    return false;
}
std::string GalacticSaveControls::load_refusal(const core::Diagnostic& diagnostic, const std::string& name) const {
    const auto mounted = state_.options.mounted_mods.value_or(mounted_mod_description().value_or(mods::ModDescription{}));
    return viewer::saved_game_restore_refusal(diagnostic)
        + viewer::saved_game_refusal_mods(diagnostic, {save_directory(state_.options), name}, mounted);
}
bool GalacticSaveControls::restore_at_start(const std::string& name) {
    if (!state_.game || !state_.galaxy) return refuse_load("The campaign for this save did not start.", true);
    auto loaded = state_.game->prepare_load(name);
    if (!loaded) return refuse_load(load_refusal(loaded.error(), name), true);
    if (!accept_loaded(std::move(loaded).value(), true)) return false;
    started_from_save_ = true;
    return true;
}
bool GalacticSaveControls::accept_loaded(std::unique_ptr<platform::PreparedLiveRestore> prepared, const bool at_start) {
    // Validate selected seat against the restored layout before releasing any presentation.
    const auto seats = prepared->layout().seats;
    const auto seat = sim::SeatId{state_.galaxy->local.seat};
    if (std::none_of(seats.begin(), seats.end(), [seat](const auto& row) {
        return row.seat_id == seat && row.active && row.kind == sim::galactic::SeatKind::human;
    })) return refuse_load("The selected seat is unavailable in this save.", at_start);
    const auto restored_hash = prepared->state_sha256();
    platform::LiveGameSession::Options options; options.workers = state_.game->worker_count();
    configure_galactic_error_logging(options);
    const auto hints = view_hints(prepared->presentation_hints());
    std::shared_ptr<const platform::LiveAutoResolveOutcome> saved_summary;
    if (!hints.automatic_summary.empty()) {
        auto decoded = viewer::galactic::decode_auto_summary_hint(hints.automatic_summary);
        if (!decoded) return refuse_load(viewer::saved_game_restore_refusal(decoded.error(), viewer::SavedGameRestoreStage::reconstruction), at_start);
        saved_summary = std::move(decoded).value();
    }
    options.pacing = state_.interactive ? platform::LiveGameSession::Pacing::real_time : platform::LiveGameSession::Pacing::driven;
    options.story_movies = state_.interactive;
    options.await_presentation = true;
    configure_galactic_tick_hash(options, options.pacing == platform::LiveGameSession::Pacing::real_time, false); // #8432
    // AB-45: battles entered after a solo load follow the local profile too; a multiplayer save starts through its room.
    if (!state_.options.lan_start && local_manual_abilities()) options.manual_ability_players = {state_.galaxy->local.player};
    // The recorded interactive seat is retained by the restored owner.

    auto started = platform::LiveGameSession::start(std::move(prepared), options);
    if (!started) return refuse_load(viewer::saved_game_restore_refusal(started.error(), viewer::SavedGameRestoreStage::owner_start), at_start);
    const auto reconstruction_failure = [this, at_start](std::string text) {
        core::Diagnostic error; error.code = checkpoint::diagnostic_codes::restore_failed;
        error.message = std::move(text);
        return refuse_load(viewer::saved_game_restore_refusal(error), at_start);
    };
    const auto first = started.value()->frame();
    if (!first.latest) return reconstruction_failure("The restored galaxy is unavailable.");
    auto observer = galactic_view::build_live_view(*first.latest, state_.metadata, seat.value, state_.neutral_owner, state_.scene_objects);
    if (!observer.view) return reconstruction_failure(observer.failure);
    restored_hash_ = restored_hash; restored_tick_ = first.session_tick; restored_conflict_ = first.conflict ? first.conflict->id : 0;
    restored_child_tick_ = first.battle ? first.battle->completed_tick() : 0;
    UtilityFunctions::print("EAWR galactic: loaded campaign seed ", static_cast<int64_t>(started.value()->record().setup.seed));
    observe_world_selection();
    state_.release_battle_presentation(); state_.game->stop(); state_.game = std::move(started).value();
    state_.reset_story_gui(); // do not reuse another timeline's dialog state or feed cursors
    state_.story_gui_restore = hints.story_gui; // SGC-19: the loaded script does not repeat the calls it made before the save
    // #10366: the battle prompt and its camera flight belong to the old timeline too. A kept "zoom reported" id would hold a
    // restored Begin's flight open forever, and a kept press latch would leave the restored prompt's buttons dead.
    state_.conflict_zoom_started = state_.conflict_zoom_reported = 0;
    state_.conflict_zoom_facts.reset();
    if (state_.seat_flight().battle_zoom_active()) state_.seat_flight().end_battle_zoom();
    state_.apply_conflict_zoom_fade(0.0F);
    if (state_.battle_dialog) state_.battle_dialog->restart();
    state_.vote_trace = {};
    if (state_.story_text) state_.story_text->reset(); if (state_.story_summary) state_.story_summary->reset(); state_.story_hud.reset(); state_.map_input.combine_off_for.reset(); state_.map_input.gates.selection_locked = false; state_.destruction_hud.forced.clear(); state_.story_feed.reset(); state_.tutorial_arrows.arrows.clear(); state_.tutorial_planet_points.clear(); state_.story_hud_ticks = 0; state_.story_hud_reported.clear(); // a load recreates no story lock or flash
    state_.owner_lifetime = state_.game->lifetime(); galaxy_pause_ = false; paused_child_ = 0;
    const auto held_summary = first.summary_hold;
    if (held_summary && hints.acknowledgement.contains(held_summary))
        state_.game->reconcile_battle_summary(seat, held_summary);
    state_.restored_auto_summary = std::move(saved_summary);
    state_.advised_outcome = {}; // WAR-64: the restored summary was announced before the save; re-prime on the next look
    // WGUI-71/WGP-122: the loaded game is a new timeline: hint deadlines and indices restart (the loaded frame then gets
    // the restored-save delay), hint data is resolved again for the loaded local faction, and the Droid Log archive of
    // the old timeline is dropped; the hints checkbox is kept.
    galactic_view::restart_hint_timeline(state_.advisor_hints); state_.hint_clock_seen = false; state_.hint_data_resolved = false;
    state_.galactic_hint_keys.clear(); state_.hint_sound.clear(); state_.jump_sound.clear(); // WGP-18: a held jump of the old timeline must not play for a reused fleet id
    state_.advisor_archive.clear(); ++state_.advisor_archive_revision;
    state_.orbit_landing_view = {}; state_.orbit_landing_event_cursor = 0; // the loaded session counts its events and conflicts anew
    state_.audio_event_cursor = 0; state_.acknowledged_battle_summary = hints.acknowledgement; state_.presented_conflict.reset();
    state_.briefing_conflict = hints.briefing; state_.briefing_done = hints.briefing_done;
    state_.restored_battle_view = hints.battle;
    // Clear the previous planet's ground lock before the restored selection applies its own restrictions.
    state_.production_tabs = {};
    if (hints.build_tab.space_for(seat)) state_.production_tabs.press_space();
    state_.fleet_gui_indices = hints.fleet_indices; state_.fleet_layout_dirty = true;
    state_.reset_fleet_projection();
    state_.map_input.selected = hints.selected; state_.selected_planet = hints.selected; state_.selected_hud = {};
    state_.held.clear(); state_.orbiting = false; state_.scrolling = false; state_.scroll_hold.end();
    state_.displayed_snapshot.reset(); state_.published_snapshot.reset(); state_.unchanged_snapshot.reset(); state_.snapshot_events.clear(); state_.pause_guard = {}; state_.player_pause = {}; state_.speed_guard.reset();
    state_.corruption_visuals.reset(); state_.corruption_publication.reset();
    for (auto& particles : state_.corruption_particles) particles.reset();
    state_.corruption_lines.reset(); state_.corruption_paths.reset(); state_.corruption_path_quads = 0;
    state_.corruption_uploaded_quads.clear(); state_.corruption_quads.clear(); state_.corruption_particle_layers.clear();
    state_.economy_hud_snapshot.reset(); state_.hud_facts_snapshot.reset(); state_.hud_command_key.reset(); state_.hud_label_key.reset(); state_.reset_label_placement();
    state_.weapon_menu.applied.reset(); state_.hud_choices_rows_owner.reset(); state_.hud_choices_planet = 0;
    state_.income_labels_snapshot.reset();
    if (!state_.refresh_game()) { message(state_.failure); return false; }
    state_.update_hud(); menu_selection_ = state_.map_input.selected;
    const auto loaded_frame = state_.game->frame(sim::SeatId{state_.galaxy->local.seat});
    // A restored battle is waited for only while this seat mounts it or its join is open. A seat that stayed on the galaxy
    // (no battle player, join decided) never signals readiness, so waiting would hold its load forever; service() drops
    // the wait when an open join resolves to that.
    if (const auto conflict = loaded_frame.conflict;
        conflict && viewer::galactic::battle_mount_awaited(loaded_frame, sim::SeatId{state_.galaxy->local.seat})) {
        pending_loaded_child_ = conflict->id; message("Loading space battle…");
    } else {
        finish_load();
    }
    return true;
}
void GalacticSaveControls::finish_load() {
    ++completed_loads_;
    state_.game->presentation_ready(); message("Game loaded."); modal_ = Modal::none;
    if (modal_root_) modal_root_->hide(); // widgets are built lazily; a start restore has none
    close();
}
void GalacticSaveControls::prepare_reviewed_load(presentation::ui::SavedGameRequest request) {
    approved_load_ = std::move(request);
    show_modal(Modal::progress_load, localized("TEXT_SAVELOAD_LOADING_MSG"));
}
void GalacticSaveControls::service() {
    using namespace std::chrono_literals;
    if (visible()) { centre_dialogs(); observe_world_selection(); position_dates(); }
    if (visible() && modal_ == Modal::checking_mods && !state_.options.mounted_mods && !mounted_mods_ready()) {
        if (!digest_wait_) digest_wait_ = mods::ContentDigests::screen_wait_lease();
    } else digest_wait_.reset();
    if (deleting_) {
        std::optional<std::string> result;
        { const std::lock_guard lock(deleting_->mutex); result = deleting_->result; }
        if (result) {
            deleting_.reset();
            if (visible()) {
                if (!result->empty()) show_modal(Modal::acknowledgement, *result);
                else if (screen_ != Screen::escape) list();
            }
        }
    }
    if (listing_ && listing_->version() != listing_version_) {
        std::uint64_t version{};
        auto rows = listing_->snapshot(version);
        if (version != listing_version_) {
            listing_version_ = version;
            if (rows.size() != listed_.size()) {
                listed_.clear(); listing_pending_.clear();
                for (auto& row : rows) {
                    listed_.push_back(std::move(row.slot)); listing_pending_.push_back(row.pending);
                }
                populate_slots();
            } else {
                for (std::size_t i = 0; i < rows.size(); ++i) {
                    listed_[i] = std::move(rows[i].slot); listing_pending_[i] = rows[i].pending;
                }
            }
        }
    }
    if (visible() && !mod_check_.valid() && !loading_.valid()
        && (modal_ == Modal::progress_save || modal_ == Modal::progress_load || modal_ == Modal::checking_mods)
        && (modal_ != Modal::checking_mods || state_.options.mounted_mods || mounted_mods_ready())
        && fade_.is_valid() && !fade_->is_running() && modal_dialog_->frame->get_modulate().a >= 1.0F) {
        fade_.unref(); ++requests_after_fade_;
        if (modal_ == Modal::progress_save) publish_save();
        else if (approved_load_) {
            // Only the explicit yes/no result (or equal mods) reaches restore,
            // after the progress dialog has faded in.
            auto* owner = state_.game.get();
            const auto request = *std::exchange(approved_load_, std::nullopt);
            loading_name_ = request.name;
            loading_ = std::async(std::launch::async, [owner, name = request.name] { return owner->prepare_load(name); });
        }
        else {
            const auto mounted = state_.options.mounted_mods.value_or(mounted_mod_description().value_or(mods::ModDescription{}));
            const presentation::ui::SavedGameRequest request{save_directory(state_.options), pending_name_};
            mod_check_ = std::async(std::launch::async, [request, mounted] { return viewer::saved_game_mod_prompt(request, mounted); });
        }
    }
    if (mod_check_.valid() && mod_check_.wait_for(0s) == std::future_status::ready) {
        auto checked = mod_check_.get();
        if (!mod_review_.waiting()) { /* Cancel discarded this check; keep the list and owner. */ }
        else if (!checked) { static_cast<void>(mod_review_.answer(false)); (void)refuse_load(core::format_diagnostic(checked.error()), false); }
        else if (mod_review_.complete(std::move(checked).value())) {
            if (auto request = mod_review_.proceed()) prepare_reviewed_load(std::move(*request));
            else show_modal(Modal::mod_confirmation, mod_review_.prompt());
        }
    }
    if (queued_quick_load_ && modal_ == Modal::none && !deleting_ && !loading_.valid() && !token_ && !pending_loaded_child_
        && !quick_save_exists(state_.options)) queued_quick_load_ = false; // the save it waited for failed
    if (queued_quick_load_ && modal_ == Modal::none && !deleting_ && !loading_.valid() && !token_ && !pending_loaded_child_) {
        const bool was_visible = visible(); open();
        if (visible()) {
            queued_quick_load_ = false; pending_quick_load_ = true;
            quick_route_ = !was_visible; list();
        }
    }
    if (pending_quick_load_ && modal_ == Modal::none && !deleting_ && !loading_.valid() && !token_ && !pending_loaded_child_) {
        const auto found = std::find_if(listed_.begin(), listed_.end(), [](const auto& slot) { return slot.name == "Quick Save"; });
        const auto index = static_cast<std::size_t>(found - listed_.begin());
        if (found != listed_.end() && index < listing_pending_.size() && listing_pending_[index]) {
            if (listing_) listing_->prioritize("Quick Save");
        } else { pending_quick_load_ = false; load("Quick Save"); }
    }
    // #8807: a multiplayer save waits for a barrier with every other peer. One that comes to nothing gives up, so the
    // progress dialog (and with it Resume and the quit) is never held for ever.
    if (token_ && state_.game) {
        const bool barrier_open = state_.game->save_barrier_open();
        if (barrier_open) ++save_barrier_frames_;
        const auto& match = state_.options.lan_match;
        const bool player_missing = match && !barrier_open && viewer::galactic::lan_player_missing(match->view());
        if (save_wait_.expired(match != nullptr, steady_ms(), state_.game->completed_tick(), barrier_open, player_missing)
            && !state_.game->terminal_save_outcome(token_))
            static_cast<void>(state_.game->cancel_save(token_, localized("TEXT_EAWR_SAVE_NO_ANSWER")));
    }
    if (token_ && state_.game) if (const auto terminal = state_.game->terminal_save_outcome(token_)) {
        const auto& outcome = *terminal;
        if (pending_autosave_quit_) {
            pending_autosave_quit_ = false; state_.leave_requested = true; // WGS-165/145: no toast, no hold-back
            quit_autosave_phase_ = outcome.phase;
        } else if (outcome.phase == platform::LiveSavePhase::completed) {
            ++completed_saves_;
            // #8807: written from this PC's last agreed state after the match ended; the other players did not agree to it.
            show_modal(Modal::acknowledgement, outcome.local_continuation
                ? localized("TEXT_SAVED_OK") + "\n" + localized("TEXT_EAWR_SAVE_THIS_PC_ONLY")
                : localized("TEXT_SAVED_OK"));
        } else show_modal(Modal::acknowledgement, outcome.diagnostic ? outcome.diagnostic->message : localized("TEXT_SAVE_FAILED"));
        token_ = 0;
    }
    if (loading_.valid() && loading_.wait_for(0s) == std::future_status::ready) {
        auto loaded = loading_.get();
        if (!loaded) (void)refuse_load(load_refusal(loaded.error(), loading_name_), false);
        else (void)accept_loaded(std::move(loaded).value());
    }
    if (pending_loaded_child_ && state_.game) {
        const auto frame = state_.game->frame(sim::SeatId{state_.galaxy->local.seat});
        const bool mounted = state_.tactical && state_.game->battle_is_ready(pending_loaded_child_);
        // A join that was open at save time resolves after the load: a seat that ends up with no battle player (stay-out) stays
        // on the galaxy and never mounts, so its wait is over too (also when the conflict is gone).
        const bool still_awaited = frame.conflict && frame.conflict->id == pending_loaded_child_
            && viewer::galactic::battle_mount_awaited(frame, sim::SeatId{state_.galaxy->local.seat});
        if (mounted || !still_awaited) { pending_loaded_child_ = 0; finish_load(); }
    }
    const bool busy = token_ != 0 || loading_.valid() || pending_loaded_child_ != 0
        || pending_quick_load_ || modal_ != Modal::none;
    const auto enabled = admission();
    const bool has_selection = selected_index_ >= 0 && static_cast<std::size_t>(selected_index_) < rows_.size()
        && rows_[static_cast<std::size_t>(selected_index_)] < listed_.size();
    const bool ready_selection = has_selection && !listing_pending_[rows_[static_cast<std::size_t>(selected_index_)]];
    const auto key = static_cast<std::uint32_t>(screen_) * 64U + (deleting_ ? 32U : 0U) + (ready_selection ? 16U : 0U) + (busy ? 8U : 0U)
        + (enabled.save ? 4U : 0U) + (enabled.load ? 2U : 0U) + (has_selection ? 1U : 0U);
    if (buttons_.empty() || button_key_ == key) return;
    button_key_ = key;
    for (auto* button : buttons_) {
        const String name = button->get_name();
        bool disabled = busy;
        if (name == "IDC_SAVE_GAME") disabled |= screen_ != Screen::escape || !enabled.save;
        else if (name == "IDC_LOAD_GAME") disabled |= screen_ != Screen::escape || !enabled.load;
        else if (name == "IDC_GAME_OPTIONS_RESUME") disabled |= screen_ != Screen::escape;
        else if (name == "IDC_SAVE_GAME_BUTTON") disabled |= deleting_ || !enabled.save;
        else if (name == "IDC_LOAD_GAME_BUTTON") disabled |= deleting_ || !enabled.load || !ready_selection;
        else if (name == "IDC_DELETE_GAME_BUTTON") disabled |= deleting_ || !has_selection;
        else if (name == "IDC_INGAME_OPTIONS" || name == "IDC_GAME_OPTIONS_QUIT") disabled |= screen_ != Screen::escape;
        button->set_disabled(disabled);
    }
}
std::string GalacticSaveControls::report_json() const {
    std::ostringstream out;
    out << "{\"visible\":" << (visible() ? "true" : "false") << ",\"saved\":" << completed_saves_
        << ",\"loaded\":" << completed_loads_ << ",\"restored_tick\":" << restored_tick_
        << ",\"restored_hash\":" << galactic_detail::json(restored_hash_)
        << ",\"started_from_save\":" << (started_from_save_ ? "true" : "false")
        << ",\"restored_conflict\":" << restored_conflict_ << ",\"restored_child_tick\":" << restored_child_tick_
        << ",\"screen\":" << galactic_detail::json(screen_ == Screen::save ? "save" : screen_ == Screen::load ? "load" : "escape")
        << ",\"modal\":" << static_cast<int>(modal_) << ",\"modal_admissions\":" << modal_admissions_
        << ",\"world_leaks\":" << (world_leaks_ + (visible() && state_.map_input.selected != menu_selection_ ? 1 : 0))
        << ",\"requests_after_fade\":" << requests_after_fade_ << ",\"save_barrier_frames\":" << save_barrier_frames_
        << ",\"quick_load_queued\":" << (queued_quick_load_ ? "true" : "false")
        << ",\"provider_seams\":[\"save-owner tutorial/movie/letterbox admission\",\"recording repository/admission\"]"
        << ",\"widget_failure\":" << galactic_detail::json(widget_failure_)
        << ",\"message\":" << galactic_detail::json(text_) << ",\"controls\":[";
    bool first = true;
    for (const auto& [name, control] : controls_) {
        if (!first) out << ','; first = false; const auto rect = control->get_global_rect();
        out << "{\"name\":\"" << name << "\",\"rect\":[" << rect.position.x << ',' << rect.position.y
            << ',' << rect.size.x << ',' << rect.size.y << "]}";
    }
    out << "]}"; return out.str();
}
} // namespace eawr::presentation::godot_backend
