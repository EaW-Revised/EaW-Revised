#include "eawr/core/text.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/core/load_profile.hpp"
#include "live_session_view.hpp"
#include "live_pose_lookup.hpp"
#include "story_attachment.hpp"
#include "eawr/platform/cheat_announcement.hpp"
#include "settings_store.hpp"
#include "ability_end_log.hpp"
#include "laser_clip.hpp"
#include "eawr/presentation/particles/lane_guard.hpp"
#include "eawr/presentation/ui/pads.hpp"

#include "shutdown_trace.hpp"
#include "frame_timer.hpp"

#include "eawr/platform/live_ai.hpp"
#include "eawr/presentation/live/base_shield_dome.hpp"
#include "eawr/presentation/live/land_attack_clips.hpp"
#include "eawr/presentation/live/land_console.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include "eawr/presentation/live/unit_fade.hpp"
#include "eawr/presentation/ui/production.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/units/content_selection.hpp"

#include "viewer_path.hpp"

#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <functional>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "live_session_internal.hpp"

namespace eawr::presentation::godot_backend {
namespace tactical = sim::tactical;
using namespace live_session_detail;

namespace {

// #497: how many shooter and target pairs the report keeps the first hit of.
constexpr std::size_t first_hits_limit = 4096;
// #535: how many rows the report's fading_log keeps (one row a fading entity a reached tick).
constexpr std::size_t fading_log_limit = 8192;

// bind_frame_units has already bound these slots this frame. They cannot be released until
// the next bind. Each ascending pass owns its cursor and falls back for every unlisted ID.
[[nodiscard]] std::optional<std::size_t> visible_ship_at(
    const std::span<const LiveSessionView::VisibleUnit> visible, std::size_t& cursor, const sim::EntityId id) {
    while (cursor < visible.size() && visible[cursor].entity < id) ++cursor;
    if (cursor < visible.size() && visible[cursor].entity == id) return visible[cursor].ship;
    return std::nullopt;
}

} // namespace

void LiveSessionView::apply_time() {
    if (!session_) return;
    if (options_.lan) {
        // Only local loading/results gate admission; the agreed player hold is
        // serviced by the network adapter while its world remains frozen.
        session_->set_paused(phase_ != Phase::running && phase_ != Phase::quitting);
        return;
    }
    if (session_->agreed_pacing()) return; // loading, Begin and results are local presentation only
    session_->set_paused((phase_ != Phase::running && phase_ != Phase::quitting) || !time_.running());
    session_->set_target_rate(time_.target_rate());
}

void LiveSessionView::loading_complete() {
    if (!session_ || phase_ != Phase::loading) return;
    phase_ = Phase::ready;
    ready_tick_ = session_->completed_tick();
    // Driven capture/replay harnesses explicitly admit Begin after finalization.
    // Interactive local battles retain the WBF-10 barrier for the player's input.
    if (!options_.begin_barrier.value_or(options_.real_time)) begin();
}

void LiveSessionView::begin() {
    if (phase_ != Phase::ready) return;
    phase_ = Phase::running;
    begin_tick_ = session_->completed_tick();
    begin_frame_ = shown_frames();
    battle_clock_start_ = std::chrono::steady_clock::now();
    driven_origin_frame_ = last_shown_;
    apply_time();
}

void LiveSessionView::press_pause() {
    if (options_.view_only) return;
    if (options_.lan) {
        if (phase_ != Phase::running) return;
        // The agreed shared pause is the only state a press acts on; any seat may pause or resume (#7973).
        const auto view = options_.lan->view();
        const bool sent = options_.lan->request_pause(!view.clock_paused);
        godot::UtilityFunctions::print("EAWR net event=pause-press tick=", static_cast<std::int64_t>(view.session_tick),
            " agreed=", view.clock_paused ? "paused" : "running", " target=", view.clock_paused ? "resume" : "pause",
            " outcome=", sent ? "sent" : "refused");
        return;
    }
    if (phase_ == Phase::ready) { begin(); return; }
    if (phase_ != Phase::running) return;
    if (session_ && session_->agreed_pacing()) {
        if (time_.press_pause(session_->completed_tick())) {
            godot::UtilityFunctions::print("EAWR net event=pause-press tick=", static_cast<std::int64_t>(session_->completed_tick()),
                " target=", time_.paused() ? "pause" : "resume", " outcome=sent");
            session_->set_paused(time_.paused());
        }
        return;
    }
    if (session_ && time_.press_pause(session_->completed_tick())) apply_time();
}

void LiveSessionView::set_retreat_flight(std::optional<RetreatFlightSetup> setup) {
    if (!setup) {
        retreat_flight_ = {};
        return;
    }
    retreat_flight_.setup = std::move(setup);
}

// #4444 (FS-R07, FC-R04, FC-R05, RC-07): while a retreat cinematic plays, the retreating ships are drawn staged around
// the entry marker and flown along the departure direction by the simulation's cinematic frame k. The simulation holds
// them where they stood; only the drawn pose, the object fade and the engine brightness change here, so every consumer
// of the frame's poses (hull, emitters, effects) agrees on where the ship is.
void LiveSessionView::apply_retreat_flight(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population, std::vector<live::LiveUnitPose>& poses) {
    namespace camera = presentation::camera;
    auto& flight = retreat_flight_;
    flight.opacity.clear();
    flight.brightness.clear();
    const auto views = latest->retreat_views();
    if (!flight.setup || views.empty() || views.front().state.phase != sim::tactical::RetreatPhase::escaping) {
        flight.planned = false;
        flight.plan.clear();
        flight.order.clear();
        flight.jumped.clear();
        return;
    }
    const auto& state = views.front().state;
    const auto& setup = *flight.setup;
    if (!flight.planned) {
        // The roster that has a model and is drawn (FS-R07: only members with a model enter the cinematic roster).
        // WR-85: the craft of an escaping squadron depart with it, so they fly with the roster (whether the debug
        // build's cinematic roster counts them is unverified, RC-07).
        std::set<sim::EntityId> roster(state.actors.begin(), state.actors.end());
        for (const auto& squadron : latest->squadrons())
            if (roster.contains(squadron.container)) roster.insert(squadron.members.begin(), squadron.members.end());
        std::vector<camera::RetreatFlightMember> members;
        for (const live::LiveUnitPose& pose : poses) {
            if (!roster.contains(pose.entity)) continue;
            const auto ship = ship_of(pose.entity, pose.type, pose.owner);
            if (!ship) continue;
            if (const auto present = population.live_ship_model_present(*ship); present && !*present) continue;
            camera::RetreatFlightMember member;
            member.id = pose.entity;
            if (const auto box = population.live_ship_box(*ship)) {
                const auto& rows = box->model_to_world.rows;
                double scale = 1.0;
                const double column_x = static_cast<double>(rows[0][0].raw()) / sim::math::Fixed::scale;
                const double column_y = static_cast<double>(rows[1][0].raw()) / sim::math::Fixed::scale;
                const double column_z = static_cast<double>(rows[2][0].raw()) / sim::math::Fixed::scale;
                const double length = std::sqrt(column_x * column_x + column_y * column_y + column_z * column_z);
                if (length > 0.0) scale = length;
                const float width = std::max(box->high[0] - box->low[0], box->high[1] - box->low[1]);
                member.radius = static_cast<float>(0.5 * static_cast<double>(width) * scale);
            }
            if (pose.instance != nullptr && pose.instance->durability)
                member.max_health = static_cast<float>(static_cast<double>(pose.instance->durability->max_hull.raw())
                    / sim::math::Fixed::scale);
            members.push_back(member);
        }
        flight.plan = camera::plan_retreat_flight(members, setup.geometry);
        flight.order.clear();
        for (std::size_t index = 0; index < flight.plan.size(); ++index) flight.order.emplace(flight.plan[index].id, index);
        flight.planned = true;
    }
    if (flight.plan.empty()) return;
    // The battle presents between its last two ticks; the flight moves with the presented fraction of a frame.
    const double lag = std::clamp(presented_tick_ - static_cast<double>(latest->completed_tick()), -1.0, 0.0);
    const double position = std::max(0.0, static_cast<double>(state.cinematic_frame) + lag);
    const auto whole = static_cast<std::uint32_t>(std::floor(position));
    const float fraction = static_cast<float>(position - std::floor(position));
    const std::size_t count = flight.plan.size();
    const float yaw = camera::retreat_flight_yaw_degrees(setup.geometry.departure_direction);
    auto& report = retreat_flight_report_;
    report.ships_max = std::max(report.ships_max, count);
    report.frame_max = std::max(report.frame_max, whole);
    for (live::LiveUnitPose& pose : poses) {
        const auto found = flight.order.find(pose.entity);
        if (found == flight.order.end()) continue;
        const std::size_t n = found->second;
        const float distance = camera::retreat_flight_distance(n, count, whole, setup.rates, fraction);
        const auto& staged = flight.plan[n].staged;
        const std::array<float, 3> at{staged[0] + setup.geometry.departure_direction[0] * distance,
            staged[1] + setup.geometry.departure_direction[1] * distance,
            staged[2] + setup.geometry.departure_direction[2] * distance};
        pose.position = {static_cast<double>(at[0]), static_cast<double>(at[1]), static_cast<double>(at[2])};
        pose.yaw_degrees = static_cast<double>(yaw);
        pose.roll_degrees = 0.0;
        pose.pitch_degrees = 0.0;
        const float dx = at[0] - setup.eye[0];
        const float dy = at[1] - setup.eye[1];
        const float dz = at[2] - setup.eye[2];
        const float fade = camera::retreat_object_fade(std::sqrt(dx * dx + dy * dy + dz * dz), setup.fade_begin, setup.fade_end);
        if (fade < 1.0F) flight.opacity[pose.entity] = fade;
        report.distance_max = std::max(report.distance_max, distance);
        report.opacity_min = std::min(report.opacity_min, fade);
        if (const auto brightness = camera::retreat_engine_brightness(n, whole, fraction)) flight.brightness[pose.entity] = *brightness;
        if (const auto accelerates = camera::retreat_flight_accelerates_at(n, count, setup.rates);
            accelerates && whole >= *accelerates && flight.jumped.insert(pose.entity).second) {
            flight.jumps.push_back({pose.entity, pose.type, pose.owner, pose.position});
            ++report.jumps;
        }
    }
    report.brightened_max = std::max(report.brightened_max, flight.brightness.size());
}

void LiveSessionView::set_cinematic_pacing(const bool on) {
    if (!session_ || options_.lan || session_->agreed_pacing()) return;
    if (time_.set_cinematic_pacing(on, session_->completed_tick())) apply_time();
}

bool LiveSessionView::request_speed(const std::uint32_t step) {
    if (options_.view_only) return false;
    if (session_ && phase_ == Phase::running && session_->agreed_pacing()) {
        if (step >= ui::speed_step_rates.size()) return false;
        session_->set_target_rate(ui::speed_step_rates[step]);
        return true;
    }
    return options_.lan && phase_ == Phase::running && options_.lan->request_speed(step);
}

void LiveSessionView::press_fast_forward() {
    if (options_.view_only) return;
    if (phase_ != Phase::running) return;
    if (options_.lan) {
        // #5355 (TP-MP06): the shared 2x (speed step 4) and back to the default step through the agreed options input,
        // one request in flight; the local 120 of TM-03 is never used in multiplayer.
        const auto view = options_.lan->view();
        if (view.clock_paused || !lan_gameplay_enabled(view)) return;
        const auto agreed = ui::speed_step_rates[std::min<std::size_t>(view.options.tactical_speed, ui::speed_step_rates.size() - 1)];
        shared_speed_.observe(agreed, view.session_tick);
        // The press acts on what the button shows (the request in flight, else the agreed rate): a press on a lit
        // button always asks for the nominal 30, even while this seat's own 2x request is still in flight.
        const auto target = ui::shared_fast_forward_target(shared_speed_.shown(agreed));
        const auto step = target == ui::shared_fast_forward_rate ? static_cast<std::uint32_t>(ui::speed_step_rates.size() - 1)
                                                                 : ui::default_speed_step;
        const char* outcome = "sent";
        if (!shared_speed_.begin(agreed, target, view.session_tick)) outcome = "in-flight";
        else if (!options_.lan->request_speed(step)) { shared_speed_.reset(); outcome = "refused"; }
        else shared_fast_forward_pressed_ = target == ui::shared_fast_forward_rate; // immediate feedback until the next frame
        godot::UtilityFunctions::print("EAWR net event=speed-press tick=", static_cast<std::int64_t>(view.session_tick),
            " agreed=", static_cast<std::int64_t>(agreed), " target=", static_cast<std::int64_t>(target), " outcome=", outcome);
        return;
    }
    if (session_) if (const auto pace = session_->agreed_pacing()) {
        // #5355 (TP-MP06): the agreed battle-child clock toggles the shared 2x, one request in flight at a time.
        shared_speed_.observe(pace->target_rate, session_->completed_tick());
        const auto target = ui::shared_fast_forward_target(shared_speed_.shown(pace->target_rate));
        if (!pace->paused && shared_speed_.begin(pace->target_rate, target, session_->completed_tick())) {
            session_->set_target_rate(target);
            shared_fast_forward_pressed_ = target == ui::shared_fast_forward_rate; // immediate feedback until the next frame
        }
        return;
    }
    if (session_ && time_.press_fast_forward(session_->completed_tick())) apply_time();
}

void LiveSessionView::resume() {
    if (options_.view_only) return;
    if (options_.lan) {
        if (phase_ == Phase::running) (void)options_.lan->request_pause(false);
        return;
    }
    if (phase_ == Phase::ready) { begin(); return; }
    if (phase_ != Phase::running) return;
    if (session_ && session_->agreed_pacing()) {
        static_cast<void>(time_.resume(session_->completed_tick())); session_->set_paused(false); return;
    }
    if (session_ && time_.resume(session_->completed_tick())) apply_time();
}

void LiveSessionView::quit() {
    godot::UtilityFunctions::print("EAWR live session quit requested in phase ", static_cast<int>(phase_));
    if (options_.lan) godot::UtilityFunctions::print("EAWR net event=quit-request tick=", session_ ? session_->completed_tick() : 0,
        " reason=", phase_ == Phase::results ? "return-from-results" : "local-leave");
    if (options_.lan && try_abort_lan(*options_.lan, std::function<void()>([this] { if (session_) session_->stop(); }))) {
        // MP-33: no tick can consume Quit while the other player is still reviewing.
        // Join the driver before closing the transport it owns.
        phase_ = Phase::returning;
        quit_ = true;
        return;
    }
    if (phase_ == Phase::results || phase_ == Phase::ready
        || (options_.lan && options_.lan->view().phase == LanPhase::ended)) {
        phase_ = Phase::returning;
        quit_ = true;
        return;
    }
    if (phase_ != Phase::running || !scheduler_ || !session_) return;
    ui::TacticalIntent intent;
    intent.verb = ui::TacticalVerb::intentional_quit;
    intent.origin = ui::CommandOrigin::hud_button;
    if (!command_sink()->issue(intent)) return;
    phase_ = Phase::quitting;
    local_quit_issued_ = true;
    // The scheduled command needs one tick even when Quit was pressed while paused.
    static_cast<void>(time_.resume(session_->completed_tick()));
    if (session_->agreed_pacing()) session_->set_paused(false); // explicit Quit must reach an unpaused child
    else apply_time();
    if (!options_.real_time) session_->advance_to(scheduler_->open_tick() + 1U);
}

bool LiveSessionView::leave() {
    godot::UtilityFunctions::print("EAWR live session leave requested in phase ", static_cast<int>(phase_));
    const Phase before = phase_;
    quit();
    if (phase_ == before) return false;
    return true;
}

std::optional<double> LiveSessionView::clone_birth_tick(const std::size_t ship) const {
    for (const auto* clones : {&active_clones_, &retiring_clones_}) {
        for (const auto& active : *clones) {
            if (death_clones_.at(active.unit).ship == ship)
                return static_cast<double>(active.death_tick > 0 ? active.death_tick - 1U : 0U);
        }
    }
    return std::nullopt;
}

core::Result<BattleScene::Update> LiveSessionView::frame(BattleScene& population, GodotRenderer& renderer,
                                                     const double delta) {
    // Both effects and audio finish reading the preceding frame before this producer runs again.
    wreck_ends_.clear();
    const auto* player_settings = ActiveSettings::get();
    show_energy_bars_ = player_settings && player_settings->gameplay.show_energy_bars;
    if (trace_frames_) {
        clock_trace_.valid = false;
        clock_trace_.frame_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count();
        clock_trace_.newest_published_us = 0.0;
    }
    particles::lane::guard_main(); // L1.2: counts a main-thread call while a lane job owns this state; never aborts
    FrameTimer frame_timer(trace_frames_ ? &live_frame_ms_ : nullptr);
    arrival_slots_.population = &population;
    arrival_slots_.renderer = &renderer;
    // Render-thread work bound: at most options_.arrival_slot_budget (default 8) new hull/clone pairs per frame.
    arrival_slots_.remaining = options_.arrival_slot_budget;
    // A battle loaded from a save composes everything present at its first frame at once, so a later frame
    // never measures that catch-up.
    const bool catch_up = std::exchange(unbounded_arrivals_, false);
    if (catch_up) arrival_slots_.remaining = std::numeric_limits<decltype(arrival_slots_.remaining)>::max();
    arrival_slots_.frame_grown = 0;
    arrival_slots_.frame_launch_read_bytes = 0;
    arrival_slots_.growth_ms = 0.0;
    arrival_slots_.undrawn.clear();
    struct GrowthScope final {
        BattleScene*& population;
        GodotRenderer*& renderer;
        ~GrowthScope() { population = nullptr; renderer = nullptr; }
    } growth_scope{arrival_slots_.population, arrival_slots_.renderer};
    tick_wait_ms_ = session_tail_ms_ = clip_pose_ms_ = 0.0;
    if (trace_frames_) {
        bookkeeping_ms_ = 0.0;
        bookkeeping_laps_.fill(0.0);
    }
    projectile_observe_ticks_ms_ = projectile_observe_final_ms_ = projectile_opacity_ms_ = 0.0;
    using UpdateResult = core::Result<BattleScene::Update>;
    const auto fail = [this](std::string message) {
        return UpdateResult::failure(frame_failure(std::move(message)));
    };
    // The simulation thread stopped: keep the last poses and carry its error to the view.
    const auto stopped = [this](const core::Diagnostic& failure) {
        if (options_.lan && local_quit_issued_) {
            // The player pressed Quit: the peer closing the link first (stall, closed link, or a driver error behind it) is the leave itself.
            // No error text, no failure replay; the peer sees its own 'left' notice.
            godot::UtilityFunctions::print("EAWR net event=battle-end reason=local-quit tick=", session_->completed_tick(),
                " code=", godot::String::utf8(failure.code.c_str()));
            quit_ = true;
            BattleScene::Update update;
            update.quit = true;
            return UpdateResult::success(std::move(update));
        }
        if (options_.lan && simulation_error_.empty()) godot::UtilityFunctions::print("EAWR net event=battle-end reason=",
            lan_connection_loss(failure.code) ? "connection-loss" : "simulation-error", " tick=", session_->completed_tick(),
            " code=", godot::String::utf8(failure.code.c_str()));
        simulation_error_ = options_.lan && lan_connection_loss(failure.code)
            ? lan_message(options_.lan->view()) : core::format_diagnostic(failure);
        save_failure_replay();
        BattleScene::Update update;
        if (options_.lan && options_.lan->view().load_cancelled) {
            // A cancellation can already be waiting on the first frame. Let Godot
            // draw once before tearing down the new scene, as for a manual Leave.
            // The session has stopped at tick zero and needs no input to return.
            phase_ = Phase::returning;
            update.hold = frames_ == 1;
            quit_ = !update.hold;
            update.quit = quit_;
            return UpdateResult::success(std::move(update));
        }
        update.quit = quit_;
        update.error = simulation_error_ + "\n"
            + (failure_replay_.empty() ? "No replay saved: " + failure_replay_error_ : "Replay saved: " + failure_replay_);
        return UpdateResult::success(std::move(update));
    };
    if (!session_) return fail("the live session is not running");
    synchronize_frame_lan();
    ++frames_;
    if (const auto failure = session_->failure()) return stopped(*failure);
    std::shared_ptr<const tactical::TacticalSnapshot> previous;
    std::shared_ptr<const tactical::TacticalSnapshot> latest;
    double alpha{};
    const std::optional<std::uint64_t> halt = session_->halt_tick();
    if (options_.real_time || phase_ == Phase::ready || phase_ == Phase::quitting
        || phase_ == Phase::results || phase_ == Phase::returning) {
        // Up to one tick behind the session: the presented tick follows it at the time panel's
        // rate (TM-02's whole-millisecond waits) and holds while paused (TM-07, TP-01).
        const platform::LiveFrame frame = session_->frame();
        previous = frame.previous;
        latest = frame.latest;
        // #8449: a campaign child battle's feed answers an empty frame once its conflict is no longer the current one (the
        // host finished it while this peer was still loading, or the session moved on). That battle is over: leave the
        // battle view for the galaxy at once, never draw a stale or empty battle and never read a tick of a null snapshot.
        if (!latest) {
            if (!conflict_gone_logged_) {
                conflict_gone_logged_ = true;
                godot::UtilityFunctions::print("EAWR live session battle-gone phase=", static_cast<int>(phase_),
                    " reason=conflict-not-current ready_tick=", static_cast<std::int64_t>(ready_tick_.value_or(0U)));
            }
            phase_ = Phase::returning;
            quit_ = true;
            BattleScene::Update gone;
            gone.quit = true;
            return UpdateResult::success(std::move(gone));
        }
        const auto newest = static_cast<double>(latest->completed_tick());
        const double rate = (phase_ == Phase::running || phase_ == Phase::quitting) && time_.running()
            ? 1000.0 / static_cast<double>(1000U / time_.target_rate()) : 0.0;
        const double advance = std::isfinite(delta) && delta > 0.0 ? delta * rate : 0.0;
        if (trace_frames_) {
            clock_trace_ = {newest, presented_tick_, 0.0, advance, delta, rate, static_cast<double>(time_.target_rate()), true, time_.running(),
                clock_trace_.frame_us, std::chrono::duration<double, std::micro>(frame.latest_published.time_since_epoch()).count()};
        }
        const double wanted_tick = presented_tick_ + advance;
        frame_stale_ = rate > 0.0 && wanted_tick > newest;
        presented_tick_ = std::clamp(wanted_tick, std::max(0.0, newest - 1.0), newest);
        alpha = presented_tick_ - (newest - 1.0);
        if (phase_ == Phase::results || phase_ == Phase::returning) {
            // WBF-42/49: a driven pause/quit does not restart its old pacing segment
            // after results open. Keep the final published status and end-frame pose.
            presented_tick_ = newest;
            alpha = 1.0;
        }
        if (trace_frames_) clock_trace_.after = presented_tick_;
        if (phase_ == Phase::ready || phase_ == Phase::quitting) {
            last_shown_ = frames_ > options_.warmup_frames ? frames_ - 1U - options_.warmup_frames : 0U;
        }
    } else {
        frame_stale_ = false;
        const std::uint64_t shown = frames_ > options_.warmup_frames ? frames_ - 1U - options_.warmup_frames : 0U;
        // TP-06: the presented tick advances --eawr-live-step x target / 30 per frame, not at all
        // while paused; a change starts a new segment at the tick the last frame showed.
        const double factor = time_.tick_factor();
        if (factor != driven_factor_) {
            driven_origin_tick_ = driven_base_;
            driven_origin_frame_ = last_shown_;
            driven_factor_ = factor;
        }
        driven_base_ = driven_origin_tick_
            + static_cast<double>(shown - driven_origin_frame_) * options_.ticks_per_frame * driven_factor_;
        last_shown_ = shown;
        presented_tick_ = driven_base_;
        if (options_.stall
            && (options_.stall->start || presented_tick_ > static_cast<double>(options_.stall->tick) + capture_tolerance)) {
            presented_tick_ += static_cast<double>(options_.stall->ticks);
        }
        // BEP-02: the session halts at end_tick; the frames hold there.
        if (halt) presented_tick_ = std::min(presented_tick_, static_cast<double>(*halt));
        auto base = static_cast<std::uint64_t>(std::floor(presented_tick_ + 1.0e-9));
        alpha = std::max(0.0, presented_tick_ - static_cast<double>(base));
        if (halt && base + 1U > *halt && *halt > 0U) {
            base = *halt - 1U;
            alpha = 1.0;
        }
        FrameTimer wait_timer(trace_frames_ ? &tick_wait_ms_ : nullptr);
        session_->advance_to(base + 1U);
        if (!session_->wait_for(base + 1U, std::chrono::seconds(60))) {
            if (const auto failure = session_->failure()) return stopped(*failure);
            return fail("the simulation thread did not reach tick " + std::to_string(base + 1U) + " within 60 s");
        }
        wait_timer.finish();
        previous = session_->snapshot_at(base);
        latest = session_->snapshot_at(base + 1U);
        if (!previous || !latest) return fail("tick " + std::to_string(base) + " left the snapshot history");
    }
    FrameTimer bookkeeping_timer(trace_frames_ ? &bookkeeping_ms_ : nullptr);
    SumLapTimer bookkeeping_lap(trace_frames_ ? bookkeeping_laps_.data() : nullptr);
    register_frame_squadrons(previous, latest);
    if (catch_up) warm_live_rosters(population, renderer, *latest);
    pump_hangar_warm(population, renderer, *latest); // #5097 PR 2: hangars of queued, pooled and called-in ships
    bookkeeping_lap.mark(bookkeeping_trace::rosters);
    // The events of the ticks this frame reached, from the session's event log rather than the
    // snapshot history, so a stall longer than the history loses none (#370 review 3). Should
    // the log's own bound have dropped some, the gap is reported, never silently skipped.
    std::optional<std::uint64_t> lost_through;
    collect_frame_events(latest, lost_through);
    observe_frame_ability_lights(latest);
    observe_frame_outcome(latest);
    cheats_used_ = latest->debug_use().count != 0; // DC-4 #8372: the battle's CHEATS marker
    if (const auto& use = latest->debug_use(); use.count != console_logged_uses_) {
        // DC-6 #9035: one godot.log line each time the battle's executed debug commands move (what a console line did).
        console_logged_uses_ = use.count;
        std::int64_t credits = -1;
        for (const auto& view : latest->economy()) if (view.player == player_) credits = view.credits.raw() / sim::math::Fixed::scale;
        godot::UtilityFunctions::print("EAWR console debug-use count=", static_cast<std::int64_t>(use.count), " tick=",
            static_cast<std::int64_t>(latest->completed_tick()), " opcode=", static_cast<std::int64_t>(use.last_opcode),
            " credits=", credits, " objects=", static_cast<std::int64_t>(latest->instances().size()));
    }
    if (options_.fixture == "replay" && latest->debug_use().count > replay_cheat_cursor_) announce_replay_cheats();
    bookkeeping_lap.mark(bookkeeping_trace::events);
    publish_frame_snapshot(previous, latest, alpha, lost_through);
    // #535: the local player's per-unit fog fade (space-fog-presentation.md FW-16 to FW-18).
    // `visible_now` is exactly what visible_units() and selection keep reading (unchanged); the
    // fade only adds ghosts of units that just left it, still drawn at their true position while
    // they ease out. `--eawr-live-reveal` (#507's draw bypass) shows every instance at full
    // opacity: the fade is not advanced, so nothing ghosts and no opacity is applied (FW-16).
    index_frame_construction(latest);
    bookkeeping_lap.mark(bookkeeping_trace::snapshot);
    const auto& visible_now = snapshot_index_.visible();
    const auto& alive_now = snapshot_index_.alive();
    // FW-24: draw unfogged environment props while retaining the raw sensor
    // list for selection, orders, minimap and simulation consumers.
    if (!unfogged_map_props_.empty()) {
        live::map_prop_draw_visibility(visible_now, alive_now, unfogged_map_props_, draw_visibility_);
    }
    const auto& drawn_now = unfogged_map_props_.empty() ? visible_now : draw_visibility_;
    auto& immediate = fog_immediate_;
    auto& observations = fog_observations_;
    if (auto failure = remember_frame_fog(latest, population, renderer, visible_now, drawn_now, immediate, observations)) return UpdateResult::failure(std::move(*failure));
    bookkeeping_lap.mark(bookkeeping_trace::fog);
    render_clock_.observe(latest->completed_tick());
    if (!live_session::is_attract(options_)) population.defer_unit_sample(render_clock_.sample());
    population.pose_pending_units(renderer, pose_workers_);
    advance_frame_visibility(latest, alive_now, drawn_now, immediate);
    // WSU-65: input still runs while paused and does not speed up with the battle.
    hover_highlight_.advance(hover_targets_, alive_now, delta);
    fading_entities_.clear();
    collect_frame_fades(latest, drawn_now, fading_entities_);
    bookkeeping_lap.mark(bookkeeping_trace::visibility);
    if (!live::interpolate_visible_units(*previous, *latest, alpha, drawn_now, options_.reveal,
                                         fading_entities_, poses_, pose_workers_)) {
        return fail("live unit interpolation failed");
    }
    apply_retreat_flight(latest, population, poses_);
    const auto& poses = poses_;
    // #447: the killed craft spinning away that the local player sees.
    const auto spinning = live::interpolate_spinning(*previous, *latest, alpha, player_, options_.reveal);
    bookkeeping_lap.mark(bookkeeping_trace::interpolate);
    bind_frame_units(latest, poses, spinning, visible_now);
    bookkeeping_lap.mark(bookkeeping_trace::bind);
    auto& live = live_poses_;
    spent_poses_.swap(live);
    live.clear();
    live.reserve(poses.size() + spinning.size() + active_clones_.size());
    auto& clip_poses = clip_poses_;
    clip_poses.clear();
    if (auto failure = compose_frame_units(population, poses, spinning, live, clip_poses)) return UpdateResult::failure(std::move(*failure));
    bookkeeping_lap.mark(bookkeeping_trace::compose);
    // Keep the same pose history, including spinning craft and script-hidden survivors.
    auto current_unit = unit_frames_.begin();
    std::erase_if(last_poses_, [&](const auto& entry) {
        while (current_unit != unit_frames_.end() && current_unit->first < entry.first) ++current_unit;
        return current_unit == unit_frames_.end() || current_unit->first != entry.first;
    });
    if (!pad_tints_.empty()) std::erase_if(pad_tints_, [this](const auto& entry) { return !unit_frames_.contains(entry.first); });
    if (!pad_hologram_fills_.empty()) std::erase_if(pad_hologram_fills_, [this](const auto& entry) { return !unit_frames_.contains(entry.first); });
    if (!pad_capture_progress_.empty()) std::erase_if(pad_capture_progress_, [this](const auto& entry) { return !unit_frames_.contains(entry.first); });
    if (!pad_clips_.empty()) std::erase_if(pad_clips_, [this](const auto& entry) { return !unit_frames_.contains(entry.first); });
    if (!pad_empty_since_.empty()) std::erase_if(pad_empty_since_, [this](const auto& entry) { return snapshot_index_.instance(entry.first) == nullptr; });
    const std::size_t seen = options_.reveal ? poses.size() : visible_now.size();
    visible_units_ = seen;
    hidden_units_ = latest->instances().size() - seen;
    compose_frame_wrecks(population, renderer, live, clip_poses);
    bookkeeping_lap.mark(bookkeeping_trace::wrecks);
    compose_frame_projectiles(previous, latest, population, renderer, live);
    bookkeeping_lap.mark(bookkeeping_trace::projectiles);
    if (auto failure = compose_frame_preview(latest, population, renderer, live)) return UpdateResult::failure(std::move(*failure));
    bookkeeping_lap.mark(bookkeeping_trace::preview);
    bookkeeping_timer.finish();
    population.trace_frames(trace_frames_);
    FrameTimer pose_timer(trace_frames_ ? &pose_ms_ : nullptr);
    compose_frame_beacons(latest, live);
    for (auto& request : take_sub_object_hide_requests()) {
        script_sound_silence_.request(request.entity, request.hidden);
        if (request.sub_object) {
            auto key = std::make_pair(request.entity, core::to_lower(request.name));
            pending_sub_object_hides_.insert_or_assign(std::move(key), std::move(request));
        }
    }
    std::erase_if(pending_sub_object_hides_, [&](const auto& entry) {
        const auto& request = entry.second;
        return population.hide_sub_object(request.entity, request.name, request.hidden)
            || snapshot_index_.instance(request.entity) == nullptr;
    });
    script_sound_silence_.observe([&](const sim::EntityId entity) { return snapshot_index_.instance(entity) != nullptr; },
        [&](const sim::EntityId entity) { return snapshot_index_.is_script_hidden(entity); });
    // Growth can follow the normal idle pass. Refresh its new palettes once before live posing.
    population.pose_pending_units(renderer, pose_workers_);
    // The idle pass leaves hidden ships alone; the ones this frame's list shows again are posed now.
    population.pose_shown_units(renderer, live, pose_workers_);
    record_draw_digest(live, clip_poses, latest->completed_tick());
    // Later opacity/turret consumers read this frame's stable composition.
    arrival_slots_.population = nullptr;
    arrival_slots_.renderer = nullptr;
    if (!population.pose_live(live, pose_workers_)) return fail(population.failure());
    if (land_content_) population.pose_land_treads(renderer);
    pose_timer.finish();
    FrameTimer opacity_timer(trace_frames_ ? &opacity_ms_ : nullptr);
    std::map<sim::EntityId, std::array<float, 3>> visual_scales;
    apply_frame_opacity(latest, population, renderer, poses, visual_scales);
    for (const auto& beacon : latest->visible_beacons(player_)) {
        const auto slot = beacon_ships_.find(beacon.player);
        if (slot == beacon_ships_.end()) continue;
        const auto colour = beacon_colour(beacon);
        if (!colour) continue;
        const std::array<float, 3> rgb{(*colour)[0] / 255.0F, (*colour)[1] / 255.0F, (*colour)[2] / 255.0F};
        for (const auto entity : population.live_ship_entities(slot->second)) renderer.set_beacon_style(entity, rgb);
    }
    opacity_timer.finish();
    FrameTimer tail_timer(trace_frames_ ? &session_tail_ms_ : nullptr);
    FrameTimer clip_timer(trace_frames_ ? &clip_pose_ms_ : nullptr);
    if (!population.pose_live_clips(renderer, clip_poses, pose_workers_)) return fail(population.failure());
    if (!population.pose_live_turrets(renderer, live, clip_poses, pose_workers_)) return fail(population.failure());
    clip_timer.finish();
    // The owner clip, its layers and inline turret edits now agree with the uploaded hull palette.
    if (!population.compose_live_pieces(pose_workers_)) return fail(population.failure());
    apply_frame_shield_flashes(population, renderer, visual_scales, delta);
    BattleScene::Update update;
    publish_frame_instances(latest, population, renderer, observations, update);
    // TSW-15: the target props the super weapon has destroyed leave the environment view's drawing.
    if (debris_) update.hidden_environment_records = std::span<const std::uint32_t>(debris_->hidden_environment_records());
    if (auto failure = schedule_frame_capture(update)) return UpdateResult::failure(std::move(*failure));
    if (options_.lan && options_.lan_quit_tick) {
        if (*options_.lan_quit_tick && session_->completed_tick() >= *options_.lan_quit_tick && phase_ == Phase::running) quit();
        if (options_.lan->view().phase == LanPhase::ended) {
            if (!lan_timing_.end_frame) lan_timing_.end_frame = frames_;
            if (frames_ >= *lan_timing_.end_frame + 30) quit();
        }
    }
    capture_memory_capacity_600(population);
    capture_memory_capacity(population);
    update.quit = quit_;
    return UpdateResult::success(std::move(update));
}

core::Diagnostic LiveSessionView::frame_failure(std::string message) const {
    if (options_.lan) godot::UtilityFunctions::print("EAWR net event=battle-end reason=viewer-error tick=",
        session_ ? session_->completed_tick() : 0, " code=EAWR-VIEWER-LIVE-SESSION");
    return {.code = "EAWR-VIEWER-LIVE-SESSION", .message = std::move(message), .logical_path = {}, .line = {}, .column = {}, .source_id = {}};
}

void LiveSessionView::synchronize_frame_lan() {
    // #5355: the one pacing read per frame; the HUD's button state is derived from it here (see agreed_pacing()).
    agreed_pace_ = session_ ? session_->agreed_pacing() : std::nullopt;
    shared_fast_forward_pressed_ = false;
    if (const auto& pace = agreed_pace_) {
        const auto tick = session_->completed_tick();
        if (shared_speed_.target()) shared_speed_.observe(pace->target_rate, tick); // expiry only while a request exists
        shared_fast_forward_pressed_ = shared_speed_.target().value_or(pace->target_rate) == ui::shared_fast_forward_rate;
        const auto rate = std::find(ui::speed_step_rates.begin(), ui::speed_step_rates.end(), pace->target_rate);
        if (rate != ui::speed_step_rates.end()) static_cast<void>(time_.set_speed_step(
            static_cast<std::uint32_t>(rate - ui::speed_step_rates.begin()), tick));
        if (pace->paused) {
            if (!time_.paused()) static_cast<void>(time_.press_pause(tick));
        } else {
            static_cast<void>(time_.resume(tick));
            if ((time_.state() == ui::TimeState::fast_forward) != (pace->target_rate == ui::fast_forward_rate))
                static_cast<void>(time_.press_fast_forward(tick));
        }
    }
    if (options_.lan) {
        const auto view = options_.lan->view();
        if (lan_gameplay_enabled(view)) recovery_input_feedback_.clear();
        static_cast<void>(time_.set_speed_step(view.options.tactical_speed, view.options_tick));
        // #5355: the skirmish LAN button state from the view read here once per frame (agreed options, or the request
        // in flight); expiry only while a request exists.
        const auto agreed = ui::speed_step_rates[std::min<std::size_t>(view.options.tactical_speed, ui::speed_step_rates.size() - 1)];
        if (shared_speed_.target()) shared_speed_.observe(agreed, view.session_tick);
        shared_fast_forward_pressed_ = shared_speed_.target().value_or(agreed) == ui::shared_fast_forward_rate;
        if (view.clock_paused && !time_.paused()) static_cast<void>(time_.press_pause(view.world_tick));
        if (!view.clock_paused && time_.paused()) static_cast<void>(time_.resume(view.world_tick));
    }
    if (options_.lan && options_.lan_quit_tick) {
        const auto now = std::chrono::steady_clock::now();
        if (!lan_timing_.progress_at || now - *lan_timing_.progress_at >= std::chrono::seconds(5)) {
            lan_timing_.progress_at = now;
            godot::UtilityFunctions::print("EAWR LAN frame peer=", player_, " frames=", frames_,
                " tick=", session_->completed_tick(), " phase=", static_cast<int>(phase_),
                " paused=", session_->paused(), " lan=", static_cast<int>(options_.lan->view().phase));
        }
    }
}

void LiveSessionView::register_frame_squadrons(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& previous,
        const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest) {
    // #518: a squadron a spawner launched registers like a tick-zero one (selection, icon,
    // dogfight grid, leader lookup). A frame may skip ticks, so both ends of it are read.
    for (const auto* snapshot : {previous.get(), latest.get()}) {
        if (snapshot == nullptr) continue;
        for (const tactical::Squadron& squadron : snapshot->squadrons()) register_squadron(squadron, snapshot->completed_tick());
    }
}

void LiveSessionView::collect_frame_events(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        std::optional<std::uint64_t>& lost_through) {
    battle_frame_.reached.clear();
    if (latest->completed_tick() > reached_tick_) {
        platform::LiveEvents reached = session_->events_after(reached_tick_, latest->completed_tick());
        lost_through = reached.lost_through;
        if (reached.lost_through) {
            event_gap_rows_.push_back("{\"after\": " + std::to_string(reached_tick_) + ", \"through\": "
                                      + std::to_string(*reached.lost_through) + "}");
            const auto gap_count = event_gap_rows_.size();
            // Keep every gap in the report, but bound diagnostics during sustained frame stalls.
            if (gap_count == 1U || gap_count % 300U == 0U) {
                const std::string message = "live session: event log gaps=" + std::to_string(gap_count)
                    + "; latest ticks " + std::to_string(reached_tick_ + 1U)
                    + " to " + std::to_string(*reached.lost_through)
                    + " left the event log before a frame reached them; their hits and deaths are not shown";
                godot::UtilityFunctions::printerr(godot::String(message.c_str()));
            }
        }
        battle_frame_.reached = std::move(reached.ticks);
    }
    for (const platform::LiveTickEvents& record : battle_frame_.reached) {
        for (const tactical::CombatEvent& event : record.combat_events) {
            if (event.kind != tactical::CombatEventKind::projectile_hit || first_hits_.size() >= first_hits_limit) continue;
            first_hits_.emplace(std::make_pair(event.shooter, event.target), event.tick);
        }
    }
    // #81: the units destroyed since the last frame's newest tick hand over to their death
    // clones, at the pose the unit was last drawn with (a unit the local player did not see
    // leaves no clone). #447: a craft that spins away keeps its ship along the spin and hands
    // over when the spin ends, at its last spin pose.
    for (const platform::LiveTickEvents& record : battle_frame_.reached) {
        for (const tactical::Event& event : record.events) {
            if (event.order == tactical::OrderKind::land_strike && event.player == player_
                && (event.kind == tactical::EventKind::order_rejected || event.kind == tactical::EventKind::order_accepted))
                last_strike_ = event;
            // #7190: the reason the simulation gave for a refused call-down of the local player's company.
            // Land only: the space pane showed no refusal before and keeps showing none.
            if (event.kind == tactical::EventKind::order_rejected && event.order == tactical::OrderKind::reinforce
                && event.player == player_ && land_terrain() != nullptr) {
                reinforcement_refusal_ = ReinforcementRefusal{event.reason, record.tick};
                continue;
            }
            if (event.kind == tactical::EventKind::pad_structure_sold && event.sequence != sim::invalid_entity_id) {
                pad_empty_since_[event.sequence] = event.tick;
            }
            if (event.kind == tactical::EventKind::station_replaced) {
                // WPR-52: future hangar slots enter the pool only after their station exists.
                if (const auto* replacement = space::find_instance(*latest, event.sequence)) {
                    for (LaunchSlot& slot : launch_slots_) {
                        if (slot.required_station == replacement->type_id && slot.station_owner == replacement->owner) {
                            slot.required_station = 0;
                        }
                    }
                }
                continue;
            }
            if (event.kind == tactical::EventKind::spin_away_started) {
                spin_rows_[event.unit] = SpinRow{record.tick, std::nullopt};
                continue;
            }
            if (event.kind == tactical::EventKind::spin_away_ended) {
                if (const auto row = spin_rows_.find(event.unit); row != spin_rows_.end()) row->second.ended = record.tick;
            } else if (event.kind != tactical::EventKind::unit_destroyed) {
                continue;
            }
            if (event.kind == tactical::EventKind::unit_destroyed
                && std::any_of(record.events.begin(), record.events.end(), [&event](const tactical::Event& other) {
                       return other.kind == tactical::EventKind::spin_away_started && other.unit == event.unit;
                   })) {
                continue;
            }
            // FW-27: a ghost is knowledge, so a hidden death plays no clone.
            if (!options_.reveal) {
                const auto memory = fog_ghosts_.states().find(event.unit);
                if (memory != fog_ghosts_.states().end() && memory->second.ghost) continue;
            }
            const auto pose = last_poses_.find(event.unit);
            if (pose == last_poses_.end()) continue;
            bind_death_clone(event.unit, pose->second, event.damage_kind, record.tick);
            const auto clone = death_clones_.find(event.unit);
            if (clone == death_clones_.end()) continue;
            // UA-13: the copy of an object built on a build pad is destroyed at once.
            if (clone->second.own_type && pad_built_units_.contains(event.unit)) continue;
            ActiveClone active{event.unit, record.tick, pose->second, std::nullopt};
            bind_presence_owner(active);
            if (clone->second.infantry_copy && arrival_slots_.population) {
                const auto& population = *arrival_slots_.population;
                const auto member = land_animation_sample(event.unit);
                const auto type = member ? std::optional{member->type} : population.land_stance(active.pose.ship);
                if (type) {
                    const auto stance = population.land_death_source(event.unit, active.pose.ship, *type, clone->second.ship);
                    active.last_stance.assign(stance.begin(), stance.end());
                }
            }
            active.pose.ship = clone->second.ship;
            active.pose.hardpoints.clear();
            // A land wreck can reuse the member's model and mount indices. Let its own clip pose them.
            if (options_.land) active.pose.hardpoint_turrets.clear();
            if (clone->second.damage_alternate) active.pose.damage_alternate = clone->second.damage_alternate; // UA-18
            active_clones_.push_back(std::move(active));
        }
    }
    latest_tick_ = latest->completed_tick();
    reached_tick_ = std::max(reached_tick_, latest_tick_);
    ability_snapshot_ = latest;
}

void LiveSessionView::observe_frame_ability_lights(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest) {
    const auto tick = latest->completed_tick();
    const auto now = static_cast<double>(tick);
    for (const tactical::TacticalInstance& instance : latest->instances()) {
        if (instance.ion_stun_frames > 0) {
            auto [row, added] = ion_stun_rows_.try_emplace(instance.entity_id, IonStunRow{tick, 0U});
            static_cast<void>(added);
            row->second.max_frames = std::max(row->second.max_frames, instance.ion_stun_frames);
        }
        if (instance.abilities.empty()) continue;
        // AB-51: one line per ability that went off. An online player reads only their own units' lines.
        if (!options_.lan || instance.owner == options_.player)
            for (const tactical::AbilityStatus& status : instance.abilities)
                if (ability_end_log::fresh(status, ability_ends_logged_))
                    godot::UtilityFunctions::print(godot::String::utf8(
                        ability_end_log::line(instance.entity_id, unit_type_name(instance.type_id), status).c_str()));
        bool checked_squadron = false;
        bool is_squadron = false;
        for (const tactical::AbilityStatus& status : instance.abilities) {
            if (status.kind == tactical::AbilityKind::ion_cannon_shot) {
                if (!checked_squadron) {
                    checked_squadron = true;
                    is_squadron = squadron_members_.contains(instance.entity_id);
                }
                if (is_squadron) {
                    IonShotRow& row = ion_shot_rows_[instance.entity_id];
                    if (status.active && !row.on) {
                        ++row.switched_on;
                        if (row.first_on == 0) row.first_on = tick;
                    }
                    if (status.active) row.last_on = tick;
                    row.on = status.active;
                }
            } else if (status.kind == tactical::AbilityKind::self_destruct) {
                const auto light = self_destruct_lights_.find(instance.entity_id);
                if (status.active && status.total_frames > 0U) {
                    if (light == self_destruct_lights_.end() || !light->second.active
                        || light->second.started != status.started_tick) {
                        const std::uint32_t elapsed = status.total_frames - std::min(status.remaining_frames, status.total_frames);
                        self_destruct_lights_[instance.entity_id] = {
                            light_effect::self_destruct_pulse(now, elapsed, status.total_frames), true, status.remaining_frames,
                            status.started_tick};
                        ++self_destruct_pulses_;
                    } else {
                        light->second.remaining = status.remaining_frames;
                    }
                } else if (light != self_destruct_lights_.end() && light->second.active) {
                    light->second.active = false;
                    light->second.state = light_effect::self_destruct_cancel(light->second.state, now, light->second.remaining);
                    ++self_destruct_cancels_;
                }
            }
        }
    }
    ability_ends_logged_ = tick;
    // WSD-02/WSD-08: the self-destruct light follows the published countdown (frozen snapshot only).
    if (tables_) for (const auto& record : battle_frame_.reached) for (const auto& event : record.combat_events) {
        if (event.kind != tactical::CombatEventKind::heal_pulse) continue;
        const auto source = space::find_instance(*latest, event.shooter);
        if (!source) continue;
        const auto type = std::find_if(tables_->units.begin(), tables_->units.end(), [&](const auto& unit) {
            return battle::type_id(unit.id) == source->type_id;
        });
        if (type == tables_->units.end()) continue;
        const auto& handlers = type->kind == units::UnitKind::squadron ? type->team_special_abilities : type->special_abilities;
        if (event.weapon >= handlers.size()) continue;
        const auto& heal = handlers[event.weapon];
        const auto colour = [](const auto& authored) {
            return std::array<float, 3>{to_float(authored[0]), to_float(authored[1]), to_float(authored[2])};
        };
        const double birth = static_cast<double>(record.tick) - 1.0;
        const auto kind = [](const tactical::HealingLightKind value) {
            if (value == tactical::HealingLightKind::two_way_pulse) return light_effect::Kind::two_way_pulse;
            return value == tactical::HealingLightKind::linear_pulse ? light_effect::Kind::linear_pulse
                : light_effect::Kind::color_flash;
        };
        // ABG-02: the self-destruct light (WSD-11) occupies the object like a healing light does.
        const auto start_light = [&](const sim::EntityId entity, const light_effect::State& requested) {
            const auto countdown = self_destruct_lights_.find(entity);
            if (countdown != self_destruct_lights_.end() && light_effect::active(countdown->second.state, birth)) return;
            light_effect::start_if_free(healing_lights_[entity], requested);
        };
        start_light(event.shooter, {kind(heal.heal_owner_light_kind), colour(heal.heal_owner_colour), birth,
            static_cast<double>(heal.heal_owner_light_frames), heal.heal_owner_light_pulses, colour(heal.heal_owner_colour2)});
        // WSH-10: zero-range self-healing presents owner effects only.
        if (heal.heal_range.raw() > 0)
            start_light(event.target, {kind(heal.heal_target_light_kind), colour(heal.heal_target_colour), birth,
                static_cast<double>(heal.heal_target_light_frames), heal.heal_target_light_pulses, colour(heal.heal_target_colour2)});
    }
    const auto start_ability_light = [&](const sim::EntityId entity, const tactical::AbilityLight& light, const double birth) {
        if (!light.frames) return;
        const auto colour = [](const auto& row) { return std::array<float, 3>{to_float(row[0]), to_float(row[1]), to_float(row[2])}; };
        const light_effect::State state{light.kind == tactical::HealingLightKind::linear_pulse ? light_effect::Kind::linear_pulse
                : light.kind == tactical::HealingLightKind::two_way_pulse ? light_effect::Kind::two_way_pulse
                : light_effect::Kind::color_flash,
            colour(light.colour), birth, static_cast<double>(light.frames), light.pulses, colour(light.colour2)};
        if (!space::find_instance(*latest, entity)) { clone_lights_.insert_or_assign(entity, state); return; }
        const auto countdown = self_destruct_lights_.find(entity);
        if (countdown == self_destruct_lights_.end() || !light_effect::active(countdown->second.state, birth))
            light_effect::start_if_free(healing_lights_[entity], state);
    };
    // WLAB-86: an ability lights its caster in the service that starts it.
    if (tables_) land_ability_lights_.visit(*latest, {}, [&](const audio::LandAbilityCues::Sound sound, const tactical::LandAbilityCue& cue) {
        if (sound != audio::LandAbilityCues::Sound::activate || !space::find_instance(*latest, cue.caster)) return;
        for (const auto& type : tables_->units) {
            if (battle::type_id(type.id) != cue.holder) continue;
            for (const auto& row : type.land_ability_sounds)
                if (row.kind == cue.kind) start_ability_light(cue.caster, row.look.owner_light, static_cast<double>(cue.tick));
            return;
        }
    });
    // WLAB-87: a cast lights its caster and its first victim when the bolts start; a victim it killed shows it on its clone.
    if (tables_ && !latest->land_beams().empty()) {
        if (land_cast_looks_.empty()) for (const auto& [key, look] : live::land_cast_looks(*tables_)) land_cast_looks_.emplace(key, *look);
        const auto birth = static_cast<double>(latest->completed_tick()) - 1.0;
        land_cast_lights_.visit(latest->land_beams(), latest->completed_tick(), [&](const tactical::LandBeamView& cast) {
            const auto look = land_cast_looks_.find({cast.holder, live::land_cast_form(cast)});
            if (look == land_cast_looks_.end()) return;
            start_ability_light(cast.caster, look->second.owner_light, birth);
            start_ability_light(cast.victim, look->second.target_light, birth);
        });
    }
    if (!healing_lights_.empty()) {
        std::erase_if(healing_lights_, [&](const auto& light) {
            return !space::find_instance(*latest, light.first)
                || now >= light.second.start_frame + light.second.duration_frames;
        });
    }
    if (!self_destruct_lights_.empty()) {
        for (auto light = self_destruct_lights_.begin(); light != self_destruct_lights_.end();) {
            light = space::find_instance(*latest, light->first) ? std::next(light) : self_destruct_lights_.erase(light);
        }
    }
}

void LiveSessionView::observe_frame_outcome(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest) {
    if (scoring_ && scoring_failure_.empty()) {
        if (auto observed = scoring_->observe(*latest); !observed) {
            scoring_failure_ = core::format_diagnostic(observed.error());
            godot::UtilityFunctions::printerr(godot::String(scoring_failure_.c_str()));
        }
    }
    if (latest->outcome() && outcome_ != latest->outcome()) {
        outcome_ = latest->outcome();
        if (options_.lan) {
            constexpr std::array conditions{"none", "enemy-starbase-destroyed", "all-enemy-units-destroyed",
                "intentional-quit", "enemies-retreated", "enemy-leader-destroyed", "campaign-station-destroyed"};
            const auto condition = static_cast<std::size_t>(outcome_->condition);
            std::string winners, losers;
            for (const auto& player : latest->players()) {
                auto& group = player.team_id == outcome_->winner_team ? winners : losers;
                group += std::to_string(player.player_id) + "@" + std::to_string(player.team_id) + ",";
            }
            godot::UtilityFunctions::print("EAWR net event=battle-end reason=simulation-outcome tick=",
                latest->completed_tick(), " local_player=", player_, " condition=",
                condition < conditions.size() ? conditions[condition] : "unknown",
                " winner_team=", outcome_->winner_team, " winning_players_at_teams=", godot::String::utf8(winners.c_str()),
                " losing_players_at_teams=", godot::String::utf8(losers.c_str()),
                " decided_tick=", outcome_->decided_tick, " end_tick=", outcome_->end_tick);
        }
        // #453 BEP-02: the battle ends at end_tick; BE-02: the winner's team wins, every other
        // lobby team loses.
        session_->halt_at(outcome_->end_tick);
        const auto team = team_of_player_.find(player_);
        const bool won = team != team_of_player_.end() && team->second == outcome_->winner_team;
        battle_end_ = BattleEnd{won ? ui::BattleResult::victory : ui::BattleResult::defeat, outcome_->decided_tick,
                                outcome_->end_tick, shown_frames(), std::nullopt};
    }
    if (battle_end_ && !battle_end_->ended_frame
        && presented_tick_ + capture_tolerance >= static_cast<double>(battle_end_->end_tick)) {
        battle_end_->ended_frame = shown_frames();
        // Skirmish results use teams even when a script changed a seatless player's stance.
        const auto relations = options_.borrowed_battle || (setup_ && setup_->campaign)
            ? latest->relations() : tactical::SnapshotRelations::teams(latest->players());
        results_ = ui::battle_results(*latest, relations, player_, [this](const tactical::TypeId id) {
            for (const auto& type : tables_->units) {
                if (battle::type_id(type.id) == id) return ui::ResultType{type.id,
                    type.score_cost_credits.value_or(sim::math::Fixed{}).raw() >= sim::math::Fixed::scale, type.named_hero,
                    type.score_cost_credits.value_or(sim::math::Fixed{}), scoring_ ? scoring_->combat_rating(id)
                        : static_cast<double>(type.score_combat_power.value_or(sim::math::Fixed{}).raw()) / sim::math::Fixed::scale};
            }
            return ui::ResultType{};
        });
        results_.picture = result_pictures_[battle_end_->result == ui::BattleResult::victory ? 0 : 1];
        // WBF-44: wall milliseconds start at Begin, excluding loading. Including explicit
        // pause is the current project policy while the retail pause contribution remains U5.
        if (battle_clock_start_) results_.elapsed_milliseconds = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - *battle_clock_start_).count());
        if (scoring_ && scoring_failure_.empty()) {
            std::array<tactical::PlayerId, 2> score_players{player_, player_};
            for (const auto& player : relations) {
                if (relations.hostile(player_, player.player_id)) {
                    score_players[1] = player.player_id;
                    break;
                }
            }
            for (std::size_t side = 0; side < score_players.size(); ++side) {
                for (const auto control : {side == 0 ? "IDC_YOUR_LOSS_VAL_STATIC" : "IDC_ENEMY_LOSS_VAL_STATIC",
                    "IDC_MILITARY_EFFICIENCY_STATIC", "IDC_KILL_EFFICIENCY_STATIC", "IDC_CONQUEST_EFFICIENCY_STATIC", "IDC_TITLE_STATIC"}) {
                    auto value = scoring_->query(score_players[side], control);
                    if (!value) {
                        scoring_failure_ = core::format_diagnostic(value.error());
                        break;
                    }
                    results_.statistics[side].emplace(control, std::move(value).value());
                }
                const auto score = results_.statistics[side].find(side == 0 ? "IDC_YOUR_LOSS_VAL_STATIC" : "IDC_ENEMY_LOSS_VAL_STATIC");
                if (score != results_.statistics[side].end()) results_.scores[side] = score->second;
                if (!scoring_failure_.empty()) break;
            }
        }
        results_.scoring_diagnostic = scoring_failure_;
        phase_ = Phase::results;
        time_.end(battle_end_->end_tick);
        apply_time();
    }
}

void LiveSessionView::publish_frame_snapshot(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& previous,
        const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        double alpha,
        const std::optional<std::uint64_t>& lost_through) {
    // Discard the old story camera poses before releasing the snapshot behind their instance pointers.
    poses_.clear();
    ++battle_frame_.number;
    battle_frame_.previous = previous;
    battle_frame_.latest = latest;
    base_power_clips_.observe(latest->instances(), latest->completed_tick());
    base_shield_clips_.observe(latest->land_base_shields(), latest->completed_tick());
    if (scheduler_) {
        scheduler_->present_snapshot(latest->completed_tick());
        if (options_.lan && lost_through) scheduler_->present_event_gap(*lost_through);
    }
    battle_frame_.alpha = std::clamp(alpha, 0.0, 1.0);
    battle_frame_.presented_tick = presented_tick_;
    battle_frame_.fog = session_->fog_at(latest->completed_tick());
    // PU-71: one scalar observation, independent of pool size and skipped ticks.
    if (const auto* ledger = local_economy()) {
        ui::PoolNotifications notification;
        notification.observe(*ledger);
        reinforcement_notifications_ = notification.additions;
        reinforcement_notification_tick_ = static_cast<double>(notification.frame);
    }
    // #530 (PU-35, PU-36): evidence of each hyperspace arrival the local player saw start: the tick
    // it was first listed, the first tick it was visible to the local team (frame 35) and the tick
    // it had landed (no arrival frame any more).
    for (const tactical::TacticalInstance& instance : latest->instances()) {
        // #9156: the script reference travels in the journalled order, so every peer marks the console's creations alike.
        if (instance.script_identity != 0 && presentation::console::is_console_spawn_identity(instance.script_identity))
            console_spawned_.insert(instance.entity_id);
        if (!instance.arrival) continue;
        auto& row = arrivals_[instance.entity_id];
        if (row.first_tick == 0) {
            row.first_tick = latest->completed_tick();
            row.owner = instance.owner;
            row.type = instance.type_id;
            row.facing_yaw = live::instance_yaw_degrees(instance.fixed_transform);
        }
        row.last_frame = *instance.arrival;
        if (row.visible_tick == 0 && !instance.arrival_hidden()) row.visible_tick = latest->completed_tick();
    }
    for (auto& [entity, row] : arrivals_) {
        if (row.landed_tick != 0) continue;
        const auto* found = space::find_instance(*latest, entity);
        if (found && !found->arrival) row.landed_tick = latest->completed_tick();
    }

}

LiveSessionView::TraceArrivals LiveSessionView::trace_arrivals() {
    TraceArrivals result;
    if (!construction_snapshot_) return result;
    std::map<std::pair<tactical::TypeId, bool>, std::size_t> arrived;
    for (const auto& instance : construction_snapshot_->instances()) {
        if (!traced_units_.insert(instance.entity_id).second) continue;
        ++result.units;
        const bool first = traced_types_.insert(instance.type_id).second;
        if (first) ++result.new_types;
        ++arrived[{instance.type_id, first}];
    }
    for (const auto& [key, count] : arrived) {
        const auto named = presentation_types_.find(key.first);
        result.names += named != presentation_types_.end() ? named->second->id : std::to_string(key.first);
        if (key.second) result.names += '*';
        result.names += ':' + std::to_string(count) + ';';
    }
    return result;
}

void LiveSessionView::index_frame_construction(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest) {
    snapshot_index_.refresh(latest, player_);
    if (construction_snapshot_ != latest) {
        construction_successors_.clear();
        for (const auto& [child, construction] : presented_construction_) {
            if (const auto* pad = pad_view(construction.parent); pad && pad->state.constructed) {
                construction_successors_.emplace(child, pad->state.constructed);
            }
        }
        presented_construction_.clear();
        for (const auto& pad : latest->pads()) {
            if (pad.construction) presented_construction_.emplace(pad.state.under_construction, *pad.construction);
            if (pad.state.constructed) pad_built_units_.insert(pad.state.constructed);
            // One shot down while still being built leaves nothing either.
            if (pad.state.under_construction) pad_built_units_.insert(pad.state.under_construction);
            // Nor does a pad that dies with its structure: the last pose it was drawn in is the empty pad's.
            if (pad.state.constructed || pad.state.under_construction) pad_built_units_.insert(pad.entity);
        }
        construction_snapshot_ = latest;
    }
    if (presentation_types_.empty() && tables_) {
        for (const auto& type : tables_->units) presentation_types_.emplace(battle::type_id(type.id), &type);
    }
}

std::optional<core::Diagnostic> LiveSessionView::remember_frame_fog(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population,
        GodotRenderer& renderer,
        const std::vector<sim::EntityId>& visible_now,
        const std::vector<sim::EntityId>& drawn_now,
        std::vector<sim::EntityId>& immediate,
        std::vector<live::FogGhosts::Observation>& observations) {
    if (fog_memory_types_.empty() && tables_) {
        const units::FootprintTypeSelection selection(*tables_);
        for (const auto& type : tables_->units) {
            if (!selection.keeps(type)) continue;
            fog_memory_types_.emplace(battle::type_id(type.id),
                std::pair{type.last_state_visible_under_fow, type.initial_state_visible_under_fow});
        }
        for (const auto& type : tables_->obstacles) {
            if (!selection.keeps(type)) continue;
            fog_memory_types_.emplace(battle::type_id(type.id),
                std::pair{type.last_state_visible_under_fow, type.initial_state_visible_under_fow});
        }
    }
    immediate.clear();
    observations.clear();
    bool fog_lookup_ready = false;
    if (!options_.reveal) {
        for (const auto& instance : latest->instances()) {
            const auto type = fog_memory_types_.find(instance.type_id);
            if (type == fog_memory_types_.end() || !type->second.first) continue;
            immediate.push_back(instance.entity_id);
            observations.push_back({instance.entity_id,
                {to_float(instance.fixed_transform.rows[0][3]), to_float(instance.fixed_transform.rows[1][3]),
                 to_float(instance.fixed_transform.rows[2][3])},
                std::binary_search(drawn_now.begin(), drawn_now.end(), instance.entity_id), type->second.second});
            const bool observed = std::binary_search(visible_now.begin(), visible_now.end(), instance.entity_id);
            const auto remembered = fog_ghosts_.states().find(instance.entity_id);
            const auto initial_ship = ship_of_entity_.find(instance.entity_id);
            // FW-25: initial model knowledge comes only from a battle-start
            // identity, before its first fog observation. A hidden replacement
            // or a last-state-only ship cannot acquire a copy this way.
            const auto* initial_world = !observations.back().visible && setup_ && type->second.second
                && remembered == fog_ghosts_.states().end() && initial_ship != ship_of_entity_.end()
                ? ui::minimap_initial_identity(setup_->units, instance.entity_id, instance.type_id) : nullptr;
            if (initial_world) {
                observations.back().position = {to_float(initial_world->position.x), to_float(initial_world->position.y),
                                                to_float(initial_world->position.z)};
            }
            // MM-18: the retail witness covers initially known build pads. Borrow the
            // battle-start identity and its already composed slot, never a hidden respawn.
            const auto definition = presentation_types_.find(instance.type_id);
            const auto* initial = !observed && setup_ && type->second.second
                && definition != presentation_types_.end() && definition->second->build_pad
                && !radar_memories_.contains(instance.entity_id) && initial_ship != ship_of_entity_.end()
                ? ui::minimap_initial_identity(setup_->units, instance.entity_id, instance.type_id) : nullptr;
            const bool initial_model = initial
                && population.live_ship_model_present(initial_ship->second).value_or(false);
            if (observed || initial_model) {
                auto& radar = radar_memories_[instance.entity_id];
                radar.type = instance.type_id;
                radar.owner = instance.owner;
                radar.position = observations.back().position;
                radar.yaw = std::atan2(to_float(instance.fixed_transform.rows[1][0]),
                    to_float(instance.fixed_transform.rows[0][0])) * 180.0 / std::acos(-1.0);
                // WNO-44: a space build pad that is no capture point is remembered in its owner's colour.
                const auto* point = economy_.pads.point(instance.type_id);
                radar.capture_point = point != nullptr && (land_content_ || point->captures);
                if (initial_model) {
                    radar.type = initial->type_id;
                    radar.owner = initial->owner;
                    radar.position = {to_float(initial->position.x), to_float(initial->position.y),
                                      to_float(initial->position.z)};
                    radar.yaw = 0.0;
                    if (const auto transform = sim::math::to_matrix(initial->rotation, initial->position)) {
                        radar.yaw = live::instance_yaw_degrees(transform.value());
                    }
                    radar.retained_model = true;
                    radar.world_half_size = {};
                    if (const auto box = population.live_ship_box(initial_ship->second)) {
                        radar.world_half_size = ui::minimap_world_half_size(box->model_to_world, box->low, box->high);
                    }
                }
            }
            if (!initial_world && (observations.back().visible || remembered == fog_ghosts_.states().end()
                || !remembered->second.known || remembered->second.ghost)) continue;
            // FW-26: capture the prior submitted frame only when sight is lost,
            // before idle sampling, live composition or colour changes advance.
            const auto ship = initial_world ? std::optional<std::size_t>{initial_ship->second}
                : ship_of(instance.entity_id, instance.type_id, instance.owner);
            if (!ship) continue;
            if (!initial_world && !fog_lookup_ready) {
                population.prepare_fog_model_capture();
                fog_lookup_ready = true;
            }
            const auto unit = tables_->find(placed_ships_[*ship].object_id);
            const bool capture = unit && fog_capture_point(*unit);
            const auto neutral = neutral_fog_poses_.find(instance.type_id);
            const std::span<const animation::BonePose> neutral_pose = neutral != neutral_fog_poses_.end()
                ? std::span<const animation::BonePose>(neutral->second) : std::span<const animation::BonePose>{};
            // WBS-04: an object is first known in the damage stage it starts the battle in.
            std::optional<std::uint32_t> initial_stage;
            if (initial_world) {
                initial_stage = unit ? ui::admitted_alternate(ui::damage_alternate(unit->damage_stages, 1.0),
                    population.live_highest_alternate(*ship)).value_or(0U) : 0U;
            }
            if (!population.remember_fog_model(renderer, instance.entity_id, *ship,
                capture ? neutral_pose : std::span<const animation::BonePose>{},
                capture ? neutral_fog_colour_ : std::nullopt, initial_stage)) return frame_failure(population.failure());
        }
        const auto fog = session_->fog_at(latest->completed_tick());
        fog_ghosts_.advance(observations, [&](const std::array<double, 3>& position) {
            if (!fog) return false;
            const double size = to_float(fog->rules.cell_size);
            if (size <= 0) return false;
            const double column = std::floor((position[0] - to_float(fog->rules.map_left)) / size);
            const double row = std::floor((to_float(fog->rules.map_top) - position[1]) / size);
            if (column < 0 || row < 0 || column >= fog->rules.cells_wide || row >= fog->rules.cells_tall) return false;
            return (*fog->values[static_cast<std::size_t>(row)])[static_cast<std::size_t>(column)] != 0;
        });
    }
    return std::nullopt;
}

void LiveSessionView::advance_frame_visibility(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        const std::vector<sim::EntityId>& alive_now,
        const std::vector<sim::EntityId>& drawn_now,
        const std::vector<sim::EntityId>& immediate) {
    if (!nebula_blend_tick_ || *nebula_blend_tick_ < latest->completed_tick()) {
        struct TypeVisCache {
            sim::tactical::TypeId id{};
            bool valid{};
            bool present{};
            bool nebula{};
            bool stealth{};
            float transition{};
        };
        std::array<TypeVisCache, 128> vis_cache{};
        const auto first = nebula_blend_tick_ ? *nebula_blend_tick_ + 1 : latest->completed_tick();
        for (auto frame = first; frame <= latest->completed_tick(); ++frame) {
            const auto sampled = frame == latest->completed_tick() ? latest : session_->snapshot_at(frame);
            if (!sampled) { ++nebula_blend_missing_ticks_; continue; }
            auto blend = nebula_blends_.begin();
            for (const auto& instance : sampled->instances()) {
                const auto slot = static_cast<std::size_t>((instance.type_id ^ (instance.type_id >> 7)) & 127U);
                auto& entry = vis_cache[slot];
                if (!entry.valid || entry.id != instance.type_id) {
                    entry.id = instance.type_id;
                    entry.valid = true;
                    const auto type = presentation_types_.find(instance.type_id);
                    if (type == presentation_types_.end()) {
                        entry.present = false;
                        entry.nebula = false;
                        entry.stealth = false;
                    } else {
                        entry.present = true;
                        entry.nebula = type->second->footprint.hazard.nebula_service;
                        const auto& handlers = type->second->special_abilities;
                        const auto cloak = std::find_if(handlers.begin(), handlers.end(), [](const auto& handler) {
                            return handler.kind == tactical::SpecialAbilityKind::stealth;
                        });
                        entry.stealth = cloak != handlers.end();
                        if (entry.stealth) entry.transition = to_float(cloak->stealth_transition);
                    }
                }
                if (!entry.present) continue;
                if (entry.nebula) {
                    while (blend != nebula_blends_.end() && blend->first < instance.entity_id) ++blend;
                    if (blend != nebula_blends_.end() && blend->first == instance.entity_id) {
                        blend->second.service(instance.in_nebula);
                    } else if (instance.in_nebula) {
                        blend = nebula_blends_.try_emplace(blend, instance.entity_id);
                        blend->second.service(true);
                    }
                }
                if (entry.stealth) {
                    if (const auto sb = stealth_blends_.find(instance.entity_id); sb != stealth_blends_.end()) {
                        sb->second.service(instance.stealth_on, entry.transition, instance.stun_revealed);
                    } else if (instance.stealth_on) {
                        stealth_blends_[instance.entity_id].service(true, entry.transition, instance.stun_revealed);
                    }
                }
            }
        }
        nebula_blend_tick_ = latest->completed_tick();
        if (!nebula_blends_.empty()) {
            auto alive = alive_now.begin();
            std::erase_if(nebula_blends_, [&](const auto& entry) {
                while (alive != alive_now.end() && *alive < entry.first) ++alive;
                return alive == alive_now.end() || *alive != entry.first;
            });
        }
        if (!stealth_blends_.empty()) {
            std::erase_if(stealth_blends_, [&](const auto& entry) {
                return !std::binary_search(alive_now.begin(), alive_now.end(), entry.first);
            });
        }
    }
    const double fade_frames = fade_presented_tick_ ? std::max(0.0, presented_tick_ - *fade_presented_tick_) : 0.0;
    fade_presented_tick_ = presented_tick_;
    // FW-18 tracks a fading ship at its current position. Never follow a land member into fog.
    if (!options_.reveal) fade_.advance(drawn_now, alive_now, fade_frames, land_content_ ? alive_now : immediate);
}

void LiveSessionView::collect_frame_fades(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        const std::vector<sim::EntityId>& drawn_now,
        std::vector<sim::EntityId>& fading_entities) {
    const auto drawn = fade_.drawn();
    std::set_difference(drawn.begin(), drawn.end(), drawn_now.begin(), drawn_now.end(),
                        std::back_inserter(fading_entities));
    fading_units_ = fading_entities.size();
    // #535: one row a unit that is not at full opacity, for each frame that shows a new newest tick
    // (K-4: a test reads a unit's ramp across several ticks from one report, instead of one run a
    // tick).
    if (latest->completed_tick() != fading_logged_tick_) {
        fading_logged_tick_ = latest->completed_tick();
        const std::uint64_t tick = latest->completed_tick();
        std::size_t fade_cursor = 0;
        for (const sim::EntityId entity : drawn) {
            if (fading_log_rows_.size() >= fading_log_limit) break;
            const auto opacity = fade_.opacity_walk(entity, fade_cursor);
            if (!opacity || *opacity >= 1.0F) continue;
            fading_log_rows_.push_back("{\"tick\": " + std::to_string(tick) + ", \"entity\": " + std::to_string(entity)
                + ", \"opacity\": " + std::to_string(*opacity) + "}");
        }
    }

}

std::optional<LiveSessionView::UnitPose> LiveSessionView::unit_pose(const sim::EntityId entity) const {
    const auto* pose = live::story_unit_pose(poses_, entity);
    if (!pose) return std::nullopt;
    UnitPose drawn;
    drawn.position = pose->position;
    auto scale = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
    if (const auto type = presentation_types_.find(pose->type); type != presentation_types_.end()) {
        if (type->second->scale_factor) scale = *type->second->scale_factor;
        if (const auto& adjust = type->second->ranged_target_z_adjust)
            drawn.z_adjust = static_cast<double>(adjust->raw()) / static_cast<double>(sim::math::Fixed::scale);
    }
    drawn.transform = live::drawn_model_axes(*pose, scale);
    return drawn;
}

void LiveSessionView::bind_frame_units(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        const std::vector<live::LiveUnitPose>& poses,
        const std::vector<live::LiveUnitPose>& spinning,
        const std::vector<sim::EntityId>& visible_now) {
    live::refresh_unit_frames(unit_frames_, poses, spinning);
    spinning_drawn_max_ = std::max(spinning_drawn_max_, spinning.size());
    const auto with_ship = std::count_if(spinning.begin(), spinning.end(),
        [this](const live::LiveUnitPose& pose) {
            return ship_of_entity_.contains(pose.entity) || launched_ship_of_entity_.contains(pose.entity);
        });
    spinning_ships_max_ = std::max(spinning_ships_max_, static_cast<std::size_t>(with_ship));
    // #82: what the local player can pick this frame, and what still stands. FW-18's fading
    // ghosts are drawn (below) but never selectable or orderable: they are not in visible_now.
    release_dead_slots(latest);
    visible_.clear();
    bound_memo_.begin(latest, player_);
    const auto show = [&](const live::LiveUnitPose& pose, const BoundUnit& unit) {
        visible_.push_back({pose.entity, unit.ship, pose.type, pose.owner, pose.owner == player_,
                            unit.hostile, pose.position, pose.yaw_degrees, unit.neutral});
    };
    const auto players = latest->players();
    struct PlayerRel {
        tactical::PlayerId id{};
        bool hostile{};
        bool neutral{};
    };
    std::array<PlayerRel, 16> rel_cache{};
    std::size_t rel_count = 0;
    const auto player_rel = [&](const tactical::PlayerId owner) -> std::pair<bool, bool> {
        for (std::size_t i = 0; i < rel_count; ++i) {
            if (rel_cache[i].id == owner) return {rel_cache[i].hostile, rel_cache[i].neutral};
        }
        const auto found = std::lower_bound(players.begin(), players.end(), owner,
            [](const tactical::SnapshotPlayer& player, const tactical::PlayerId id) { return player.player_id < id; });
        const auto relations = latest->relations();
        const bool hostile = relations.hostile(player_, owner);
        const bool neutral = found == players.end() || found->player_id != owner || found->neutral
            || (options_.borrowed_battle && !hostile && !relations.allied(player_, owner));
        if (rel_count < rel_cache.size()) rel_cache[rel_count++] = {owner, hostile, neutral};
        return {hostile, neutral};
    };
    const bool has_land_points = !land_point_records_.empty();
    auto sensor = visible_now.begin();
    for (const live::LiveUnitPose& pose : poses) {
        const bool standing = !land_content_ && pose.instance != nullptr && !pose.spinning;
        if (standing) {
            if (const BoundUnit* kept = bound_memo_.find(pose.entity)) {
                if (kept->shown) show(pose, *kept);
                continue;
            }
        }
        const auto keep = [&](const BoundUnit& unit) { if (standing) bound_memo_.keep(pose.entity, unit); };
        if (!pad_visible(pose.entity)) { keep({}); continue; }
        if (!options_.reveal) {
            while (sensor != visible_now.end() && *sensor < pose.entity) ++sensor;
            if (sensor == visible_now.end() || *sensor != pose.entity) { keep({}); continue; }
        }
        const auto ship = ship_of(pose.entity, pose.type, pose.owner);
        if (!ship) continue; // asked again next frame: its slot may arrive between ticks
        // A static reinforcement crest has no unit pick rules. Keep it out of the default selectable boxes.
        if (has_land_points && land_point_records_.contains(*ship)) { keep({}); continue; }
        const auto [hostile, neutral] = player_rel(pose.owner);
        const BoundUnit unit{*ship, true, hostile, neutral};
        keep(unit);
        show(pose, unit);
    }
}

std::optional<core::Diagnostic> LiveSessionView::compose_frame_units(BattleScene& population,
        const std::vector<live::LiveUnitPose>& poses,
        const std::vector<live::LiveUnitPose>& spinning,
        std::vector<BattleScene::LivePose>& live,
        std::vector<BattleScene::LiveClipPose>& clip_poses) {
    std::vector<sim::EntityId> next_riders;
    const auto waiting_for_rope = [&](const auto& unit) {
        return std::ranges::find(next_riders, unit.entity) != next_riders.end();
    };
    if (session_ && land_content_) {
        if (!land_playback_started_) {
            land_transports_.clear();
            const auto initial = session_->land_motion();
            if (initial && initial->tick == 0) {
                advance_land_playback(population, *initial);
                advance_land_holster(population, *initial);
            }
            land_playback_started_ = true;
        }
        const auto presented = static_cast<std::uint64_t>(std::max(0.0, std::floor(presented_tick_)));
        const auto count = session_->land_motion_through(land_playback_tick_, presented, land_motion_buffer_,
            battle_frame_.latest->completed_tick() > presented ? &next_riders : nullptr);
        // #12814. Keep the newly bound slots ready, but do not draw or pick a rider at
        // its logical ground position before playback can place it on the carrier.
        if (!next_riders.empty()) std::erase_if(visible_, waiting_for_rope);
        for (std::size_t index = 0; index < count; ++index) {
            const auto& frame = land_motion_buffer_[index];
            advance_land_playback(population, frame);
            advance_land_holster(population, frame);
            record_transport_sounds(frame);
            land_playback_tick_ = frame.tick;
        }
        // Only the valid prefix was filled. A reused buffer can still have later
        // rows from a previous catch-up. Only bind the exact presented tick.
        if (count != 0)
            land_motion_buffer_[count - 1].bind_landings(presented, player_, land_content_->land, land_transports_);
        else if (land_playback_tick_ != presented) land_transports_.clear();
        compose_land_transports(population, live, clip_poses);
    }
    std::size_t visible_cursor = 0;
    std::size_t spent = 0;
    composed_memo_.begin(battle_frame_.latest, player_);
    struct TypeCacheEntry {
        sim::tactical::TypeId id{};
        const units::UnitType* unit{};
        std::optional<std::uint32_t> recorded_highest{};
        bool has_recorded_highest{};
        bool valid{};
    };
    std::array<TypeCacheEntry, 128> type_cache{};
    const auto lookup_type_entry = [&](const sim::tactical::TypeId type_id) -> TypeCacheEntry& {
        auto& slot = type_cache[static_cast<std::size_t>((type_id ^ (type_id >> 7)) & 127U)];
        if (slot.valid && slot.id == type_id) return slot;
        const auto found = presentation_types_.find(type_id);
        slot.id = type_id;
        slot.unit = found == presentation_types_.end() ? nullptr : found->second;
        slot.recorded_highest.reset();
        slot.has_recorded_highest = false;
        slot.valid = true;
        return slot;
    };
    const auto lookup_type = [&](const sim::tactical::TypeId type_id) -> const units::UnitType* {
        return lookup_type_entry(type_id).unit;
    };
    for (const auto* drawn : {&poses, &spinning}) {
        auto remembered = last_poses_.begin();
        for (const live::LiveUnitPose& pose : *drawn) {
            if (!next_riders.empty() && waiting_for_rope(pose)) continue;
            const bool standing = !land_content_ && pose.instance != nullptr && !pose.spinning;
            ComposedUnit unit;
            if (const ComposedUnit* kept = standing ? composed_memo_.find(pose.entity) : nullptr) {
                unit = *kept;
            } else {
                // Spawned after tick zero without a launch slot (a squadron's container): nothing composed.
                // TL-14: a unit the script hid keeps its simulation and loses its model.
                unit.drawn = (pad_visible(pose.entity) || standalone_land_point(pose.type))
                    && !snapshot_index_.is_script_hidden(pose.entity);
                if (unit.drawn) {
                    // Keep the original bind/retry point for fading units, missed launches and spins.
                    auto found = drawn == &poses ? visible_ship_at(visible_, visible_cursor, pose.entity) : std::nullopt;
                    if (!found) found = ship_of(pose.entity, pose.type, pose.owner);
                    if (!found) continue;
                    unit.ship = *found;
                    // WLAB-17: a mobile builder's clips stay its own; only a map pad poses as emptied.
                    const auto* posed = snapshot_index_.instance(pose.entity);
                    unit.pad = posed && mobile_builder(posed->type_id) ? nullptr : pad_view(pose.entity);
                    unit.construction = pad_construction(pose.entity);
                }
                if (standing) composed_memo_.keep(pose.entity, unit);
            }
            if (!unit.drawn) continue;
            const std::optional<std::size_t> ship{unit.ship};
            BattleScene::LivePose placed;
            if (spent < spent_poses_.size()) {
                placed.hardpoints.swap(spent_poses_[spent].hardpoints);
                placed.hardpoint_turrets.swap(spent_poses_[spent].hardpoint_turrets);
                placed.hardpoints.clear();
                placed.hardpoint_turrets.clear();
                ++spent;
            }
            placed.ship = *ship;
            placed.entity = pose.entity;
            const auto* aim = land_content_ && !pose.spinning ? infantry_aim(pose.entity, land_playback_tick_) : nullptr;
            // #506: a squadron craft's pitch too, so it flies nose first (space-fighters FM-02, FM-05).
            std::array<sim::math::Fixed, 6> values{};
            const std::array<double, 6> source{pose.position[0], pose.position[1], pose.position[2], aim ? *aim->yaw : pose.yaw_degrees,
                                               pose.roll_degrees, pose.pitch_degrees};
            for (std::size_t index = 0; index < values.size(); ++index) {
                auto fixed = scene::fixed_from_binary32(static_cast<float>(source[index]));
                if (!fixed) return frame_failure("live unit " + std::to_string(pose.entity) + " pose is not finite");
                values[index] = fixed.value();
            }
            placed.position = {values[0], values[1], values[2]};
            placed.yaw_degrees = values[3];
            placed.roll_degrees = values[4];
            placed.pitch_degrees = values[5];
            const auto land = land_playback_.empty() ? land_playback_.end() : land_playback_.find(pose.entity);
            if (land != land_playback_.end() && (land->second.initialized || land->second.flight.sampled)) {
                if (land->second.rope_position && land->second.tick == land_playback_tick_) {
                    const auto& point = *land->second.rope_position;
                    const auto x = scene::fixed_from_binary32(point[0]), y = scene::fixed_from_binary32(point[1]),
                        z = scene::fixed_from_binary32(point[2]);
                    if (x && y && z) placed.position = {x.value(), y.value(), z.value()};
                }
                if (const auto roll = scene::fixed_from_binary32(land->second.roll); roll) {
                    if (const auto combined = sim::math::add(placed.roll_degrees, roll.value()); combined)
                        placed.roll_degrees = combined.value();
                }
            }
            // LBS-12: both fixed and mobile generators play their shield clip in place of idle.
            const auto shields = battle_frame_.latest->land_base_shields();
            std::optional<live::BasePowerPose> shield_pose;
            if (!shields.empty() && !unit.construction && base_shield_clips_.contains(pose.entity)) {
                placed.dome_upgraded = live::base_shield_dome(shields, pose.entity);
                const auto clip = [&](const std::size_t type) {
                    const auto* player = population.base_power_clip(*ship, type);
                    return player ? live::BasePowerClip{player->playable_frames(), player->frames_per_second()} : live::BasePowerClip{};
                };
                shield_pose = base_shield_clips_.pose(pose.entity, presented_tick_,
                    clip(animation::clip_types::shield_off), clip(animation::clip_types::shield_on));
            }
            if (shield_pose) {
                constexpr std::uint32_t subdivisions = 64;
                clip_poses.push_back({*ship, {static_cast<std::uint64_t>(shield_pose->frame * subdivisions), subdivisions}, 0.0F});
                clip_poses.back().power_type = shield_pose->up ? animation::clip_types::shield_on : animation::clip_types::shield_off;
            } else if (land != land_playback_.end() && land->second.initialized
                && population.land_clip(*ship, land->second.type)) {
                const auto& playback = land->second;
                const auto locomotion = [](const std::size_t type) {
                    // Idle, shots and deployment have independent clocks. In particular
                    // a held or unaligned deployment must not advance between publications.
                    return type != animation::clip_types::idle && live::clip_variant_type(type) != animation::clip_types::attack
                        && type != animation::clip_types::attack_idle;
                };
                const double fraction = !playback.deployment_clip()
                    && (locomotion(playback.type) || (playback.blend.active() && locomotion(playback.outgoing_type)))
                    ? animation::land_clip_fraction(presented_tick_, playback.tick, playback.shot_seen) : 0.0;
                const auto sample = [&](const std::size_t type, const std::uint64_t position, const float rate, const bool loop) {
                    if (fraction == 0.0 || !locomotion(type)) return position;
                    const auto* player = population.land_clip(*ship, type);
                    return player ? animation::land_clip_position(position, player->playable_frames(),
                        player->frames_per_second(), rate, loop, fraction) : position;
                };
                BattleScene::LiveClipPose request;
                request.ship = *ship; request.land_type = playback.type;
                request.position = {sample(playback.type, playback.position, playback.rate, playback.loop),
                    animation::land_clip_subdivisions};
                if (playback.deployment_clip()
                    && (std::floor(presented_tick_) != static_cast<double>(playback.tick) || playback.member_type != pose.type)) {
                    // History gap or recycled slot. Do not submit a different member's or tick's deployment.
                    request.land_type = animation::clip_types::idle;
                    request.position.position = 0;
                }
                if (!playback.blend.stance().empty()) {
                    // The joined pose pass borrows this member's frozen locals.
                    request.last_stance = playback.blend.stance();
                    request.blend_from = playback.blend.weight(playback.tick, fraction);
                } else if (playback.blend.active()) {
                    request.outgoing_land_type = playback.outgoing_type;
                    request.outgoing_position = {sample(playback.outgoing_type, playback.outgoing_position,
                        playback.outgoing_rate, playback.outgoing_loop), animation::land_clip_subdivisions};
                    request.land_blend = playback.blend.weight(playback.tick, fraction);
                }
                if (playback.layer) {
                    request.land_layer = playback.layer;
                    request.layer_position = {playback.layer_position, animation::land_clip_subdivisions};
                }
                land_holster_pose(population, *ship, pose.entity, pose.type, request);
                clip_poses.push_back(request);
            } else if (options_.land) {
                // A newly visible slot can precede its first motion sample. Pose all
                // its skinned pieces now, without starting the member's clip clock.
                if (const auto stance = population.land_stance(*ship)) {
                    BattleScene::LiveClipPose request;
                    request.ship = *ship;
                    request.land_type = *stance;
                    request.position = population.land_idle_position(*ship, land_playback_tick_)
                        .value_or(animation::ClipPosition{0, animation::land_clip_subdivisions});
                    land_holster_pose(population, *ship, pose.entity, pose.type, request);
                    clip_poses.push_back(request);
                }
            }
            if (const auto* pad = unit.pad) {
                if (const auto emptied = pad_empty_since_.find(pose.entity); emptied != pad_empty_since_.end()
                    && !pad->state.constructed && !pad->state.under_construction) {
                    if (const auto* player = population.live_clip(*ship); player && player->playable_frames() > 0) {
                        const double elapsed = std::max(0.0, presented_tick_ - static_cast<double>(emptied->second));
                        const double frame = std::min(elapsed * player->frames_per_second() / tactical::logical_frames_per_second,
                            static_cast<double>(player->playable_frames() - 1));
                        constexpr std::uint32_t subdivisions = 64;
                        clip_poses.push_back({*ship, {static_cast<std::uint64_t>(frame * subdivisions), subdivisions}, 0.0F});
                    }
                }
                // #9390 (debug build capture service): a point shows its owner's colour at rest and, while a capture runs,
                // the owner's colour moving to the target's by the transition. A neutral point shows the neutral
                // faction's own colour once a capture has touched it; a point nobody has touched keeps its authored look.
                const double progress = static_cast<double>(pad->state.progress.raw()) / sim::math::Fixed::scale;
                const bool touched = progress > 0 || pad_hologram_fills_.contains(pose.entity);
                const auto type_id = pose.instance ? pose.instance->type_id : sim::tactical::TypeId{};
                const auto colour_of = [&](const tactical::PlayerId player) {
                    if (player == economy_.pads.neutral && touched) {
                        const auto neutral = ui::neutral_faction_colour(faction_colours_);
                        return std::array<std::uint8_t, 3>{neutral.r, neutral.g, neutral.b};
                    }
                    return model_colour_of_type(player, type_id).value_or(std::array<std::uint8_t, 3>{255, 255, 255});
                };
                // WBP-55: the faction crest is the model's own idle or transition clip.
                auto& choice = pad_clips_[pose.entity];
                ui::update_capture_point_clip(choice, pose.owner, pad->state.target, economy_.pads.neutral, progress);
                auto faction = player_faction(choice.faction_of);
                if (faction.empty()) faction = "Neutral";
                if (const auto position = population.capture_point_clip(*ship, choice.transition, faction,
                        static_cast<std::uint32_t>(pose.entity), presented_tick_)) {
                    clip_poses.push_back({*ship, *position, 0.0F});
                    clip_poses.back().effects = true;
                }
                const auto from = colour_of(pose.owner);
                pad_tints_[pose.entity] = ui::capture_colour(progress, from, progress > 0 ? colour_of(pad->state.target) : from);
                // The hologram takes the colour the model's colorization gets and the fill: the transition, one minus it
                // when the owner the service moves the point toward this step is neutral (the target while the capture
                // advances, the point's own owner while it falls back), and its end value after it.
                auto& direction = pad_capture_progress_[pose.entity];
                if (progress > direction.last) direction.advancing = true;
                else if (progress < direction.last) direction.advancing = false;
                direction.last = progress;
                if (touched) {
                    const bool toward_neutral = (direction.advancing ? pad->state.target : pose.owner) == economy_.pads.neutral;
                    pad_hologram_fills_[pose.entity] = static_cast<float>(ui::capture_hologram_fill(progress, toward_neutral));
                }
            }
            if (const auto* construction = unit.construction) {
                if (pose.instance && pose.instance->durability && pose.instance->durability->max_hull.raw() > 0) {
                    placed.construction_hull = static_cast<double>(pose.instance->durability->hull.raw())
                        / static_cast<double>(pose.instance->durability->max_hull.raw());
                }
                if (const auto* player = population.live_clip(*ship); player && player->playable_frames() > 0) {
                    const double progress = ui::pad_time_progress(presented_tick_, construction->start_frame,
                                                                 construction->finish_frame);
                    constexpr std::uint32_t subdivisions = 64;
                    const double frame = progress * static_cast<double>(player->playable_frames() - 1);
                    clip_poses.push_back({*ship, {static_cast<std::uint64_t>(frame * subdivisions), subdivisions}, 0.0F});
                }
            }
            // UA-05, FC-61: a turret object without base power switches off, and on again when the power is back. The turret
            // angles it holds are applied on top, as for any other clip.
            if (const auto* down = population.base_power_clip(*ship, animation::clip_types::power_down),
                    * up = population.base_power_clip(*ship, animation::clip_types::power_up);
                (down || up) && !shield_pose && !unit.construction && pose.instance != nullptr) {
                const auto clip = [](const animation::Player* player) {
                    return player ? live::BasePowerClip{player->playable_frames(), player->frames_per_second()} : live::BasePowerClip{};
                };
                if (const auto power = base_power_clips_.pose(pose.entity, presented_tick_, clip(down), clip(up))) {
                    constexpr std::uint32_t subdivisions = 64;
                    clip_poses.push_back({*ship, {static_cast<std::uint64_t>(power->frame * subdivisions), subdivisions}, 0.0F});
                    clip_poses.back().power_type = power->up ? animation::clip_types::power_up : animation::clip_types::power_down;
                }
            }
            // WBS-03/04: every other type with damage stages follows them; a dummy pad has no hull and is whole.
            // The model decides which stages exist; the sounds ask for the same answer (damage_stage_highest).
            const auto highest = unit.construction ? std::nullopt : population.live_highest_alternate(*ship);
            if (highest && pose.instance != nullptr) {
                auto& type_entry = lookup_type_entry(pose.instance->type_id);
                const auto* named = type_entry.unit;
                if (named != nullptr && !named->under_construction) {
                    const auto& durability = pose.instance->durability;
                    const double health = durability && durability->max_hull.raw() > 0
                        ? static_cast<double>(durability->hull.raw()) / static_cast<double>(durability->max_hull.raw()) : 1.0;
                    if (!named->damage_stages.empty()) {
                        if (!type_entry.has_recorded_highest || type_entry.recorded_highest != highest) {
                            damage_stage_highest_.insert_or_assign(pose.instance->type_id, highest);
                            type_entry.recorded_highest = highest;
                            type_entry.has_recorded_highest = true;
                        }
                        placed.damage_alternate = ui::admitted_alternate(
                            ui::damage_alternate(named->damage_stages, health), highest);
                    }
                }
            }
            const animation::Player* const live_clip0 = population.live_clip(*ship);
            bool spoiler_lock_active = false;
            const tactical::AbilityStatus* laser_ability = nullptr;
            // A spinning craft (#447) is dead: no DEFEND shell.
            placed.defend_active = options_.defend && !pose.spinning;
            if (pose.instance != nullptr) {
                if (pose.instance->object_turret) {
                    const auto& turret = *pose.instance->object_turret;
                    placed.turret = BattleScene::LivePose::TurretPose{turret.yaw, turret.pitch,
                        pose.instance->object_turret_xy_only, pose.instance->object_turret_barrel};
                }
                // HPT-07 / WAD-40: draw committed mechanical angles from both HP services.
                // Manual barrel-less guns retain pitch on the yaw bone; ordinary HPs do not.
                if (!pose.instance->manual_weapons.empty() || !pose.instance->hardpoint_turrets.empty()) {
                    for (const auto& views : {std::cref(pose.instance->manual_weapons),
                             std::cref(pose.instance->hardpoint_turrets)}) for (const auto& weapon : views.get()) {
                        if (!weapon.admission_profile || !weapon.admission_profile->manual_turret) continue;
                        placed.hardpoint_turrets.push_back({weapon.hardpoint,
                            {weapon.yaw, weapon.pitch, !weapon.admission_profile->requires_manual_target
                                && !weapon.admission_profile->manual_turret->barrel,
                                weapon.admission_profile->manual_turret->barrel}});
                    }
                }
                for (const tactical::AbilityStatus& ability : pose.instance->abilities) {
                    if (ability.kind == tactical::AbilityKind::defend && ability.active) placed.defend_active = true;
                    if (ability.kind == tactical::AbilityKind::blast) {
                        placed.blast_charging = ability.blast_charge_remaining != 0;
                        placed.blast_charged = !placed.blast_charging && ability.blast_charged_presentation;
                    }
                    if (ability.kind == tactical::AbilityKind::spoiler_lock && ability.active) spoiler_lock_active = true;
                    if (laser_ability == nullptr && laser_clip::clip_shown(ability)) laser_ability = &ability;
                }
                placed.stealth_active = pose.instance->stealth_on; // WST-12
            }
            if (pose.instance != nullptr && pose.instance->durability) {
                if (land_content_ && !pose.spinning) {
                    const auto& policies = land_content_->land.fire_deployments;
                    const auto policy = policies.find(pose.instance->type_id);
                    if (policy != policies.end() && !policy->second.shield_mesh.empty()) {
                        const auto& health = *pose.instance->durability;
                        placed.defend_active = health.shields_online && health.shields && health.shields->raw() > 0;
                    }
                }
                placed.hardpoints.reserve(pose.instance->durability->hardpoints.size());
                for (const tactical::HardpointStatus& hardpoint : pose.instance->durability->hardpoints) {
                    placed.hardpoints.push_back(static_cast<scene::HardpointState>(hardpoint.state));
                }
            }
            // #76 AB-31 (UA-06): the S-foils follow SPOILER_LOCK. A switch starts the other clip at the
            // frame that mirrors the running clip's remaining frames, at the type's Deployment_Anim_Rate
            // (retail's 1/30 s blend is not drawn), and it holds its last frame.
            // A craft spinning away (#447) keeps the S-foils it died with.
            if (live_clip0 != nullptr && (pose.instance != nullptr || pose.spinning) && population.live_clip(*ship, true) != nullptr) {
                SFoil& foil = sfoils_[pose.entity];
                const bool on = pose.instance != nullptr ? spoiler_lock_active : foil.on;
                const auto clip_of = [&](const SFoil& state) {
                    const animation::Player* player = state.alternate ? population.live_clip(*ship, true) : live_clip0;
                    return animation::SFoilClip{player->playable_frames(), player->frames_per_second()};
                };
                if (on != foil.on) {
                    const auto* named = lookup_type(pose.instance->type_id);
                    const double rate = named == nullptr ? 1.0
                        : static_cast<double>(named->deployment_anim_rate.raw()) / sim::math::Fixed::scale;
                    foil = animation::s_foil_switched(foil, clip_of(foil), on, presented_tick_,
                        tactical::logical_frames_per_second, rate);
                    ++sfoil_switches_;
                }
                if (foil.started) {
                    constexpr std::uint32_t subdivisions = 64;
                    const double frame = animation::s_foil_frame(foil, clip_of(foil), presented_tick_, tactical::logical_frames_per_second);
                    clip_poses.push_back({*ship, {static_cast<std::uint64_t>(frame * subdivisions), subdivisions}, 0.0F,
                                          foil.alternate});
                }
            }
            // #6554 (WSPL-08/09): a SUPER_LASER unit plays its attack clip from the clip start the snapshot publishes,
            // at the clip's rate and held at its last playable frame (as the sim's fire gate counts it), until the use ends.
            if (laser_ability != nullptr) {
                if (live_clip0 != nullptr && live_clip0->playable_frames() > 0) {
                    constexpr std::uint32_t subdivisions = 64;
                    const double frame = laser_clip::clip_frame(presented_tick_ - static_cast<double>(laser_ability->laser_clip_tick),
                        live_clip0->frames_per_second(), live_clip0->playable_frames(), tactical::logical_frames_per_second);
                    clip_poses.push_back({*ship, {static_cast<std::uint64_t>(frame * subdivisions), subdivisions}, 0.0F});
                    clip_poses.back().effects = true;
                    ++laser_clip_poses_;
                    if (laser_ability->laser_phase == tactical::LaserPhase::clip) ++laser_clip_poses_before_fire_;
                }
            }
            // TSW-15: a tactical super weapon plays its attack clip from the sim's attack start to the target's
            // destruction, at the clip's rate and held at its last playable frame.
            if (debris_ != nullptr && pose.instance != nullptr) {
                if (const auto window = debris_->tsw_clip(pose.entity)) {
                    if (const auto elapsed = space::tsw_clip_elapsed(*window, presented_tick_)) {
                        if (live_clip0 != nullptr && live_clip0->playable_frames() > 0) {
                            constexpr std::uint32_t subdivisions = 64;
                            const double frame = laser_clip::clip_frame(*elapsed, live_clip0->frames_per_second(),
                                live_clip0->playable_frames(), tactical::logical_frames_per_second);
                            clip_poses.push_back({*ship, {static_cast<std::uint64_t>(frame * subdivisions), subdivisions}, 0.0F});
                            clip_poses.back().effects = true;
                        }
                    }
                }
            }
            // Each list ascends independently. Do not drop a prior pose just because this pass
            // skipped its model: unit_frames_ determines which entries leave after both lists.
            while (remembered != last_poses_.end() && remembered->first < pose.entity) ++remembered;
            if (remembered == last_poses_.end() || remembered->first != pose.entity)
                remembered = last_poses_.try_emplace(remembered, pose.entity);
            // Death clones always clear hardpoints on birth (collect_frame_events); avoid copying
            // every live unit's hardpoint vector into last_poses_ each frame.
            std::vector<scene::HardpointState> saved_hardpoints;
            saved_hardpoints.swap(placed.hardpoints);
            remembered->second = placed;
            placed.hardpoints.swap(saved_hardpoints);
            live.push_back(std::move(placed));
        }
    }
    return std::nullopt;
}

void LiveSessionView::compose_frame_wrecks(BattleScene& population,
        GodotRenderer& renderer,
        std::vector<BattleScene::LivePose>& live,
        std::vector<BattleScene::LiveClipPose>& clip_poses) {
    // A clone shows from the first frame past its unit's last drawn tick, its clip clock
    // counting whole ticks of the presentation clock from there.
    // A clone whose clip did not start (no clip of its type, or it did not bind) is removed at
    // once with Remove_Upon_Death and otherwise keeps its pose; one that has faded out leaves.
    // Either way it is no longer drawn, and its ship is retired and its resources released once
    // the frame's unit emitters have run the samples it still stood in (#429).
    retire_clones(population, renderer);
    for (auto active = active_clones_.begin(); active != active_clones_.end();) {
        const DeathClone& clone = death_clones_.at(active->unit);
        const animation::Player* player = population.live_clip(clone.ship);
        const double elapsed = presented_tick_ - (static_cast<double>(active->death_tick) - 1.0);
        const auto tick = static_cast<std::uint64_t>(std::max(0.0, std::floor(elapsed + 1.0e-9)));
        const animation::DeathStart start = animation::death_start(player != nullptr, clone.remove_upon_death);
        const auto death = clone_death_frame(clone, player, tick);
        if (start == animation::DeathStart::removed || (death && !death->shown) || active->hidden_since) {
            retired_clone_rows_.push_back("{\"unit\": " + std::to_string(active->unit) + ", \"death_tick\": "
                + std::to_string(active->death_tick) + ", \"clone_tick\": " + std::to_string(tick) + ", \"reason\": "
                + json(active->hidden_since ? "terminal hidden geometry"
                    : start == animation::DeathStart::removed ? "removed: clip did not start" : "faded out") + "}");
            if (!active->hidden_since) record_wreck_end(population, *active);
            retiring_clones_.push_back(std::move(*active));
            active = active_clones_.erase(active);
            continue;
        }
        if (death) {
            auto placed = active->pose;
            placed.turret.reset(); // A death clone follows its clip, without a live tracking update.
            live.push_back(std::move(placed));
            if (player != nullptr) {
                if (options_.land) record_death_sounds(*active, clone.clip, death->position);
                BattleScene::LiveClipPose request{clone.ship, death->position, death->blend_from};
                if (clone.infantry_copy) {
                    // UA-P3: without a compatible visible source, start directly on the authored death frame.
                    if (death->blend_from == 0.0F && !active->last_stance.empty())
                        std::vector<animation::BonePose>{}.swap(active->last_stance);
                    if (active->last_stance.empty()) request.blend_from = 0.0F;
                    else request.last_stance = active->last_stance;
                }
                clip_poses.push_back(request);
            }
        }
        ++active;
    }
}

void LiveSessionView::compose_frame_projectiles(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& previous,
        const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population,
        GodotRenderer& renderer,
        std::vector<BattleScene::LivePose>& live) {
    // #391: the breakoff props of the hardpoints destroyed so far.
    if (debris_) {
        debris_->pose(battle_frame_.reached, [this](const std::uint64_t tick) { return session_->snapshot_at(tick); },
                      player_, presented_tick_, live, options_.reveal, population,
                      [&](const sim::EntityId unit, const tactical::PlayerId owner, const sim::math::Vec3& point) {
                          if (!pad_visible(unit)) return false;
                          const auto& fog = battle_frame_.fog;
                          if (options_.reveal) return true;
                          return fog && fog->player == player_ && fog->tick == latest->completed_tick()
                              && snapshot_index_.point_visible(owner, point, fog.get());
                      });
    }
    // #456: the model projectiles in flight, each on its pool's placed ship.
    if (projectile_models_) {
        // #862: the ion shots launched since the last frame pose as the ability shot's model.
        projectile_models_->note_ability_shots(battle_frame_.reached, *latest,
            [this](const std::uint64_t tick) { return session_->snapshot_at(tick); });
        if (!projectile_fog_samples_) {
            projectile_fog_samples_ = std::make_shared<std::map<std::uint64_t, std::shared_ptr<const platform::LiveFog>>>();
        } else {
            projectile_fog_samples_->clear();
        }
        const BattleEffects::ProjectileObserver observer =
            [this, latest, latest_fog = battle_frame_.fog, samples = projectile_fog_samples_]
            (const tactical::PlayerId owner, const sim::math::Vec3& position, const std::uint64_t tick, const bool visible_to_enemy) {
                if (!visible_to_enemy) {
                    const auto players = latest->players();
                    const auto local = std::find_if(players.begin(), players.end(),
                        [this](const auto& player) { return player.player_id == local_player(); });
                    const auto source = std::find_if(players.begin(), players.end(),
                        [owner](const auto& player) { return player.player_id == owner; });
                    if (local == players.end() || source == players.end() || local->team_id != source->team_id) return false;
                }
                auto [sample, inserted] = samples->try_emplace(tick);
                if (inserted) sample->second = latest_fog && latest_fog->tick == tick
                    ? latest_fog : session_->fog_at(tick);
                // A missing historical land sample is not a fog-disabled battle.
                if (land_content_ && !options_.reveal && (!sample->second || sample->second->player != player_))
                    return false;
                return snapshot_index_.point_visible(owner, position, sample->second.get(), options_.reveal);
            };
        // Events can span several ticks in a fast frame. Observe those retained
        // snapshots before terminal admission, including shots already gone.
        // The last per-tick observation already is the frame's own observation when it saw the same two
        // snapshots at the same presented tick: a second identical pass changes nothing (the same
        // maps get the same values, and ProjectileHide::advance returns at an equal tick before it asks
        // the observer anything). Only a frame whose newest tick carried no event, or whose
        // snapshots are gone, still needs the final pass.
        bool final_observed = false;
        {
            FrameTimer observe_timer(trace_frames_ ? &projectile_observe_ticks_ms_ : nullptr, true);
            for (const auto& record : battle_frame_.reached) {
                const auto before = record.tick > 0 ? session_->snapshot_at(record.tick - 1) : nullptr;
                const auto after = session_->snapshot_at(record.tick);
                if (!before || !after) continue;
                const double observed_at = std::min(static_cast<double>(record.tick), presented_tick_);
                projectile_models_->observe_projectiles(*before, *after, observed_at, observer);
                final_observed = before.get() == previous.get() && after.get() == latest.get()
                    && observed_at == presented_tick_;
            }
        }
        if (!final_observed) {
            FrameTimer final_timer(trace_frames_ ? &projectile_observe_final_ms_ : nullptr, true);
            projectile_models_->observe_projectiles(*previous, *latest, presented_tick_, observer);
        }
        projectile_models_->pose_projectile_models(*previous, *latest, battle_frame_.alpha,
            [this](const sim::EntityId entity) { return unit_frame(entity); }, live, &population, &renderer);
        // Only the poses the pool just appended can be projectile models: no scan of every live pose.
        FrameTimer opacity_timer(trace_frames_ ? &projectile_opacity_ms_ : nullptr, true);
        for (const auto& model : projectile_models_->posed_model_ships())
            population.set_live_opacity(renderer, model.ship, model.opacity);
    }
}

std::optional<core::Diagnostic> LiveSessionView::compose_frame_preview(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population,
        GodotRenderer& renderer,
        std::vector<BattleScene::LivePose>& live) {
    // WR-12..14: cursor-following clones use the same composed model, scale and idle reader
    // as ordinary ships. Emitters were removed from their private placements at composition.
    if (preview_type_ && preview_point_ && reinforcement_allowed()) {
        const auto* player = economy_.player(player_);
        if (player != nullptr) {
            const auto yaw = reinforcement_facing();
            const auto direction = tactical::planar_direction(yaw);
            if (!direction) return frame_failure(core::format_diagnostic(direction.error()));
            std::ostringstream sample;
            sample << "{\"tick\": " << latest->completed_tick() << ", \"valid\": "
                   << (preview_verdict_.valid() ? "true" : "false") << ", \"facing_yaw\": " << to_float(yaw) << ", \"clones\": [";
            std::size_t clone_index = 0;
            for (const auto& clone : placement_clones_) {
                if (clone.type != *preview_type_) continue;
                const auto xx = sim::math::multiply(clone.offset.x, direction.value().x);
                const auto yy = sim::math::multiply(clone.offset.y, direction.value().y);
                const auto xy = sim::math::multiply(clone.offset.x, direction.value().y);
                const auto yx = sim::math::multiply(clone.offset.y, direction.value().x);
                if (!xx || !yy || !xy || !yx) return frame_failure("reinforcement preview offset overflow");
                BattleScene::LivePose placed;
                placed.ship = clone.ship;
                placed.position = {sim::math::Fixed::from_raw(preview_point_->x.raw() + xx.value().raw() - yy.value().raw()),
                    sim::math::Fixed::from_raw(preview_point_->y.raw() + xy.value().raw() + yx.value().raw()),
                    sim::math::Fixed::from_raw(clone.layer_z.raw() + clone.offset.z.raw())};
                // Project choice, retail capture pending (#7210): ground each member independently;
                // keep the shared facing and bad-colour behaviour for land.
                if (options_.land) {
                    const auto terrain = land_terrain();
                    const auto height = terrain ? terrain->height_at(placed.position.x, placed.position.y) : std::nullopt;
                    if (!height) continue;
                    placed.position.z = *height;
                }
                placed.yaw_degrees = yaw;
                live.push_back(placed);
                sample << (clone_index++ ? ", " : "") << "[" << to_float(placed.position.x) << ", "
                       << to_float(placed.position.y) << ", " << to_float(placed.position.z) << "]";
                population.set_live_opacity(renderer, clone.ship, 1.0F); // authored colour alpha is not opacity
                for (const auto entity : population.live_ship_entities(clone.ship)) {
                    renderer.set_light_scale(entity, preview_colours_[preview_verdict_.valid() ? 0 : 1]);
                }
            }
            sample << "]}";
            if (preview_rows_.size() < 256) preview_rows_.push_back(sample.str());
            ++preview_frames_;
        }
    }
    return std::nullopt;
}

void LiveSessionView::compose_frame_beacons(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        std::vector<BattleScene::LivePose>& live) {
    for (const auto& beacon : latest->visible_beacons(player_)) {
        const auto slot = beacon_ships_.find(beacon.player);
        if (slot == beacon_ships_.end()) continue;
        BattleScene::LivePose pose;
        pose.ship = slot->second;
        pose.entity = placed_ships_[pose.ship].live_entity;
        pose.position = beacon.position;
        live.push_back(std::move(pose));
    }
}

void LiveSessionView::begin_silhouette_frame(const BattleScene& population, const std::vector<live::LiveUnitPose>& poses) {
    if (silhouette_types_.empty() || !silhouette_eye_) return; // the gate stays closed
    silhouette_gate_.begin_frame(*silhouette_eye_);
    std::size_t visible_cursor = 0;
    for (const live::LiveUnitPose& pose : poses) {
        if (pose.spinning) continue;
        const auto& mesh = silhouette_blocker(pose.type);
        if (!mesh) continue;
        const auto ship = visible_ship_at(visible_, visible_cursor, pose.entity);
        if (!ship) continue;
        const auto box = population.live_ship_box(*ship);
        if (!box) continue; // not drawn
        ui::OcclusionGate::Blocker blocker{mesh, {}};
        for (std::size_t row = 0; row < 3; ++row) for (std::size_t column = 0; column < 4; ++column)
            blocker.model_to_world[row * 4 + column] = to_float(box->model_to_world.rows[row][column]);
        silhouette_gate_.add(std::move(blocker));
    }
}

void LiveSessionView::apply_frame_opacity(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population,
        GodotRenderer& renderer,
        const std::vector<live::LiveUnitPose>& poses,
        std::map<sim::EntityId, std::array<float, 3>>& visual_scales) {
    apply_gc_colour_toggle();
    silhouette_frame_styles_.clear(); // OS-06: capacity is kept, so a frame allocates nothing here
    begin_silhouette_frame(population, poses);
    lit_units_.clear();
    // #535: the fog fade's opacity (FW-16 to FW-19) goes to every piece of the ship; the pieces
    // whose adapters carry the unit's opacity uniform (the hull surfaces, as BP-21's shield flash
    // reaches) dither with it, the others ignore it (G-FW14).
    // Only the two flash passes read these base scales. A shield hit can start later this frame.
    const bool retain_scales = options_.shield_flash || !shield_flash_start_.empty() || !order_flash_elapsed_.empty();
    const bool has_nebula = !nebula_blends_.empty();
    const bool has_stealth = !stealth_blends_.empty();
    const bool has_pads = !pad_tints_.empty();
    const bool has_self_destruct = !self_destruct_lights_.empty();
    const bool has_healing = !healing_lights_.empty();
    const bool has_hover = hover_highlight_.active() != 0;
    const bool has_silhouettes = !silhouette_types_.empty();
    std::size_t visible_cursor = 0, fade_cursor = 0;
    auto blend = nebula_blends_.begin();
    for (const live::LiveUnitPose& pose : poses) {
        auto ship = visible_ship_at(visible_, visible_cursor, pose.entity);
        // Fading ghosts still need model opacity. Their overlay has no fog fade of its own.
        const bool allow_silhouette = !land_content_ || options_.view_only || ship.has_value();
        if (!ship) ship = composed_ship(pose.entity);
        if (!ship) continue;
        float nebula = 0.0F;
        if (has_nebula) {
            while (blend != nebula_blends_.end() && blend->first < pose.entity) ++blend;
            if (blend != nebula_blends_.end() && blend->first == pose.entity && blend->second.value() > 0.01F)
                nebula = blend->second.value();
        }
        // WST-12: the debug build multiplies the whole model's RGBA by the smoothed cloak tint,
        // including the hull after switch-off. Reuse the sourced damped ease, sampled per logical frame.
        std::array<float, 4> cloak_tint{1, 1, 1, 1};
        if (has_stealth) {
            if (const auto cloak_blend = stealth_blends_.find(pose.entity);
                cloak_blend != stealth_blends_.end() && cloak_blend->second.value() > 0.01F) {
                const auto type = presentation_types_.find(pose.type);
                if (type != presentation_types_.end()) {
                    const auto& handlers = type->second->special_abilities;
                    const auto handler = std::find_if(handlers.begin(), handlers.end(), [](const auto& entry) {
                        return entry.kind == tactical::SpecialAbilityKind::stealth;
                    });
                    if (handler != handlers.end()) for (std::size_t channel = 0; channel < cloak_tint.size(); ++channel)
                        cloak_tint[channel] += cloak_blend->second.value() * (handler->stealth_colour[channel] / 255.0F - 1.0F);
                }
            }
        }
        const float opacity = fade_.opacity_walk(pose.entity, fade_cursor).value_or(1.0F) * retreat_flight_opacity(pose.entity)
            * (1.0F + nebula * (nebula_colour_.a / 255.0F - 1.0F)) * cloak_tint[3];
        population.set_live_opacity(renderer, *ship, opacity);
        // WR-37: frame 35 starts a light fade lasting 115/(FPS*4) seconds for a REINFORCEMENT arrival. A Lua
        // Cinematic_Hyperspace_In arrival (#9461 TL-16, the eaw-layerz entry) shows the hull at full light: a retail capture of
        // such a ship draws it at its normal brightness from its first visible frame, so it skips the fade.
        // Presentation time interpolates the logical counter; fog opacity stays independent.
        float light = 1.0F;
        // OA-06: the battle-opening arrival has no light fade either.
        if (pose.instance != nullptr && pose.instance->arrival && !pose.instance->arrival_scripted && !pose.instance->arrival_opening) {
            const double birth = static_cast<double>(latest->completed_tick()) - *pose.instance->arrival;
            light = static_cast<float>(std::clamp((presented_tick_ - birth - tactical::arrival_visible_frame)
                / (static_cast<double>(tactical::arrival_sweep_frames) / 4.0), 0.0, 1.0));
        }
        const auto pad = has_pads ? pad_tints_.find(pose.entity) : pad_tints_.end();
        std::array<float, 3> scale{light * (1.0F + nebula * (nebula_colour_.r / 255.0F - 1.0F)),
            light * (1.0F + nebula * (nebula_colour_.g / 255.0F - 1.0F)),
            light * (1.0F + nebula * (nebula_colour_.b / 255.0F - 1.0F))};
        for (std::size_t channel = 0; channel < scale.size(); ++channel) scale[channel] *= cloak_tint[channel];
        // WSD-02/WSD-08: the effect blends the object's final light toward its colour.
        if (has_self_destruct) {
            if (const auto effect = self_destruct_lights_.find(pose.entity); effect != self_destruct_lights_.end()) {
                if (const auto lit = light_effect::apply(effect->second.state, presented_tick_, scale)) {
                    scale = *lit;
                    ++self_destruct_light_samples_;
                    max_self_destruct_light_red_ = std::max(max_self_destruct_light_red_, scale[0]);
                }
            }
        }
        if (has_healing) {
            if (const auto effect = healing_lights_.find(pose.entity); effect != healing_lights_.end())
                if (const auto lit = light_effect::apply(effect->second, presented_tick_, scale)) {
                    scale = *lit;
                    // Verification is opt-in for real-time play; driven proof runs enable it by default.
                    if (options_.verify.value_or(!options_.real_time) && healing_light_samples_.size() < 1024U)
                        healing_light_samples_.push_back({pose.entity, presented_tick_, effect->second.start_frame,
                            effect->second.kind, effect->second.pulses, scale});
                }
        }
        // WSU-65: the unit under the pointer brightens; its flashes multiply this light too.
        if (has_hover) {
            const float hover = hover_highlight_.multiplier(pose.entity, hover_highlight_scale_);
            for (float& channel : scale) channel *= hover;
        }
        if (retain_scales) visual_scales.emplace_hint(visual_scales.end(), pose.entity, scale);
        if (scale != std::array<float, 3>{1.0F, 1.0F, 1.0F}) lit_units_.emplace_back(pose.entity, scale);
        std::optional<std::array<std::uint8_t, 3>> participant_model;
        if (options_.borrowed_battle && pose.instance) {
            participant_model = instance_model_colour(*pose.instance, placed_ships_[*ship].object_id);
            placed_ships_[*ship].team_colour = participant_model;
            if (pad == pad_tints_.end()) population.set_live_colour(renderer, *ship, participant_model);
        }
        // OS-06: the occlusion silhouette follows the unit's type, owner and mode; the renderer is touched only on a change.
        if (has_silhouettes) {
            // The style depends on the owner only once the type is enabled: one lookup per owner per frame.
            std::optional<ui::OcclusionSilhouetteStyle> style;
            if (allow_silhouette && !pose.spinning && silhouette_types_.contains(pose.type)) {
                auto cached = std::find_if(silhouette_frame_styles_.begin(), silhouette_frame_styles_.end(),
                    [&](const auto& entry) { return entry.first == pose.owner; });
                if (cached == silhouette_frame_styles_.end()) {
                    silhouette_frame_styles_.emplace_back(pose.owner, occlusion_silhouette_style(pose.type, pose.owner));
                    cached = std::prev(silhouette_frame_styles_.end());
                }
                style = cached->second;
            }
            const auto sent = silhouette_sent_.find(*ship);
            const bool changed = sent == silhouette_sent_.end() ? style.has_value()
                : !style || sent->second.style != *style || (land_content_ && sent->second.entity != pose.entity);
            if (changed) {
                for (const sim::EntityId piece : population.live_ship_entities(*ship)) {
                    if (style) renderer.set_occlusion_silhouette(piece, style->rgb, style->alpha);
                    else renderer.clear_occlusion_silhouette(piece);
                }
                if (style) silhouette_sent_[*ship] = {pose.entity, *style}; // the renderer shows a newly set one
                else silhouette_sent_.erase(*ship);
            }
            // OS-08: drawn only while a model stands between the ground at the unit and the camera.
            if (style) {
                const bool shown = silhouette_gate_.open({static_cast<float>(pose.position[0]),
                    static_cast<float>(pose.position[1]), static_cast<float>(pose.position[2])});
                auto& now = silhouette_sent_.at(*ship);
                if (now.shown != shown) {
                    for (const sim::EntityId piece : population.live_ship_entities(*ship)) renderer.show_occlusion_silhouette(piece, shown);
                    now.shown = shown;
                }
            }
        }
        // WBP-52: capture colour belongs to each material mask, independently of lighting.
        for (const sim::EntityId piece : population.live_ship_entities(*ship)) {
            if (pad != pad_tints_.end()) renderer.set_unit_colorization(piece, pad->second);
            if (pad != pad_tints_.end()) {
                if (const auto fill = pad_hologram_fills_.find(pose.entity); fill != pad_hologram_fills_.end())
                    renderer.set_unit_hologram(piece, pad->second, fill->second);
            }
            renderer.set_light_scale(piece, scale);
            if (uploaded_light_scale_samples_.size() < 8U && scale != std::array<float, 3>{1.0F, 1.0F, 1.0F}) {
                const auto uploaded = renderer.uploaded_instance_parameters(piece);
                if (uploaded.instance) uploaded_light_scale_samples_.push_back({piece, scale, uploaded.light_scale});
            }
        }
    }
    for (auto light = clone_lights_.begin(); light != clone_lights_.end();) {
        const auto clone = std::ranges::find(active_clones_, light->first, &ActiveClone::unit);
        if (clone == active_clones_.end()) { light = clone_lights_.erase(light); continue; }
        const auto lit = light_effect::apply(light->second, presented_tick_, {1.0F, 1.0F, 1.0F});
        for (const sim::EntityId piece : population.live_ship_entities(clone->pose.ship))
            renderer.set_light_scale(piece, lit.value_or(std::array<float, 3>{1.0F, 1.0F, 1.0F}));
        if (lit) ++clone_light_samples_;
        if (!lit && presented_tick_ >= light->second.start_frame) light = clone_lights_.erase(light);
        else ++light;
    }
}

void LiveSessionView::apply_frame_shield_flashes(BattleScene& population,
        GodotRenderer& renderer,
        const std::map<sim::EntityId, std::array<float, 3>>& visual_scales_in, const double delta) {
    // WU-61: hull-click feedback uses a gentle bounded pulse; hardpoint clicks keep WU-42.
    // No work after the last burst and its quiet interval finish.
    const std::map<sim::EntityId, std::array<float, 3>>* scales_in_use = &visual_scales_in;
    std::map<sim::EntityId, std::array<float, 3>> flashed_scales;
    // #10666: a ship that arrived during the battle has no start binding; this frame's visible units (ascending
    // by entity) name its slot. Both flashes below resolve their target here.
    const auto flash_ship = [this](const sim::EntityId target) -> std::optional<std::size_t> {
        if (const auto found = ship_of_entity_.find(target); found != ship_of_entity_.end()) return found->second;
        const auto unit = std::lower_bound(visible_.begin(), visible_.end(), target,
            [](const auto& row, const sim::EntityId id) { return row.entity < id; });
        if (unit == visible_.end() || unit->entity != target) return std::nullopt;
        return unit->ship;
    };
    for (auto gate = order_flash_gates_.begin(); gate != order_flash_gates_.end();) {
        gate->second.advance(delta);
        if (gate->second.ready()) gate = order_flash_gates_.erase(gate);
        else ++gate;
    }
    if (!order_flash_elapsed_.empty()) {
        const double advance = std::isfinite(delta) ? std::max(0.0, delta) : 0.0;
        flashed_scales = visual_scales_in;
        scales_in_use = &flashed_scales;
        for (auto flash = order_flash_elapsed_.begin(); flash != order_flash_elapsed_.end();) {
            // WU-61: unscaled render time keeps the comfort envelope unchanged at fast-forward or pause.
            const double seconds = flash->second;
            flash->second += advance;
            double footprint_half_area = 0.0;
            const auto ship = flash_ship(flash->first);
            if (ship) {
                if (const auto box = population.live_ship_box(*ship)) {
                    const auto half = ui::minimap_world_half_size(box->model_to_world, box->low, box->high);
                    footprint_half_area = static_cast<double>(half[0]) * half[1];
                }
            }
            const auto multiplier = presentation_constants::order_flash_multiplier(
                order_flash_constants_, seconds, footprint_half_area);
            if (!multiplier) { flash = order_flash_elapsed_.erase(flash); continue; }
            ++order_flash_samples_;
            max_order_flash_multiplier_ = std::max(max_order_flash_multiplier_, *multiplier);
            if (ship) {
                std::array<float, 3> scale{1.0F, 1.0F, 1.0F};
                if (const auto base = flashed_scales.find(flash->first); base != flashed_scales.end()) scale = base->second;
                for (float& channel : scale) channel *= *multiplier;
                flashed_scales[flash->first] = scale;
                const auto pieces = population.live_ship_entities(*ship);
                for (const sim::EntityId piece : pieces) renderer.set_light_scale(piece, scale);
                if (!pieces.empty() && order_flash_drawn_.size() < flash_drawn_limit) order_flash_drawn_.insert(flash->first);
            }
            ++flash;
        }
    }
    const auto& visual_scales = *scales_in_use;
    // #427/#438 BP-21: opt-in only. A hit the shield took whole starts the colour flash at the tick's
    // start (as its particles are born, BattleEffects), restarting a running one: its own
    // surfaces' light scale RGB starts at Shield_Flash_Scale and returns linearly to 1 over
    // Shield_Flash_Duration. Its hardpoints' attached models are other objects and keep theirs.
    if (options_.shield_flash) {
        for (const platform::LiveTickEvents& record : battle_frame_.reached) {
            for (const tactical::AsteroidImpact& impact : record.asteroid_impacts) {
                if (!impact.outcome.storm_shield_branch) continue;
                shield_flash_start_[impact.target] = static_cast<double>(record.tick) - 1.0;
                ++shield_flashes_;
            }
            for (const tactical::CombatEvent& event : record.combat_events) {
                if (event.kind != tactical::CombatEventKind::projectile_hit
                    || (event.outcome & (tactical::hit_outcome_shield_absorbed | tactical::hit_outcome_storm_shield)) == 0U) {
                    continue;
                }
                shield_flash_start_[event.target] = static_cast<double>(record.tick) - 1.0;
                ++shield_flashes_;
            }
        }
    }
    for (auto flash = shield_flash_start_.begin(); flash != shield_flash_start_.end();) {
        const double seconds = (presented_tick_ - flash->second) / tactical::logical_frames_per_second;
        const bool running = seconds >= 0.0 && seconds < shield_flash_constants_.duration;
        if (running) ++shield_flash_samples_;
        std::array<float, 3> scale{1.0F, 1.0F, 1.0F};
        for (std::size_t channel = 0; running && channel < 3; ++channel) {
            const double t = seconds / shield_flash_constants_.duration;
            scale[channel] = static_cast<float>(shield_flash_constants_.scale[channel] + (1.0 - shield_flash_constants_.scale[channel]) * t);
        }
        for (std::size_t channel = 0; channel < 3; ++channel) {
            max_shield_flash_scale_[channel] = std::max(max_shield_flash_scale_[channel], scale[channel]);
        }
        if (const auto ship = flash_ship(flash->first)) {
            if (const auto base = visual_scales.find(flash->first); base != visual_scales.end()) {
                for (std::size_t channel = 0; channel < 3; ++channel) scale[channel] *= base->second[channel];
            }
            const auto hulls = population.live_hull_entities(*ship);
            if (running && !hulls.empty() && shield_flash_drawn_.size() < flash_drawn_limit)
                shield_flash_drawn_.try_emplace(flash->first, static_cast<std::uint64_t>(std::max(0.0, presented_tick_)));
            for (const sim::EntityId entity : hulls) {
                renderer.set_light_scale(entity, scale);
                if (uploaded_light_scale_samples_.size() < 8U && scale != std::array<float, 3>{1.0F, 1.0F, 1.0F}) {
                    const auto uploaded = renderer.uploaded_instance_parameters(entity);
                    if (uploaded.instance) uploaded_light_scale_samples_.push_back({entity, scale, uploaded.light_scale});
                }
            }
        }
        flash = running ? std::next(flash) : shield_flash_start_.erase(flash);
    }

}

void LiveSessionView::publish_frame_instances(const std::shared_ptr<const sim::tactical::TacticalSnapshot>& latest,
        BattleScene& population,
        GodotRenderer& renderer,
        const std::vector<live::FogGhosts::Observation>& observations,
        BattleScene::Update& update) {
    for (const auto& visible : visible_) {
        const auto entry = radar_memories_.find(visible.entity);
        if (entry == radar_memories_.end()) continue;
        auto& memory = entry->second;
        memory.position = visible.position;
        memory.yaw = visible.yaw;
        memory.world_half_size = {};
        if (const auto box = population.live_ship_box(visible.ship)) {
            memory.world_half_size = ui::minimap_world_half_size(box->model_to_world, box->low, box->high);
        }
    }
    fog_ghost_instances_.clear();
    if (!options_.reveal) population.draw_fog_models(renderer, fog_ghosts_, fog_ghost_instances_);
    std::erase_if(radar_memories_, [this](const auto& entry) { return !fog_ghosts_.states().contains(entry.first); });
    for (auto& [entity, memory] : radar_memories_) {
        const auto& state = fog_ghosts_.states().at(entity);
        // MM-18: a radar-only initial copy survives hidden changes until knowledge is retired.
        memory.retained_model = state.known && state.ghost
            && (memory.retained_model || population.fog_model_pieces(entity) != 0);
    }
    if (fog_ghost_logged_tick_ != latest->completed_tick()) {
        fog_ghost_logged_tick_ = latest->completed_tick();
        for (const auto& observation : observations) {
            if (fog_ghost_rows_.size() >= 8192) break;
            const auto memory = fog_ghosts_.states().find(observation.entity);
            const bool ghost = memory != fog_ghosts_.states().end() && memory->second.ghost;
            const auto pieces = population.fog_model_pieces(observation.entity);
            const auto state = std::tuple{observation.visible, ghost && pieces != 0, pieces};
            const auto logged = fog_ghost_logged_states_.find(observation.entity);
            if (logged != fog_ghost_logged_states_.end() && logged->second == state) continue;
            fog_ghost_logged_states_.insert_or_assign(observation.entity, state);
            fog_ghost_rows_.push_back("{\"tick\": " + std::to_string(latest->completed_tick())
                + ", \"entity\": " + std::to_string(observation.entity) + ", \"visible\": "
                + (observation.visible ? "true" : "false") + ", \"ghost\": " + (ghost && pieces ? "true" : "false")
                + ", \"pieces\": " + std::to_string(pieces) + ", \"stage\": " + [&] {
                    const auto stage = population.fog_model_alternate(observation.entity);
                    return stage ? std::to_string(*stage) : std::string("null");
                }() + ", \"neutral_colour\": " + [&] {
                    const auto colour = population.fog_model_neutral_colour(observation.entity);
                    return colour ? "[" + std::to_string((*colour)[0]) + ", " + std::to_string((*colour)[1]) + ", "
                        + std::to_string((*colour)[2]) + "]" : std::string("null");
                }() + ", \"light_scale\": " + (ghost ? "0.5" : "1.0") + "}");
        }
    }
    update.instances.emplace();
    update.instances->reserve(population.instances().size() + fog_ghost_instances_.size());
    update.instances->insert(update.instances->end(), population.instances().begin(), population.instances().end());
    update.instances->insert(update.instances->end(), fog_ghost_instances_.begin(), fog_ghost_instances_.end());
}

std::optional<core::Diagnostic> LiveSessionView::schedule_frame_capture(BattleScene::Update& update) {
    if (!options_.real_time) {
        // The clock holds at tick 0 through the warm-up frames; nothing is captured before
        // they have drawn. prepare() admits only capture ticks a frame shows, so the frame that
        // reaches one shows exactly that tick, which names the file.
        if (frames_ > options_.warmup_frames && next_capture_ < options_.capture_ticks.size()) {
            const auto wanted = static_cast<double>(options_.capture_ticks[next_capture_]);
            if (presented_tick_ > wanted + capture_tolerance) {
                return frame_failure("capture tick " + std::to_string(options_.capture_ticks[next_capture_])
                            + " was not shown by any frame");
            }
            if (presented_tick_ + capture_tolerance >= wanted) {
                char suffix[32];
                std::snprintf(suffix, sizeof(suffix), "_t%04llu",
                              static_cast<unsigned long long>(options_.capture_ticks[next_capture_]));
                update.capture_suffix = suffix;
                ++next_capture_;
            }
        }
        // #459: captures by shown frame, for what a paused battle shows over several frames.
        if (next_capture_frame_ < options_.capture_frames.size()
            && shown_frames() >= options_.capture_frames[next_capture_frame_]) {
            if (update.capture_suffix) {
                return frame_failure("capture frame " + std::to_string(options_.capture_frames[next_capture_frame_])
                            + " shows a capture tick too; ask for one of them");
            }
            char suffix[32];
            std::snprintf(suffix, sizeof(suffix), "_f%04llu",
                          static_cast<unsigned long long>(options_.capture_frames[next_capture_frame_]));
            update.capture_suffix = suffix;
            ++next_capture_frame_;
        }
        const std::uint64_t end = std::max<std::uint64_t>(options_.end_tick.value_or(0U),
            options_.capture_ticks.empty() ? 0U : options_.capture_ticks.back());
        // An agreed LAN hold freezes the presented tick, so a driven run must not wait for it.
        update.hold = presented_tick_ + 1.0e-9 < static_cast<double>(end) && !(options_.lan && time_.paused());
        if (battle_end_ && battle_end_->ended_frame) {
            // BEP-02: the battle halted; the run keeps drawing the frames it would have taken to
            // reach its last tick, so the end panel can be looked at and clicked, then stops.
            const double rest = std::max(0.0, static_cast<double>(end) - static_cast<double>(battle_end_->end_tick));
            const auto frames = static_cast<std::uint64_t>(std::ceil(rest / options_.ticks_per_frame - 1.0e-9));
            update.hold = shown_frames() < *battle_end_->ended_frame + frames;
        }
        if (next_capture_frame_ < options_.capture_frames.size()) update.hold = true;
    }
    return std::nullopt;
}

void LiveSessionView::finish() {
    if (finished_ || !session_) return;
    finished_ = true;
    land_transports_.clear();
    land_transport_slots_.clear();
    shutdown_trace::mark("finish: session stop begins");
    session_->stop();
    shutdown_trace::mark("finish: session stopped");
    hashes_ = session_->tick_hashes();
    const bool verify = options_.verify.value_or(!options_.real_time);
    tactical::TacticalReplay replay;
    if (verify || !options_.replay_path.empty()) replay = session_->record();
    shutdown_trace::mark("finish: " + std::to_string(hashes_.size()) + " ticks, replay verification "
                         + (verify ? "on" : "off"));
    finish_status_ = "stopped";
    if (verify) {
        // The viewer-attached run against a headless run of the same command stream.
        auto headless = land_content_ ? platform::headless_tick_hashes(replay, *land_content_)
            : platform::headless_tick_hashes(replay, content_->sensors, content_->durability, content_->motion,
                                                       content_->combat, victory_, content_->fog, content_->abilities,
                                                       economy_, content_->map_box);
        shutdown_trace::mark("finish: headless replay done");
        // A loaded battle knows no hashes before its saved tick: compare the ticks it ran.
        const auto from = std::min<std::size_t>(static_cast<std::size_t>(loaded_tick_), hashes_.size());
        headless_equal_ = headless && headless.value().size() == hashes_.size()
            && std::equal(hashes_.begin() + static_cast<std::ptrdiff_t>(from), hashes_.end(),
                headless.value().begin() + static_cast<std::ptrdiff_t>(from));
        if (!headless) finish_status_ = "headless replay failed: " + core::format_diagnostic(headless.error());
    }
    if (const auto failure = session_->failure(); failure && !(options_.lan && local_quit_issued_)) {
        simulation_error_ = core::format_diagnostic(*failure);
        finish_status_ = "simulation_failed";
        save_failure_replay();
    }
    // A failed or unreached save is the status of a battle that otherwise stopped cleanly; an earlier
    // failure (the simulation, the headless replay) stays the status.
    if (save_error_ && *save_error_ && finish_status_ == "stopped") finish_status_ = **save_error_;
    if (!options_.hashes_path.empty()) {
        std::ofstream output(options_.hashes_path, std::ios::binary | std::ios::trunc);
        output << "tick,sha256\n";
        for (std::size_t index = 0; index < hashes_.size(); ++index) output << index + 1 << ',' << hashes_[index] << '\n';
        if (!output) finish_status_ = "could not write " + ViewerPath::utf8(options_.hashes_path);
    }
    if (!options_.replay_path.empty()) {
        auto bytes = tactical::write_replay(replay);
        std::ofstream output(options_.replay_path, std::ios::binary | std::ios::trunc);
        if (bytes) output.write(reinterpret_cast<const char*>(bytes.value().data()), static_cast<std::streamsize>(bytes.value().size()));
        if (!bytes || !output) finish_status_ = "could not write " + ViewerPath::utf8(options_.replay_path);
        // #459 TP-04: the time track beside the replay; the replay itself is unchanged.
        if (options_.lan) {
            auto journal = options_.lan->record_pause_replay();
            std::filesystem::path journal_path = options_.replay_path; journal_path += ".session";
            std::ofstream control_output(journal_path, std::ios::binary | std::ios::trunc);
            if (journal && control_output) control_output.write(reinterpret_cast<const char*>(journal.value().data()), static_cast<std::streamsize>(journal.value().size()));
            if (!journal || !control_output) finish_status_ = "could not write multiplayer session recording";
        }
        std::filesystem::path time_path = options_.replay_path;
        time_path += ".time.csv";
        std::ofstream time(time_path, std::ios::binary | std::ios::trunc);
        time << time_.track_csv();
        if (!time) finish_status_ = "could not write " + ViewerPath::utf8(time_path);
    }
}

void LiveSessionView::flash_order_target(const sim::EntityId target) {
    // WU-60: a squadron (named by its container or by a member) flashes every member.
    const auto container = squadron_of_.find(target);
    const sim::EntityId root = container == squadron_of_.end() ? target : container->second;
    // WU-61: root/member aliases share admission; a refused repeat changes neither timer nor order dispatch.
    auto& gate = order_flash_gates_[root];
    if (!gate.try_start(order_flash_constants_)) {
        if (gate.ready()) order_flash_gates_.erase(root);
        return;
    }
    const auto members = squadron_members_.find(root);
    if (members == squadron_members_.end()) {
        order_flash_elapsed_[target] = 0.0;
    } else {
        for (const sim::EntityId member : members->second) order_flash_elapsed_[member] = 0.0;
        order_flash_elapsed_[root] = 0.0;
    }
    ++order_flashes_started_;
}

} // namespace eawr::presentation::godot_backend

namespace eawr::presentation::godot_backend {

// DC-6 viewer attachment (#9035, #8991): the console's battle facts. Everything is read from what this view already holds for
// the local player (its fog-filtered drawn units, its selection, its scheduler); the simulation sees only the commands.
std::uint64_t LiveSessionView::ConsoleSequences::next(const sim::tactical::PlayerId issuer) {
    static_cast<void>(issuer); // every console order goes out under the local player's own key
    return scheduler != nullptr ? scheduler->reserve_sequence() : 0U;
}

bool LiveSessionView::console_facts(presentation::console::BattleFacts& facts, const std::span<const sim::EntityId> selection) {
    // A campaign battle's borrowed feed uses its scheduler to send commands through the campaign order path.
    if (phase_ != Phase::running || !scheduler_ || !setup_ || (replay_ && !options_.borrowed_feed) || options_.view_only) return false;
    console_sequences_.scheduler = scheduler_.get();
    console_sequences_.player = player_;
    facts.me = player_;
    facts.seat = options_.controller_seat.value;
    for (const auto& player : setup_->players) {
        const auto display = console_faction_display_.find(player.player_id);
        presentation::console::BattlePlayer row{player.player_id, player_faction(player.player_id), player.commandable(),
            display == console_faction_display_.end() ? std::string{} : display->second};
        row.team = player.team_id;
        // A commandable slot is an AI's when the battle's AI list holds it; any other commandable slot is a human's.
        row.ai = std::find(ai_players_.begin(), ai_players_.end(), player.player_id) != ai_players_.end();
        // The slot's credits from the latest snapshot (every ledger; a slot with none stays unknown).
        if (battle_frame_.latest)
            for (const auto& view : battle_frame_.latest->economy())
                if (view.player == player.player_id) row.credits = view.credits.raw() / sim::math::Fixed::scale;
        facts.players.push_back(std::move(row));
    }
    facts.unnamed_label = console_unnamed_label_;
    facts.words = console_words_;
    facts.space = setup_->domain == tactical::BattleDomain::space;
    facts.permitted = facts.space ? setup_->debug_permitted
        : !options_.lan && !options_.borrowed_feed && tactical::local_land_console_permitted(*setup_, player_);
    facts.multiplayer = observer_multiplayer(); // #10794: a campaign battle borrows the campaign's session
    facts.local_permitted = facts.multiplayer && setup_->debug_permitted;
    facts.movement_host = options_.lan ? options_.lan->view().host : options_.movement_host;
    if (battle_frame_.latest) {
        facts.movement_rules = battle_frame_.latest->space_movement_rules();
        facts.initial_movement = battle_frame_.latest->initial_space_movement_rules();
    }
    if (!console_types_) {
        std::vector<presentation::console::BattleType> types;
        if (!facts.space && facts.permitted && land_content_ && tables_) {
            types = live::land_console_types(land_content_->land, economy_, *tables_, land_member_types_,
                console_type_display_, std::cerr);
            live::append_land_console_structures(types, *setup_, *land_content_, *tables_, land_structure_types_,
                console_type_display_, std::cerr);
        }
        // #8991: space offers a squadron, a craft or a type with a footprint.
        const auto* table = motion();
        if (facts.space && tables_) for (const auto& type : tables_->units) {
            const auto id = battle::type_id(type.id);
            const bool squadron = table != nullptr && (table->squadrons.find_squadron(id) != nullptr || table->squadrons.find_craft(id) != nullptr);
            const bool spawnable = (squadron || economy_.footprint_of(id) != nullptr) && economy_.upgrade(id) == nullptr
                && !economy_.disabled_types.contains(id);
            if (!spawnable) continue;
            const auto display = console_type_display_.find(type.id);
            const auto body = space_console_body(type);
            types.push_back({id, type.id, true, body.drawable,
                display == console_type_display_.end() ? std::string{} : display->second, body.creatable});
        }
        console_types_ = std::move(types);
    }
    facts.types = *console_types_;
    const auto describe = [&](const sim::EntityId entity, const sim::tactical::TypeId type, const sim::tactical::PlayerId owner) {
        presentation::console::BattleUnit row;
        row.id = entity;
        row.type_name = unit_type_name(type);
        row.owner = owner;
        if (const auto display = console_type_display_.find(row.type_name); display != console_type_display_.end()) row.display = display->second;
        if (const auto* instance = snapshot_index_.instance(entity); instance != nullptr && instance->durability && instance->durability->max_hull.raw() > 0)
            row.health_percent = static_cast<int>(static_cast<double>(instance->durability->hull.raw()) * 100.0
                / static_cast<double>(instance->durability->max_hull.raw()));
        return row;
    };
    // On land a body answers to its squad's id, the one a click selects and the pointer shows. As there, a body whose squad is
    // out of sight keeps its own.
    const auto& seen = snapshot_index_.visible();
    std::set<sim::EntityId> squads;
    for (const auto& unit : visible_) {
        const auto squad = facts.space ? squadron_of_.end() : squadron_of_.find(unit.entity);
        const auto* root = squad == squadron_of_.end() || (unit.hostile && !(options_.reveal && !local_reveal())
                && !std::binary_search(seen.begin(), seen.end(), squad->second)) ? nullptr : snapshot_index_.instance(squad->second);
        if (root == nullptr) facts.units.push_back(describe(unit.entity, unit.type, unit.owner));
        else if (squads.insert(squad->second).second) {
            auto row = describe(squad->second, root->type_id, root->owner);
            // A company type has no row among the units: the squad goes by the name of its first body in sight.
            if (row.type_name.empty()) {
                auto body = describe(unit.entity, unit.type, unit.owner);
                row.type_name = std::move(body.type_name);
                row.display = std::move(body.display);
            }
            facts.units.push_back(std::move(row));
        }
    }
    facts.selection.assign(selection.begin(), selection.end());
    // A selected unit the frame did not list (no composed ship yet) is still the player's: `kill` and `selected` act on it.
    for (const auto entity : facts.selection) {
        if (std::any_of(facts.units.begin(), facts.units.end(), [entity](const auto& row) { return row.id == entity; })) continue;
        if (const auto* instance = snapshot_index_.instance(entity)) facts.units.push_back(describe(entity, instance->type_id, instance->owner));
    }
    facts.tick = scheduler_->open_tick();
    facts.sequences = &console_sequences_;
    return true;
}

std::optional<presentation::console::DebugIdEntry> LiveSessionView::debug_id_subject(const sim::EntityId entity) const {
    const auto* instance = snapshot_index_.instance(entity);
    if (instance == nullptr) return std::nullopt;
    presentation::console::DebugIdEntry entry;
    entry.id = entity;
    entry.name = unit_type_name(instance->type_id);
    if (const auto display = console_type_display_.find(entry.name); display != console_type_display_.end() && !display->second.empty())
        entry.name = display->second;
    entry.faction = player_faction(instance->owner);
    return entry;
}

bool LiveSessionView::console_submit(std::vector<sim::tactical::PlayerCommand> commands) {
    // #9156: the draw demand is not recorded here: it is read from the journalled creation's own script reference in the
    // snapshot, so the peers that only receive the order draw the unit too.
    if (phase_ != Phase::running || !scheduler_) return false;
    return static_cast<bool>(scheduler_->issue_debug(std::move(commands)));
}

// #9969: a campaign battle's agreed refusals of this seat's console commands ("console command refused (seat N): reason", from the
// campaign session; every peer computes the same text). Submit only queues, so the reason comes back here; the new ones since the
// last call are returned, oldest first, as the reason text alone.
std::vector<std::string> LiveSessionView::console_refusals() {
    std::vector<std::string> reasons;
    if (!session_) return reasons;
    // A multiplayer skirmish has no controller seat: the match itself hands over this seat's refused console commands.
    if (options_.lan) reasons = options_.lan->take_console_refusals();
    const bool local_land = options_.land && !options_.lan && !options_.borrowed_feed && !options_.view_only
        && !replay_ && setup_ && tactical::local_land_console_permitted(*setup_, player_);
    if (!local_land && options_.controller_seat.value == 0) return reasons;
    const auto rejected = session_->rejected_orders();
    if (rejected.size() < console_refusals_seen_) console_refusals_seen_ = 0;
    if (rejected.size() == console_refusals_seen_) return reasons;
    const std::string prefix = local_land ? tactical::land_console_refusal_prefix(player_)
        : tactical::console_refusal_prefix(options_.controller_seat.value);
    for (std::size_t index = console_refusals_seen_; index < rejected.size(); ++index)
        if (rejected[index].message.rfind(prefix, 0) == 0) reasons.push_back(rejected[index].message.substr(prefix.size()));
    console_refusals_seen_ = rejected.size();
    return reasons;
}

bool LiveSessionView::console_speed(const std::uint32_t rate) {
    if (phase_ != Phase::running || !session_) return false;
    const auto step = std::find(ui::speed_step_rates.begin(), ui::speed_step_rates.end(), rate);
    if (options_.lan || session_->agreed_pacing()) {
        // A shared clock takes the speed steps only (no local fast forward in multiplayer, TP-MP06).
        return step != ui::speed_step_rates.end() && request_speed(static_cast<std::uint32_t>(step - ui::speed_step_rates.begin()));
    }
    const auto tick = session_->completed_tick();
    if (rate == ui::fast_forward_rate) {
        if (time_.state() != ui::TimeState::fast_forward && !time_.press_fast_forward(tick)) return false;
    } else {
        if (step == ui::speed_step_rates.end()) return false;
        if (time_.state() == ui::TimeState::fast_forward) static_cast<void>(time_.press_fast_forward(tick));
        static_cast<void>(time_.set_speed_step(static_cast<std::uint32_t>(step - ui::speed_step_rates.begin()), tick));
    }
    apply_time();
    return true;
}

} // namespace eawr::presentation::godot_backend

namespace eawr::presentation::godot_backend {

// DC-7 #8374: a watched replay announces each executed cheat like a live battle does, from the same recorded commands. The hub
// is local-only (no transport, nothing can be posted); a busy simulation thread just means the next frame asks again.
void LiveSessionView::announce_replay_cheats() {
    if (!session_ || !setup_) return;
    const auto records = session_->debug_use_records(replay_cheat_cursor_);
    if (!records || records->empty()) return;
    if (!replay_chat_) {
        net::MatchChatHub::Options options;
        options.self = 0; options.host = 0;
        options.roles.assign(setup_->players.size(), net::ChatRole::bystander);
        for (std::size_t seat = 0; seat < setup_->players.size(); ++seat) {
            std::string name = player_faction(setup_->players[seat].player_id);
            if (name.empty()) name = "Player " + std::to_string(setup_->players[seat].player_id);
            options.seats.push_back({std::move(name), static_cast<std::uint32_t>(seat)});
        }
        replay_chat_ = std::make_shared<net::MatchChatHub>(std::move(options));
        replay_chat_->attach_local();
        net::ActiveMatchChat::publish(replay_chat_);
    }
    const auto seat_of = [this](const sim::tactical::PlayerId player) -> std::optional<net::PeerIndex> {
        for (std::size_t seat = 0; seat < setup_->players.size(); ++seat)
            if (setup_->players[seat].player_id == player) return static_cast<net::PeerIndex>(seat);
        return std::nullopt;
    };
    // A command the execution refused is not announced: each record carries the simulation's own result of its tick, so this
    // does not depend on how long presentation was away (no kept snapshot is read).
    replay_cheat_cursor_ = eawr::platform::announce_executed_cheats(*replay_chat_, *records, seat_of, replay_cheat_cursor_);
}

void LiveSessionView::record_death_sounds(ActiveClone& active, const std::string& clip,
                                          const animation::ClipPosition& position) {
    if (clip.empty() || position.subdivisions == 0) return;
    const auto now = static_cast<std::int64_t>(position.position * animation::land_clip_subdivisions / position.subdivisions);
    // A death clip does not loop and holds its last frame.
    const auto span = audio::animation_clip_span(active.sound_position >= 0, active.sound_position, now, true);
    active.sound_position = now;
    if (!span || span->to < span->from) return;
    std::string stem = core::to_lower(clip);
    if (const auto slash = stem.rfind('/'); slash != std::string::npos) stem.erase(0, slash + 1);
    if (const auto dot = stem.rfind('.'); dot != std::string::npos) stem.erase(dot);
    const auto stored = death_clip_stems_.insert(std::move(stem)).first;
    death_clip_spans_.push_back({++death_clip_sequence_, active.unit, &*stored, *span, active.pose.position});
    if (death_clip_spans_.size() > 256) death_clip_spans_.erase(death_clip_spans_.begin(), death_clip_spans_.end() - 256);
}

} // namespace eawr::presentation::godot_backend
