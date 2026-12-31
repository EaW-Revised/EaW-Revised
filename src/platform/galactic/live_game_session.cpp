#include "eawr/platform/live_game_session.hpp"
#include "ai_plan_load_notes.hpp"
#include "eawr/campaign/joiner_retreat.hpp"
#include "eawr/core/beside.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/platform/degradation_summary.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/diagnostics/gc_memory_watch.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/platform/live_game_lockstep.hpp"
#include "eawr/presentation/ui/settings.hpp"
#include "eawr/presentation/ui/time_controls.hpp"
#include "eawr/platform/save_agreement_log.hpp"
#include "eawr/net/galactic_clock_policy.hpp"
#include "eawr/platform/agreed_campaign.hpp"
#include "eawr/platform/tactical_feed.hpp"
#include "eawr/platform/collision_debug_overlay_build.hpp"
#include "../live_script_hide_requests.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/campaign_end_provider.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/core/ascii.hpp"
#include "eawr/core/text.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/core/gc_tick_trace.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"

#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/campaign/galactic_ai_services.hpp"
#include "eawr/sim/galactic/victory.hpp"
#include "eawr/sim/galactic/debug_console.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/campaign/shared_unit_tables.hpp"
#include "eawr/campaign/live_conflict.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/foc/galactic_ai_lane_role.hpp"
#include "eawr/core/perf_diag/feed_writer.hpp"
#include "eawr/core/perf_diag/sim_feed.hpp"
#include "eawr/core/perf_diag/thread_cpu.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/checkpoint/save_file.hpp"
#include "eawr/checkpoint/game.hpp"
#include "save_repository.hpp"
#include "../script_presentation.hpp"
#include "live_save_transport.hpp"
#include "save_names.hpp"
#include "../../campaign/galactic_ai_runtime.hpp"
#include "../../campaign/galactic_ai_usability.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <condition_variable>
#include <cstdlib>
#include <cstdio>
#include <exception>
#include <future>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <deque>
#include <mutex>
#include <numeric>
#include <optional>
#include <thread>
#include <stdexcept>
#include <utility>
#include <variant>

namespace eawr::platform {
namespace galactic = sim::galactic;
using Clock = std::chrono::steady_clock;
void configure_galactic_ai_lane_executor() {
    campaign::set_galactic_ai_lane_executor_factory([]() -> std::shared_ptr<const sim::PartitionExecutor> {
        const auto workers = std::clamp<std::size_t>(ThreadWorkerAdapter::hardware_worker_count() / 2, 1, 4);
        return std::make_shared<ThreadWorkerAdapter>(workers, ThreadWorkerAdapter::Dispatch::by_cost);
    });
}

namespace {
void note_changed_auto_resolve(const campaign::GameSession& game, const campaign::AutoResolverInputs& inputs,
                               std::vector<core::LoadNote>& notes) {
    if (!game.saved_auto_resolve_rules_differ(campaign::auto_resolver_file_fingerprint(inputs))) return;
    auto& note = notes.emplace_back();
    note.code = galactic::diagnostic_codes::invalid_setup;
    note.file = "data/xml/revisedautoresolve.xml";
    note.action = core::LoadAction::accepted;
    note.message = "RevisedAutoResolve.xml differs from this save. New battles use the current rules.";
}

constexpr std::string_view prebattle_save_name = "Auto Save";

// Diagnostic timing is opt-in; the mutex wait probes log after releasing the lock.
bool publication_timing_enabled() {
    static const bool enabled = [] {
#ifdef _MSC_VER
        char* value{}; std::size_t size{};
        if (_dupenv_s(&value, &size, "EAWR_GC_PUBLICATION_TIMING") || !value) return false;
        const bool on = std::string_view(value) == "1";
        std::free(value); return on;
#else
        const auto* value = std::getenv("EAWR_GC_PUBLICATION_TIMING");
        return value && std::string_view(value) == "1";
#endif
    }();
    return enabled;
}
class PublicationTiming {
public:
    explicit PublicationTiming(const char* label, const std::function<void(std::string_view)>& log)
        : label_(label), log_(log), enabled_(publication_timing_enabled() && static_cast<bool>(log)) {
        if (enabled_) started_ = Clock::now();
    }
    void acquired() { if (enabled_) acquired_ = Clock::now(); }
    ~PublicationTiming() {
        if (!enabled_) return;
        const auto end = Clock::now();
        if (acquired_ == Clock::time_point{}) acquired_ = started_;
        const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        if (ms(started_, acquired_) < 1.0 && ms(acquired_, end) < 1.0) return;
        const auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(started_.time_since_epoch()).count();
        char line[256];
        std::snprintf(line, sizeof(line), "EAWR-GC-PUBLICATION %s steady_us=%lld wait_ms=%.3f hold_ms=%.3f",
            label_, static_cast<long long>(timestamp), ms(started_, acquired_), ms(acquired_, end));
        log_(line);
    }
private:
    const char* label_;
    const std::function<void(std::string_view)>& log_;
    bool enabled_;
    Clock::time_point started_{}, acquired_{};
};
// Fine feeds share the existing process-wide GC profiler. One session must not disable it while another is recording.
std::mutex gc_feed_mutex;
std::size_t gc_feed_users{};
bool gc_feed_was_enabled{};
void acquire_gc_feed() {
    const std::lock_guard lock(gc_feed_mutex);
    if (gc_feed_users++ == 0) {
        gc_feed_was_enabled = gc_profile::enabled.exchange(true, std::memory_order_relaxed);
    }
}
void release_gc_feed() {
    const std::lock_guard lock(gc_feed_mutex);
    if (--gc_feed_users == 0 && !gc_feed_was_enabled)
        gc_profile::enabled.store(false, std::memory_order_relaxed);
}
using HeroReturns = std::vector<galactic::HeroReturnView>;
std::shared_ptr<const HeroReturns> hero_return_publication(HeroReturns rows,
    const std::shared_ptr<const HeroReturns>& previous = {}) {
    if (rows.empty()) return {};
    if (previous && *previous == rows) return previous;
    return std::make_shared<const HeroReturns>(std::move(rows));
}
core::Diagnostic diagnostic(const std::string_view code, std::string message) {
    core::Diagnostic result;
    result.code = code;
    result.message = std::move(message);
    return result;
}

// GCMP-03 (#4359): a lockstep driver owns the clock and the stamping, so options that bring a second source of
// ticks or orders are refused before any thread starts.
std::optional<core::Diagnostic> lockstep_options_refusal(const LiveGameSession::Options& options) {
    if (!options.step_driver) return std::nullopt;
    if (options.await_presentation)
        return diagnostic("EAWR-PLATFORM-0600", "A lockstep live game cannot await presentation readiness (GCMP-08).");
    if (!options.entries.empty())
        return diagnostic("EAWR-PLATFORM-0600", "A lockstep live game cannot stage local conflict entries.");
    return std::nullopt;
}
LiveAutoResolveProgress progress_view(const campaign::AutoResolveProgress& source) {
    LiveAutoResolveProgress result;
    result.conflict = source.conflict;
    result.elapsed_seconds = static_cast<double>(source.elapsed_mode_seconds.raw()) / sim::math::Fixed::scale;
    result.display_seconds = static_cast<double>(source.display_seconds.raw()) / sim::math::Fixed::scale;
    result.initiated = source.initiated;
    result.withdraw_admitted = source.withdraw_admitted;
    result.retreating_player = source.retreating_player;
    if (source.roster) {
        result.roster.emplace(std::array<LiveAutoResolveProgress::SideRoster, 2>{});
        const auto copy = [](const auto& row) { return LiveAutoResolveProgress::Combatant{row.owner, row.original_type, row.current_type}; };
        for (std::size_t side = 0; side < 2; ++side) {
            const auto& from = (*source.roster)[side]; auto& to = (*result.roster)[side];
            to.owner = from.owner;
            if (from.current) to.current = copy(*from.current);
            if (from.escort) to.escort = copy(*from.escort);
            for (const auto& row : from.queue) to.queue.push_back(copy(row));
        }
    }
    for (std::size_t i = 0; i < result.combatants.size(); ++i) {
        const auto& combatant = source.combatants[i];
        result.combatants[i] = {combatant.owner, combatant.original_type, combatant.current_type};
    }
    return result;
}
void publish_progress(LiveGameFrame& frame, const campaign::AutoResolveProgress& source) {
    frame.auto_resolve_progress = std::make_shared<const LiveAutoResolveProgress>(progress_view(source));
    LiveAutoResolveProgress observer;
    observer.conflict = source.conflict;
    observer.elapsed_seconds = frame.auto_resolve_progress->elapsed_seconds;
    observer.display_seconds = frame.auto_resolve_progress->display_seconds;
    frame.auto_resolve_observer_progress = std::make_shared<const LiveAutoResolveProgress>(std::move(observer));
}
std::shared_ptr<const LiveAutoResolveOutcome> outcome_view(const campaign::AutoResolveOutcomeApplication& source) {
    auto result = std::make_shared<LiveAutoResolveOutcome>();
    result->planet = source.planet;
    result->invader = source.invader;
    result->defender = source.defender;
    result->land = source.land;
    result->result = source.result;
    result->record.reserve(source.record.size());
    for (const auto& row : source.record) result->record.push_back({row.original_type, row.owner});
    result->structure_losses.reserve(source.structure_losses.size());
    for (const auto& row : source.structure_losses) result->structure_losses.push_back({row.original_type, row.owner});
    return result;
}
}

std::optional<CampaignTacticalView> campaign_tactical_view_for_observer(const LiveGameFrame& frame,
    galactic::SeatId seat) {
    if (!frame.latest || !frame.conflict || !frame.battle) return std::nullopt;
    const auto seats = frame.latest->seats();
    const auto observer = std::find_if(seats.begin(), seats.end(),
        [seat](const auto& row) { return row.seat_id == seat; });
    if (observer == seats.end() || !observer->active || observer->kind != galactic::SeatKind::human) return std::nullopt;
    const auto binding = std::find_if(frame.conflict->seats.begin(), frame.conflict->seats.end(),
        [seat](const auto& row) { return row.seat == seat; });
    if (binding == frame.conflict->seats.end() || binding->player == 0
        || (binding->player != frame.conflict->invader && binding->player != frame.conflict->defender)) return std::nullopt;
    // #8823: a seat sees the side it commands: its own faction, or (a joiner, D11/D12) the side it joined while its own
    // faction takes no part in the fight. A seat of a fighting faction bound to the other side stays refused.
    const bool joiner = observer->player != frame.conflict->invader && observer->player != frame.conflict->defender;
    if (binding->player != observer->player && !joiner) return std::nullopt;
    CampaignTacticalView view; view.player = binding->player;
    view.retreat_allowed = campaign::seat_may_order_retreat(seats, *frame.conflict, seat);
    for (const auto& row : frame.battle->economy()) if (row.player == view.player) { view.economy = &row; break; }
    for (const auto& row : frame.battle->retreat_views()) if (row.player == view.player) { view.retreat = &row; break; }
    if (frame.retreat_policy && frame.retreat_policy->conflict == frame.conflict->id) view.policy = frame.retreat_policy;
    return view;
}

campaign::ForecastTicket wait_for_battle_forecast(const LiveGameFrame& frame) {
    if (!frame.pending_conflict || !frame.pending_conflict->forecast) return {};
    if (frame.latest && frame.latest->multiplayer()) return {}; // a networked vote never waits for it
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    do {
        if (auto shown = frame.pending_conflict->forecast()) return shown;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("battle forecast timed out");
}

std::optional<LiveGameOrder> battle_choice_order(const LiveGameFrame& frame,
    galactic::SeatId seat, sim::EntityId conflict, bool tactical, campaign::ForecastTicket shown) {
    const auto pending = frame.pending_conflict;
    if (!frame.latest || !pending || !pending->choice_ready || pending->conflict.id != conflict
        || (tactical ? pending->land.active : pending->arbitration.forced_tactical) // #14112: a land prompt has no Begin
        || (pending->alert && !(tactical ? pending->alert->begin_admitted : pending->alert->resolve_admitted))) return std::nullopt;
    const auto seats = frame.latest->seats();
    const auto issuer = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == seat; });
    if (issuer == seats.end() || !issuer->active || issuer->kind != galactic::SeatKind::human
        || (issuer->player != pending->conflict.invader && issuer->player != pending->conflict.defender)
        || (pending->alert && pending->alert->local != issuer->player)) return std::nullopt;
    LiveGameOrder order{seat, galactic::BattleChoice{conflict, tactical}, {}};
    // A networked vote is the plain command: a ticket exists on one machine only.
    if (!tactical && shown && !frame.latest->multiplayer() && shown->status == campaign::AutoResolveForecast::Status::ready)
        order.forecast = std::move(shown);
    return order;
}

std::optional<LiveGameOrder> pending_battle_retreat_order(const LiveGameFrame& frame, galactic::SeatId seat, sim::EntityId conflict) {
    const auto pending = frame.pending_conflict;
    if (!frame.latest || !pending || !pending->choice_ready || pending->conflict.id != conflict || !pending->retreat.offered) return std::nullopt;
    const auto seats = frame.latest->seats();
    const auto issuer = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == seat; });
    if (issuer == seats.end() || !issuer->active || issuer->kind != galactic::SeatKind::human
        || (issuer->player != pending->conflict.invader && issuer->player != pending->conflict.defender)) return std::nullopt;
    return LiveGameOrder{seat, galactic::PendingBattleRetreat{conflict}, {}};
}

std::optional<LiveGameOrder> battle_join_order(const LiveGameFrame& frame, galactic::SeatId seat,
    sim::EntityId conflict, bool first) {
    return battle_join_order(frame, seat, conflict, first ? galactic::BattleJoinSide::first : galactic::BattleJoinSide::second);
}

std::optional<LiveGameOrder> battle_join_order(const LiveGameFrame& frame, galactic::SeatId seat,
    sim::EntityId conflict, galactic::BattleJoinSide side) {
    if (side == galactic::BattleJoinSide::pending) return std::nullopt;
    const auto& join = frame.battle_join;
    if (!frame.latest || !join || join->conflict != conflict
        || std::find(join->pending.begin(), join->pending.end(), seat) == join->pending.end()) return std::nullopt;
    // Fighting joins close at the side-choice timeout (the session refuses a command whose lockstep tick is at or after the
    // deadline tick) and stay closed once the battle has started; the bystander's stay_out / spectate switch stays open until
    // the battle ends. The offer follows the same agreed ticks, so a button is disabled on the tick the session starts refusing.
    if ((side == galactic::BattleJoinSide::first || side == galactic::BattleJoinSide::second)
        && ((join->resolved && join->ready_resolved) || frame.session_tick >= join->deadline_tick))
        return std::nullopt;
    const auto seats = frame.latest->seats();
    const auto issuer = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == seat; });
    if (issuer == seats.end() || !issuer->active || issuer->kind != galactic::SeatKind::human) return std::nullopt;
    return LiveGameOrder{seat, galactic::JoinBattleSide{conflict, side}, {}};
}

std::optional<LiveGameOrder> battle_ready_order(const LiveGameFrame& frame, galactic::SeatId seat, sim::EntityId conflict) {
    const auto& join = frame.battle_join;
    if (!frame.latest || !join || join->conflict != conflict || join->ready_resolved
        || std::find(join->unready.begin(), join->unready.end(), seat) == join->unready.end()) return std::nullopt;
    const auto seats = frame.latest->seats();
    const auto issuer = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == seat; });
    if (issuer == seats.end() || !issuer->active || issuer->kind != galactic::SeatKind::human) return std::nullopt;
    return LiveGameOrder{seat, galactic::BattleViewReady{conflict}, {}};
}

bool battle_join_open(const LiveGameFrame& frame) noexcept {
    const auto& join = frame.battle_join;
    return join && !join->resolved && frame.conflict && frame.conflict->id == join->conflict;
}

std::string LiveAwaitedInput::describe() const {
    const char* name = "galaxy_paused";
    switch (kind) {
    case Kind::battle_summary: name = "battle_summary"; break;
    case Kind::conflict_choice: name = "conflict_choice"; break;
    case Kind::conflict_announcement: name = "conflict_announcement"; break;
    case Kind::galaxy_paused: break;
    }
    return std::string("awaiting_input kind=") + name + " conflict=" + std::to_string(conflict) + " planet=" + std::to_string(planet)
        + detail;
}

std::optional<LiveAwaitedInput> awaited_input(const LiveGameFrame& frame) {
    if (!frame.latest || frame.auto_resolve_progress) return std::nullopt;
    if (frame.summary_hold) {
        LiveAwaitedInput waiting{LiveAwaitedInput::Kind::battle_summary, frame.summary_hold, {}, {}};
        if (frame.result_conflict) waiting.planet = frame.result_conflict->planet;
        return waiting;
    }
    if (frame.pending_conflict) {
        const auto& conflict = frame.pending_conflict->conflict;
        const auto& pending = *frame.pending_conflict;
        return LiveAwaitedInput{pending.choice_ready ? LiveAwaitedInput::Kind::conflict_choice
            : LiveAwaitedInput::Kind::conflict_announcement, conflict.id, conflict.planet,
            pending.choice_ready ? std::string{}
                : " route=" + std::to_string(static_cast<unsigned>(pending.arbitration.route))
                    + " forced=" + std::to_string(pending.arbitration.forced_tactical)
                    + " zoom=" + std::to_string(pending.zoom_wait)
                    + " paused=" + std::to_string(frame.latest->clock().pause_depth)};
    }
    if (frame.latest->clock().pause_depth) return LiveAwaitedInput{LiveAwaitedInput::Kind::galaxy_paused, {}, {}, {}};
    return std::nullopt;
}

std::optional<LiveGameOrder> pending_battle_timeout_order(const LiveGameFrame& frame, galactic::SeatId seat) {
    if (!frame.pending_conflict || !frame.pending_conflict->alert || !frame.pending_conflict->alert->timeout_due) return std::nullopt;
    return battle_choice_order(frame, seat, frame.pending_conflict->conflict.id, true);
}

std::optional<LiveGameOrder> auto_resolve_withdraw_order(const LiveGameFrame& frame,
    galactic::SeatId seat, sim::EntityId conflict) {
    if (!frame.latest || !frame.pending_conflict || !frame.auto_resolve_progress
        || frame.pending_conflict->conflict.id != conflict || frame.auto_resolve_progress->conflict != conflict
        || !frame.auto_resolve_progress->initiated || !frame.auto_resolve_progress->withdraw_admitted) return std::nullopt;
    const auto seats = frame.latest->seats();
    const auto issuer = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == seat; });
    const auto& entry = frame.pending_conflict->conflict;
    if (issuer == seats.end() || !issuer->active || issuer->kind != galactic::SeatKind::human
        || (issuer->player != entry.defender && issuer->player != entry.invader)) return std::nullopt;
    return LiveGameOrder{seat, galactic::AutoResolveWithdraw{conflict}, {}};
}

std::shared_ptr<const LiveAutoResolveProgress> auto_resolve_progress_for_observer(const LiveGameFrame& frame, galactic::SeatId observer) {
    if (!frame.auto_resolve_progress) return {};
    const auto* entry = frame.pending_conflict ? &frame.pending_conflict->conflict : frame.conflict.get();
    const auto seats = frame.latest ? frame.latest->seats() : std::span<const galactic::Seat>{};
    const auto seat = std::find_if(seats.begin(), seats.end(), [&](const auto& value) { return value.seat_id == observer; });
    if (!entry || frame.auto_resolve_progress->conflict != entry->id || seat == seats.end() || !seat->active
        || (seat->player != entry->invader && seat->player != entry->defender))
        return frame.auto_resolve_observer_progress;
    return frame.auto_resolve_progress;
}

class PreparedLiveCampaign::Impl {
public:
    Impl(campaign::CampaignRoot value, std::shared_ptr<const CampaignServiceConfiguration> config)
        : root(std::move(value)), services(std::move(config)) {}
    campaign::CampaignRoot root;
    std::shared_ptr<const CampaignServiceConfiguration> services;
    LiveSaveCampaignSource saved_campaign; // #3035
    std::vector<core::LoadNote> space_load_notes;
    std::vector<NativeAiPlayer> native_ai_players;
    std::vector<std::string> native_ai_diagnostics;
    std::function<std::vector<std::string>()> native_ai_goal_reader;
    std::shared_ptr<const vfs::Vfs> files; // the mounted data, for the degradation ledger's script-fault sources
};
PreparedLiveCampaign::PreparedLiveCampaign(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
PreparedLiveCampaign::~PreparedLiveCampaign() = default;
core::Result<std::unique_ptr<PreparedLiveCampaign>> PreparedLiveCampaign::create(
    std::shared_ptr<const vfs::Vfs> filesystem_owner, const data::Catalog& catalog, const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& types, std::string_view name,
    campaign::CampaignSetupOptions options, std::string_view difficulty, bool install_native_ai,
    std::array<std::uint64_t, 6> ai_service_periods, bool observe_native_ai, CampaignPrepareObserver* observer,
    const campaign::PreparationAhead* ahead) {
    using Result = core::Result<std::unique_ptr<PreparedLiveCampaign>>;
    if (!filesystem_owner) return Result::failure(diagnostic("EAWR-SAVE-0104", "Missing campaign filesystem owner."));
    const auto& filesystem = *filesystem_owner;
    if (auto seats = campaign::validate_live_campaign_seats(data, options.players, options.seats); !seats)
        return Result::failure(seats.error());
    // #3035: the authored names a save needs to prepare this campaign again.
    LiveSaveCampaignSource saved_campaign;
    if (const auto* authored = data.campaign(name)) {
        saved_campaign.campaign = authored->name; saved_campaign.campaign_set = authored->campaign_set;
    } else saved_campaign.campaign = std::string(name);
    saved_campaign.difficulty = std::string(difficulty);
    saved_campaign.multiplayer = options.mode == campaign::CampaignSetupMode::multiplayer;
    saved_campaign.custom = options.custom;
    auto plan = campaign::plan_live_campaign_setup(filesystem, data, types, name, std::move(options), difficulty);
    if (!plan) return Result::failure(plan.error());
    for (const auto& player : plan.value().player_bindings())
        saved_campaign.factions.push_back({player.player.player_id, player.faction, player.display_name});
    auto prepared = prepare_campaign(std::move(filesystem_owner), catalog, data, types, std::move(plan).value(),
        difficulty, install_native_ai, ai_service_periods, observe_native_ai, {}, {}, observer, nullptr, nullptr, ahead);
    if (prepared) prepared.value()->impl_->saved_campaign = std::move(saved_campaign);
    return prepared;
}
std::optional<CampaignRetreatPolicy> campaign_retreat_policy(const campaign::CampaignSetupPlan& plan,
    const data::galactic::GalacticData& data, const campaign::ConflictRecord& conflict,
    const std::map<galactic::TypeId, bool>& prevented_types) {
    const auto* rules = data.campaign(plan.campaign_name());
    if (!rules) return std::nullopt;
    CampaignRetreatPolicy policy; policy.conflict = conflict.id;
    policy.multiplayer = plan.rules_flavour() == campaign::CampaignRulesFlavour::multiplayer;
    const auto location = std::find_if(plan.locations().begin(), plan.locations().end(),
        [&](const auto& row) { return row.planet && row.planet->id == conflict.planet; });
    if (location == plan.locations().end()) return std::nullopt;
    const auto equal = [](std::string_view left, std::string_view right) {
        return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(),
            [](unsigned char a, unsigned char b) { return core::ascii_upper(a) == core::ascii_upper(b); });
    };
    // WAR-03/65: the global Is_Autoresolve_Allowed=No keeps the retreat button on the solver-free path as before.
    policy.planet_excluded = rules->is_autoresolve_allowed == false;
    // WAR-75: the location list belongs to story UI, and consists of location/layer pairs.
    if (rules->is_story_campaign.value_or(false)) {
        const auto& entries = rules->autoresolve_exclusion_locations;
        const auto layer = conflict.layer == campaign::BattleLayer::land ? "land" : "space";
        for (std::size_t i = 0; i + 1 < entries.size(); i += 2) {
            if (equal(entries[i], location->original_type) && equal(entries[i + 1], layer)) {
                policy.planet_excluded = true;
                break;
            }
        }
    }
    policy.story_prevented = campaign_story_prevention(rules->is_story_campaign.value_or(false), conflict, prevented_types);
    return policy;
}

core::Result<std::unique_ptr<PreparedLiveCampaign>> PreparedLiveCampaign::from_plan(
    std::shared_ptr<const vfs::Vfs> filesystem_owner, const data::Catalog& catalog, const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& types, campaign::CampaignSetupPlan plan, std::string_view difficulty,
    bool install_native_ai, std::array<std::uint64_t, 6> ai_service_periods, bool observe_native_ai, std::span<const std::uint8_t> exact_checkpoint, std::array<std::uint8_t, 32> checkpoint_mod_list,
    CampaignPrepareObserver* observer, checkpoint::RecoveredCheckpoint* recovered) {
    return prepare_campaign(std::move(filesystem_owner), catalog, data, types, std::move(plan), difficulty, install_native_ai,
        ai_service_periods, observe_native_ai, exact_checkpoint, checkpoint_mod_list, observer, recovered, nullptr, nullptr);
}

core::Result<std::unique_ptr<PreparedLiveCampaign>> PreparedLiveCampaign::prepare_campaign(
    std::shared_ptr<const vfs::Vfs> filesystem_owner, const data::Catalog& catalog, const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& types, campaign::CampaignSetupPlan plan, std::string_view difficulty,
    bool install_native_ai, std::array<std::uint64_t, 6> ai_service_periods, bool observe_native_ai,
    std::span<const std::uint8_t> exact_checkpoint, std::array<std::uint8_t, 32> checkpoint_mod_list,
    CampaignPrepareObserver* observer, checkpoint::RecoveredCheckpoint* recovered,
    std::shared_ptr<const CampaignServiceConfiguration>* services_only, const campaign::PreparationAhead* ahead) {
    using Result = core::Result<std::unique_ptr<PreparedLiveCampaign>>;
    if (!filesystem_owner) return Result::failure(diagnostic("EAWR-SAVE-0104", "Missing campaign filesystem owner."));
    const auto& filesystem = *filesystem_owner;
    const std::shared_ptr<const vfs::Vfs> scoring_files = filesystem_owner;
    // A preparation ahead of Start is cancelled between the steps below; the started work is joined as the futures die.
    const auto stopped = [ahead] { return ahead && ahead->stopped(); };
    const auto cancelled = [] {
        return Result::failure(diagnostic("EAWR-SAVE-0104", "Campaign preparation cancelled."));
    };
    if (stopped()) return cancelled();
    // The space preparation owns its result and load notes. Its VFS model-cache
    // wrapper is private; the mount's shared model store and VFS attachments
    // are internally locked. Nothing is published until the original join.
    // Tag tracing is process-wide, while its suppression scope is thread-local.
    // Retain the serial path when recording.
    const bool overlap = !data::tag_trace::enabled();
    // A helper that cannot be started (core::run_beside) does its work where the result is taken, so a start never fails for
    // want of a thread.
    const auto prepare_space = [&] {
        core::gc_load::Scope space_step("prep.space_entry");
        return campaign::prepare_stock_space_entry(filesystem, catalog, data, types, plan, difficulty, ahead); // WGT-128: solo too
    };
    auto space_work = overlap ? core::run_beside(prepare_space) : std::async(std::launch::deferred, prepare_space);
    std::optional<core::gc_load::Scope> step(std::in_place, "prep.services");
    auto services = campaign::prepare_live_campaign_services(filesystem, catalog, data, types, plan, difficulty);
    if (!services) return Result::failure(services.error());
    step.reset();
    if (stopped()) return cancelled();
    // The shared unit load reads only the mounted inputs and the immutable
    // plan. Overlap it with fresh root construction, then consume its result
    // at the original point. With tag tracing the deferred task is never run.
    const auto load_tables = [&filesystem, &catalog, &plan] {
        core::gc_load::Scope load("prep.shared_unit_tables");
        return campaign::prepare_shared_unit_tables(filesystem, catalog, plan);
    };
    auto unit_work = (overlap && exact_checkpoint.empty() ? core::run_beside(load_tables)
                                                          : std::async(std::launch::deferred, load_tables)).share();
    // The helpers below wait for that load themselves; a refused load leaves them without shared tables, as it does this thread.
    const auto tables_of = [](const auto& work) -> std::shared_ptr<const campaign::SharedUnitTables> {
        const auto& loaded = work.get();
        return loaded ? loaded.value() : nullptr;
    };
    // The galactic AI runtime preparation reads only the files, catalog, data, types, plan and the shared unit tables (never the
    // space provider, the services, the root or the session), and it publishes nothing until its result is consumed at its
    // original point below. A fresh start therefore starts it as soon as the shared tables are there, beside the root, the
    // resolver inputs and the wait for the space preparation, instead of after them. Its inputs and arguments are the ones the consuming
    // step would pass; only the thread differs. A campaign without a native AI seat first loads its story scripts here, as the
    // consuming step does: they decide whether it gets the story-only runtime. With tag tracing, a checkpoint restore or a reseed
    // beside a running campaign it stays where it was.
    using AiRuntimeResult = core::Result<std::shared_ptr<const campaign::GalacticAiRuntimeSetup>>;
    using StoryScriptsResult = core::Result<std::shared_ptr<const campaign::GalacticStoryScripts>>;
    struct AiRuntimeWork final {
        std::optional<StoryScriptsResult> story_scripts; // only without a native AI seat
        std::optional<AiRuntimeResult> runtime;          // absent when no story script runs either
    };
    const auto load_story_scripts = [&filesystem, &data, &plan]() -> StoryScriptsResult {
        auto plots = campaign::load_story_plots(filesystem, data, plan);
        const std::vector<galactic::story::SubPlotDef> none;
        return campaign::GalacticStoryScripts::load(filesystem,
            plots ? std::span<const galactic::story::SubPlotDef>(plots.value().subplots)
                  : std::span<const galactic::story::SubPlotDef>(none));
    };
    std::future<AiRuntimeWork> ai_runtime_work;
    if (overlap && exact_checkpoint.empty() && services_only == nullptr && install_native_ai) {
        const auto* fog = data.constant("AIUsesFogOfWarGalactic");
        const auto uses_fog = fog ? data::retail::boolean(fog->text) : std::optional<bool>{false};
        if (uses_fog) {
            const bool classic_schedule = script::foc::galactic_ai_lane_setting() == "classic";
            ai_runtime_work = core::run_beside([&filesystem, &catalog, &data, &types, &plan, difficulty = std::string(difficulty),
                ai_service_periods, classic_schedule, uses_fog = *uses_fog, unit_work, tables_of, stopped, load_story_scripts,
                story_only = !campaign::galactic_ai_selects_any_player(data, plan)]() -> AiRuntimeWork {
                const auto tables = tables_of(unit_work);
                core::gc_load::Scope scope("prep.ai_runtime.overlapped");
                AiRuntimeWork work;
                if (stopped()) return work; // the consuming steps check it before they read the work
                if (story_only) {
                    work.story_scripts.emplace(load_story_scripts());
                    if (!*work.story_scripts || stopped()) return work;
                    if (!work.story_scripts->value()->runs_scripts()) {
                        const auto perceives = campaign::campaign_serves_human_perception(filesystem, catalog, data, plan);
                        if (!perceives || !perceives.value() || stopped()) return work;
                    }
                }
                work.runtime.emplace(campaign::prepare_stock_galactic_ai_runtime(filesystem, catalog, data, types, plan, {},
                    std::make_shared<sim::InlineExecutor>(), uses_fog, galactic::galactic_max_objects, galactic::galactic_max_objects, difficulty,
                    ai_service_periods, classic_schedule ? script::foc::galactic_ai::standard_async_schedule : script::foc::galactic_ai::lane_async_schedule,
                    tables, story_only));
                return work;
            });
        }
    }
    // The auto-resolver's inputs depend on the files, catalog, data, types and plan only (not on the space provider or the
    // session), so a fresh start builds them beside the root too.
    using ResolverInputsResult = core::Result<std::shared_ptr<const campaign::AutoResolverInputs>>;
    std::future<std::optional<ResolverInputsResult>> resolver_work;
    if (overlap && exact_checkpoint.empty())
        resolver_work = core::run_beside([&filesystem, &filesystem_owner, &catalog, &data, &types, &plan, unit_work, tables_of, stopped]() -> std::optional<ResolverInputsResult> {
            const auto tables = tables_of(unit_work);
            if (stopped()) return std::nullopt;
            core::gc_load::Scope scope("prep.resolver_inputs");
            return campaign::prepare_auto_resolver_inputs(filesystem, catalog, data, types, plan, tables, filesystem_owner);
        });
    // Fresh root construction does not consume the space provider. Keep it on
    // this thread, and defer its refusal until all earlier stages have passed.
    // Checkpoint restore uses the provider and remains after the join.
    std::optional<core::Result<campaign::CampaignRoot>> fresh_root;
    if (overlap && exact_checkpoint.empty()) {
        step.emplace("prep.root");
        fresh_root.emplace(campaign::CampaignRoot::create(campaign::CampaignSetupPlan(plan), services.value()));
    }
    // The auto-resolver's inputs are shared, immutable, by the fresh conflict setup below and by every checkpoint restore
    // (which builds them here, in the wait for the space preparation). A refusal here is not raised: the
    // later setup rebuilds the inputs itself and refuses at its usual point with its usual error. With tag tracing the
    // serial path stays (the setup builds them inline).
    // The unit-table load behind the resolver inputs, the AI selection content and the object-query catalog is one load of
    // the same types: it is made once here and handed to each of them (each uses it only where its own list is the same).
    // It is released after the AI runtime preparation and is not kept by the restore closure.
    std::shared_ptr<const campaign::AutoResolverInputs> resolver_inputs;
    std::shared_ptr<const campaign::SharedUnitTables> shared_tables;
    if (overlap) {
        step.reset();
        shared_tables = tables_of(unit_work);
        unit_work = {}; // the tables are released with their last user, not with this function
    }
    if (stopped()) return cancelled();
    // A campaign without a native AI seat installs its object scripts itself. Reading them needs the files, catalog and plan
    // only, so a fresh start reads them here, beside the rest, and the installing step below takes the result.
    std::future<core::Result<std::shared_ptr<const campaign::GalacticObjectScripts>>> world_scripts_work;
    if (overlap && exact_checkpoint.empty() && services_only == nullptr
        && (!install_native_ai || !campaign::galactic_ai_selects_any_player(data, plan)))
        world_scripts_work = core::run_beside([&filesystem, &catalog, &plan] {
            core::gc_load::Scope scope("prep.world_scripts.overlapped");
            return campaign::load_world_object_scripts(filesystem, catalog, plan);
        });
    if (overlap) {
        std::optional<ResolverInputsResult> built;
        if (resolver_work.valid()) built = resolver_work.get();
        else {
            step.emplace("prep.resolver_inputs");
            built = campaign::prepare_auto_resolver_inputs(filesystem, catalog, data, types, plan, shared_tables, filesystem_owner,
                !exact_checkpoint.empty());
        }
        if (built && *built) resolver_inputs = std::move(*built).value();
    }
    // The modern auto-resolve builds its profiles from these tables at the end of this preparation. Only the restored
    // session tells whether a save uses it.
    auto profile_tables = !exact_checkpoint.empty()
            || plan.galaxy().auto_resolve_selection.solver == galactic::AutoResolveSolverId::modern
        ? shared_tables : nullptr;
    step.reset();
    if (stopped()) return cancelled();
    auto provider = space_work.get();
    if (!provider) return Result::failure(provider.error());
    if (observer != nullptr) observer->space_entry_joined();
    step.emplace("prep.conflicts_and_copies");
    auto configuration = std::make_shared<CampaignServiceConfiguration>();
    const auto space = provider.value();
    if (plan.mode() == campaign::CampaignSetupMode::multiplayer && exact_checkpoint.empty()) configuration->provider_identity = space->prepared_identity(filesystem);
    diagnostics::GcMemoryWatch memory_watch;
    configuration->restore.content = [space](const auto& conflict) { return space->content(conflict); };
    // The restore adapter retains the immutable mounted VFS independently of presentation.
    // All other provider inputs are copied once; every restore gets fresh deterministic adapters.
    const auto kept_catalog = memory_watch.watch("gc.restore.catalog", std::make_shared<data::Catalog>(catalog));
    const auto kept_data = memory_watch.watch("gc.restore.galactic_data", std::make_shared<data::galactic::GalacticData>(data));
    const auto kept_types = memory_watch.watch("gc.restore.types", std::make_shared<units::GalacticTypeTable>(types));
    configuration->restore.configure_session = [filesystem = filesystem_owner, catalog = kept_catalog, data = kept_data, types = kept_types,
        plan = std::make_shared<campaign::CampaignSetupPlan>(plan), space, resolver_inputs](auto& game) {
        return campaign::configure_live_campaign_conflicts(game, *filesystem, *catalog, *data, *types, *plan, space, resolver_inputs);
    };
    // #10153: a solo campaign can load a save of itself that was started from another seed; the services for that seed are
    // this same preparation. A multiplayer room agrees its seed before preparing and never loads inside a match.
    configuration->seed = plan.galaxy().seed;
    if (plan.mode() != campaign::CampaignSetupMode::multiplayer) {
        configuration->for_seed = [filesystem = filesystem_owner, catalog = kept_catalog, data = kept_data, types = kept_types,
            plan = std::make_shared<const campaign::CampaignSetupPlan>(plan), difficulty = std::string(difficulty),
            install_native_ai, ai_service_periods, observe_native_ai](
            const std::uint64_t seed, const std::span<const std::uint8_t> checkpoint)
            -> core::Result<std::shared_ptr<const CampaignServiceConfiguration>> {
            using Services = core::Result<std::shared_ptr<const CampaignServiceConfiguration>>;
            std::shared_ptr<const CampaignServiceConfiguration> made;
            auto prepared = prepare_campaign(filesystem, *catalog, *data, *types, plan->with_seed(seed), difficulty, install_native_ai,
                ai_service_periods, observe_native_ai, checkpoint, {}, nullptr, nullptr, &made, nullptr);
            if (!prepared) return Services::failure(prepared.error());
            return Services::success(std::move(made));
        };
    }
    configuration->presentation = [space](const auto& conflict) {
        std::optional<gc_profile::Scope> phase; // #9742: diagnostic counters only
        phase.emplace(gc_profile::Phase::pres_content);
        auto content = space->content(conflict);
        if (!content) return core::Result<std::shared_ptr<const PreparedCampaignBattle>>::failure(content.error());
        phase.emplace(gc_profile::Phase::pres_scene);
        return space->presentation(conflict, content.value());
    };
    configuration->loading_descriptor = [plan = std::make_shared<campaign::CampaignSetupPlan>(plan),
        data = memory_watch.watch("gc.loading.galactic_data", std::make_shared<data::galactic::GalacticData>(data))](const auto& conflict, const auto& snapshot) {
        CampaignLoadingDescriptor descriptor;
        descriptor.conflict = conflict.id; descriptor.planet = conflict.planet; descriptor.layer = conflict.layer;
        descriptor.invader = conflict.invader; descriptor.defender = conflict.defender;
        descriptor.selected_map = conflict.map_identity;
        descriptor.kind = conflict.corruption_mission ? CampaignLoadingKind::corruption
            : conflict.tutorial ? CampaignLoadingKind::tutorial
            : !conflict.story_plot.empty() ? CampaignLoadingKind::story : CampaignLoadingKind::ordinary;
        // WGP-169/170: a mission's dialog map is its authored override map: the map file the conflict names, without the maps
        // folder the battle resolved it into. The mission heading, briefing and map picture are read from it.
        if (descriptor.kind != CampaignLoadingKind::ordinary) {
            const auto& map = conflict.map_identity;
            const auto folder = map.find_last_of("/\\");
            if (auto name = folder == std::string::npos ? map : map.substr(folder + 1); !name.empty()) descriptor.dialog_map = std::move(name);
        }
        for (const auto& planet : snapshot.planets()) if (planet.id == conflict.planet) descriptor.actual_owner = planet.owner;
        bool destroyed = false;
        if (const auto* control = snapshot.control()) for (const auto& planet : control->planets) if (planet.planet == conflict.planet) {
            destroyed = planet.destroyed;
            descriptor.base_level = conflict.layer == campaign::BattleLayer::space ? planet.starbase.level : planet.ground_base.level;
        }
        for (const auto& location : plan->locations()) if (location.planet && location.planet->id == conflict.planet) {
            descriptor.location_type = location.original_type;
            if (const auto* planet = data->planet(location.original_type)) {
                // Authored model input only: live animation/clone phase remains
                // unavailable (WGP-51/52, loading provider legacy #1115).
                const auto& model = destroyed ? planet->destroyed_galactic_model_name : planet->galactic_model_name;
                if (!model.empty()) descriptor.authored_model = model;
                descriptor.model_scale = planet->scale_factor;
                descriptor.basic_income = destroyed ? planet->planet_destroyed_credit_value : planet->planet_credit_value;
            }
        }
        // An ordinary battle's dialog/original map, current runtime type and queued script are not
        // reconstructible from the selected child map (WGP-161/170).
        return descriptor;
    };
    configuration->tactical_capability = [space](const auto& conflict) { return space->availability(conflict); };
    // WGP-37/111, GHUD-S48: authored score text, pictures and movie names are copied from
    // the local and winning factions before shutdown. The scoring half stays absent
    // until the scoring owner binds its provider (title and efficiencies show WGP-97's `0%`).
    {
        // GHUD-S61: the authored scoring module is mounted at the end boundary only, from the
        // saved ledger; everything it reads is copied here, once.
        auto scoring = std::make_shared<CampaignScoringSource>();
        scoring->files = scoring_files;
        scoring->catalog = memory_watch.watch("gc.scoring.catalog", std::make_shared<const data::Catalog>(catalog));
        scoring->types = memory_watch.watch("gc.scoring.types", std::make_shared<const units::GalacticTypeTable>(types));
        scoring->campaign_name = std::string(plan.campaign_name());
        for (const auto& binding : plan.type_bindings())
            scoring->type_names.emplace(binding.id, binding.original_type);
        for (const auto& location : plan.locations())
            if (location.planet) scoring->planet_types.emplace(location.planet->id, location.original_type);
        const auto scoring_catalog = scoring->catalog;
        configuration->campaign_end_inputs = campaign_end_inputs_provider(scoring_catalog, std::move(scoring));
    }
    // Resolve effective mod-authored flags once, outside the publication loop.
    std::map<galactic::TypeId, bool> prevented_types;
    for (const auto& type : types.types) {
        auto effective = catalog.resolve_shared(type.name, data::Category::game_object);
        if (!effective) {
            // CGS-07: a variant whose base resolves to no object keeps its own authored tags (the type table lists the
            // unresolved base as an issue).
            bool own_prevents = false;
            if (const auto* own = catalog.find(type.name, data::Category::game_object))
                for (const auto& child : own->root.children)
                    if (core::iequals(child.name, "Prevents_Story_Campaign_Autoresolve"))
                        own_prevents = data::retail::boolean(child.raw_text).value_or(false);
            prevented_types.emplace(assets::object_type_crc(type.name), own_prevents);
            continue;
        }
        bool prevents = false;
        if (const auto* value = effective.value()->value("Prevents_Story_Campaign_Autoresolve")) {
            data::tag_trace::used(value->value);
            prevents = data::retail::boolean(value->value.raw_text).value_or(false);
        }
        prevented_types.emplace(assets::object_type_crc(type.name), prevents);
    }
    configuration->retreat_policy = [plan = std::make_shared<campaign::CampaignSetupPlan>(plan),
        data = memory_watch.watch("gc.retreat.galactic_data", std::make_shared<data::galactic::GalacticData>(data)), prevented_types = std::move(prevented_types)](
        const campaign::ConflictRecord& conflict) -> std::optional<CampaignRetreatPolicy> {
        return campaign_retreat_policy(*plan, *data, conflict, prevented_types);
    };
    const auto& campaign_plan = plan;
    // Only a seat that acquires a controller runs the native AI: under multiplayer rules a room whose AI seats are all
    // ambient factions without an authored campaign assignment (GCMP-AI-03) starts like an all-human one.
    const bool has_ai = campaign::galactic_ai_selects_any_player(data, campaign_plan);
    // WST-03/53: authored plot scripts run even when no seat has an AI controller.
    // WGA-80: so is the perception of a human whom the campaign assigns an AI player type; the same runtime serves both.
    // Old checkpoints with no native owner restore by their original empty-story path.
    bool story_only = false;
    bool old_without_native = false;
    std::vector<std::string> optional_runtime_notes;
    AiRuntimeWork ai_work;
    if (ai_runtime_work.valid()) {
        step.emplace("prep.ai_runtime.wait");
        ai_work = ai_runtime_work.get(); // also releases the work's own hold on the shared tables
    }
    if (stopped()) return cancelled();
    if (install_native_ai && !has_ai) {
        if (!exact_checkpoint.empty()) {
            auto parsed_checkpoint = checkpoint::parse_checkpoint(exact_checkpoint);
            if (!parsed_checkpoint) return Result::failure(parsed_checkpoint.error());
            const auto* section = parsed_checkpoint.value().find(checkpoint::SectionId::galactic_ai);
            if (!section) return Result::failure(diagnostic(galactic::diagnostic_codes::invalid_setup, "Saved galactic AI section is missing."));
            auto saved_ai = campaign::decode_galactic_ai_save(section->bytes);
            if (!saved_ai) return Result::failure(saved_ai.error());
            old_without_native = !saved_ai.value().state.has_value();
        }
        auto scripts = ai_work.story_scripts ? std::move(*ai_work.story_scripts) : load_story_scripts();
        if (!scripts) {
            // A campaign with no AI controller started before the scripts were hosted for it: a legacy save did not need
            // them and a fresh start never required them. A script file the host cannot take must not turn that start or
            // load into a refusal (a script that cannot run is reported and the game goes on, as in retail).
            if (!old_without_native && !exact_checkpoint.empty()) return Result::failure(scripts.error());
            optional_runtime_notes.push_back(std::string(old_without_native ? "story-only future restore unavailable: "
                : "story scripts not started: ") + scripts.error().message);
        } else {
            story_only = scripts.value()->runs_scripts();
            if (!story_only) {
                const auto perceives = campaign::campaign_serves_human_perception(filesystem, catalog, data, campaign_plan);
                if (perceives) story_only = perceives.value();
                else optional_runtime_notes.push_back("perception of the human players not started: " + perceives.error().message);
            }
        }
    }
    std::vector<NativeAiPlayer> native_ai_players;
    if (stopped()) return cancelled();
    step.emplace("prep.ai_runtime");
    std::shared_ptr<const campaign::GalacticAiRuntimeSetup> installed_runtime;
    const auto observed_view = std::make_shared<campaign::GalacticAiRuntimeView>();
    std::function<core::Result<void>(campaign::GameSession&)> install_world_objects;
    SaveNames::Source save_names;
    const auto base_restore = configuration->restore;
    if (!install_native_ai || !has_ai) {
        auto content = world_scripts_work.valid() ? world_scripts_work.get() : campaign::load_world_object_scripts(filesystem, catalog, campaign_plan);
        if (!content) return Result::failure(content.error());
        if (!content.value()->types().empty()) {
            campaign::GalacticStoryPlayers players;
            for (const auto& faction : data.factions) players.factions.push_back(faction.name);
            for (const auto& binding : campaign_plan.player_bindings())
                players.players.push_back({binding.player.player_id, binding.faction, "Normal",
                    campaign::story_player_human(campaign_plan, binding.player.player_id), false, binding.display_name}); // #7102
            players.local_player = campaign_plan.solo_reference_human();
            players.shared_local_player = campaign::shared_story_local_player(campaign_plan);
            players.multiplayer = campaign_plan.mode() == campaign::CampaignSetupMode::multiplayer;
            auto next = galactic::TypeId{};
            for (const auto& binding : campaign_plan.type_bindings()) {
                players.types.emplace_back(binding.original_type, binding.id);
                next = std::max(next, binding.id);
                if (const auto* type = types.find(binding.original_type); type && type->build_cost_credits)
                    players.type_build_costs.emplace(binding.id, *type->build_cost_credits);
                if (const auto* type = types.find(binding.original_type); type && type->tech_level)
                    players.type_tech_levels.emplace(binding.id, *type->tech_level);
            }
            for (const auto& location : campaign_plan.locations()) if (location.planet) {
                if (next == std::numeric_limits<galactic::TypeId>::max())
                    return Result::failure(diagnostic(galactic::diagnostic_codes::invalid_setup, "Planet type identity exhausted."));
                players.types.emplace_back(location.original_type, ++next);
                players.planets.emplace_back(location.original_type, location.planet->id);
            }
            if (campaign::assign_unplaced_object_types(catalog, next, players, campaign_plan.type_bindings()))
                return Result::failure(diagnostic(galactic::diagnostic_codes::invalid_setup, "Unplaced type identity exhausted."));
            save_names.script_types = players.types; save_names.unused_types = players.unplaced_types;
            save_names.scripts.push_back({checkpoint::script_host_object, {content.value(), &content.value()->modules()}});
            units::LoadInput input; input.catalog = &catalog; input.filesystem = &filesystem;
            input.script_named_types = false; // SSU-09 applies to tactical sessions; this load only names galactic types
            for (const auto& [name, id] : players.types) { (void)id; input.types.push_back(name); }
            // The shared load answers only when it was made from these files and catalog and requested with exactly this list; otherwise load for this step.
            std::optional<units::UnitTables> own_vocabulary;
            const bool shared_hit = shared_tables && shared_tables->built_for(filesystem, catalog) && shared_tables->requested_exactly(input.types);
            if (!shared_hit) {
                auto vocabulary = units::load_unit_tables(input);
                if (!vocabulary) return Result::failure(vocabulary.error());
                own_vocabulary.emplace(std::move(vocabulary).value());
            }
            if (core::gc_load::trace.active()) core::gc_load::trace.mark(std::string("prep.ai_runtime.object_query_unit_tables.shared=") + (shared_hit ? "hit" : "own"));
            auto query_catalog = campaign::make_galactic_object_query_catalog(shared_hit ? shared_tables->tables() : *own_vocabulary, players.types, players.unplaced_types, &types);
            if (!query_catalog) return Result::failure(query_catalog.error());
            campaign::GalacticObjectEffectsFactory effects = [starting = services.value().stock_starting_forces,
                query_catalog = std::make_shared<const campaign::GalacticObjectQueryCatalog>(std::move(query_catalog).value()), players, perception = content.value()->perception()](galactic::GalacticSession& world,
                const sim::PartitionExecutor& executor) -> core::Result<std::shared_ptr<script::authoritative::ImmediateEffectHost>> {
                campaign::GalacticWorldImmediateRules rules;
                rules.placement = [starting](const auto& request, const auto& view, auto first) {
                    return campaign::stock_native_force_shadow_builder(starting, {request.player, request.target, request.type, {}})(view, first);
                };
                for (const auto& player : players.players)
                    rules.credit_multipliers.emplace(player.id, sim::math::Fixed::from_raw(sim::math::Fixed::scale));
                rules.executor = [&executor] { return &executor; };
                campaign::add_galactic_object_world_rules(rules, query_catalog, executor, perception, players.logical_fps, players.planets);
                return core::Result<std::shared_ptr<script::authoritative::ImmediateEffectHost>>::success(
                    campaign::make_galactic_world_immediate_host(world, std::move(rules), galactic::galactic_max_objects));
            };
            script::authoritative::SessionConfig config; config.seed = campaign_plan.galaxy().seed; config.galactic_clock = true;
            config.tick_duration = {1, galactic::galactic_frames_per_second};
            const auto prepare = [content = content.value(), players, effects, config]() {
                using Prepared = checkpoint::GameLoadOptions::PreparedGalacticScripts;
                using PreparedResult = core::Result<Prepared>;
                auto ai = script::authoritative::ScriptScheduler::create(config, {});
                if (!ai) return PreparedResult::failure(ai.error());
                auto story = script::authoritative::ScriptScheduler::create(config, {});
                if (!story) return PreparedResult::failure(story.error());
                auto objects = content->create_scheduler(config);
                if (!objects) return PreparedResult::failure(objects.error());
                auto link = std::make_shared<campaign::GalacticStoryLink>();
                if (auto bound = campaign::register_galactic_object_bindings(objects.value(), players, link); !bound)
                    return PreparedResult::failure(bound.error());
                Prepared result{{std::move(ai).value(), std::move(story).value()}, {}, {}, {}, {}, std::move(objects).value(),
                    [content, link, effects](campaign::GameSession& game) {
                        return campaign::configure_world_object_scripts(game, content, link, effects);
                    }};
                return PreparedResult::success(std::move(result));
            };
            configuration->restore.prepare_galactic = prepare;
            const auto prior_session = configuration->restore.configure_session;
            configuration->restore.configure_session = [prior_session, starting = services.value().stock_starting_forces](campaign::GameSession& game) {
                if (prior_session) if (auto configured = prior_session(game); !configured) return configured;
                return game.configure_native_replay_owners([starting](galactic::GalacticSession& world) {
                    script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(world,
                        [starting](const auto& request, const auto& snapshot, auto first) {
                            return campaign::stock_native_force_builder(starting, {request.player, request.target, request.type, {}})(snapshot, first);
                        });
                    return core::Result<void>::success();
                });
            };
            install_world_objects = [content = content.value(), players, effects, config](campaign::GameSession& game) {
                return campaign::install_world_object_scripts(game, content, config, players,
                    std::make_shared<campaign::GalacticStoryLink>(), effects);
            };
        }
    }
    std::optional<CampaignServiceConfiguration> legacy_configuration;
    if (story_only || old_without_native) legacy_configuration = *configuration;
    if (story_only) {
        configuration->restore_without_native = configuration->restore;
        configuration->restore = base_restore;
    }
    if (install_native_ai && (has_ai || story_only)) {
        const auto configure_runtime = [&]() -> core::Result<void> {
            const auto* fog = data.constant("AIUsesFogOfWarGalactic");
            // #10518: an omitted constant keeps the code default, fog off (WGC-02).
            const auto uses_fog = fog ? data::retail::boolean(fog->text) : std::optional<bool>{false};
            if (!uses_fog) return core::Result<void>::failure(diagnostic(galactic::diagnostic_codes::invalid_setup, "Invalid galactic AI fog policy."));
            // Startup/reconstruction uses an inline adapter; live frame phases use
            // the session's actual worker adapter through the existing runtime seam.
            // These are resource ceilings, not gameplay pacing or stock-data limits.
            // Async AI on its own thread: the window body runs on a lane thread with its own small worker pool. EAWR_GCAI_LANE=off keeps the body
            // on the main thread (same schedule, same results); EAWR_GCAI_LANE=classic is a developer diagnostic with the pre-lane schedule (the
            // body at the cut). It is not bitwise equal to builds before the lane and desyncs from default peers (galactic_ai_lane_setting).
            const bool classic_schedule = script::foc::galactic_ai_lane_setting() == "classic";
            // A reseed prepares beside a running campaign, whose preparation registered the process-wide lane pool.
            if (!services_only) configure_galactic_ai_lane_executor();
            // Started beside the space preparation above when its inputs allowed it (same arguments; only the thread differs).
            auto runtime = ai_work.runtime ? std::move(*ai_work.runtime) : campaign::prepare_stock_galactic_ai_runtime(filesystem, catalog, data, types, campaign_plan, {},
                std::make_shared<sim::InlineExecutor>(), *uses_fog, galactic::galactic_max_objects, galactic::galactic_max_objects, difficulty,
                ai_service_periods, classic_schedule ? script::foc::galactic_ai::standard_async_schedule : script::foc::galactic_ai::lane_async_schedule,
                shared_tables, story_only);
            shared_tables.reset();
            if (!runtime) return core::Result<void>::failure(runtime.error());
            installed_runtime = runtime.value();
            for (const auto& selected : runtime.value()->lifecycle.players) {
                native_ai_players.push_back({selected.player, selected.player_type});
                // #8687 / #6917: an AI player installed with the type None runs no AI goals until a story reward (SWITCH_CONTROL, called by
                // the mod's own Lua) assigns a real type. That is authored (stock does it for inert factions, mods for every faction
                // they switch at run time), but a mod whose scripts never switch it plays with no AI, so the ledger says so (observation only).
                const auto is_none = selected.player_type.size() == 4 && std::equal(selected.player_type.begin(), selected.player_type.end(), "none",
                    [](char a, char b) { return (a >= 'A' && a <= 'Z' ? static_cast<char>(a + ('a' - 'A')) : a) == b; });
                if (!is_none) continue;
                std::string faction = "player " + std::to_string(selected.player);
                for (const auto& binding : campaign_plan.player_bindings())
                    if (binding.player.player_id == selected.player) { faction = binding.faction; break; }
                core::degradation::record("EAWR-GCAI-TYPE-0001", core::degradation::campaign_source(), faction,
                    "galactic AI type resolved to None: the authored player type runs no goals; only a story reward (SWITCH_CONTROL) can give it a type");
            }
            step.emplace("prep.ai_usability");
            std::optional<core::gc_load::Scope> usability_scope(std::in_place, "prep.ai_usability.prepare");
            auto usability = campaign::prepare_stock_galactic_ai_usability(data, campaign_plan, runtime.value()->perception);
            usability_scope.reset();
            if (!usability) return core::Result<void>::failure(usability.error());
            campaign::GalacticAiStockQueryFactory queries = [content = usability.value()] {
                auto owner = std::make_shared<campaign::GalacticAiUsabilityProvider>(content);
                campaign::GalacticAiStockQueries out;
                out.usability = [owner](auto player, const auto& snapshot, auto planet) { return owner->usability(player, snapshot, planet); };
                out.connectivity_publication = [owner](const auto& parent, auto& world, auto& engine, const auto& workers) { return owner->connectivity_publication(parent, world, engine, workers); };
                out.movement = [owner](auto player, const auto& snapshot, const auto& world, const auto& engine, const auto& workers) { return owner->movement(player, snapshot, world, engine, workers); };
                out.external.emplace("GALACTIC_USABILITY", std::move(owner));
                return core::Result<campaign::GalacticAiStockQueries>::success(std::move(out));
            };
            std::function<void(campaign::GalacticAiRuntimeView)> watch;
            if (observe_native_ai || diagnostics::GcMemory::enabled()) {
                gc_profile::enabled.store(true, std::memory_order_relaxed); // the refusal counters the goal lines print
                watch = [holder = observed_view](campaign::GalacticAiRuntimeView view) { *holder = std::move(view); };
            }
            auto factory = campaign::stock_galactic_ai_providers(runtime.value(), services.value().stock_starting_forces, space, std::move(queries),
                {}, {}, std::move(watch));
            if (!factory) return core::Result<void>::failure(factory.error());
            if (auto configured = campaign::configure_galactic_ai_runtime(*configuration, runtime.value(), std::move(factory).value()); !configured)
                return core::Result<void>::failure(configured.error());
            return core::Result<void>::success();
        };
        if (auto configured = configure_runtime(); !configured) {
            // Only a runtime without an AI player can be given up, and only where no saved native state needs it: the AI-less campaign
            // started before this runtime existed, so its data (AI players, plans, perception) must not refuse it now.
            if (!story_only || (!old_without_native && !exact_checkpoint.empty())) return Result::failure(configured.error());
            optional_runtime_notes.push_back(std::string(old_without_native ? "story-only future restore unavailable: "
                : "story scripts not started: ") + configured.error().message);
            *configuration = *legacy_configuration;
            installed_runtime.reset();
            native_ai_players.clear();
            story_only = false;
        }
    }
    shared_tables.reset(); // also when no native AI was prepared: only profile_tables keeps the shared load any longer
    if (installed_runtime) {
        // The runtime hosts every script of the campaign, and its type identities are the ones the scripts hold.
        const auto& runtime = *installed_runtime;
        save_names.script_types = runtime.story_players.types; save_names.unused_types = runtime.story_players.unplaced_types;
        for (const auto& [planet, type] : runtime.story_players.planet_types) { (void)planet; save_names.planet_types.push_back(type); }
        save_names.scripts.clear();
        save_names.scripts.push_back({checkpoint::script_host_ai, {installed_runtime, &runtime.modules}});
        if (runtime.story_scripts) for (const auto* modules : {&runtime.story_scripts->modules(), &runtime.story_scripts->scoring_modules()})
            save_names.scripts.push_back({checkpoint::script_host_story, {installed_runtime, modules}});
        if (runtime.object_scripts) save_names.scripts.push_back({checkpoint::script_host_object, {installed_runtime, &runtime.object_scripts->modules()}});
    }
    save_names.catalog = kept_catalog;
    save_names.files = scoring_files;
    save_names.abilities = services.value().numbered_abilities;
    configuration->save_names = std::make_shared<const SaveNames>(std::move(save_names), campaign_plan);
    if (services_only) {
        configuration->configure_native_ai = {}; // as below: a restore installs through `restore`
        *services_only = std::move(configuration);
        return Result::success(nullptr);
    }
    if (stopped()) return cancelled();
    // A restore installs through `restore`: drop the fresh runtime the configuration check prepared before the save is decoded.
    if (!exact_checkpoint.empty()) configuration->configure_native_ai = {};
    // Restore prepares fresh mounted services without startup placement or AI decisions.
    std::vector<core::LoadNote> restore_notes; // #8946: script bindings of the save mapped by name
    auto root = [&]() -> core::Result<campaign::CampaignRoot> {
        if (fresh_root) return std::move(*fresh_root);
        const core::gc_load::Scope root_scope("prep.ai_usability.campaign_root");
        if (exact_checkpoint.empty()) return campaign::CampaignRoot::create(campaign::CampaignSetupPlan(plan), services.value());
        auto options = old_without_native && configuration->restore_without_native
            ? *configuration->restore_without_native : configuration->restore;
        options.player_load = false;
        const sim::InlineExecutor executor;
        auto identities = checkpoint::game_identities(plan.galaxy()); identities.mod_list = checkpoint_mod_list;
        std::span<const std::uint8_t> restore_bytes = exact_checkpoint;
        if (recovered) {
            auto converted = checkpoint::recover_checkpoint_history(exact_checkpoint, identities, options, executor);
            if (!converted) return core::Result<campaign::CampaignRoot>::failure(converted.error());
            *recovered = std::move(converted).value();
            restore_bytes = recovered->bytes; // the converted file loads through the strict path, as it will on every peer
        }
        std::optional<core::gc_load::Scope> load_scope(std::in_place, "restore.load_game_checkpoint");
        auto restored = checkpoint::load_game_checkpoint(restore_bytes, identities, options, executor);
        load_scope.reset();
        if (!restored) return core::Result<campaign::CampaignRoot>::failure(restored.error());
        restore_notes = std::move(restored.value().load_notes);
        return core::Result<campaign::CampaignRoot>::success(campaign::CampaignRoot::from_restored(
            campaign::CampaignSetupPlan(plan), std::move(restored).value().session));
    }();
    if (!root) return Result::failure(root.error());
    if (exact_checkpoint.empty()) {
        const core::gc_load::Scope conflict_scope("prep.ai_usability.conflict_setup");
        if (auto configured = campaign::configure_live_campaign_conflicts(root.value(), filesystem, catalog, data, types, provider.value(), resolver_inputs); !configured)
            return Result::failure(configured.error());
    }
    // Install before publishing the prepared snapshot: owner transfer must not
    // reconstruct its galaxy. The off path skips all native AI preparation,
    // validation and restore hooks; native AI saves require the explicit opt-in.
    if (stopped()) return cancelled();
    step.emplace("prep.ai_install");
    if (exact_checkpoint.empty() && install_native_ai && configuration->configure_native_ai) {
        auto configured = configuration->configure_native_ai(*root.value().game());
        if (!configured) return Result::failure(configured.error());
    }
    if (exact_checkpoint.empty() && install_world_objects && !story_only) {
        auto configured = install_world_objects(*root.value().game());
        if (!configured) return Result::failure(configured.error());
    }
    // The prepared owner already completed startup; restore uses its independent
    // reconstruction factory rather than rerunning this fresh-campaign callback.
    configuration->configure_native_ai = {};
    step.reset();
    auto impl = std::make_unique<Impl>(std::move(root).value(), std::move(configuration));
    impl->space_load_notes = provider.value()->load_notes();
    {
        auto& game = *impl->root.game();
        if (const auto* installed = game.modern_auto_resolver_inputs(); installed && !exact_checkpoint.empty())
            note_changed_auto_resolve(game, *installed, impl->space_load_notes);
        const ThreadWorkerAdapter pool(std::clamp<std::size_t>(ThreadWorkerAdapter::hardware_worker_count(), 1, ThreadWorkerAdapter::max_worker_count));
        const auto notes = game.report_auto_resolver_notes(pool);
        impl->space_load_notes.insert(impl->space_load_notes.end(), notes.begin(), notes.end());
    }
    profile_tables.reset();
    if (installed_runtime) {
        auto notes = ai_plan_load_notes(installed_runtime->plans.plans.size(), installed_runtime->plans.skipped_plans);
        impl->space_load_notes.insert(impl->space_load_notes.end(), std::make_move_iterator(notes.begin()), std::make_move_iterator(notes.end()));
    }
    impl->space_load_notes.insert(impl->space_load_notes.end(), restore_notes.begin(), restore_notes.end());
    if (const auto* story = impl->root.game()->story_engine()) { // #10174: events that never fire, once each
        auto notes = campaign::story_load_notes(filesystem, story->unavailable());
        impl->space_load_notes.insert(impl->space_load_notes.end(), std::make_move_iterator(notes.begin()), std::make_move_iterator(notes.end()));
    }
    impl->files = scoring_files;
    impl->native_ai_players = std::move(native_ai_players);
    if (installed_runtime) impl->native_ai_diagnostics = installed_runtime->load_diagnostics; // includes what the install skipped
    impl->native_ai_diagnostics.insert(impl->native_ai_diagnostics.end(), optional_runtime_notes.begin(), optional_runtime_notes.end());
    if ((installed_runtime && observe_native_ai) || diagnostics::GcMemory::enabled())
        impl->native_ai_goal_reader = [setup = installed_runtime, observed_view, space, scripts = impl->root.game()->galactic_scripts(),
            memory_watch = std::move(memory_watch), provider_memory = services.value().memory_inventory] {
            if (diagnostics::GcMemory::enabled()) {
                diagnostics::GcMemory memory;
                memory_watch.read(memory);
                if (provider_memory) provider_memory(memory);
                if (const auto world = observed_view->world.lock()) world->memory_inventory(memory);
                if (const auto engine = observed_view->engine.lock()) engine->memory_inventory(memory);
                space->memory_inventory(memory);
                if (setup) memory.row("gc.ai.modules", setup->modules, setup->content_identity);
                if (scripts)
                    memory.rows["lua.story_vm_lower_bound"] += scripts->story_scheduler().diagnostic_lua_bytes();
                std::ostringstream output;
                memory.write(output);
                return std::vector<std::string>{output.str()};
            }
            return campaign::describe_galactic_ai_goals(*observed_view, *setup);
        };
    return Result::success(std::unique_ptr<PreparedLiveCampaign>(new PreparedLiveCampaign(std::move(impl))));
}
campaign::GameSession& AgreedCampaignAccess::session(PreparedLiveCampaign& prepared) noexcept { return *prepared.impl_->root.game(); }
std::vector<core::LoadNote> AgreedCampaignAccess::load_notes(const PreparedLiveCampaign& prepared) {
    const auto notes = prepared.impl_->root.load_notes();
    std::vector<core::LoadNote> result{notes.begin(), notes.end()};
    result.insert(result.end(), prepared.impl_->space_load_notes.begin(), prepared.impl_->space_load_notes.end());
    return result;
}
std::shared_ptr<const CampaignServiceConfiguration> PreparedLiveCampaign::services() const noexcept { return impl_->services; }
const campaign::CampaignSetupPlan& PreparedLiveCampaign::plan() const noexcept { return *impl_->root.plan(); }
const galactic::GalacticSetup& PreparedLiveCampaign::layout() const noexcept { return impl_->root.game()->galaxy().setup(); }
std::string PreparedLiveCampaign::state_sha256() const { return impl_->root.game()->state_sha256(); }
std::shared_ptr<const galactic::GalacticSnapshot> PreparedLiveCampaign::snapshot() const { return impl_->root.game()->galaxy().snapshot(); }
core::Result<void> PreparedLiveCampaign::apply_handoff_starting_tech(std::int64_t level) {
    return impl_->root.game()->apply_handoff_starting_tech(level);
}
std::shared_ptr<const galactic::GalacticSnapshot> PreparedLiveCampaign::snapshot(galactic::SeatId seat_id) const {
    const auto& galaxy = impl_->root.game()->galaxy();
    const auto seats = galaxy.seats(); // #9637: the live seat table, as the agreement and the lobby use it
    const auto seat = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == seat_id; });
    if (seat == seats.end() || !seat->active || seat->kind != galactic::SeatKind::human) return {};
    return galaxy.view_snapshot({seat->player});
}
const std::vector<PreparedLiveCampaign::NativeAiPlayer>& PreparedLiveCampaign::native_ai_players() const noexcept { return impl_->native_ai_players; }
const std::vector<std::string>& PreparedLiveCampaign::native_ai_diagnostics() const noexcept { return impl_->native_ai_diagnostics; }
std::function<std::vector<std::string>()> PreparedLiveCampaign::native_ai_goal_reader() const { return impl_->native_ai_goal_reader; }
bool PreparedLiveCampaign::native_ai_installed() const noexcept { return impl_->root.game()->native_ai_installed(); }

core::Result<std::vector<std::uint8_t>> encode_auto_summary_hint(
    const LiveAutoResolveOutcome& summary, std::string planet_type) {
    campaign::AutoResolveOutcomeApplication value;
    value.planet = summary.planet; value.invader = summary.invader; value.defender = summary.defender;
    value.land = summary.land; value.result = summary.result; value.planet_type = std::move(planet_type);
    for (const auto& row : summary.record) value.record.push_back({row.original_type, row.owner});
    for (const auto& row : summary.structure_losses) value.structure_losses.push_back({row.original_type, row.owner});
    return campaign::encode_auto_resolve_outcome(value);
}
core::Result<std::shared_ptr<const LiveAutoResolveOutcome>> decode_auto_summary_hint(
    const std::vector<std::uint8_t>& bytes) {
    using Result = core::Result<std::shared_ptr<const LiveAutoResolveOutcome>>;
    auto decoded = campaign::decode_auto_resolve_outcome(bytes);
    if (!decoded) return Result::failure(decoded.error());
    return Result::success(outcome_view(decoded.value()));
}
class PreparedLiveRestore::Impl {
public:
    checkpoint::GameRestore restored;
    save_detail::Input input;
    std::string state_sha256;
    std::shared_ptr<const CampaignServiceConfiguration> services;
    LiveSaveOptions saves;
    Impl(checkpoint::GameRestore value, save_detail::Input queued,
        std::shared_ptr<const CampaignServiceConfiguration> config, LiveSaveOptions repository)
        : restored(std::move(value)), input(std::move(queued)), state_sha256(restored.session.state_sha256()),
          services(std::move(config)), saves(std::move(repository)) {}
};
PreparedLiveRestore::PreparedLiveRestore(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
PreparedLiveRestore::~PreparedLiveRestore() = default;
const galactic::GalacticSetup& PreparedLiveRestore::layout() const noexcept { return impl_->restored.session.galaxy().setup(); }
std::uint64_t PreparedLiveRestore::completed_tick() const noexcept { return impl_->restored.session.completed_tick(); }
const std::vector<std::uint8_t>& PreparedLiveRestore::presentation_hints() const noexcept { return impl_->restored.presentation_hints; }
const std::string& PreparedLiveRestore::state_sha256() const noexcept { return impl_->state_sha256; }

void LiveStoryPause::step(const std::uint32_t depth, const bool battle_hold,
    const std::span<const galactic::story::Triggered> rewards) {
    const auto change = [](const galactic::story::Triggered& reward) {
        if (!reward.outcome.starts_with("applied")) return 0;
        return reward.reward_type == "PAUSE_GALACTIC" ? 1 : reward.reward_type == "UNPAUSE_GALACTIC" ? -1 : 0;
    };
    const auto limit = [&](const std::int64_t counter) {
        levels_ = std::clamp<std::int64_t>(levels_, 0, std::max<std::int64_t>(0, counter - (battle_hold ? 1 : 0)));
    };
    // The step's commands came before its rewards: take the rewards off the counter to see what the commands left.
    std::int64_t before = depth;
    for (const auto& reward : rewards) before -= change(reward);
    limit(before);
    for (const auto& reward : rewards) levels_ = std::max<std::int64_t>(0, levels_ + change(reward));
    limit(depth);
}

class LiveGameSession::Impl {
public:
    class Feed;
    Impl(campaign::GameSession session, Options options)
        : owner_(std::move(session)), session_(&std::get<campaign::GameSession>(owner_)), options_(std::move(options)) {
        initialize();
    }
    Impl(std::shared_ptr<campaign::GameSession> session, Options options)
        : owner_(session), session_(session.get()), options_(std::move(options)) {
        published_load_note_count_ = session_->galaxy().load_note_count();
        initialize();
    }
    Impl(campaign::CampaignRoot root, Options options)
        : owner_(std::move(root)), session_(std::get<campaign::CampaignRoot>(owner_).game()), options_(std::move(options)) {
        initialize();
    }
    void initialize(bool recovering = false) {
        story_feed_.play_movies(options_.story_movies && !options_.step_driver);
        story_pause_ = {};
        script_faults_ = ScriptFaultLedger(options_.fault_files);
        if (!options_.manual_ability_players.empty()) session_->set_manual_ability_players(options_.manual_ability_players);
        debug_used_.store(session_->debug_used().used(), std::memory_order_relaxed);
        debug_permitted_.store(galactic::debug_console_permitted(session_->galaxy().setup()), std::memory_order_relaxed);
        maximum_tech_.store(galactic::supported_tech_level(session_->galaxy().setup()), std::memory_order_relaxed);
        // Root startup already published its initial notes on this caller.
        if (std::holds_alternative<campaign::CampaignRoot>(owner_))
            published_load_note_count_ = session_->galaxy().load_note_count();
        if (options_.load_note_sink && published_load_note_count_) {
            for (const auto& note : session_->galaxy().load_notes()) staged_load_note_keys_.emplace(note.code, note.object);
        }
        // A recovered network game keeps no observer seat in the session (the policy of set_interactive_seat), so there is nothing to set.
        if (options_.interactive_seat.value && !(recovering && session_->galaxy().multiplayer())) {
            auto configured = session_->set_interactive_seat(options_.interactive_seat);
            if (!configured) throw std::invalid_argument(configured.error().message);
        }
        ++session_starts_; // a new or recovered game: its screen's tray filter is gone (tray_refresh_epoch)
        // A recovery may follow reverted Lua edits, which do not bump the engine's listener revision: rebuild from scratch.
        click_listeners_.reset();
        refresh_click_listeners();
        story_extra_texts_.reset(); // likewise
        refresh_story_extra_texts();
        refresh_story_speech();
        const auto snapshot = session_->galaxy().snapshot();
        frame_ = {snapshot, snapshot, Clock::now(), session_->completed_tick(), {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, false, {}, {}, {}, {}};
        frame_.summary_hold = session_->battle_summary_hold();
        frame_.hero_returns = hero_return_publication(
            galactic::local_hero_returns(session_->return_state().heroes,
                snapshot->observer() ? snapshot->observer()->solo_reference_human : 0));
        target_ = session_->completed_tick();
        if (const auto* result = session_->latest_tactical_result()) frame_.result = *result;
        if (const auto* context = session_->latest_tactical_context()) {
            frame_.result_conflict = std::make_shared<const campaign::ConflictRecord>(*context);
            const auto observer = snapshot->observer() ? snapshot->observer()->solo_reference_human : 0;
            frame_.invasion_offer = invasion_publication_.publish(session_->latest_tactical_result(), context, *snapshot,
                observer, session_->galaxy().native_invasion_available(), invasion_selection_revision_, session_->battle_summary_hold() == context->id);
        }
        // Retained selections are private owner state; presentation receives
        // them only through its observer-filtered fact, not the raw result.
        if (frame_.result) frame_.result->invasion_offers.clear();
        for (const auto& command : session_->record().commands) {
            if (command.key.tick >= session_->completed_tick()) continue;
            sequences_[command.key.seat] = std::max(sequences_[command.key.seat], command.key.sequence);
            if (const auto* request = std::get_if<galactic::SaveRequest>(&command.payload); request && request->slot > 0)
                save_token_ = std::max(save_token_, static_cast<std::uint64_t>(request->slot));
        }
        frame_.auto_resolve_selection = session_->auto_resolve_selection();
        if (auto pending = session_->pending_conflict_view())
            frame_.pending_conflict = std::make_shared<const campaign::PendingConflictView>(std::move(*pending));
        if (const auto* conflict = session_->conflict()) {
            active_conflict_ = std::make_shared<const campaign::ConflictRecord>(*conflict);
            frame_.conflict = active_conflict_;
            publish_battle_join();
            frame_.battle = session_->battle()->snapshot();
            frame_.battle_lifetime = session_->battle_lifetime();
            battle_frame_ = {frame_.battle, frame_.battle, Clock::now()};
            battle_snapshots_.push_back(frame_.battle);
            if (const auto* cells = session_->battle()->fog_cells())
                for (std::size_t player = 0; player < session_->battle()->players().size(); ++player) {
                    const auto owner = session_->battle()->players()[player].player_id;
                    battle_fog_[owner].push_back(std::make_shared<const LiveFog>(LiveFog{
                        frame_.battle->completed_tick(), cells->rules(), owner, cells->presented_rows(player),
                        cells->fully_revealed(owner)}));
                }
        }
        if (const auto progress = session_->auto_resolve_progress()) publish_progress(frame_, *progress);
        for (const auto& planet : snapshot->planets()) published_owners_.emplace(planet.id, planet.owner);
        session_->set_state_hasher(std::make_shared<ThreadStateHasher>());
        session_->set_state_hash_policy(options_.step_driver ? sim::StateHashPolicy::always : options_.state_hash_policy); // #8432
        session_->set_technology_notice_handler([this](const auto& notice) {
            // SND-68/WGEP-130: the setter has already qualified a new unlock
            // batch and its local recipient. Never infer it from build choices.
            if (notice.kind == galactic::GalacticSession::TechnologyNotice::Kind::new_options) {
                const std::lock_guard lock(mutex_);
                LiveGalacticEvent published{};
                published.cursor = ++galactic_cursor_;
                published.construction_options_player = notice.player;
                galactic_events_.push_back(std::move(published));
                if (galactic_events_.size() > 4096) galactic_events_.pop_front();
            }
            return core::Result<void>::success();
        });
        session_->set_feedback_notice_handler([this](const auto& notice) {
            // Simulation-thread staging: failed steps publish no feedback, and
            // WGP-53's ownership notice stays before its credited reward cue.
            pending_feedback_.push_back(notice);
        });
        settle_story_movie(); // the movie of a loaded game is not played again
        publish_view_frames();
        if (!recovering) publish_preparation();
    }

    // The open join choice of the active battle (D11), or none once it is decided or when no seat has to choose. Owner
    // thread, beside the publication of the active conflict.
    void publish_battle_join() {
        frame_.battle_join.reset();
        if (!frame_.conflict) return;
        const auto& state = session_->galaxy().seat_control();
        if (!state || !state->battle || state->battle->conflict != frame_.conflict->id) return;
        const auto& battle = *state->battle;
        auto join = std::make_shared<LiveBattleJoin>();
        join->conflict = battle.conflict; join->first_player = battle.first_player; join->second_player = battle.second_player;
        join->started_tick = battle.started_tick; join->deadline_tick = battle.deadline_tick; join->resolved = battle.resolved;
        // The seats whose choice is still open: a legacy row until it chose (#8821), a seat that stays out or spectates until
        // the battle ends (#9635, owner 12-08: a bystander may still pick Spectate while the battle runs). A seat that joined a
        // side is decided for good and listed nowhere.
        for (const auto& row : battle.joins) {
            const bool open = (row.side == galactic::BattleJoinSide::pending
                    || row.side == galactic::BattleJoinSide::stay_out || row.side == galactic::BattleJoinSide::spectate);
            if (!open) continue;
            const auto seat = std::find_if(session_->galaxy().seats().begin(), session_->galaxy().seats().end(),
                [&](const auto& value) { return value.seat_id == row.seat; });
            if (seat != session_->galaxy().seats().end() && seat->active) join->pending.push_back(row.seat);
        }
        join->ready_resolved = battle.ready_resolved;
        if (!battle.ready_resolved) for (const auto& row : battle.ready) {
            if (row.ready) continue;
            const auto seat = std::find_if(session_->galaxy().seats().begin(), session_->galaxy().seats().end(),
                [&](const auto& value) { return value.seat_id == row.seat; });
            if (seat != session_->galaxy().seats().end() && seat->active) join->unready.push_back(row.seat);
        }
        frame_.battle_join = std::move(join);
    }

    using StagedViews = std::map<galactic::PlayerId, std::shared_ptr<const galactic::GalacticSnapshot>>;
    // The simulation owner holds state_mutex_ here. Readers keep the previous
    // complete publication while potentially expensive projections are built.
    StagedViews stage_view_snapshots(const std::shared_ptr<const galactic::GalacticSnapshot>& snapshot) {
        PublicationTiming timing("view-snapshots", options_.publication_timing_log);
        StagedViews staged;
        if (!snapshot || !snapshot->observer()) return staged;
        for (const auto& seat : snapshot->seats()) {
            if (!seat.active || (seat.kind != galactic::SeatKind::human
                && seat.player != snapshot->observer()->solo_reference_human) || staged.contains(seat.player)) continue;
            PublicationTiming view_timing("view-snapshot", options_.publication_timing_log);
            staged.emplace(seat.player, session_->galaxy().view_snapshot({seat.player}));
        }
        return staged;
    }
    void publish_view_frames(const StagedViews* staged = nullptr) {
        PublicationTiming timing("view-frames", options_.publication_timing_log);
        // Owner-thread projection, before immutable frames cross the publication mutex.
        // Co-op seats share one player cache; no selected seat ever reaches the simulation.
        std::map<galactic::PlayerId, LiveGameFrame> players;
        std::map<galactic::SeatId, LiveGameFrame> next;
        for (const auto& seat : frame_.latest->seats()) {
            if (!seat.active || (seat.kind != galactic::SeatKind::human
                && (!frame_.latest->observer() || seat.player != frame_.latest->observer()->solo_reference_human))) continue;
            auto at = players.find(seat.player);
            if (at == players.end()) {
                LiveGameFrame view;
                {
                    PublicationTiming view_timing("view-snapshot", options_.publication_timing_log);
                    if (frame_.latest->observer() && staged) {
                        const auto found = staged->find(seat.player);
                        if (found != staged->end()) view.latest = found->second;
                    } else view.latest = frame_.latest->observer() ? session_->galaxy().view_snapshot({seat.player}) : frame_.latest;
                }
                if (!view.latest) continue;
                if (auto pending = session_->pending_conflict_view(seat.seat_id))
                    view.pending_conflict = std::make_shared<const campaign::PendingConflictView>(std::move(*pending));
                if (frame_.latest->observer()) view.hero_returns = hero_return_publication(
                    galactic::local_hero_returns(session_->return_state().heroes, seat.player),
                    view_frames_.contains(seat.seat_id) ? view_frames_.at(seat.seat_id).hero_returns : frame_.hero_returns);
                view.invasion_offer = invasion_publications_[seat.player].publish(session_->latest_tactical_result(),
                    session_->latest_tactical_context(), *view.latest, seat.player,
                    session_->galaxy().native_invasion_available(), invasion_selection_revision_,
                    session_->latest_tactical_context() && session_->battle_summary_hold() == session_->latest_tactical_context()->id);
                at = players.emplace(seat.player, std::move(view)).first;
            }
            auto view = at->second;
            const auto previous = view_frames_.find(seat.seat_id);
            view.previous = previous == view_frames_.end() ? view.latest : previous->second.latest;
            next.emplace(seat.seat_id, std::move(view));
        }
        view_frames_ = std::move(next);
        multiplayer_arbitration_ = session_->galaxy().multiplayer();
    }
    // WAR-08/10/75: a story campaign's excluded planet or prevention unit leaves the prompt with Begin only. A presentation
    // fact: the recorded arbitration is untouched. A battle that cannot be fought here, or whose start was refused, keeps
    // Auto-Resolve, or the prompt would have no way out.
    void publish_auto_resolve_exclusion(const CampaignServiceConfiguration& services) {
        if (!frame_.pending_conflict || frame_.pending_conflict->land.active || !frame_.tactical_available || !services.retreat_policy
            || refused_choice_ == frame_.pending_conflict->conflict.id) return;
        const auto policy = services.retreat_policy(frame_.pending_conflict->conflict);
        // An unknown prevention scan (the flattened force list omits an outer container) does not take the button away.
        if (!policy || policy->multiplayer || !(policy->planet_excluded || policy->story_prevented.value_or(false))) return;
        const auto begin_only = [](std::shared_ptr<const campaign::PendingConflictView>& published) {
            if (!published) return;
            auto view = std::make_shared<campaign::PendingConflictView>(*published);
            view->arbitration.forced_tactical = true;
            if (view->alert) { view->alert->single_button = true; view->alert->resolve_admitted = false; }
            published = std::move(view);
        };
        begin_only(frame_.pending_conflict);
        for (auto& [seat, view] : view_frames_) { (void)seat; begin_only(view.pending_conflict); }
    }
    void publish_preparation(std::unique_lock<std::mutex>* publication_lock = nullptr) {
        if (!frame_.conflict) { loading_.clear(); prepared_battle_.reset(); prepared_conflict_ = 0; }
        if (!options_.services) return;
        const auto& services = *options_.services;
        frame_.retreat_policy.reset();
        if (frame_.conflict && services.retreat_policy) {
            frame_.retreat_policy = services.retreat_policy(*frame_.conflict);
            if (frame_.retreat_policy) frame_.retreat_policy->conflict = frame_.conflict->id;
        }
        // #14112: no land conflict can be fought, and its prompt offers no fight: there is no refusal to publish for it.
        const bool land = frame_.pending_conflict && frame_.pending_conflict->conflict.layer == campaign::BattleLayer::land;
        if (frame_.pending_conflict && services.tactical_capability) {
            const auto capability = services.tactical_capability(frame_.pending_conflict->conflict);
            frame_.tactical_available = bool(capability);
            if (!capability && !land) {
                frame_.tactical_refusal = capability.error().message;
                frame_.tactical_refusal_code = capability.error().code;
            }
        }
        publish_auto_resolve_exclusion(services);
        if (frame_.conflict && (services.presentation || services.loading_presentation)) {
            if (prepared_conflict_ != frame_.conflict->id) {
                const auto conflict = frame_.conflict;
                CampaignLoadingDescriptor descriptor;
                if (services.loading_descriptor && frame_.latest) descriptor = services.loading_descriptor(*conflict, *frame_.latest);
                else descriptor.kind = conflict->corruption_mission ? CampaignLoadingKind::corruption
                    : conflict->tutorial ? CampaignLoadingKind::tutorial
                    : !conflict->story_plot.empty() ? CampaignLoadingKind::story : CampaignLoadingKind::ordinary;
                // The owner fixes identity; a descriptor callback cannot redirect it.
                descriptor.conflict = conflict->id; descriptor.planet = conflict->planet; descriptor.layer = conflict->layer;
                descriptor.invader = conflict->invader; descriptor.defender = conflict->defender;
                descriptor.selected_map = conflict->map_identity;
                loading_.begin(std::move(descriptor));
                prepared_conflict_ = conflict->id; prepared_battle_.reset();
                frame_.battle_presentation.reset();
                published_.notify_all();
                // Keep owning session state locked, but allow read-only UI access
                // to the retained descriptor while platform preparation runs.
                if (publication_lock) publication_lock->unlock();
                const CampaignLoadingReporter report = [this, id = conflict->id, concurrent = publication_lock != nullptr](auto progress) {
                    std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
                    if (concurrent) lock.lock();
                    const auto view = loading_.view();
                    if (view && view->descriptor.conflict == id) loading_.report(progress);
                    published_.notify_all();
                };
                try {
                    auto prepared = services.loading_presentation ? services.loading_presentation(*conflict, report)
                        : services.presentation(*conflict);
                    if (publication_lock) publication_lock->lock();
                    if (prepared && prepared.value()) {
                        prepared_battle_ = std::move(prepared).value(); loading_.finish();
                    } else {
                        const auto error = prepared ? diagnostic(galactic::diagnostic_codes::invalid_setup,
                            "Campaign presentation provider returned no prepared content.") : prepared.error();
                        loading_.finish(error);
                        frame_.tactical_refusal = error.message; frame_.tactical_refusal_code = error.code;
                    }
                } catch (...) {
                    if (publication_lock && !publication_lock->owns_lock()) publication_lock->lock();
                    loading_.finish(diagnostic(galactic::diagnostic_codes::worker_failure,
                        "Campaign presentation preparation threw an exception."));
                    throw;
                }
            }
            frame_.battle_presentation = prepared_battle_;
        }
        if (frame_.pending_conflict && !land && !frame_.tactical_available && frame_.tactical_refusal.empty()) {
            frame_.tactical_refusal = "Tactical content is unavailable for this conflict.";
            frame_.tactical_refusal_code = galactic::diagnostic_codes::invalid_setup;
        }
    }

    ~Impl() { stop(); }
    void start() {
        disk_thread_ = std::thread([this] { disk_loop(); });
        thread_ = std::thread([this] { run(); });
    }
    void stop() {
        const std::lock_guard join_lock(join_mutex_);
        stop_locked();
    }
    void stop_locked() {
        // Once: the destructor's call after a stop() must not write the diagnostics again (it may run on another thread).
        if (stopped_) return;
        stopped_ = true;
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        published_.notify_all();
        if (thread_.joinable()) thread_.join();
        if (gc_profile_owned_) { release_gc_feed(); gc_profile_owned_ = false; }
        { const std::lock_guard lock(mutex_); disk_stopping_ = true; }
        disk_wake_.notify_all();
        if (disk_thread_.joinable()) disk_thread_.join();
        {
            const std::lock_guard lock(mutex_);
            for (auto& [token, outcome] : save_outcomes_) {
                (void)token;
                if (outcome.phase == LiveSavePhase::requested) {
                    outcome.phase = LiveSavePhase::failed;
                    outcome.diagnostic = diagnostic("EAWR-SAVE-0102", "Session stopped before save admission.");
                }
            }
        }
        published_.notify_all();
        // The simulation thread is gone: write out the rows it queued (the opt-in tick trace stays open for a later session
        // of this process, and nothing joins its writer at process exit; #7109).
        // A bounded wait: a stuck trace file never holds the session end.
        if (auto& trace = gc_profile::TickTrace::instance(); trace.active()) static_cast<void>(trace.flush());
        gc_profile::write_ai_stats_report_from_environment(); // diagnostics only: the AI counters of a live run (EAWR_PROFILE_GALACTIC_AI_REPORT)
    }

    void stop_for_retirement() {
        stop();
        const std::lock_guard state_lock(state_mutex_);
        if (session_) session_->settle_scripts();
    }

    core::Result<std::shared_ptr<const CampaignEndView>> consume_campaign_result(
        galactic::SeatId observer, bool dialog_active, bool movie_playing) {
        using Result = core::Result<std::shared_ptr<const CampaignEndView>>;
        // The presentation caller owns outer admission. Never self-join the
        // simulation thread or insert a guessed frame-service position.
        const std::lock_guard join_lock(join_mutex_);
        std::map<galactic::SeatId, std::shared_ptr<const CampaignEndView>> staged;
        if (thread_.get_id() == std::this_thread::get_id()) return Result::failure(diagnostic(
            galactic::diagnostic_codes::invalid_setup, "Campaign result requires its outer presentation owner."));
        {
            const std::lock_guard state_lock(state_mutex_);
            {
                const std::lock_guard lock(mutex_);
                if (const auto at = campaign_end_publications_.find(observer); at != campaign_end_publications_.end())
                    return Result::success(at->second);
                if (stopping_ || ended_ || !session_) return Result::failure(diagnostic(
                    galactic::diagnostic_codes::invalid_setup, "Campaign result has no live owner."));
            }
            const auto snapshot = session_->galaxy().snapshot();
            const auto seats = snapshot->seats();
            const auto local = std::find_if(seats.begin(), seats.end(), [observer](const auto& row) { return row.seat_id == observer; });
            if (local == seats.end() || !local->active || !local->player || local->kind != galactic::SeatKind::human)
                return Result::failure(diagnostic(galactic::diagnostic_codes::invalid_setup, "Campaign result observer is not an active human seat."));
            const auto monitor = session_->galaxy().victory();
            if (!monitor || session_->mode() != campaign::SessionMode::galaxy) return Result::success({});
            const auto result = galactic::campaign_result(*monitor, local->player, dialog_active, movie_playing, snapshot->multiplayer());
            if (!result) return Result::success({});
            const auto winner = std::find_if(monitor->context.players.begin(), monitor->context.players.end(),
                [&](const auto& row) { return row.player == result->condition.player; });
            const auto make_view = [&](galactic::PlayerId player) {
                CampaignEndView view;
                view.condition = result->condition; view.local_player = player;
                view.local_won = view.condition.player == player;
                view.cheated = session_->debug_used().used();
                view.cheats_allowed = save_detail::host_allowed_cheats(session_->galaxy().setup());
                if (winner != monitor->context.players.end()) view.winner_faction = winner->faction;
                view.route = snapshot->multiplayer() ? CampaignEndRoute::multiplayer_quit : CampaignEndRoute::score;
                view.ending_mode = snapshot->multiplayer() ? CampaignEndingMode::other_multiplayer : CampaignEndingMode::solo;
                if (options_.services && snapshot->multiplayer()
                    && options_.services->ending_mode == CampaignEndingMode::lan) view.ending_mode = CampaignEndingMode::lan;
                return view;
            };
            if (result->route == galactic::CampaignResultRoute::multiplayer_quit) {
                // WGS-177: deduplicate this local intent, independent of winner.
                auto view = std::make_shared<const CampaignEndView>(make_view(local->player));
                const std::lock_guard lock(mutex_);
                for (const auto& seat : seats) if (seat.active && seat.kind == galactic::SeatKind::human && seat.player == local->player)
                    campaign_end_publications_.emplace(seat.seat_id, view);
                if (snapshot->observer() && snapshot->observer()->solo_reference_human == local->player) default_end_ = view;
                return Result::success(std::move(view));
            }
            // WGP-111: bounded local-player copies occur once at the end boundary,
            // never during ordinary frames. Co-op seats share the same local copy.
            std::map<galactic::PlayerId, std::shared_ptr<const CampaignEndView>> players;
            for (const auto& seat : seats) {
                if (!seat.active || !seat.player || seat.kind != galactic::SeatKind::human) continue;
                auto at = players.find(seat.player);
                if (at == players.end()) {
                    auto view = make_view(seat.player);
                    if (options_.services && options_.services->campaign_end_inputs) {
                        auto local_result = *result; local_result.local_won = view.local_won;
                        auto inputs = options_.services->campaign_end_inputs(*session_, local_result, seat.player);
                        if (!inputs) return Result::failure(inputs.error());
                        view.inputs = std::move(inputs).value();
                        view.provider_seam = view.inputs->scoring_seam;
                    } else view.provider_seam = "campaign scoring controls and authored faction/movie inputs are unbound";
                    at = players.emplace(seat.player, std::make_shared<const CampaignEndView>(std::move(view))).first;
                }
                staged.emplace(seat.seat_id, at->second);
            }
            ended_record_ = session_->record();
            { const std::lock_guard lock(mutex_); stopping_ = true; }
        }
        // WGS-176: finish admitted disk work and join all workers before releasing
        // AI/script ownership. End admission itself requests no autosave.
        stop_locked();
        {
            const std::lock_guard state_lock(state_mutex_);
            owner_.emplace<std::monostate>(); session_ = nullptr;
            options_.services.reset(); options_.command_source = {}; options_.entries.clear();
            const std::lock_guard lock(mutex_);
            battle_source_ = {}; battle_paused_source_ = {}; battle_paused_done_ = {};
            active_conflict_.reset(); prepared_battle_.reset();
            battle_sound_calls_.clear(); battle_sound_drops_ = 0;
            order_inbox_.clear(); command_inbox_.clear();
            frame_.conflict.reset(); frame_.battle.reset(); frame_.battle_presentation.reset();
            frame_.pending_conflict.reset(); frame_.invasion_offer.reset();
            campaign_end_publications_ = std::move(staged);
            const auto default_player = frame_.latest->observer() ? frame_.latest->observer()->solo_reference_human : 0;
            for (const auto& [seat, view] : campaign_end_publications_) {
                (void)seat; if (view->local_player == default_player) { default_end_ = view; break; }
            }
        }
        published_.notify_all();
        return Result::success(campaign_end_publications_.at(observer));
    }

    // Observer only: the disk phase of the agreed save's log line (#8828). The write itself is unchanged.
    static void finish_write_times(const std::shared_ptr<SaveWriteTimes>& times, const Clock::time_point from,
        const core::Diagnostic* failure = nullptr) {
        if (!times) return;
        if (failure) times->failure = failure->code + ": " + failure->message;
        times->disk_us.store(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            Clock::now() - from).count()), std::memory_order_relaxed);
        times->done.store(true, std::memory_order_release);
    }
    // Caller holds mutex_. The names belong to the campaign that was captured, also when a campaign switch follows.
    void queue_disk_save(const std::uint64_t token, LiveSaveRequest request, checkpoint::Checkpoint snapshot,
        std::shared_ptr<SaveWriteTimes> times = {}) {
        disk_saves_.push_back({token, std::move(request), std::move(snapshot), std::move(times),
            options_.services ? options_.services->save_names : nullptr});
        disk_wake_.notify_one();
    }
    void write_disk_save(auto& job) {
        const auto disk_from = Clock::now();
        try {
            const auto publisher = std::this_thread::get_id();
            // The highest section ids, so they go last. Made here: the first save's hashing never holds the simulation.
            if (job.names) for (const auto& section : {job.names->section(), job.names->script_texts()})
                if (section) job.snapshot.sections.push_back(*section);
            const auto bytes = checkpoint::write_save_file(job.snapshot);
            const auto written = bytes ? save_detail::write(options_.saves.directory, job.request.name, bytes.value(), job.request.overwrite)
                                       : core::Result<void>::failure(bytes.error());
            finish_write_times(job.times, disk_from, written ? nullptr : &written.error());
            const std::lock_guard lock(mutex_);
            if (!job.token) { if (!written) rejected_.push_back(written.error()); return; } // #8806: a copy nobody waits for
            auto& outcome = save_outcomes_.at(job.token);
            outcome.published_off_capture_thread = written && publisher != job.capture_thread;
            outcome.phase = written ? LiveSavePhase::completed : LiveSavePhase::failed;
            if (!written) outcome.diagnostic = written.error();
        } catch (const std::exception& error) {
            auto failure = diagnostic("EAWR-SAVE-0101", error.what());
            // The write may have settled the line already: a reader can hold the times from then on.
            if (job.times && !job.times->done.load(std::memory_order_acquire)) finish_write_times(job.times, disk_from, &failure);
            const std::lock_guard lock(mutex_);
            if (!job.token) { rejected_.push_back(std::move(failure)); return; }
            auto& outcome = save_outcomes_.at(job.token); outcome.phase = LiveSavePhase::failed;
            outcome.diagnostic = std::move(failure);
        }
        published_.notify_all();
    }

    void publish_galactic_events(core::Result<campaign::GameTick>& stepped) {
        // Session controls can replace the published snapshot
        // during a child while the galaxy's tick stays frozen.
        if (stepped.value().galaxy != frame_.latest) {
            std::size_t event_index{}, feedback_index{};
            const auto publish_feedback = [&](bool recover_approaches = false) {
                while (feedback_index < pending_feedback_.size()
                    && (recover_approaches || pending_feedback_[feedback_index].preceding_events <= event_index)) {
                    LiveGalacticEvent published{};
                    const auto notice = pending_feedback_[feedback_index++];
                    if (notice.kind == galactic::GalacticFeedbackNotice::Kind::enemy_approaching) {
                        const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                            Clock::now().time_since_epoch()).count());
                        if (!approach_throttle_.admit(notice.player, now)) continue;
                    } else if (recover_approaches) continue;
                    published.cursor = ++galactic_cursor_;
                    published.feedback = notice;
                    galactic_events_.push_back(std::move(published));
                    if (galactic_events_.size() > 4096) galactic_events_.pop_front();
                }
            };
            // #9965: a battle freezes the galaxy snapshot's event list, and a held order of a seat that stays out (#9283) builds
            // its replacement snapshot from every earlier event plus its own. The events the previous snapshot already published
            // lead the new list unchanged: they are not published again, or each later order replays the earlier orders' cues.
            std::size_t already_published{};
            if (frame_.latest) {
                const auto before = frame_.latest->events();
                const auto now = stepped.value().galaxy->events();
                const auto limit = std::min(before.size(), now.size());
                while (already_published < limit && before[already_published] == now[already_published]) ++already_published;
            }
            for (const auto& event : stepped.value().galaxy->events()) {
                publish_feedback();
                if (event_index < already_published) { ++event_index; continue; }
                LiveGalacticEvent published{++galactic_cursor_, event, std::nullopt};
                if (event.kind == galactic::GalacticEventKind::conflict_pending) {
                    const auto alert = stepped.value().pending_alerts.find(event.subject);
                    if (alert != stepped.value().pending_alerts.end())
                        published.pending_alert = LiveGalacticEvent::PendingAlert{
                            alert->second.invader, alert->second.defender, alert->second.land};
                }
                if (event.kind == galactic::GalacticEventKind::planet_combat_begin)
                    if (const auto found = stepped.value().land_invasions.find(event.value); found != stepped.value().land_invasions.end())
                        published.land_invader = found->second;
                if (event.kind == galactic::GalacticEventKind::planet_owner_changed) {
                    if (const auto* control = stepped.value().galaxy->control()) {
                        const auto owner = std::find_if(control->players.begin(), control->players.end(),
                            [&](const auto& player) { return player.player == event.value; });
                        published.new_owner_playable = owner != control->players.end() && owner->playable;
                    }
                    if (const auto found = published_owners_.find(event.subject); found != published_owners_.end()) {
                        published.previous_owner = found->second;
                        found->second = static_cast<galactic::PlayerId>(event.value);
                    }
                }
                galactic_events_.push_back(std::move(published));
                // A presentation resource bound, not a gameplay limit.
                if (galactic_events_.size() > 4096) galactic_events_.pop_front();
                ++event_index;
            }
            publish_feedback();
            // WGM-89: the conflict tail can remove a landing or carried orbit
            // request when its fleet departs. Recover WGUI-114/122 warnings
            // staged beyond the shortened event list without replaying other cues.
            if (feedback_index < pending_feedback_.size()) publish_feedback(true);
            pending_feedback_.clear();
        }
    }

    // #5857: the components the story's click events name, kept for the HUD (a click is raised only for these). The set
    // changes only on a Lua Event_Param edit, so the engine's revision tells when to rebuild it. Caller holds mutex_.
    void refresh_click_listeners() {
        tray_refresh_epoch_.store(session_ && session_->wants_tray_refresh() ? session_starts_ : 0, std::memory_order_relaxed);
        const auto* engine = session_ ? session_->story_engine() : nullptr;
        const auto revision = engine ? engine->click_listener_revision() : 0;
        if (click_listeners_ && revision == click_revision_) return;
        click_revision_ = revision;
        click_listeners_ = std::make_shared<const std::vector<std::string>>(engine ? engine->click_listeners() : std::vector<std::string>{});
    }
    // WST-56/68: the events' extra dialog lines, copied only after a Lua edit changed them. Caller holds mutex_.
    void refresh_story_extra_texts() {
        const auto* engine = session_ ? session_->story_engine() : nullptr;
        const auto revision = engine ? engine->extra_text_revision() : 0;
        if (story_extra_texts_ && revision == story_extra_text_revision_) return;
        story_extra_text_revision_ = revision;
        story_extra_texts_ = engine ? engine->extra_texts() : std::vector<sim::galactic::story::ExtraText>{};
    }
    // WST-108..110: the story's speech lines for the presentation, which plays them and reports each one finished
    // (StorySpeechDone). Caller holds mutex_.
    void refresh_story_speech() {
        // WST-121: the running story battle's own queue, published beside the galactic one with the battle it belongs to.
        const auto* battle = session_ ? session_->battle_story_speech() : nullptr;
        const auto* conflict = session_ ? session_->conflict() : nullptr;
        const auto* plots = battle ? session_->battle_story_engine() : nullptr;
        const auto clicks = plots ? plots->click_listener_revision() : 0;
        if (!battle || !conflict) battle_story_speech_.reset();
        else if (!battle_story_speech_ || battle_story_speech_->conflict != conflict->id || battle_story_speech_->queue != *battle
            || battle_story_speech_->click_revision != clicks)
            battle_story_speech_ = std::make_shared<const LiveBattleStorySpeech>(LiveBattleStorySpeech{conflict->id, *battle,
                plots ? plots->click_listeners() : std::vector<std::string>{}, clicks});
        // WST-123: the land mission waiting for its Begin.
        const auto* land = session_ ? session_->pending_land_mission() : nullptr;
        if (!land) pending_land_mission_.reset();
        else if (!pending_land_mission_ || *pending_land_mission_ != *land)
            pending_land_mission_ = std::make_shared<const campaign::PendingLandMission>(*land);
        const auto* engine = session_ ? session_->story_engine() : nullptr;
        if (!engine) { story_speech_.reset(); return; }
        if (!story_speech_ || *story_speech_ != engine->speech())
            story_speech_ = std::make_shared<const sim::galactic::story::SpeechQueue>(engine->speech());
    }

    // WST-73: the story waits for its full-screen movie's end. A host that plays movies reports it (story_movie_finished). One that
    // plays none, a movie without a name and the movie of a loaded game end at once: the report goes into the next step, on this
    // thread, so a run without a viewer gives the same orders at the same ticks every time. Caller holds mutex_.
    void settle_story_movie() {
        const auto* engine = session_ ? session_->story_engine() : nullptr;
        story_movie_ = engine ? engine->movie() : 0;
        if (story_movie_reported_ != story_movie_) story_movie_reported_ = 0; // the reported end arrived
        if (!story_feed_.plays(story_movie_)) report_story_movie();
    }
    // One report per movie, by the first human seat: the end has no owner. Caller holds mutex_.
    void report_story_movie() {
        if (story_movie_ == 0 || story_movie_ == story_movie_reported_ || !frame_.latest) return;
        for (const auto& seat : frame_.latest->seats()) {
            if (seat.kind != galactic::SeatKind::human || !seat.active) continue;
            story_movie_reported_ = story_movie_;
            order_inbox_.push_back(LiveGameOrder{seat.seat_id, galactic::StoryMovieDone{story_movie_}, {}});
            return;
        }
    }

    void publish_story_notices(core::Result<campaign::GameTick>& stepped, const galactic::PlayerId observer) {
        refresh_click_listeners();
        refresh_story_extra_texts();
        refresh_story_speech();
        for (auto& attach : stepped.value().particle_attaches) {
            particle_feed_.emplace_back(++particle_cursor_, std::move(attach));
            if (particle_feed_.size() > particle_retention) particle_feed_.pop_front(); // a presentation bound
        }
        // WST-58: unhashed holocron goal requests; the feed also keeps each owner's objective state for a reader that falls behind.
        // WST-124: a seat with a battle player leaves the galaxy for the battle. One that stays out or only watches does not.
        std::set<sim::galactic::story::Player> in_battle;
        if (const auto* conflict = session_ ? session_->conflict() : nullptr)
            for (const auto& bound : conflict->seats) {
                if (bound.player == 0) continue;
                for (const auto& seat : frame_.latest->seats())
                    if (seat.seat_id == bound.seat && seat.active && seat.kind == galactic::SeatKind::human) in_battle.insert(seat.player);
            }
        story_feed_.publish(stepped.value().story_presentation, [this](sim::galactic::story::Player owner) {
            return session_ ? session_->story_goals(owner) : nullptr;
        }, LiveStoryFeed::Clock::now(), in_battle);
        settle_story_movie();
        story_pause_.step(session_->galaxy().clock().pause_depth,
            session_->pending_conflict() || session_->conflict() || session_->battle_summary_hold() != 0, stepped.value().story_triggers);
        frame_.story_pause_levels = story_pause_.levels();
        story_notice_publications_.clear();
        frame_.story_notices.reset();
        if (!stepped.value().story_notices.empty()) {
            std::map<galactic::PlayerId, std::shared_ptr<const std::vector<campaign::GameStoryNotice>>> by_player;
            for (const auto& seat : frame_.latest->seats()) {
                if (!seat.active || seat.kind != galactic::SeatKind::human || !seat.player) continue;
                auto at = by_player.find(seat.player);
                if (at == by_player.end()) {
                    auto notices = stepped.value().observer_story_notices(seat.player);
                    if (notices.empty()) continue;
                    at = by_player.emplace(seat.player,
                        std::make_shared<const std::vector<campaign::GameStoryNotice>>(std::move(notices))).first;
                }
                story_notice_publications_.emplace(seat.seat_id, at->second);
                if (seat.player == observer) frame_.story_notices = at->second;
            }
        }
    }

    void publish_battle_frame(core::Result<campaign::GameTick>& stepped) {
        if (!session_->conflict()) battle_sound_calls_.clear();
        if (const auto* conflict = session_->conflict()) {
            if (!active_conflict_ || active_conflict_->id != conflict->id) {
                active_conflict_ = std::make_shared<const campaign::ConflictRecord>(*conflict);
                battle_frame_ = {};
                battle_snapshots_.clear();
                battle_hashes_.clear();
                battle_events_ = LiveEventLog{LiveEventLog::Bounds{}};
                battle_sub_object_hides_.clear();
                battle_sound_calls_.clear();
                battle_sound_drops_ = 0;
                battle_script_presentation_ = {};
                battle_goals_.reset();
                battle_fog_.clear();
                ready_conflict_ = 0;
                battle_paused_ = true;
                battle_source_ = {}; battle_paused_source_ = {}; battle_paused_done_ = {};
                battle_execution_observers_.clear();
                battle_pause_requests_.clear();
                battle_base_types_.clear();
            }
            else if (active_conflict_->seats != conflict->seats || active_conflict_->tactical.controllers != conflict->tactical.controllers) {
                // D11: a join decided at the countdown's end changes the effective seat mapping and the controller roster of
                // the running conflict; the published copy follows (the heavy per-battle state above is kept).
                active_conflict_ = std::make_shared<const campaign::ConflictRecord>(*conflict);
            }
            frame_.conflict = active_conflict_;
            publish_battle_join();
            if (options_.step_driver) {
                battle_paused_ = session_->child_paused();
                // A request ends when the agreed state equals it, a refusal of its seat is published (below), or one
                // answer window of session ticks has passed: a refused or dropped request must never leave the seat's
                // press ignored until another seat flips the agreed state (#7973).
                const auto answered_by = stepped.value().completed_tick;
                std::erase_if(battle_pause_requests_, [&](const auto& row) {
                    return row.second.paused == battle_paused_ || answered_by >= row.second.since + pause_request_release_ticks;
                });
                const auto raw_rate = session_->galaxy().clock().tactical_speed.raw() * sim::tactical::logical_frames_per_second;
                battle_rate_ = std::max(1U, static_cast<std::uint32_t>(
                    (raw_rate + sim::math::Fixed::scale / 2) / sim::math::Fixed::scale));
            }
        }
        if (frame_.battle) {
            const auto snapshot = frame_.battle;
            // Paused lockstep session ticks republish the same child snapshot. Its events and history belong
            // to a child tick once, so a pause must not replay effects or fill the tactical history with duplicates.
            if (options_.step_driver && battle_frame_.latest
                && battle_frame_.latest->completed_tick() == snapshot->completed_tick()) return;
            battle_frame_ = {battle_frame_.latest ? battle_frame_.latest : snapshot, snapshot, Clock::now()};
            battle_snapshots_.push_back(snapshot);
            if (battle_snapshots_.size() > 64) battle_snapshots_.pop_front();
            battle_events_.record(*snapshot, stepped.value().asteroid_impacts, battle_base_types_, stepped.value().damage_changes,
                stepped.value().land_notices, stepped.value().duel_wins);
            publish_battle_presentation(stepped.value().battle_presentation, snapshot->completed_tick());
            if (session_->conflict()) {
                for (auto& call : script_presentation::calls(stepped.value().battle_presentation, snapshot->completed_tick())) {
                    if (!is_script_audio_call(call.name)) continue;
                    constexpr std::size_t capacity = 256;
                    // A full queue gives up an object sound before a music or switch call (the live session does the same).
                    if (battle_sound_calls_.size() == capacity) {
                        const auto sound = std::find_if(battle_sound_calls_.begin(), battle_sound_calls_.end(),
                            [](const auto& pending) { return pending.name == "Play_SFX_Event"; });
                        battle_sound_calls_.erase(sound != battle_sound_calls_.end() ? sound : battle_sound_calls_.begin());
                        ++battle_sound_drops_;
                    }
                    battle_sound_calls_.push_back(std::move(call));
                }
            }
            for (const auto& command : stepped.value().battle_presentation) {
                const bool sub_object = command.verb == script::foc::verb_hide_sub_object;
                if ((!sub_object && command.verb != script::foc::verb_hide_sound)
                    || command.arguments.size() != (sub_object ? 3U : 2U)) continue;
                const auto* object = std::get_if<script::authoritative::Handle>(&command.arguments[0].data);
                const auto* hidden = std::get_if<bool>(&command.arguments[1].data);
                const auto* name = sub_object ? std::get_if<std::string>(&command.arguments[2].data) : nullptr;
                if (object && hidden && (!sub_object || name))
                    battle_sub_object_hides_.add({object->id, *hidden, name ? *name : std::string{}, sub_object});
            }
            if (const auto* world = session_->battle()) {
                if (const auto* cells = world->fog_cells()) {
                    for (std::size_t player = 0; player < world->players().size(); ++player) {
                        const auto owner = world->players()[player].player_id;
                        battle_fog_[owner].push_back(std::make_shared<const LiveFog>(LiveFog{
                            snapshot->completed_tick(), cells->rules(), owner, cells->presented_rows(player),
                            cells->fully_revealed(owner)}));
                        if (battle_fog_[owner].size() > 64) battle_fog_[owner].pop_front();
                    }
                }
            }
            if (snapshot->completed_tick() != 0) battle_hashes_.push_back(stepped.value().battle_state_hash);
        }
    }

    // #8058: write-only diagnostics of one completed parent step, to the feed's rings. Called under the publication lock
    // but wait-free: nothing here allocates once the ids are interned, and nothing reads simulation state.
    void publish_diag(const campaign::GameTick& tick, const double total_ms, const double source_ms, const double step_ms) {
        namespace pd = core::perf_diag;
        diag_tick_ = tick.completed_tick;
        if (!diag_ids_.ready) {
            diag_ids_.source = feed_.intern_static("command-source");
            diag_ids_.step = feed_.intern_static("session-step");
            for (std::size_t i = 0; i < gc_profile::names.size(); ++i) diag_ids_.gc[i] = feed_.intern_static(gc_profile::names[i]);
            diag_ids_.ready = true;
        }
        std::uint16_t phases = 2;
        feed_.push_phase(tick.completed_tick, diag_ids_.source, source_ms);
        feed_.push_phase(tick.completed_tick, diag_ids_.step, step_ms);
        if (feed_.fine()) {
            // One instrument, two consumers: the same gc_profile counters EAWR_GC_TICK_TRACE reads, as per-tick deltas.
            if (!gc_profile_owned_) {
                acquire_gc_feed();
                gc_profile_owned_ = true;
                gc_previous_ = gc_profile::snapshot();
                gc_previous_valid_ = true;
            } else {
                const auto current = gc_profile::snapshot();
                if (gc_previous_valid_) {
                    const auto delta = gc_profile::difference(gc_previous_, current);
                    constexpr auto wall_end = static_cast<std::size_t>(gc_profile::Phase::perception); // the rest is summed CPU
                    for (std::size_t i = 0; i < wall_end; ++i) {
                        if (delta[i].calls == 0) continue;
                        feed_.push_phase(tick.completed_tick, diag_ids_.gc[i], static_cast<double>(delta[i].exclusive_ns) / 1.0e6);
                        ++phases;
                    }
                }
                gc_previous_ = current;
                gc_previous_valid_ = true;
            }
        } else {
            if (gc_profile_owned_) { release_gc_feed(); gc_profile_owned_ = false; }
            gc_previous_valid_ = false;
        }
        pd::TickRecord record;
        record.tick = tick.completed_tick;
        record.wall_us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            Clock::now().time_since_epoch()).count());
        record.total_ms = static_cast<float>(total_ms);
        record.pacing_lag_ms = static_cast<float>(pace_lag_ms_);
        record.cpu_ratio = pd::thread_cpu_ratio(cpu_start_, pd::thread_cpu_now());
        record.interval_ms = 0.0F;
        const bool in_battle = tick.mode == campaign::SessionMode::battle;
        record.flags = static_cast<std::uint16_t>((clock_reset_ ? pd::TickFlags::clock_reset : 0)
            | (in_battle ? pd::TickFlags::battle : 0));
        record.phase_count = phases;
        feed_.push_tick(record);
        // Derived markers: what the tick already returned.
        if (tick.galaxy_work.fiscal_cycles > 0) feed_.mark(pd::MarkerKind::galactic_day, tick.completed_tick);
        if (in_battle != diag_in_battle_) {
            feed_.mark(in_battle ? pd::MarkerKind::battle_start : pd::MarkerKind::battle_end, tick.completed_tick);
            diag_in_battle_ = in_battle;
        }
    }

    void publish_completed_tick(core::Result<campaign::GameTick>& stepped, const Clock::time_point step_started,
        const Clock::time_point source_done, const Clock::time_point step_done,
        const std::vector<LiveGameOrder>& orders, const std::vector<galactic::GameCommand>& commands,
        std::vector<LiveBattleChoiceResponse>& choice_responses, std::unique_lock<std::mutex>& lock,
        const StagedViews& staged_views) {
        const gc_profile::Scope publish_scope(gc_profile::Phase::tick_publish); // lands in the next traced row
        {
            const auto ms = [](const Clock::time_point from, const Clock::time_point to) {
                return std::chrono::duration<double, std::milli>(to - from).count();
            };
            LiveTickCost cost = next_tick_cost(costs_, tick_cost_history);
            cost.tick = stepped.value().completed_tick;
            cost.total_ms = ms(step_started, step_done);
            cost.phases.push_back({"command-source", ms(step_started, source_done)});
            cost.phases.push_back({"session-step", ms(source_done, step_done)});
            // #6933: the opt-in per-tick series (EAWR_GC_TICK_TRACE); one bool test when off.
            if (auto& trace = gc_profile::TickTrace::instance(); trace.active())
                trace.record(cost.tick, cost.total_ms, cost.phases[0].ms, cost.phases[1].ms);
            if (feed_.enabled()) publish_diag(stepped.value(), cost.total_ms, cost.phases[0].ms, cost.phases[1].ms);
            else if (gc_profile_owned_) { release_gc_feed(); gc_profile_owned_ = false; }
            costs_.push_back(std::move(cost));
        }
        // Stage new diagnostics after the deterministic owner commit. Normal
        // ticks read only the cached count; the presentation caller owns sink I/O.
        const auto note_count = session_->galaxy().load_note_count();
        if (options_.load_note_sink && note_count != published_load_note_count_) {
            for (auto note : session_->galaxy().load_notes()) {
                if (staged_load_note_keys_.emplace(note.code, note.object).second)
                    pending_load_notes_.push_back(std::move(note));
            }
            published_load_note_count_ = note_count;
        }
        // #14030: what the modern auto-resolve reports once a switch during play has prepared its profiles. Not through
        // the galaxy's notes, which keep one runtime note per code and object.
        for (auto& note : session_->take_late_auto_resolver_notes())
            if (options_.load_note_sink) pending_load_notes_.push_back(std::move(note));
        if (session_->debug_used().used()) debug_used_.store(true, std::memory_order_relaxed);
        {
            const gc_profile::Scope capture_scope(gc_profile::Phase::pub_capture_saves); // #9742: diagnostic counters only
            capture_saves(stepped.value(), orders, commands);
        }
        hashes_.push_back(std::move(stepped.value().state_hash));
        if (options_.tick_hash_history != 0 && hashes_.size() > options_.tick_hash_history) hashes_.pop_front();
        const auto previous_result = frame_.result;
        const auto previous_result_context = frame_.result_conflict;
        const auto previous_hero_returns = frame_.hero_returns;
        publish_galactic_events(stepped);
        for (const auto& response : stepped.value().invasion_accept_responses) {
            // The command already ran at its tick on the agreed state; this only publishes its outcome.
            ++invasion_selection_revision_; // a partial refusal can also consume a fleet selection
            if (!response.refusal.empty()) {
                // Lockstep publishes the matching GameTick diagnostic once through its agreed step.
                if (!options_.step_driver)
                    rejected_.push_back(diagnostic(galactic::diagnostic_codes::invalid_command, response.refusal));
            }
            else if (response.summary_closed) { summary_closed_ = response.conflict; summary_closed_seat_ = response.seat; }
        }
        frame_ = {frame_.latest, stepped.value().galaxy, Clock::now(), 0, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, false, {}, {}, {}, {}};
        frame_.session_tick = stepped.value().completed_tick;
        HeroReturns solo_returns;
        if (frame_.latest->observer() && frame_.latest->observer()->solo_reference_human)
            for (const auto& row : stepped.value().hero_returns)
                if (row.owner == frame_.latest->observer()->solo_reference_human) solo_returns.push_back(row);
        frame_.hero_returns = hero_return_publication(std::move(solo_returns), previous_hero_returns);
        if (stepped.value().campaign_switch) // WST-95: sticky until the host settles it
            campaign_switch_pub_ = std::make_shared<const campaign::CampaignSwitchRequest>(*stepped.value().campaign_switch);
        frame_.campaign_switch = campaign_switch_pub_;
        frame_.summary_hold = session_->battle_summary_hold();
        frame_.summary_closed = summary_closed_; frame_.summary_closed_seat = summary_closed_seat_;
        // Presentation may be slower than the real-time parent pacer.
        frame_.result = stepped.value().result ? stepped.value().result : previous_result;
        frame_.result_conflict = previous_result_context;
        if (stepped.value().result) {
            ++invasion_selection_revision_;
            frame_.result_conflict.reset();
            if (const auto* context = session_->latest_tactical_context(); context && context->id == stepped.value().result->conflict)
                frame_.result_conflict = std::make_shared<const campaign::ConflictRecord>(*context);
        }
        frame_.battle = stepped.value().battle;
        const auto observer = frame_.latest->observer() ? frame_.latest->observer()->solo_reference_human : 0;
        publish_story_notices(stepped, observer);
        frame_.invasion_offer = invasion_publication_.publish(session_->latest_tactical_result(),
            session_->latest_tactical_context(), *frame_.latest, observer,
            session_->galaxy().native_invasion_available(), invasion_selection_revision_,
            session_->latest_tactical_context() && session_->battle_summary_hold() == session_->latest_tactical_context()->id);
        if (frame_.result) frame_.result->invasion_offers.clear();
        frame_.battle_lifetime = session_->battle_lifetime();
        if (const auto progress = session_->auto_resolve_progress())
            publish_progress(frame_, *progress);
        const auto outcome = session_->latest_auto_resolve_outcome();
        if (outcome != published_outcome_) {
            published_outcome_ = outcome;
            published_outcome_view_ = outcome ? outcome_view(*outcome) : nullptr;
        }
        frame_.auto_resolve_outcome = published_outcome_view_;
        for (const auto& response : stepped.value().battle_choice_responses) {
            choice_responses.push_back({response.conflict, 0, response.seat, response.refusal, response.refusal_key});
            if (!response.refusal.empty()) refused_choice_ = response.conflict;
        }
        frame_.auto_resolve_selection = session_->auto_resolve_selection();
        if (auto pending = session_->pending_conflict_view())
            frame_.pending_conflict = std::make_shared<const campaign::PendingConflictView>(std::move(*pending));
        {
            const gc_profile::Scope views_scope(gc_profile::Phase::pub_views);
            publish_view_frames(&staged_views);
        }
        {
            const gc_profile::Scope battle_scope(gc_profile::Phase::pub_battle_frame);
            publish_battle_frame(stepped);
        }
        const gc_profile::Scope preparation_scope(gc_profile::Phase::pub_preparation);
        publish_preparation(&lock);
    }

    void submit_pending_input(const std::uint64_t tick, const std::vector<galactic::GameCommand>& due_commands,
        const std::vector<std::size_t>& command_order, std::vector<LiveGameOrder>& due_orders,
        const auto& reject, bool& accepted) {
        for (const auto index : command_order) {
            const auto& command = due_commands[index];
            if (auto submitted = session_->submit(command); !submitted) reject(command.key.seat, command.payload, submitted.error());
            else {
                sequences_[command.key.seat] = std::max(sequences_[command.key.seat], command.key.sequence);
                accepted = true;
            }
        }
        for (auto& order : due_orders) {
            auto& sequence = sequences_[order.seat];
            if (sequence == std::numeric_limits<std::uint64_t>::max()) {
                reject(order.seat, order.payload, diagnostic(galactic::diagnostic_codes::resource_limit,
                    "live game seat sequence exhausted"));
            } else {
                const galactic::GameCommand command{{order.tick.value_or(tick), order.seat, sequence + 1}, std::move(order.payload)};
                if (auto submitted = session_->submit(command, order.forecast); !submitted) reject(command.key.seat, command.payload, submitted.error());
                else { ++sequence; accepted = true; }
            }
        }
    }

    bool publish_input_outcomes(const std::vector<core::Diagnostic>& rejected,
        const std::vector<LiveBattleChoiceResponse>& choice_responses) {
        {
            const std::lock_guard lock(mutex_);
            rejected_.insert(rejected_.end(), rejected.begin(), rejected.end());
            for (auto response : choice_responses) {
                response.revision = ++choice_response_revision_;
                choice_responses_[response.seat] = std::move(response);
            }
            frame_.battle_choice_responses.clear();
            for (const auto& [seat, response] : choice_responses_) {
                (void)seat;
                frame_.battle_choice_responses.push_back(response);
            }
            if (failure_) {
                for (auto& [token, outcome] : save_outcomes_) {
                    (void)token;
                    if (outcome.phase == LiveSavePhase::requested) {
                        outcome.phase = LiveSavePhase::failed; outcome.diagnostic = failure_;
                    }
                }
                published_.notify_all();
                return false;
            }
        }
        return true;
    }

    void advance_schedule(const bool accepted, const bool paced, const auto& clock,
        const std::uint32_t battle_rate, LivePaceSchedule& schedule) {
        // Pace on a fixed-rate schedule so neither wake-up latency nor simulation work adds to every
        // interval; a backlog beyond max_catch_up is dropped. Resume and speed commands start a
        // fresh interval; pacing remains outside deterministic state (ADR-013).
        if (accepted || paced) {
            const auto after = session_->galaxy().clock();
            const bool changed = after.pause_depth != clock.pause_depth || after.strategic_speed != clock.strategic_speed;
            // A paused galaxy steps at the normal frame rate whatever speed is set for the resume, as lockstep does.
            const auto interval = session_->mode() == campaign::SessionMode::battle ? LiveSession::tick_interval(battle_rate)
                : tick_interval(after.pause_depth != 0 ? sim::math::Fixed::from_raw(sim::math::Fixed::scale) : after.strategic_speed);
            if (changed && feed_.enabled()) {
                if (after.pause_depth != clock.pause_depth)
                    feed_.mark(after.pause_depth != 0 ? core::perf_diag::MarkerKind::pause : core::perf_diag::MarkerKind::resume, diag_tick_);
                if (after.strategic_speed != clock.strategic_speed)
                    feed_.mark(core::perf_diag::MarkerKind::speed, diag_tick_, static_cast<std::int32_t>(after.strategic_speed.trunc_to_integer()));
            }
            if (changed || interval != schedule.interval()) schedule.rebase(Clock::now(), interval);
            else schedule.stepped();
        }
    }

    // #10201 (TP-03a): the simulation thread, parked on a locally paused solo battle: the local player's reinforcement call-ins
    // run in the paused frame, between two session ticks (GameSession::service_paused_battle). Each runs as a command of the
    // session tick that has not run (keyed to it, flagged `paused`, recorded), so the galactic replay runs it at the same point.
    // A call-in the paused frame cannot take goes back to the viewer's scheduler and runs with the next tick, as before.
    void service_paused_battle(const std::uint64_t tick) {
        const std::lock_guard source_lock(source_mutex_);
        std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t)> source;
        std::function<void(std::vector<sim::tactical::PlayerCommand>, std::vector<sim::tactical::PlayerCommand>)> done;
        galactic::SeatId seat{};
        std::uint64_t child_tick{};
        {
            const std::lock_guard lock(mutex_);
            if (stopping_ || !battle_paused_ || !battle_paused_source_ || !battle_frame_.latest
                || battle_frame_.latest->outcome()) return;
            source = battle_paused_source_; done = battle_paused_done_; seat = battle_seat_;
            child_tick = battle_frame_.latest->completed_tick();
        }
        auto sourced = source(child_tick);
        if (sourced.empty()) return;
        std::vector<sim::tactical::PlayerCommand> ran, declined;
        std::vector<core::Diagnostic> refused;
        {
            const std::lock_guard state_lock(state_mutex_);
            if (!session_ || session_->mode() != campaign::SessionMode::battle || !session_->conflict() || !session_->battle()
                || session_->completed_tick() != tick) {
                declined = std::move(sourced);
            } else {
                for (auto& command : sourced) {
                    auto payload = tactical_payload(*session_->conflict(), command, seat);
                    if (!payload) { refused.push_back(payload.error()); continue; }
                    payload.value().paused = true;
                    auto& sequence = sequences_[seat];
                    const galactic::GameCommand game{{tick, seat, sequence + 1}, std::move(payload).value()};
                    auto serviced = session_->service_paused_battle(game);
                    if (!serviced) { refused.push_back(serviced.error()); continue; }
                    if (serviced.value()) { ++sequence; ran.push_back(std::move(command)); }
                    else declined.push_back(std::move(command));
                }
                if (!ran.empty()) publish_paused_battle_frame();
            }
        }
        if (!refused.empty()) {
            const std::lock_guard lock(mutex_);
            rejected_.insert(rejected_.end(), refused.begin(), refused.end());
        }
        if (done && (!ran.empty() || !declined.empty())) done(std::move(ran), std::move(declined));
        published_.notify_all();
    }

    // The paused battle changed without a tick: the newest snapshot (and fog) of the same tick is replaced by the world's current
    // one. The frame keeps its previous snapshot and publication time, so a paused picture holds and nothing slides in again.
    // Caller holds state_mutex_.
    void publish_paused_battle_frame() {
        const auto* world = session_->battle();
        const auto snapshot = world->snapshot();
        std::vector<std::pair<sim::tactical::PlayerId, std::shared_ptr<const LiveFog>>> fogs;
        if (const auto* cells = world->fog_cells()) {
            for (std::size_t player = 0; player < world->players().size(); ++player) {
                const auto owner = world->players()[player].player_id;
                fogs.emplace_back(owner, std::make_shared<const LiveFog>(LiveFog{
                    snapshot->completed_tick(), cells->rules(), owner, cells->presented_rows(player),
                    cells->fully_revealed(owner)}));
            }
        }
        const std::lock_guard lock(mutex_);
        battle_frame_ = {battle_frame_.previous, snapshot, battle_frame_.latest_published};
        frame_.battle = snapshot;
        if (!battle_snapshots_.empty() && battle_snapshots_.back()->completed_tick() == snapshot->completed_tick())
            battle_snapshots_.back() = snapshot;
        else battle_snapshots_.push_back(snapshot);
        for (auto& [owner, fog] : fogs) {
            auto& list = battle_fog_[owner];
            if (!list.empty() && list.back()->tick == fog->tick) list.back() = std::move(fog);
            else list.push_back(std::move(fog));
        }
    }

    // Both sides of the startup barrier use the same publication, under mutex_.
    bool opening_boundary() const {
        return frame_.session_tick >= opening_ticks || story_feed_.movie() || opening_movie_finished_ || frame_.conflict
            || frame_.pending_conflict || frame_.battle || frame_.summary_hold != 0 || frame_.campaign_switch;
    }

    bool await_tick_input(const std::uint64_t tick, const bool in_battle, bool& paused,
        const auto& due_order, const auto& due_command, std::vector<LiveGameOrder>& orders,
        std::vector<galactic::GameCommand>& commands, LivePaceSchedule& schedule,
        std::uint32_t& battle_rate, bool& commanded, bool& paced) {
        {
            std::unique_lock lock(mutex_);
            if (opening_ && opening_boundary()) {
                wake_.wait(lock, [&] { return stopping_ || presentation_ready_; });
                if (stopping_) return false;
                // Time spent building the view must not become catch-up ticks.
                schedule.rebase(Clock::now(), schedule.interval());
            }
            // WST-73: a full-screen story movie holds the next step, unless it follows another movie's end. The time it took is
            // no backlog.
            if (story_feed_.movie_holds()) {
                wake_.wait(lock, [&] { return stopping_ || !story_feed_.movie_holds(); });
                if (stopping_) return false;
                schedule.rebase(Clock::now(), schedule.interval());
            }
            // ADR-019: creation publishes tick zero, but presentation may still
            // be loading. This wait belongs only to the live pacer.
            if (in_battle) {
                const auto id = session_->conflict()->id;
                if (!wake_.wait_for(lock, options_.readiness_timeout, [&] { return stopping_ || ready_conflict_ == id; })) {
                    failure_ = diagnostic(galactic::diagnostic_codes::worker_failure,
                        "viewer readiness timed out for conflict " + std::to_string(id) + " at child tick zero");
                    published_.notify_all();
                    return false;
                }
                const auto unparked = [&] { return stopping_ || !battle_paused_ || !save_requests_.empty(); };
                if (!options_.step_driver && battle_paused_source_) {
                    // #10201: a paused solo battle still takes the reinforcement call-ins, in the paused frame. Poll for them.
                    while (!unparked()) {
                        if (wake_.wait_for(lock, std::chrono::milliseconds(16), unparked)) break;
                        lock.unlock();
                        service_paused_battle(tick);
                        lock.lock();
                    }
                } else wake_.wait(lock, unparked);
                if (stopping_) return false;
                paused = battle_paused_;
            }
            const auto ready = [&] {
                return stopping_ || settle_switch_ || !order_inbox_.empty() || !command_inbox_.empty()
                    || (paused && (std::any_of(orders.begin(), orders.end(), due_order)
                        || std::any_of(commands.begin(), commands.end(), due_command)))
                    || (!paused && options_.pacing == Pacing::driven && target_ > tick);
            };
            if (paused || options_.pacing == Pacing::driven) wake_.wait(lock, ready);
            else wake_.wait_until(lock, schedule.next_due(), ready);
            if (stopping_) return false;
            if (settle_switch_) { // WST-95: the host refused the campaign switch; this thread owns the session
                settle_switch_ = false;
                static_cast<void>(session_->settle_campaign_switch());
                campaign_switch_pub_.reset();
                frame_.campaign_switch.reset();
            }
            battle_rate = battle_rate_;
            std::move(order_inbox_.begin(), order_inbox_.end(), std::back_inserter(orders));
            std::move(command_inbox_.begin(), command_inbox_.end(), std::back_inserter(commands));
            order_inbox_.clear();
            command_inbox_.clear();
            commanded = std::any_of(orders.begin(), orders.end(), due_order)
                || std::any_of(commands.begin(), commands.end(), due_command);
            paced = !paused && (options_.pacing == Pacing::driven ? target_ > tick : Clock::now() >= schedule.next_due());
            // Too slow for real time: drop the missed wall time rather than spiral.
            pace_lag_ms_ = 0.0;
            clock_reset_ = false;
            if (paced && options_.pacing == Pacing::real_time) {
                // The clock is read for the drop test anyway: the lag is a subtraction, so it is always kept.
                const auto now = Clock::now();
                pace_lag_ms_ = std::max(0.0, std::chrono::duration<double, std::milli>(now - schedule.next_due()).count());
                if (schedule.drop_backlog(now, options_.max_catch_up)) {
                    clock_reset_ = true;
                    if (feed_.enabled()) {
                        feed_.note_clock_reset();
                        feed_.mark(core::perf_diag::MarkerKind::clock_reset, diag_tick_);
                    }
                }
            }
        }
        return true;
    }

    void disk_loop() noexcept {
        for (;;) {
            DiskSave job;
            {
                std::unique_lock lock(mutex_);
                disk_wake_.wait(lock, [&] { return disk_stopping_ || !disk_saves_.empty(); });
                if (disk_saves_.empty()) return;
                job = std::move(disk_saves_.front()); disk_saves_.pop_front();
            }
            write_disk_save(job);
        }
    }

    // The canonical commitment already succeeded on every peer. Local hints and
    // repository metadata enter only the host's optional sections before disk I/O.
    // A save request refused before it reached the sealed input settles as rejected, so it cannot stay requested and
    // hold every later save of this peer as busy. Caller holds mutex_. Lock order: mutex_ comes BEFORE any driver lock
    // (request_save calls may_save under mutex_), so a driver must never refuse an order while holding its own lock.
    void settle_refused_save_locked(const LiveGameOrder& order, const core::Diagnostic& error) {
        const auto* save = std::get_if<galactic::SaveRequest>(&order.payload);
        if (!save) return;
        const auto token = static_cast<std::uint64_t>(save->slot);
        const auto request = save_requests_.find(token);
        if (request == save_requests_.end() || request->second.seat != order.seat) return;
        auto& outcome = save_outcomes_.at(token);
        outcome.phase = LiveSavePhase::rejected; outcome.diagnostic = error;
        save_requests_.erase(request);
        published_.notify_all();
    }

    // #8807: every save still waiting for its barrier settles as rejected (the match ended, or the player gave up on it).
    // Caller holds mutex_. A barrier that still reaches this peer later finds no request for the token and saves nothing.
    void settle_open_saves_locked(const core::Diagnostic& error) {
        if (save_requests_.empty()) return;
        for (const auto& [token, request] : save_requests_) {
            (void)request;
            const auto found = save_outcomes_.find(token);
            if (found == save_outcomes_.end() || found->second.phase != LiveSavePhase::requested) continue;
            found->second.phase = LiveSavePhase::rejected; found->second.diagnostic = error;
        }
        save_requests_.clear();
        published_.notify_all();
    }

    std::vector<LiveSaveSeating> seating_changes() const {
        return options_.step_driver ? options_.step_driver->seating_changes() : std::vector<LiveSaveSeating>{};
    }
    // #8807: a local save of this peer's last agreed state, for a match that ended without the other players. Caller holds
    // state_mutex_ (the simulation thread is between steps or gone) and not mutex_: the capture is a full checkpoint.
    core::Result<checkpoint::Checkpoint> capture_local_save(const LiveSaveRequest& request) {
        if (!session_) return core::Result<checkpoint::Checkpoint>::failure(
            diagnostic("EAWR-SAVE-0104", "Ended campaign has no live save owner."));
        const auto identities = checkpoint::game_identities(session_->galaxy().setup());
        const auto mounted = options_.saves.mounted_mods_snapshot ? options_.saves.mounted_mods_snapshot() : options_.saves.mounted_mods;
        auto saved = checkpoint::capture_save_sections(*session_, identities, request.presentation_hints, mounted);
        if (!saved) return saved;
        if (auto identity = save_detail::save_campaign(options_.saves, session_->galaxy().seats(), request.seat)) {
            identity->this_pc_only = true; // #8876: the list tells it apart from a save every player agreed to
            saved.value().sections.push_back(save_detail::encode_campaign(*identity));
        }
        saved.value().sections.push_back(checkpoint::encode_build_identity(core::build_identity()));
        if (auto seating = save_detail::seating_section(options_.saves, seating_changes())) saved.value().sections.push_back(std::move(*seating));
        return saved;
    }

    // The agreed container with this peer's own optional sections, ready for the disk.
    core::Result<checkpoint::Checkpoint> agreed_save_file(AgreedGameSave& saved, const galactic::SeatId seat,
        const std::vector<std::uint8_t>& presentation_hints) const {
        // The agreed capture already holds the parsed container: edit its sections here instead of parsing the bytes again.
        auto container = saved.container ? core::Result<checkpoint::Checkpoint>::success(std::move(*saved.container))
                                         : checkpoint::parse_checkpoint(saved.bytes);
        if (!container) return container;
        const auto mounted = options_.saves.mounted_mods_snapshot ? options_.saves.mounted_mods_snapshot() : options_.saves.mounted_mods;
        auto description = mods::encode_description(mounted);
        if (!description) return core::Result<checkpoint::Checkpoint>::failure(
            diagnostic("EAWR-SAVE-0103", "Mounted mod description is invalid or too large."));
        for (auto& section : container.value().sections)
            if (section.id == static_cast<std::uint16_t>(checkpoint::SectionId::mod_list)) section.bytes = std::move(*description);
        if (!presentation_hints.empty()) container.value().sections.push_back({
            static_cast<std::uint16_t>(checkpoint::SectionId::presentation_hints), 1, false, presentation_hints});
        if (const auto identity = save_detail::save_campaign(options_.saves, session_->galaxy().seats(), seat))
            container.value().sections.push_back(save_detail::encode_campaign(*identity));
        if (auto seating = save_detail::seating_section(options_.saves, seating_changes())) container.value().sections.push_back(std::move(*seating));
        return container;
    }

    // #8806: this peer's own file of a prebattle autosave another peer requested. The player asked for nothing here, so it has no
    // token and no outcome: it neither blocks nor retries a save of this peer. A failed write is named in the save log line and in
    // rejected_orders().
    void publish_save_copy(AgreedGameSave saved) {
        const auto publish_from = Clock::now();
        const auto drop = [&](core::Diagnostic failure) {
            finish_write_times(saved.write_times, publish_from, &failure);
            rejected_.push_back(std::move(failure));
        };
        if (options_.saves.directory.empty()) { // set up without saves: the log line says so, and nothing was refused
            const auto none = diagnostic("EAWR-SAVE-0101", "this peer has no save directory");
            return finish_write_times(saved.write_times, publish_from, &none);
        }
        LiveSaveRequest request;
        request.seat = *saved.copy_for; request.name = prebattle_save_name; request.overwrite = true;
        request.autosave = true; request.prebattle = true;
        auto container = agreed_save_file(saved, request.seat, request.presentation_hints);
        if (!container) return drop(container.error());
        if (saved.write_times) saved.write_times->publish_us.store(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - publish_from).count()), std::memory_order_relaxed);
        queue_disk_save(0, std::move(request), std::move(container).value(), std::move(saved.write_times));
    }

    void publish_agreed_save(AgreedGameSave saved) {
        if (saved.copy_for) return publish_save_copy(std::move(saved));
        const auto found = save_requests_.find(saved.event.value);
        if (found == save_requests_.end() || found->second.seat != saved.event.producer) return;
        const auto token = found->first; auto request = std::move(found->second); save_requests_.erase(found);
        // A barrier that overlapped a delay or roster change saved nothing and failed nothing: ask again (the same token
        // keeps the outcome "requested", so the player sees no error), a bounded number of times.
        constexpr std::uint32_t max_save_retries = 16;
        // The reserved prebattle autosave belongs to one open prompt: once that conflict is gone (the battle began or the
        // prompt ended) asking again would only be refused by the session, so it settles as rejected now.
        if (saved.failure && saved.retry && request.prebattle && !session_->pending_conflict()) {
            auto& outcome = save_outcomes_.at(token); outcome.completed_tick = saved.completed_tick;
            outcome.phase = LiveSavePhase::rejected;
            outcome.diagnostic = diagnostic("EAWR-SAVE-0103", "Prebattle autosave dropped: the conflict prompt closed before it could be retried.");
            published_.notify_all();
            return;
        }
        if (saved.failure && saved.retry && request.attempts < max_save_retries && !stopping_ && !ended_) {
            ++request.attempts;
            order_inbox_.push_back({request.seat, galactic::SaveRequest{static_cast<std::int64_t>(token),
                request.quick, request.autosave, request.prebattle}, {}});
            save_requests_.emplace(token, std::move(request));
            wake_.notify_all();
            return;
        }
        auto& outcome = save_outcomes_.at(token); outcome.completed_tick = saved.completed_tick;
        const auto publish_from = Clock::now();
        // The log line's publish and disk fields (#8828): settled here on every exit that never reaches the disk thread.
        const auto times = saved.write_times;
        const auto settle_times = [&](const bool queued, const core::Diagnostic* failure = nullptr) {
            if (!times) return;
            if (failure) times->failure = failure->code + ": " + failure->message;
            times->publish_us.store(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                Clock::now() - publish_from).count()), std::memory_order_relaxed);
            if (!queued) times->done.store(true, std::memory_order_release);
        };
        if (saved.failure) { settle_times(false, &*saved.failure); outcome.phase = LiveSavePhase::failed; outcome.diagnostic = std::move(saved.failure); return; }
        auto container = agreed_save_file(saved, request.seat, request.presentation_hints);
        if (!container) { settle_times(false, &container.error()); outcome.phase = LiveSavePhase::failed; outcome.diagnostic = container.error(); return; }
        outcome.phase = LiveSavePhase::captured;
        settle_times(true);
        queue_disk_save(token, std::move(request), std::move(container).value(), times);
    }

    // Called under both session and publication locks, after the admitted save tick.
    void capture_saves(const campaign::GameTick& tick,
        const std::vector<LiveGameOrder>& orders, const std::vector<galactic::GameCommand>& commands) {
        for (const auto& event : tick.save_events) {
            const auto found = save_requests_.find(event.value);
            if (found == save_requests_.end() || found->second.seat != event.producer) continue;
            if (options_.step_driver && event.kind == galactic::GalacticEventKind::save_requested) continue;
            const auto token = found->first; auto request = std::move(found->second); save_requests_.erase(found);
            auto& outcome = save_outcomes_.at(token); outcome.completed_tick = tick.completed_tick;
            if (event.kind != galactic::GalacticEventKind::save_rejected)
                feed_.mark(request.prebattle ? core::perf_diag::MarkerKind::prebattle_autosave
                    : request.autosave ? core::perf_diag::MarkerKind::autosave : core::perf_diag::MarkerKind::save,
                    tick.completed_tick);
            if (event.kind == galactic::GalacticEventKind::save_rejected) {
                outcome.phase = LiveSavePhase::rejected;
                // #11344: the player reads this text. WGS-33: a quick save is never written in a multiplayer game; the ordinary save is.
                outcome.diagnostic = diagnostic("EAWR-SAVE-0103", request.quick && session_->galaxy().multiplayer()
                    ? "Quick save is not available in a multiplayer game. To save, press Esc and choose Save Game."
                    : "The game cannot be saved at this moment. Try again in a few seconds.");
                continue;
            }
            auto identities = checkpoint::game_identities(session_->galaxy().setup());
            const auto mounted = options_.saves.mounted_mods_snapshot ? options_.saves.mounted_mods_snapshot() : options_.saves.mounted_mods;
            save_detail::Input input{orders, commands};
            input.orders.insert(input.orders.end(), order_inbox_.begin(), order_inbox_.end());
            input.commands.insert(input.commands.end(), command_inbox_.begin(), command_inbox_.end());
            // Already-late transport packets can only produce local refusals; they
            // are not admitted future input and claim no authoritative cursor.
            std::erase_if(input.orders, [&](const auto& order) { return order.tick && *order.tick < tick.completed_tick; });
            std::erase_if(input.commands, [&](const auto& command) { return command.key.tick < tick.completed_tick; });
            // #10366 (WGS-142): the reserved prebattle autosave holds the open choice. The Begin it was written for waits one
            // tick behind it and is still queued here; saved as future input it would run again on every load.
            if (request.prebattle) {
                std::erase_if(input.orders, [](const auto& order) { return std::holds_alternative<galactic::BattleChoice>(order.payload); });
                std::erase_if(input.commands, [](const auto& command) { return std::holds_alternative<galactic::BattleChoice>(command.payload); });
            }
            std::optional<save_detail::InputWindows> windows;
            if (!input.orders.empty() || !input.commands.empty()) {
                auto prepared = save_detail::input_windows(tick.completed_tick, input);
                if (!prepared) { outcome.phase = LiveSavePhase::failed; outcome.diagnostic = prepared.error(); continue; }
                windows.emplace(std::move(prepared).value());
            }
            std::optional<gc_profile::Scope> sections_scope;
            sections_scope.emplace(gc_profile::Phase::pub_save_sections);
            auto saved = checkpoint::capture_save_sections(*session_, identities, request.presentation_hints, mounted,
                windows ? std::span<galactic::ReplayCommandWindow>(*windows) : std::span<galactic::ReplayCommandWindow>{});
            sections_scope.reset();
            if (!saved) { outcome.phase = LiveSavePhase::failed; outcome.diagnostic = saved.error(); continue; }
            if (windows) {
                auto encoded = save_detail::input_section_from(*windows, true);
                if (!encoded) {
                    outcome.phase = LiveSavePhase::failed; outcome.diagnostic = encoded.error(); continue;
                }
                saved.value().sections.push_back(std::move(encoded).value());
            }
            if (const auto identity = save_detail::save_campaign(options_.saves, session_->galaxy().seats(), request.seat))
                saved.value().sections.push_back(save_detail::encode_campaign(*identity));
            saved.value().sections.push_back(checkpoint::encode_build_identity(core::build_identity()));
            if (auto seating = save_detail::seating_section(options_.saves, seating_changes())) saved.value().sections.push_back(std::move(*seating));
            outcome.phase = LiveSavePhase::captured;
            queue_disk_save(token, std::move(request), std::move(saved).value());
        }
    }

    void run() noexcept {
        const core::perf_diag::ThreadLabel gc_label("gc-sim"); // a no-op without a telemetry feed
        try {
            loop();
        } catch (const std::exception& error) {
            fail(error.what());
        } catch (...) {
            fail("non-standard exception");
        }
        if (options_.step_driver) options_.step_driver->session_ended();
        {
            const std::lock_guard lock(mutex_);
            ended_ = true;
        }
        published_.notify_all();
    }

    void fail(const char* message) noexcept {
        try {
            const std::lock_guard lock(mutex_);
            failure_ = diagnostic(galactic::diagnostic_codes::worker_failure,
                std::string("live game simulation thread stopped: ") + message);
        } catch (...) {
            // Even allocation failure wakes waiters through ended_.
        }
    }

    // WGS-99/142/143/145: choosing the tactical battle of a pending single-player space conflict
    // first writes the reserved autosave. The save request runs in this tick while the conflict is
    // still pending (the capture is the pre-battle state); the choice itself follows next tick. A
    // refused or failed save never holds the battle back. Skirmish and the first Begin
    // after restoring the autosave itself do not produce one (WGS-142/143).
    void request_prebattle_autosave(const std::uint64_t tick, std::vector<LiveGameOrder>& due_orders,
        std::vector<LiveGameOrder>& kept_orders) {
        const auto* pending = session_->pending_conflict();
        if (!pending || session_->mode() == campaign::SessionMode::battle || options_.saves.directory.empty()) return;
        if (pending->layer != campaign::BattleLayer::space || pending->tactical.skirmish) return;
        const auto& seats = session_->galaxy().setup().seats;
        // Multiplayer deviation from retail (WGS-33, owner #7852): the lowest active human seat writes the reserved
        // autosave when the conflict prompt opens. The request is a lockstep command, so every peer captures the
        // same barrier state. While that barrier is open the session takes no input: the driver holds the choices given in the
        // meantime and submits them once it clears (#8802), so none is lost and remote seats choose at any agreed tick after it.
        if (session_->galaxy().multiplayer()) {
            if (!options_.step_driver) return;
            // One agreed writer on every peer: the lowest active human seat of the live roster. After a host drop it
            // moves to the next seat on every peer alike; only the peer that owns that seat issues the request.
            const auto live_seats = session_->galaxy().seats();
            const auto host = std::find_if(live_seats.begin(), live_seats.end(), [](const auto& seat) {
                return seat.kind == galactic::SeatKind::human && seat.active; });
            // #8828 D: the skip decision is agreed state only (the completed tick and the tick of the last COMMITTED agreed save, both
            // identical on every peer), and EVERY peer takes it when the prompt first shows, so a successor writer after a host drop
            // holds the same answer and the prompt stays unsaved. The first prompt of a session or after a load always saves.
            if (prebattle_skip_checked_ != pending->id) {
                prebattle_skip_checked_ = pending->id;
                const auto gap = options_.saves.prebattle_autosave_gap_ticks;
                if (!platform::prebattle_autosave_due(last_agreed_save_tick_, tick, gap) && prebattle_saved_ != pending->id) {
                    prebattle_saved_ = pending->id;
                    options_.step_driver->save_log_line(platform::format_prebattle_skip_line(tick, *last_agreed_save_tick_, gap));
                    return;
                }
            }
            if (host == live_seats.end() || !options_.step_driver->may_save(host->seat_id) || prebattle_saved_ == pending->id) return;
            prebattle_saved_ = pending->id;
            if (std::exchange(skip_next_prebattle_autosave_, false)) return;
            LiveSaveRequest request;
            request.seat = host->seat_id; request.name = prebattle_save_name; request.overwrite = true;
            request.autosave = true; request.prebattle = true;
            const std::lock_guard lock(mutex_);
            const bool busy = std::any_of(save_outcomes_.begin(), save_outcomes_.end(), [](const auto& row) {
                return row.second.phase == LiveSavePhase::requested || row.second.phase == LiveSavePhase::captured;
            });
            if (busy || stopping_ || ended_ || save_token_ >= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return;
            const auto token = ++save_token_;
            due_orders.push_back({request.seat, galactic::SaveRequest{static_cast<std::int64_t>(token), false, true, true}, {}});
            save_outcomes_.emplace(token, LiveSaveOutcome{token, frame_.session_tick, request.name, LiveSavePhase::requested, {}});
            save_requests_.emplace(token, std::move(request));
            return;
        }
        if (std::count_if(seats.begin(), seats.end(), [](const auto& seat) { return seat.kind == galactic::SeatKind::human; }) != 1) return;
        for (auto at = due_orders.begin(); at != due_orders.end(); ++at) {
            const auto* choice = std::get_if<galactic::BattleChoice>(&at->payload);
            if (!choice || !choice->tactical || choice->conflict != pending->id) continue;
            if (prebattle_saved_ == pending->id) return; // second pass: the save already ran
            prebattle_saved_ = pending->id;
            if (std::exchange(skip_next_prebattle_autosave_, false)) return;
            LiveSaveRequest request;
            request.seat = at->seat; request.name = prebattle_save_name; request.overwrite = true;
            request.autosave = true; request.prebattle = true;
            LiveGameOrder save{at->seat, galactic::SaveRequest{0, false, true, true}, tick};
            {
                const std::lock_guard lock(mutex_);
                const bool busy = std::any_of(save_outcomes_.begin(), save_outcomes_.end(), [](const auto& row) {
                    return row.second.phase == LiveSavePhase::requested || row.second.phase == LiveSavePhase::captured;
                });
                if (busy || stopping_ || ended_ || save_token_ >= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return;
                const auto token = ++save_token_;
                std::get<galactic::SaveRequest>(save.payload).slot = static_cast<std::int64_t>(token);
                save_outcomes_.emplace(token, LiveSaveOutcome{token, frame_.session_tick, request.name, LiveSavePhase::requested, {}});
                save_requests_.emplace(token, std::move(request));
            }
            at->tick = tick + 1; // the choice waits one tick behind the save
            kept_orders.push_back(std::move(*at));
            due_orders.erase(at);
            due_orders.push_back(std::move(save));
            return;
        }
    }

    // GCMP-03 (#4359): the lockstep variant of loop(). The agreed frontier, never a local stamp or clock, decides which
    // tick runs: local orders go to the driver as untimed seat inputs, the driver steps exactly what the frontier
    // releases (including while the galaxy is paused: pause and speed are agreed commands, and a paused session still
    // has to execute its resume). The schedule below only decides WHEN a step may be requested (ADR-013), from the
    // agreed galaxy clock. Singleplayer never enters this function.
    void lockstep_loop() {
        const ThreadWorkerAdapter executor(options_.workers, ThreadWorkerAdapter::Dispatch::by_cost, {}, "gc-worker");
        // A paused lockstep session keeps ticking at the normal rate so the resume can be agreed.
        const auto interval_for = [&](const auto& clock) {
            if (session_->mode() == campaign::SessionMode::battle)
                return tick_interval(session_->child_paused() ? sim::math::Fixed::from_raw(sim::math::Fixed::scale)
                                                             : clock.tactical_speed);
            return tick_interval(clock.pause_depth != 0 ? sim::math::Fixed::from_raw(sim::math::Fixed::scale)
                                                        : clock.strategic_speed);
        };
        // Begin and return are shared GameSession transitions keyed by completed session tick and conflict ID.
        // The same sealed frontier drives the parent and child; neither transition waits for local presentation.
        const auto child_refusal = [&]() -> std::optional<core::Diagnostic> {
            if (!session_->conflict()) return std::nullopt;
            if (!session_->galaxy().multiplayer())
                return diagnostic("EAWR-PLATFORM-0600", "A lockstep child requires a saved multiplayer campaign setup.");
            if (session_->conflict()->layer == campaign::BattleLayer::space) return std::nullopt;
            return diagnostic("EAWR-PLATFORM-0600",
                "Playable land battles are unavailable in lockstep; land conflicts must auto-resolve.");
        };
        LivePaceSchedule schedule;
        schedule.rebase(Clock::now(), interval_for(session_->galaxy().clock()));
        std::vector<LiveGameOrder> orders;
        const std::vector<galactic::GameCommand> no_commands;
        const std::vector<LiveGameOrder> no_orders; // lockstep captures no local input into a save yet (GCMP-17)
        for (;;) {
            {
                std::unique_lock lock(mutex_);
                // Like the tactical step driver, poll about every 2 ms so the transport is serviced while no tick is due.
                wake_.wait_for(lock, std::chrono::milliseconds(2), [&] {
                    return stopping_ || !order_inbox_.empty() || !command_inbox_.empty();
                });
                if (stopping_) return;
                std::move(order_inbox_.begin(), order_inbox_.end(), std::back_inserter(orders));
                order_inbox_.clear();
                // A pre-stamped command is a local stamp; under lockstep only the sealed batches stamp.
                for (const auto& command : command_inbox_) {
                    (void)command;
                    rejected_.push_back(diagnostic("EAWR-PLATFORM-0600", "A lockstep live game does not accept pre-stamped commands."));
                }
                command_inbox_.clear();
            }
            if (const auto refusal = child_refusal()) {
                options_.step_driver->announce_failure(*refusal);
                { const std::lock_guard lock(mutex_); failure_ = *refusal; }
                publish_input_outcomes({}, {});
                return;
            }
            // The borrowed viewer's scheduler produces local human intents. Drain it even while the child
            // is paused, and discard its local tick for outer admission: only the sealed batch stamps execution.
            // Engine-side sources remain inside the driver's agreed step below.
            if (session_->battle()) {
                const std::lock_guard source_lock(source_mutex_);
                std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t)> source;
                galactic::SeatId source_seat{};
                {
                    const std::lock_guard lock(mutex_);
                    source = battle_source_; source_seat = battle_seat_;
                }
                if (source) for (const auto& command : source(session_->battle()->completed_tick())) {
                    auto payload = tactical_payload(*session_->conflict(), command, source_seat);
                    if (payload) orders.push_back({source_seat, std::move(payload).value(), {}});
                    else { const std::lock_guard lock(mutex_); rejected_.push_back(payload.error()); }
                }
            }
            const auto tick = session_->completed_tick();
            // Multiplayer deviation (#7852): loop() hands over to this function whenever a step driver exists, so the
            // producer must be called from here; its single-player call site is never reached in multiplayer.
            // The save goes first in this peer's input, so a Begin choice made at the same moment cannot run before it.
            if (session_->mode() != campaign::SessionMode::battle) {
                std::vector<LiveGameOrder> autosave;
                request_prebattle_autosave(tick, autosave, autosave);
                orders.insert(orders.begin(), std::make_move_iterator(autosave.begin()), std::make_move_iterator(autosave.end()));
            }
            bool due = false;
            {
                const auto now = Clock::now();
                const auto interval = interval_for(session_->galaxy().clock());
                if (interval != schedule.interval()) schedule.rebase(now, interval);
                if (options_.pacing == Pacing::driven) {
                    const std::lock_guard lock(mutex_);
                    due = target_ > tick;
                } else {
                    due = now >= schedule.next_due();
                    if (due) schedule.drop_backlog(now, options_.max_catch_up);
                }
            }
            std::vector<core::Diagnostic> rejected;
            std::vector<LiveBattleChoiceResponse> choice_responses;
            std::vector<std::pair<TacticalFeed::ExecutionObserver, campaign::TacticalInputExecution>> executed_input;
            std::chrono::nanoseconds source_time{};
            LiveGameStepContext context{*session_, executor, due, {}, [&](core::Diagnostic error) { rejected.push_back(std::move(error)); }};
            // A save request refused before it reached the sealed input settles as rejected, so it cannot stay requested
            // and hold every later save of this peer as busy (the same settling as the single-player loop).
            context.reject_order = [&](const LiveGameOrder& order, core::Diagnostic error) {
                const std::lock_guard lock(mutex_);
                settle_refused_save_locked(order, error);
            };
            context.save_filename = [&](const galactic::GalacticEvent& event, const bool copy) -> std::string {
                if (copy) return save_detail::slot_file({}, prebattle_save_name).filename().string();
                const std::lock_guard lock(mutex_);
                const auto found = save_requests_.find(event.value);
                if (found == save_requests_.end() || found->second.seat != event.producer) return {};
                return save_detail::slot_file({}, found->second.name).filename().string();
            };
            context.adopt_recovered_owner = [&](RecoveredGameOwner replacement) -> core::Result<void> {
                if (!replacement.session || replacement.session->completed_tick() != replacement.completed_tick
                    // A solo interactive owner keeps its observer seat in the session; a network match keeps none there (the viewer's seat
                    // is presentation only), so the viewer of a returning player adopts its recovered game like any other.
                    || replacement.completed_tick < session_->completed_tick()
                    || (options_.interactive_seat.value && !session_->galaxy().multiplayer())
                    || checkpoint::game_identities(replacement.session->galaxy().setup())
                        != checkpoint::game_identities(session_->galaxy().setup()))
                    return core::Result<void>::failure(diagnostic("EAWR-PLATFORM-0600", "recovery_owner_boundary_or_identity_mismatch"));
                const std::lock_guard lock(mutex_);
                // Queued local intents have not entered the sealed frontier. Give
                // them a named refusal while preserving all accepted wire input.
                for (const auto& order : order_inbox_) {
                    const auto refusal = diagnostic("EAWR-PLATFORM-0600", "recovery_publication_pending");
                    settle_refused_save_locked(order, refusal); rejected.push_back(refusal);
                }
                // The orders already handed to this step end here too: settle their save requests the same way.
                for (const auto& order : orders) settle_refused_save_locked(order, diagnostic("EAWR-PLATFORM-0600", "recovery_publication_pending"));
                order_inbox_.clear(); command_inbox_.clear();
                const auto target = target_;
                owner_.emplace<std::shared_ptr<campaign::GameSession>>(replacement.session);
                session_ = replacement.session.get(); options_.services = std::move(replacement.services);
                active_conflict_.reset(); prepared_battle_.reset(); prepared_conflict_ = 0;
                battle_sound_calls_.clear(); battle_sound_drops_ = 0;
                published_outcome_view_.reset(); published_owners_.clear(); battle_fog_.clear(); battle_snapshots_.clear();
                pending_feedback_.clear(); battle_pause_requests_.clear(); sequences_.clear(); hashes_.clear(); costs_.clear();
                published_load_note_count_ = session_->galaxy().load_note_count();
                initialize(true); sequences_ = session_->producer_sequences();
                target_ = std::max(target, session_->completed_tick());
                return core::Result<void>::success();
            };
            if (options_.command_source)
                context.command_source = [&](const std::uint64_t next_tick) {
                    const auto began = Clock::now();
                    auto sourced = options_.command_source(next_tick);
                    source_time += Clock::now() - began;
                    return sourced;
                };
            {
                const std::lock_guard state_lock(state_mutex_);
                { const std::lock_guard lock(mutex_); if (stopping_) return; }
                const auto step_started = Clock::now();
                if (feed_.enabled()) cpu_start_ = core::perf_diag::thread_cpu_now();
                pace_lag_ms_ = 0.0; clock_reset_ = false;
                auto driven = options_.step_driver->step(context, orders, static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(step_started.time_since_epoch()).count()));
                const auto step_done = Clock::now();
                if (auto saved = options_.step_driver->take_agreed_save()) {
                    const std::lock_guard lock(mutex_); publish_agreed_save(std::move(*saved));
                }
                // #8828 D: the pre-battle autosave window restarts when an agreed save COMMITTED (any kind: manual, quick, autosave,
                // pre-battle), the same tick on every peer. A request that was refused or failed commits nothing, so it restarts nothing.
                if (const auto committed = options_.step_driver->last_agreed_save_tick()) last_agreed_save_tick_ = committed;
                // #8807: a match that ended can run no barrier; a save click waiting for one settles now.
                if (options_.step_driver->saves_closed()) {
                    const std::lock_guard lock(mutex_);
                    settle_open_saves_locked(diagnostic("EAWR-SAVE-0103", "The match ended before the save could be agreed."));
                }
                if (!driven) {
                    const std::lock_guard lock(mutex_);
                    failure_ = driven.error();
                } else if (driven.value()) {
                    if (const auto refusal = child_refusal()) {
                        options_.step_driver->announce_failure(*refusal);
                        const std::lock_guard lock(mutex_);
                        failure_ = *refusal;
                    } else {
                        auto stepped = core::Result<campaign::GameTick>::success(std::move(*driven.value()));
                        rejected.insert(rejected.end(), stepped.value().diagnostics.begin(), stepped.value().diagnostics.end());
                        if (!stepped.value().diagnostics.empty()) record_script_faults(stepped.value().diagnostics);
                        if (options_.tick_diagnostics && !stepped.value().diagnostics.empty()) options_.tick_diagnostics(stepped.value().diagnostics);
                        const auto staged_views = stage_view_snapshots(stepped.value().galaxy);
                        PublicationTiming publish_timing("publish", options_.publication_timing_log);
                        std::unique_lock lock(mutex_);
                        publish_timing.acquired();
                        for (const auto seat : options_.step_driver->pause_refusals()) battle_pause_requests_.erase(seat);
                        publish_completed_tick(stepped, step_started, step_started + source_time, step_done,
                            no_orders, no_commands, choice_responses, lock, staged_views);
                        for (const auto& execution : stepped.value().tactical_input_executions) {
                            const auto observer = battle_execution_observers_.find(execution.seat);
                            if (observer != battle_execution_observers_.end()) executed_input.emplace_back(observer->second, execution);
                        }
                        // One reserved autosave per prompt across a writer departure: any executed save while the prompt
                        // is still open (from any seat, on every peer alike) means the next writer must not save it again.
                        for (const auto& event : stepped.value().save_events)
                            if (event.kind == galactic::GalacticEventKind::save_requested && event.subject == 1U) // reserved autosave only
                                if (const auto* open = session_->pending_conflict()) prebattle_saved_ = open->id;
                        schedule.stepped();
                    }
                }
            }
            orders.clear();
            // A producer may read the feed from its own mutex. Never call it under owner/state locks.
            for (const auto& [observer, execution] : executed_input)
                observer(execution.producer_sequence, execution.tactical_tick);
            if (!publish_input_outcomes(rejected, choice_responses)) return;
            published_.notify_all();
        }
    }

    void loop() {
        {
            const auto recording = session_->recording();
            // The newest restore prologue decides: this session came from the reserved autosave.
            const auto* load = recording.load_fixups.empty() ? nullptr
                : std::get_if<galactic::PostLoadFixup>(&recording.load_fixups.back().payload);
            skip_next_prebattle_autosave_ = load && load->autosave;
        }
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [&] { return stopping_ || !options_.await_presentation || opening_ || presentation_ready_; });
            if (stopping_) return;
        }
        if (options_.step_driver) { lockstep_loop(); return; }
        const ThreadWorkerAdapter executor(options_.workers, ThreadWorkerAdapter::Dispatch::by_cost, {}, "gc-worker");
        // ADR-013: speed only sets the interval of this wall-clock schedule (LivePaceSchedule).
        LivePaceSchedule schedule;
        schedule.rebase(Clock::now(), tick_interval(frame_.latest->clock().strategic_speed));
        std::vector<LiveGameOrder> orders = std::move(restored_input_.orders);
        std::vector<galactic::GameCommand> commands = std::move(restored_input_.commands);
        for (;;) {
            const auto tick = session_->completed_tick();
            const auto clock = session_->galaxy().clock();
            const bool in_battle = session_->mode() == campaign::SessionMode::battle;
            // The conflict manager can service its resolver under its own
            // nested pause. GameSession keeps movement and fiscal time frozen;
            // only the ordered outer session clock advances (GFD-26).
            const bool resolver_service = !in_battle
                && (session_->auto_resolve_needs_service() || session_->battle_entry_needs_service());
            // #10150, GFSC-14: the original keeps serving a paused galaxy on every frame (its story scripts run, the save
            // menu open or not), so the real-time pacer keeps stepping one; the galaxy clock stays frozen inside the step.
            // A driven session (tools, tests, replays) still steps a paused galaxy only on input.
            bool paused = clock.pause_depth != 0 && !resolver_service
                && (in_battle || options_.pacing == Pacing::driven);
            const auto due_order = [tick](const LiveGameOrder& order) { return !order.tick || *order.tick <= tick; };
            const auto due_command = [tick](const galactic::GameCommand& command) { return command.key.tick <= tick; };
            bool commanded = false;
            bool paced = false;
            std::uint32_t battle_rate = 30;
            if (!await_tick_input(tick, in_battle, paused, due_order, due_command, orders, commands,
                schedule, battle_rate, commanded, paced)) return;
            if (!commanded && !paced) continue;

            std::vector<core::Diagnostic> rejected;
            std::vector<LiveBattleChoiceResponse> choice_responses;
            const auto reject = [&](galactic::SeatId seat, const galactic::CommandPayload& payload, const core::Diagnostic& error) {
                rejected.push_back(error);
                if (const auto* choice = std::get_if<galactic::BattleChoice>(&payload))
                    choice_responses.push_back({choice->conflict, 0, seat, error.message,
                        error.code == campaign::forecast_changed.key ? error.code : std::string{}});
                if (const auto* save = std::get_if<galactic::SaveRequest>(&payload)) {
                    const std::lock_guard lock(mutex_);
                    const auto token = static_cast<std::uint64_t>(save->slot);
                    const auto request = save_requests_.find(token);
                    if (request != save_requests_.end() && request->second.seat == seat) {
                        auto& outcome = save_outcomes_.at(token); outcome.phase = LiveSavePhase::rejected;
                        outcome.diagnostic = error; save_requests_.erase(request);
                    }
                }
            };
            bool accepted = false;
            const bool current_input = std::any_of(orders.begin(), orders.end(), [tick](const auto& order) {
                return !order.tick || *order.tick == tick;
            }) || std::any_of(commands.begin(), commands.end(), [tick](const auto& command) {
                return command.key.tick == tick;
            });
            // A parked session polls no callback: explicit input is its wake-up mechanism.
            const bool stepping = paced || (paused && current_input);
            const auto step_started = Clock::now();
            if (feed_.enabled()) cpu_start_ = core::perf_diag::thread_cpu_now();
            if (stepping && options_.command_source) {
                auto sourced = options_.command_source(tick);
                std::move(sourced.begin(), sourced.end(), std::back_inserter(commands));
            }
            const auto source_done = Clock::now();
            std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t)> battle_source;
            const std::lock_guard source_lock(source_mutex_);
            {
                const std::lock_guard lock(mutex_);
                if (in_battle) battle_source = battle_source_;
            }
            if (stepping && battle_source) {
                const auto child_tick = session_->battle()->completed_tick();
                for (auto& command : battle_source(child_tick)) {
                    auto payload = tactical_payload(*session_->conflict(), command, battle_seat_);
                    if (payload) orders.push_back({battle_seat_, std::move(payload).value(), tick});
                    else { const std::lock_guard lock(mutex_); rejected_.push_back(payload.error()); }
                }
            }
            std::vector<galactic::GameCommand> due_commands;
            std::vector<galactic::GameCommand> kept_commands;
            for (auto& command : commands) {
                const bool due = due_command(command) && (stepping || command.key.tick < tick);
                (due ? due_commands : kept_commands).push_back(std::move(command));
            }
            commands = std::move(kept_commands);
            // Sort indices, not variant payloads: avoids the compiler's variant-swap
            // warning and moves each queued command only once through this boundary.
            std::vector<std::size_t> command_order(due_commands.size());
            std::iota(command_order.begin(), command_order.end(), std::size_t{0});
            std::stable_sort(command_order.begin(), command_order.end(), [&](const auto a, const auto b) {
                return due_commands[a].key < due_commands[b].key;
            });
            std::vector<LiveGameOrder> due_orders;
            std::vector<LiveGameOrder> kept_orders;
            for (auto& order : orders) {
                const bool due = due_order(order) && (stepping || (order.tick && *order.tick < tick));
                (due ? due_orders : kept_orders).push_back(std::move(order));
            }
            orders = std::move(kept_orders);
            if (stepping && !in_battle) {
                const gc_profile::Scope autosave_scope(gc_profile::Phase::tick_autosave_request);
                request_prebattle_autosave(tick, due_orders, orders);
            }
            {
                const std::lock_guard state_lock(state_mutex_);
                { const std::lock_guard lock(mutex_); if (stopping_) return; }
                {
                    const gc_profile::Scope submit_scope(gc_profile::Phase::tick_submit_input);
                    std::erase_if(due_orders, [&](const LiveGameOrder& order) {
                        const auto* choice = std::get_if<galactic::BattleChoice>(&order.payload);
                        if (!order.forecast || !choice || choice->tactical
                            || session_->validate_forecast(choice->conflict, order.forecast)) return false;
                        core::Diagnostic changed;
                        changed.code = campaign::forecast_changed.key;
                        changed.message = campaign::forecast_changed.english;
                        reject(order.seat, order.payload, changed);
                        // A driven, paused session may publish no new tick after a refusal.
                        // Replace its reader now so the panel can poll the new job.
                        if (auto pending = session_->pending_conflict_view(order.seat)) {
                            auto refreshed = std::make_shared<const campaign::PendingConflictView>(std::move(*pending));
                            const std::lock_guard lock(mutex_);
                            frame_.pending_conflict = refreshed;
                            if (auto at = view_frames_.find(order.seat); at != view_frames_.end())
                                at->second.pending_conflict = std::move(refreshed);
                        }
                        return true;
                    });
                    submit_pending_input(tick, due_commands, command_order, due_orders, reject, accepted);
                }
                if (accepted || paced) {
                    if (!in_battle) {
                        for (const auto& entry : options_.entries) {
                            if (entry.tick != tick) continue;
                            const gc_profile::Scope stage_scope(gc_profile::Phase::tick_stage_battle);
                            if (auto staged = session_->stage_battle(entry.conflict, entry.content, entry.script_requirement); !staged) {
                                const std::lock_guard lock(mutex_);
                                failure_ = staged.error();
                                return;
                            }
                        }
                    }
                    auto stepped = session_->step(executor);
                    if (stepped && !stepped.value().diagnostics.empty()) record_script_faults(stepped.value().diagnostics);
                    if (stepped && options_.tick_diagnostics && !stepped.value().diagnostics.empty()) options_.tick_diagnostics(stepped.value().diagnostics);
                    const auto step_done = Clock::now();
                    const auto staged_views = stepped ? stage_view_snapshots(stepped.value().galaxy) : StagedViews{};
                    PublicationTiming publish_timing("publish", options_.publication_timing_log);
                    std::unique_lock lock(mutex_);
                    publish_timing.acquired();
                    if (!stepped) failure_ = stepped.error();
                    else {
                        publish_completed_tick(stepped, step_started, source_done, step_done, orders, commands, choice_responses, lock, staged_views);
                    }
                }
            }
            if (!publish_input_outcomes(rejected, choice_responses)) return;
            published_.notify_all();
            advance_schedule(accepted, paced, clock, battle_rate, schedule);
        }
    }

    // Called by the presentation owner, outside the simulation worker and mutex.
    void publish_load_notes() {
        std::vector<core::LoadNote> notes;
        { const std::lock_guard lock(mutex_); notes.swap(pending_load_notes_); }
        if (!notes.empty() && options_.load_note_sink) options_.load_note_sink(notes);
    }
    std::size_t published_load_note_count_{};
    std::atomic<bool> debug_used_{false};
    std::atomic<std::int64_t> maximum_tech_{galactic::engine_maximum_tech_level}; // #10793: read by the console
    std::atomic<bool> debug_permitted_{false}; // DC-5 #8378: the agreed setup's gate, read by the console // DC-3 #8377: mirrors the session latch after each committed step
    std::set<std::pair<std::string, std::string>> staged_load_note_keys_;
    std::vector<core::LoadNote> pending_load_notes_;
    std::variant<std::monostate, campaign::GameSession, campaign::CampaignRoot, std::shared_ptr<campaign::GameSession>> owner_;
    campaign::GameSession* session_;
    std::optional<galactic::GalacticReplay> ended_record_;
    std::map<galactic::SeatId, std::shared_ptr<const CampaignEndView>> campaign_end_publications_;
    std::shared_ptr<const CampaignEndView> default_end_;
    Options options_;
    mutable std::mutex mutex_;
    mutable std::mutex state_mutex_;
    // Counts the script faults a completed step published in the degradation ledger (observation only: nothing reads it
    // back). Runs on the simulation thread after the step, never inside a worker's tick.
    void record_script_faults(const std::span<const core::Diagnostic> rows) { script_faults_.record(rows); }
    ScriptFaultLedger script_faults_;
    std::mutex join_mutex_;
    std::mutex source_mutex_;
    mutable std::condition_variable published_;
    std::condition_variable wake_;
    LiveGameFrame frame_;
    std::map<galactic::SeatId, LiveGameFrame> view_frames_;
    bool multiplayer_arbitration_{}; // GCMP-06: only MP filters conflict result notices per seat; solo keeps every notice
    std::map<galactic::PlayerId, campaign::InvasionOfferPublication> invasion_publications_;
    std::map<galactic::SeatId, std::shared_ptr<const std::vector<campaign::GameStoryNotice>>> story_notice_publications_;
    std::shared_ptr<const PreparedCampaignBattle> prepared_battle_;
    sim::EntityId prepared_conflict_{};
    CampaignLoadingPublication loading_;
    std::shared_ptr<const campaign::AutoResolveOutcomeApplication> published_outcome_;
    std::shared_ptr<const LiveAutoResolveOutcome> published_outcome_view_;
    std::map<sim::SeatId, LiveBattleChoiceResponse> choice_responses_;
    sim::EntityId refused_choice_{}; // the last conflict whose battle choice the session refused
    sim::EntityId prebattle_saved_{};            // simulation thread only (WGS-142)
    bool skip_next_prebattle_autosave_{};        // restored from the autosave itself (WGS-142)
    sim::EntityId prebattle_skip_checked_{};     // simulation thread only: the prompt whose #8828 D window check already ran
    // Simulation thread only: tick of the last COMMITTED agreed save of this session (#8828 D). Deliberately not in the checkpoint:
    // the first battle prompt after a load (or a new session) finds none and always saves, so a loaded game never skips its first save.
    std::optional<std::uint64_t> last_agreed_save_tick_{};
    std::uint64_t choice_response_revision_{};
    LiveFrame battle_frame_;
    std::shared_ptr<const campaign::ConflictRecord> active_conflict_;
    campaign::InvasionOfferPublication invasion_publication_;
    std::uint64_t invasion_selection_revision_{};
    sim::EntityId summary_closed_{};
    galactic::SeatId summary_closed_seat_{};
    std::deque<std::shared_ptr<const sim::tactical::TacticalSnapshot>> battle_snapshots_;
    LiveEventLog battle_events_{LiveEventLog::Bounds{}};
    LiveScriptHideRequests battle_sub_object_hides_;
    std::deque<LivePresentationCall> battle_sound_calls_;
    std::uint64_t battle_sound_drops_{};
    // The child battle's script presentation since the viewer last took it (story camera, letterbox and fade, lock controls,
    // the story battle's objectives and text, presentation calls); local presentation only, never saved or hashed.
    struct BattleScriptPresentation {
        std::vector<LiveStoryRequest> story;
        std::vector<LiveStoryPresentationRequest> story_presentation;
        std::vector<LivePresentationCall> calls;
    } battle_script_presentation_;
    std::optional<sim::galactic::story::Goals> battle_goals_; // a story battle's own objective list, numbered as the galaxy's

    // The battle scripts' presentation, and a story battle's text and objective rewards (script_presentation::story_battle).
    // Bounded: the newest count.
    void publish_battle_presentation(const std::vector<script::authoritative::ScriptCommand>& commands, const std::uint64_t tick) {
        auto& out = battle_script_presentation_;
        const auto keep = [](auto& list, auto made) {
            list.insert(list.end(), std::make_move_iterator(made.begin()), std::make_move_iterator(made.end()));
            constexpr std::size_t bound = 256;
            if (list.size() > bound) list.erase(list.begin(), list.end() - static_cast<std::ptrdiff_t>(bound));
        };
        keep(out.story, script_presentation::story(commands, tick));
        keep(out.story_presentation, script_presentation::lock_controls(commands, tick));
        // The audio calls have their own queue (battle_sound_calls_), so a burst of sounds cannot push radar blips out of this one.
        auto calls = script_presentation::calls(commands, tick);
        std::erase_if(calls, [](const LivePresentationCall& call) { return is_script_audio_call(call.name); });
        keep(out.calls, std::move(calls));
        keep(out.story_presentation, script_presentation::story_battle(commands, battle_goals_, tick));
    }
    std::uint64_t galactic_cursor_{};
    std::deque<LiveGalacticEvent> galactic_events_;
    LiveStoryFeed story_feed_;
    LiveStoryPause story_pause_;
    // WST-73: the movie the story waited for after the last step, and the one whose end is on its way to it; guarded by mutex_.
    std::uint64_t story_movie_{}, story_movie_reported_{};
    static constexpr std::size_t particle_retention = 4096;
    std::uint64_t particle_cursor_{};
    std::deque<std::pair<std::uint64_t, campaign::GameParticleAttach>> particle_feed_;
    std::uint64_t click_revision_{};
    std::uint64_t session_starts_{};
    std::atomic<std::uint64_t> tray_refresh_epoch_{};
    std::optional<std::vector<sim::galactic::story::ExtraText>> story_extra_texts_; // guarded by mutex_
    std::uint64_t story_extra_text_revision_{};
    std::shared_ptr<const std::vector<std::string>> click_listeners_; // upper-cased, sorted; guarded by mutex_
    // WST-108..110: the story's speech lines as of the last step, replaced only when they change; guarded by mutex_.
    std::shared_ptr<const sim::galactic::story::SpeechQueue> story_speech_;
    std::shared_ptr<const LiveBattleStorySpeech> battle_story_speech_;
    std::shared_ptr<const campaign::PendingLandMission> pending_land_mission_; // WST-123, guarded by mutex_
    std::vector<galactic::GalacticFeedbackNotice> pending_feedback_; // simulation thread only
    GalacticApproachThrottle approach_throttle_;
    std::map<galactic::PlanetId, galactic::PlayerId> published_owners_;
    std::map<sim::tactical::PlayerId, std::deque<std::shared_ptr<const LiveFog>>> battle_fog_;
    std::vector<sim::StateHash> battle_hashes_;
    std::vector<sim::tactical::TypeId> battle_base_types_;
    sim::EntityId ready_conflict_{};
    sim::galactic::SeatId battle_seat_{};
    bool battle_paused_{true};
    std::uint32_t battle_rate_{30};
    std::deque<LiveTickCost> costs_;
    // #8058 diagnostics (write-only; the simulation thread is the only producer).
    core::perf_diag::SimFeed feed_;
    // #8058 P6: with a telemetry feed running, the writer drains feed_ (declared after it: detached before it dies).
    core::perf_diag::FeedAttachment feed_attachment_{feed_, "galactic", options_.workers};
    core::perf_diag::ThreadCpuStamp cpu_start_{};
    double pace_lag_ms_{};
    bool clock_reset_{}, diag_in_battle_{}, gc_profile_owned_{}, gc_previous_valid_{};
    std::uint64_t diag_tick_{};
    gc_profile::Snapshot gc_previous_{};
    struct DiagIds final {
        core::perf_diag::PhaseId source{}, step{};
        std::array<core::perf_diag::PhaseId, gc_profile::names.size()> gc{};
        bool ready{};
    } diag_ids_;
    std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t)> battle_source_;
    // #10201: the local player's reinforcement call-ins made while the battle is paused (solo play), and how they went. Guarded
    // like battle_source_ (source_mutex_ and mutex_ to write, either to read).
    std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t)> battle_paused_source_;
    std::function<void(std::vector<sim::tactical::PlayerCommand>, std::vector<sim::tactical::PlayerCommand>)> battle_paused_done_;
    std::map<galactic::SeatId, TacticalFeed::ExecutionObserver> battle_execution_observers_; // observation only
    struct PauseRequest { bool paused{}; std::uint64_t since{}; };
    static constexpr std::uint64_t pause_request_release_ticks = 2 * eawr::net::ClockThrottle::pause_debounce_ticks;
    std::map<galactic::SeatId, PauseRequest> battle_pause_requests_; // local requested state while agreed input is in flight
    std::vector<LiveGameOrder> order_inbox_;
    std::vector<galactic::GameCommand> command_inbox_;
    std::map<galactic::SeatId, std::uint64_t> sequences_;
    std::deque<sim::StateHash> hashes_; // the newest Options::tick_hash_history ticks (0: every tick)
    std::vector<core::Diagnostic> rejected_;
    std::optional<core::Diagnostic> failure_;
    std::uint64_t target_{};
    bool stopping_{};
    bool stopped_{}; // join_mutex_
    bool ended_{};
    bool opening_{};
    bool opening_movie_finished_{};
    bool presentation_ready_{};
    bool settle_switch_{};                                                 // the host refused a campaign switch (WST-95)
    std::shared_ptr<const campaign::CampaignSwitchRequest> campaign_switch_pub_; // the request frame() publishes until settled
    std::thread thread_;
    struct DiskSave {
        std::uint64_t token{};
        LiveSaveRequest request;
        checkpoint::Checkpoint snapshot;
        std::shared_ptr<SaveWriteTimes> times{};
        std::shared_ptr<const SaveNames> names{};
        std::thread::id capture_thread{std::this_thread::get_id()};
    };
    std::thread disk_thread_;
    std::condition_variable disk_wake_;
    bool disk_stopping_{};
    std::deque<DiskSave> disk_saves_;
    std::uint64_t save_token_{};
    std::map<std::uint64_t, LiveSaveRequest> save_requests_;
    std::map<std::uint64_t, LiveSaveOutcome> save_outcomes_;
    save_detail::Input restored_input_;

    static core::Result<galactic::TacticalLayerCommand> tactical_payload(const campaign::ConflictRecord& conflict,
        sim::tactical::PlayerCommand command, const galactic::SeatId seat) {
        using Result = core::Result<galactic::TacticalLayerCommand>;
        namespace tactical = sim::tactical;
        // Borrowed human input is authenticated by its feed, including direct
        // LiveOrder callers that do not carry scheduler provenance yet.
        if (command.origin == tactical::CommandOrigin::engine
            || (command.issuing_seat.value != 0 && command.issuing_seat != seat))
            return Result::failure(diagnostic(tactical::diagnostic_codes::invalid_issuer,
                "Dropped child order with forged controller provenance."));
        if (conflict.tactical.controllers && command.origin == tactical::CommandOrigin::ordinary) {
            command.origin = tactical::CommandOrigin::seat;
            command.issuing_seat = seat;
        }
        // Encode the body against the actual child setup. A players-only scratch
        // replay loses controller/queue identities and rejects valid co-op input.
        auto body = tactical::encode_command_body(command, conflict.tactical);
        if (!body && command.debug) { // #9969: a console command the local encoding refuses says so (shape, permission)
            auto refused = body.error();
            refused.message = tactical::console_refusal_prefix(seat.value) + refused.message;
            return Result::failure(std::move(refused));
        }
        if (!body) return Result::failure(body.error());
        return Result::success({conflict.id, tactical::command_body_opcode(command), std::move(body).value()});
    }
};

class LiveGameSession::Impl::Feed final : public TacticalFeed {
public:
    // `player` is the battle player the seat commands (0 for a seat that only watches); `view_player` is the perspective
    // its fog and snapshot follow: the same player, or the agreed observer perspective of a spectating seat.
    Feed(std::shared_ptr<Impl> owner, std::shared_ptr<const campaign::ConflictRecord> conflict,
        galactic::SeatId seat, sim::tactical::PlayerId player, sim::tactical::PlayerId view_player)
        : owner_(std::move(owner)), conflict_(std::move(conflict)), seat_(seat), player_(player), view_player_(view_player) {}
    bool current() const { return owner_->active_conflict_ && owner_->active_conflict_->id == conflict_->id; }
    std::vector<LiveSubObjectHideRequest> take_sub_object_hide_requests() override {
        const std::lock_guard lock(owner_->mutex_);
        return current() ? owner_->battle_sub_object_hides_.take() : std::vector<LiveSubObjectHideRequest>{};
    }
    std::vector<LivePresentationCall> take_audio_calls() override {
        const std::lock_guard lock(owner_->mutex_);
        if (!current()) return {};
        std::vector<LivePresentationCall> out(std::make_move_iterator(owner_->battle_sound_calls_.begin()),
            std::make_move_iterator(owner_->battle_sound_calls_.end()));
        owner_->battle_sound_calls_.clear();
        return out;
    }
    std::uint64_t take_presentation_drops() override {
        const std::lock_guard lock(owner_->mutex_);
        return current() ? std::exchange(owner_->battle_sound_drops_, 0) : 0;
    }
    std::vector<LiveStoryRequest> take_story_requests() override {
        const std::lock_guard lock(owner_->mutex_);
        return current() ? std::exchange(owner_->battle_script_presentation_.story, {}) : std::vector<LiveStoryRequest>{};
    }
    std::vector<LiveStoryPresentationRequest> take_story_presentation_requests() override {
        const std::lock_guard lock(owner_->mutex_);
        return current() ? std::exchange(owner_->battle_script_presentation_.story_presentation, {}) : std::vector<LiveStoryPresentationRequest>{};
    }
    std::vector<LivePresentationCall> take_presentation_calls() override {
        const std::lock_guard lock(owner_->mutex_);
        return current() ? std::exchange(owner_->battle_script_presentation_.calls, {}) : std::vector<LivePresentationCall>{};
    }
    bool running() const { return !owner_->stopping_ && current() && owner_->frame_.conflict && owner_->frame_.conflict->id == conflict_->id; }
    std::optional<AgreedPacing> agreed_pacing() const override {
        if (!owner_->options_.step_driver) return {};
        const std::lock_guard lock(owner_->mutex_);
        return running() ? std::optional(AgreedPacing{owner_->battle_paused_, owner_->battle_rate_}) : std::nullopt;
    }
    void set_execution_observer(ExecutionObserver observer) override {
        if (!owner_->options_.step_driver) return;
        const std::lock_guard lock(owner_->mutex_);
        if (!running() || player_ == 0) return;
        if (observer) owner_->battle_execution_observers_[seat_] = std::move(observer);
        else owner_->battle_execution_observers_.erase(seat_);
    }
    void submit(LiveOrder order) override { (void)try_submit(std::move(order)); }
    // #8864 (D11): while an uninvolved human is still choosing a side the child sits at tick zero and no seat has a battle
    // view, so the agreed step would refuse the order anyway. Refuse it here with a plain notice instead of sending it.
    core::Result<void> try_submit(LiveOrder order) override {
        const std::lock_guard lock(owner_->mutex_);
        if (running() && player_ != 0 && join_open()) {
            join_notice_ = diagnostic("EAWR-PLATFORM-0600",
                "Order refused: the battle has not started, a player is still choosing a side. Try again in a moment.");
            return core::Result<void>::failure(*join_notice_);
        }
        join_notice_.reset();
        submit_locked(std::move(order));
        return core::Result<void>::success();
    }
    std::optional<core::Diagnostic> submission_notice() const override {
        const std::lock_guard lock(owner_->mutex_);
        return join_notice_ && running() && join_open() ? join_notice_ : std::nullopt;
    }
    void submit_locked(LiveOrder order) {
        if (!running() || player_ == 0 || order.issuer != player_) return;
        const auto tick = owner_->battle_frame_.latest->completed_tick();
        if (order.tick && *order.tick < tick) {
            owner_->rejected_.push_back(diagnostic(galactic::diagnostic_codes::late_command, "child tick already executed"));
            return;
        }
        sim::tactical::PlayerCommand command{{order.tick.value_or(tick), player_, 1}, std::move(order.units), std::move(order.payload)};
        // Untimed input belongs to the owner's next inbox drain. The published
        // tick may already be executing when presentation submits an order.
        // Explicit child ticks retain their exact parent-clock mapping.
        const std::optional<std::uint64_t> due = order.tick
            ? std::optional(owner_->frame_.session_tick + (command.key.tick > tick ? command.key.tick - tick : 0))
            : std::nullopt;
        auto payload = tactical_payload(*conflict_, std::move(command), seat_);
        if (!payload) { owner_->rejected_.push_back(payload.error()); return; }
        owner_->order_inbox_.push_back({seat_, std::move(payload).value(), due});
        owner_->wake_.notify_all();
    }
    void advance_to(std::uint64_t tick) override {
        const std::lock_guard lock(owner_->mutex_);
        if (!running()) return;
        const auto child_tick = owner_->battle_frame_.latest->completed_tick();
        if (tick > child_tick) owner_->target_ = std::max(owner_->target_, owner_->frame_.session_tick + tick - child_tick);
        owner_->wake_.notify_all();
    }
    void set_paused(bool paused) override {
        if (player_ == 0) return;
        if (owner_->options_.step_driver) {
            const std::lock_guard lock(owner_->mutex_);
            const auto pending = owner_->battle_pause_requests_.find(seat_);
            const auto requested = pending == owner_->battle_pause_requests_.end() ? owner_->battle_paused_ : pending->second.paused;
            if (running() && paused != requested) {
                galactic::CommandPayload control = paused ? galactic::CommandPayload{galactic::PauseGalaxy{}}
                                                         : galactic::CommandPayload{galactic::ResumeGalaxy{}};
                owner_->order_inbox_.push_back({seat_, std::move(control), {}});
                owner_->battle_pause_requests_[seat_] = {paused, owner_->frame_.session_tick};
                owner_->wake_.notify_all();
            }
            return;
        }
        { const std::lock_guard lock(owner_->mutex_); if (running()) owner_->battle_paused_ = paused
            && !(owner_->battle_frame_.latest && owner_->battle_frame_.latest->outcome()); }
        owner_->wake_.notify_all();
    }
    bool paused() const override {
        const std::lock_guard lock(owner_->mutex_);
        return running() && owner_->battle_paused_;
    }
    void set_target_rate(std::uint32_t rate) override {
        if (player_ == 0) return;
        const std::lock_guard lock(owner_->mutex_);
        if (owner_->options_.step_driver) {
            if (running()) {
                const auto maximum = static_cast<std::uint32_t>(galactic::max_speed_factor_raw / sim::math::Fixed::scale)
                    * sim::tactical::logical_frames_per_second;
                const auto factor = sim::math::Fixed::from_ratio(std::clamp(rate, 1U, maximum),
                    sim::tactical::logical_frames_per_second).value();
                owner_->order_inbox_.push_back({seat_, galactic::SetSpeed{true, factor}, {}});
                owner_->wake_.notify_all();
            }
            return;
        }
        if (running()) owner_->battle_rate_ = std::clamp(rate, 1U, 1000U);
    }
    // The child ending barrier belongs to GameSession; the view can freeze its
    // results frame while the owner performs the one deterministic return tick.
    void halt_at(std::uint64_t) override {}
    std::optional<std::uint64_t> halt_tick() const override { return {}; }
    bool wait_for(std::uint64_t tick, std::chrono::milliseconds timeout) const override {
        std::unique_lock lock(owner_->mutex_);
        owner_->published_.wait_for(lock, timeout, [&] {
            return !running() || owner_->failure_ || owner_->stopping_
                || (owner_->battle_frame_.latest && owner_->battle_frame_.latest->completed_tick() >= tick);
        });
        return current() && owner_->battle_frame_.latest && owner_->battle_frame_.latest->completed_tick() >= tick;
    }
    LiveFrame frame() const override {
        const std::lock_guard lock(owner_->mutex_);
        return current() ? owner_->battle_frame_ : LiveFrame{};
    }
    std::shared_ptr<const sim::tactical::TacticalSnapshot> snapshot_at(std::uint64_t tick) const override {
        const std::lock_guard lock(owner_->mutex_);
        if (current()) for (const auto& snapshot : owner_->battle_snapshots_) if (snapshot->completed_tick() == tick) return snapshot;
        return {};
    }
    LiveSession::SnapshotHistory history_copy() const override {
        const std::lock_guard lock(owner_->mutex_);
        return current() ? LiveSession::SnapshotHistory(owner_->battle_snapshots_.begin(), owner_->battle_snapshots_.end())
                         : LiveSession::SnapshotHistory{};
    }
    std::shared_ptr<const LiveFog> fog_at(std::uint64_t tick) const override {
        const std::lock_guard lock(owner_->mutex_);
        if (current()) if (const auto found = owner_->battle_fog_.find(view_player_); found != owner_->battle_fog_.end())
            for (const auto& fog : found->second) if (fog->tick == tick) return fog;
        return {};
    }
    LiveEvents events_after(std::uint64_t after, std::uint64_t through) const override {
        const std::lock_guard lock(owner_->mutex_);
        return current() ? owner_->battle_events_.after(after, through) : LiveEvents{};
    }
    std::vector<LiveTickCost> tick_costs_after(std::uint64_t) const override { return {}; }
    std::uint64_t completed_tick() const override { const auto value = frame(); return value.latest ? value.latest->completed_tick() : 0; }
    std::optional<core::Diagnostic> failure() const override { const std::lock_guard lock(owner_->mutex_); return owner_->failure_; }
    std::vector<core::Diagnostic> rejected_orders() const override { const std::lock_guard lock(owner_->mutex_); return owner_->rejected_; }
    std::size_t worker_count() const noexcept override { return owner_->options_.workers; }
    LiveScriptReport script_report() const override { return {}; }
    void stop() override {
        // Wait for a callback already in flight before its view/scheduler dies.
        const std::lock_guard source_lock(owner_->source_mutex_);
        const std::lock_guard lock(owner_->mutex_);
        if (current()) {
            if (owner_->battle_seat_ == seat_) {
                owner_->battle_source_ = {}; owner_->battle_paused_source_ = {}; owner_->battle_paused_done_ = {};
            }
            owner_->battle_execution_observers_.erase(seat_);
            owner_->battle_pause_requests_.erase(seat_);
        }
    }
    std::vector<std::string> tick_hashes() const override {
        const std::lock_guard lock(owner_->mutex_);
        std::vector<std::string> result;
        if (current()) for (const auto& hash : owner_->battle_hashes_) result.push_back(hash.get());
        return result;
    }
    sim::tactical::TacticalReplay record() const override {
        const std::lock_guard state_lock(owner_->state_mutex_);
        const std::lock_guard lock(owner_->mutex_);
        if (current() && owner_->session_) if (auto replay = owner_->session_->battle_record()) return *replay;
        return {conflict_->tactical, 0, {}};
    }
    sim::tactical::TacticalReplay failure_record() const override { return record(); }
    std::optional<bool> reinforcement_point(sim::tactical::PlayerId player, sim::tactical::TypeId type,
        const sim::math::Vec3& point, std::optional<sim::math::Fixed> facing) const override {
        std::unique_lock state_lock(owner_->state_mutex_, std::try_to_lock);
        if (!state_lock.owns_lock()) return {};
        const std::lock_guard lock(owner_->mutex_);
        const auto* world = running() ? owner_->session_->battle() : nullptr;
        if (!world || player != player_ || player_ == 0) return false;
        const auto result = world->reinforcement_point(player, type, point, nullptr, facing);
        return result ? std::optional(result.value()) : std::optional(false);
    }
    // #12420: a campaign battle's collision overlay, copied like the point verdict above.
    std::shared_ptr<const sim::tactical::CollisionOverlayData> collision_overlay(
        const sim::tactical::CollisionOverlayFilter filter, const std::optional<std::uint64_t> drawn_tick) const override {
        const std::unique_lock state_lock(owner_->state_mutex_, std::try_to_lock);
        if (!state_lock.owns_lock()) return nullptr;
        const std::lock_guard lock(owner_->mutex_);
        const auto* world = running() ? owner_->session_->battle() : nullptr;
        return world == nullptr ? nullptr : sim::tactical::next_collision_overlay(*world, filter, drawn_tick);
    }
    // #10000: the drop of a reinforcement waits for the simulation (one event), like production_view below.
    bool reinforcement_point_wait(sim::tactical::PlayerId player, sim::tactical::TypeId type,
        const sim::math::Vec3& point, std::optional<sim::math::Fixed> facing) const override {
        const std::lock_guard state_lock(owner_->state_mutex_);
        const std::lock_guard lock(owner_->mutex_);
        const auto* world = running() ? owner_->session_->battle() : nullptr;
        if (!world || player != player_ || player_ == 0) return false;
        const auto result = world->reinforcement_point(player, type, point, nullptr, facing);
        return result && result.value();
    }
    LiveSession::ProductionView production_view(sim::tactical::PlayerId player, sim::tactical::TypeId type) const override {
        const std::lock_guard state_lock(owner_->state_mutex_);
        const std::lock_guard lock(owner_->mutex_);
        const auto* world = running() ? owner_->session_->battle() : nullptr;
        if (!world || player != player_) return {};
        return {world->production_counts(player, type), world->snapshot()};
    }
    void command_source(std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t)> source) override {
        const std::lock_guard source_lock(owner_->source_mutex_);
        const std::lock_guard lock(owner_->mutex_);
        if (running() && player_ != 0) { owner_->battle_seat_ = seat_; owner_->battle_source_ = std::move(source); }
    }
    void paused_command_source(std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t)> source,
        std::function<void(std::vector<sim::tactical::PlayerCommand>, std::vector<sim::tactical::PlayerCommand>)> done) override {
        // Only a solo game pauses its battle locally; a lockstep game keeps TP-MP04 (the agreed pause freezes the child).
        if (owner_->options_.step_driver) return;
        const std::lock_guard source_lock(owner_->source_mutex_);
        const std::lock_guard lock(owner_->mutex_);
        if (running() && player_ != 0 && owner_->battle_seat_ == seat_) {
            owner_->battle_paused_source_ = std::move(source); owner_->battle_paused_done_ = std::move(done);
        }
    }
    void configure_notifications(std::vector<sim::tactical::TypeId> types) override {
        const std::lock_guard lock(owner_->mutex_);
        if (running()) owner_->battle_base_types_ = std::move(types);
    }
private:
    std::shared_ptr<Impl> owner_;
    std::shared_ptr<const campaign::ConflictRecord> conflict_;
    galactic::SeatId seat_{};
    sim::tactical::PlayerId player_{}, view_player_{};
    mutable std::optional<core::Diagnostic> join_notice_; // guarded by owner_->mutex_
    bool join_open() const {
        const auto& join = owner_->frame_.battle_join;
        return join && !join->resolved && join->conflict == conflict_->id;
    }
};

std::shared_ptr<TacticalFeed> LiveGameSession::battle_feed(sim::EntityId conflict, galactic::SeatId seat) {
    const std::lock_guard lock(impl_->mutex_);
    const auto record = impl_->frame_.conflict;
    if (!record || record->id != conflict) return {};
    const auto binding = std::find_if(record->seats.begin(), record->seats.end(), [seat](const auto& row) { return row.seat == seat; });
    if (binding == record->seats.end()) return {};
    if (binding->player == 0) {
        const auto& frame = impl_->frame_;
        if (!frame.latest) return {};
        const auto& control = frame.latest->seat_control();
        if (!control || !control->battle || !control->battle->resolved || !control->battle->ready_resolved || !control->battle->first_player ||
            control->battle->conflict != conflict ||
            std::none_of(frame.latest->seats().begin(), frame.latest->seats().end(), [&](const auto& row) {
                return row.seat_id == seat && row.active && row.kind == sim::SeatKind::human;
            }) ||
            !std::any_of(control->battle->joins.begin(), control->battle->joins.end(), [&](const auto& row) {
                return row.seat == seat && row.side == galactic::BattleJoinSide::spectate;
            })) return {};
        return std::make_shared<Impl::Feed>(impl_, record, seat, 0, control->battle->first_player);
    }
    return std::make_shared<Impl::Feed>(impl_, record, seat, binding->player, binding->player);
}
void LiveGameSession::battle_ready(sim::EntityId conflict) {
    { const std::lock_guard lock(impl_->mutex_);
        const auto loading = impl_->loading_.view();
        if (impl_->frame_.conflict && impl_->frame_.conflict->id == conflict
            && (!loading || loading->outcome == CampaignLoadingOutcome::succeeded)) impl_->ready_conflict_ = conflict;
    }
    impl_->wake_.notify_all();
}

std::chrono::nanoseconds LiveGameSession::tick_interval(const sim::math::Fixed speed) noexcept {
    const auto raw = std::clamp(speed.raw(), std::int64_t{1}, galactic::max_speed_factor_raw);
    return std::chrono::nanoseconds(std::max(std::int64_t{1},
        (std::int64_t{1'000'000'000} * sim::math::Fixed::scale) / (galactic::galactic_frames_per_second * raw)));
}

core::Result<std::unique_ptr<LiveGameSession>> LiveGameSession::start(const galactic::GalacticSetup& setup, Options options) {
    using Result = core::Result<std::unique_ptr<LiveGameSession>>;
    if (options.workers == 0 || options.workers > ThreadWorkerAdapter::max_worker_count
        || options.readiness_timeout <= std::chrono::milliseconds::zero()) {
        return Result::failure(diagnostic(galactic::diagnostic_codes::worker_failure, "invalid live game worker count or readiness timeout"));
    }
    std::optional<std::uint64_t> previous_entry;
    std::set<sim::EntityId> conflict_ids;
    for (const auto& entry : options.entries) {
        if (entry.tick >= galactic::galactic_max_ticks || (previous_entry && entry.tick <= *previous_entry)
            || !conflict_ids.insert(entry.conflict.id).second) {
            return Result::failure(diagnostic(galactic::diagnostic_codes::invalid_setup,
                "live conflict entries need unique IDs and strictly increasing in-range ticks"));
        }
        previous_entry = entry.tick;
    }
    if (const auto refusal = lockstep_options_refusal(options)) return Result::failure(*refusal);
    auto created = campaign::GameSession::create(setup);
    if (!created) return Result::failure(created.error());
    try {
        if (options.services && options.services->configure) {
            auto configured = options.services->configure(created.value());
            if (!configured) return Result::failure(configured.error());
        }
        if (options.services && options.services->configure_native_ai) {
            auto configured = options.services->configure_native_ai(created.value());
            if (!configured) return Result::failure(configured.error());
        }
        auto impl = std::make_shared<Impl>(std::move(created).value(), std::move(options));
        impl->start();
        return Result::success(std::unique_ptr<LiveGameSession>(new LiveGameSession(std::move(impl))));
    } catch (const std::exception& error) {
        return Result::failure(diagnostic(galactic::diagnostic_codes::worker_failure, error.what()));
    } catch (...) {
        return Result::failure(diagnostic(galactic::diagnostic_codes::worker_failure, "live game initialization threw"));
    }
}

core::Result<std::unique_ptr<LiveGameSession>> LiveGameSession::start(
    std::shared_ptr<PreparedLiveAgreement> prepared, Options options) {
    using Result = core::Result<std::unique_ptr<LiveGameSession>>;
    auto session = prepared ? prepared->session : nullptr;
    if (!session || session->completed_tick() != prepared->initial_tick || !options.step_driver || !options.entries.empty())
        return Result::failure(diagnostic(galactic::diagnostic_codes::invalid_setup,
            "An agreed live campaign needs its prepared boundary session and lockstep driver."));
    if (options.workers == 0 || options.workers > ThreadWorkerAdapter::max_worker_count
        || options.readiness_timeout <= std::chrono::milliseconds::zero())
        return Result::failure(diagnostic(galactic::diagnostic_codes::worker_failure, "invalid live game worker count or readiness timeout"));
    if (const auto refusal = lockstep_options_refusal(options)) return Result::failure(*refusal);
    try {
        if (options.load_note_sink) options.load_note_sink(prepared->load_notes);
        auto impl = std::make_shared<Impl>(std::move(session), std::move(options));
        impl->start();
        return Result::success(std::unique_ptr<LiveGameSession>(new LiveGameSession(std::move(impl))));
    } catch (const std::exception& error) {
        return Result::failure(diagnostic(galactic::diagnostic_codes::worker_failure, error.what()));
    } catch (...) {
        return Result::failure(diagnostic(galactic::diagnostic_codes::worker_failure, "live game initialization threw"));
    }
}

core::Result<std::unique_ptr<LiveGameSession>> LiveGameSession::start(campaign::CampaignRoot root, Options options) {
    using Result = core::Result<std::unique_ptr<LiveGameSession>>;
    if (!root.game() || !root.plan() || root.game()->completed_tick() != 0)
        return Result::failure(diagnostic(galactic::diagnostic_codes::invalid_setup, "live campaign needs an initialized tick-zero root"));
    if (options.workers == 0 || options.workers > ThreadWorkerAdapter::max_worker_count
        || options.readiness_timeout <= std::chrono::milliseconds::zero())
        return Result::failure(diagnostic(galactic::diagnostic_codes::worker_failure, "invalid live game worker count or readiness timeout"));
    std::optional<std::uint64_t> previous_entry;
    std::set<sim::EntityId> conflict_ids;
    for (const auto& entry : options.entries) {
        if (entry.tick >= galactic::galactic_max_ticks || (previous_entry && entry.tick <= *previous_entry)
            || !conflict_ids.insert(entry.conflict.id).second)
            return Result::failure(diagnostic(galactic::diagnostic_codes::invalid_setup,
                "live conflict entries need unique IDs and strictly increasing in-range ticks"));
        previous_entry = entry.tick;
    }
    if (const auto refusal = lockstep_options_refusal(options)) return Result::failure(*refusal);
    try {
        if (options.services && options.services->configure) {
            auto configured = options.services->configure(*root.game());
            if (!configured) return Result::failure(configured.error());
        }
        if (options.services && options.services->configure_native_ai) {
            auto configured = options.services->configure_native_ai(*root.game());
            if (!configured) return Result::failure(configured.error());
        }
        if (options.load_note_sink) options.load_note_sink(root.load_notes());
        auto impl = std::make_shared<Impl>(std::move(root), std::move(options));
        impl->start();
        return Result::success(std::unique_ptr<LiveGameSession>(new LiveGameSession(std::move(impl))));
    } catch (const std::exception& error) {
        return Result::failure(diagnostic(galactic::diagnostic_codes::worker_failure, error.what()));
    } catch (...) {
        return Result::failure(diagnostic(galactic::diagnostic_codes::worker_failure, "live game initialization threw"));
    }
}

core::Result<std::unique_ptr<LiveGameSession>> LiveGameSession::start(
    std::unique_ptr<PreparedLiveCampaign> prepared, Options options) {
    if (!prepared) return core::Result<std::unique_ptr<LiveGameSession>>::failure(
        diagnostic(galactic::diagnostic_codes::invalid_setup, "live campaign owner is missing"));
    if (options.load_note_sink && !prepared->impl_->space_load_notes.empty())
        options.load_note_sink(prepared->impl_->space_load_notes);
    if (!options.services) options.services = prepared->impl_->services;
    if (!options.fault_files) options.fault_files = prepared->impl_->files;
    if (!options.saves.campaign) options.saves.campaign = std::move(prepared->impl_->saved_campaign);
    return start(std::move(prepared->impl_->root), std::move(options));
}
LiveGameSession::LiveGameSession(std::shared_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
core::Result<std::unique_ptr<LiveGameSession>> LiveGameSession::start(
    std::unique_ptr<PreparedLiveRestore> prepared, Options options) {
    using Result = core::Result<std::unique_ptr<LiveGameSession>>;
    if (!prepared || options.workers == 0 || options.workers > ThreadWorkerAdapter::max_worker_count
        || options.readiness_timeout <= std::chrono::milliseconds::zero() || !options.entries.empty())
        return Result::failure(diagnostic(galactic::diagnostic_codes::invalid_setup, "Invalid restored live owner/options."));
    // Agreed multiplayer saves and resume are GCMP-17; a restored session keeps its local pacer.
    if (options.step_driver)
        return Result::failure(diagnostic("EAWR-PLATFORM-0600", "A restored live game cannot run under a lockstep driver yet."));
    try {
        // Restore already installed fresh adapters and applied the explicit player prologue.
        options.services = prepared->impl_->services;
        if (options.saves.directory.empty()) options.saves = prepared->impl_->saves;
        if (!options.saves.campaign) options.saves.campaign = prepared->impl_->saves.campaign; // #3035
        if (options.load_note_sink && !prepared->impl_->restored.load_notes.empty())
            options.load_note_sink(prepared->impl_->restored.load_notes); // #8946
        if (options.load_note_sink && !prepared->impl_->restored.mod_findings.empty()) {
            std::vector<core::LoadNote> notes;
            for (const auto& finding : prepared->impl_->restored.mod_findings) {
                core::LoadNote note;
                note.code = "EAWR-LOAD-MODS";
                note.object = finding.mod.name;
                note.message = mods::describe_finding(finding);
                notes.push_back(std::move(note));
            }
            options.load_note_sink(notes);
        }
        auto impl = std::make_shared<Impl>(std::move(prepared->impl_->restored.session), std::move(options));
        impl->restored_input_ = std::move(prepared->impl_->input);
        impl->start();
        return Result::success(std::unique_ptr<LiveGameSession>(new LiveGameSession(std::move(impl))));
    } catch (const std::exception& error) {
        return Result::failure(diagnostic(galactic::diagnostic_codes::worker_failure, error.what()));
    }
}
bool LiveGameSession::battle_paused(sim::EntityId conflict) const {
    const std::lock_guard lock(impl_->mutex_);
    return impl_->frame_.conflict && impl_->frame_.conflict->id == conflict && impl_->battle_paused_;
}
bool LiveGameSession::battle_is_ready(sim::EntityId conflict) const {
    const std::lock_guard lock(impl_->mutex_);
    return impl_->frame_.conflict && impl_->frame_.conflict->id == conflict && impl_->ready_conflict_ == conflict;
}
void LiveGameSession::reconcile_battle_summary(galactic::SeatId observer, sim::EntityId acknowledged) {
    const std::lock_guard lock(impl_->mutex_);
    if (!impl_->options_.await_presentation || impl_->presentation_ready_ || !acknowledged
        || impl_->frame_.summary_hold != acknowledged) return;
    impl_->order_inbox_.push_back({observer, galactic::BattleSummaryAcknowledge{acknowledged}, {}});
}
void LiveGameSession::begin_opening() {
    {
        const std::lock_guard lock(impl_->mutex_);
        if (!impl_->options_.await_presentation || impl_->presentation_ready_ || impl_->options_.pacing != Pacing::real_time) return;
        impl_->opening_ = true;
    }
    impl_->wake_.notify_all();
}
void LiveGameSession::presentation_ready() {
    {
        const std::lock_guard lock(impl_->mutex_);
        impl_->opening_ = false;
        impl_->opening_movie_finished_ = false;
        impl_->presentation_ready_ = true;
    }
    impl_->wake_.notify_all();
}
LiveGameSession::~LiveGameSession() { stop(); }
std::uint64_t LiveGameSession::request_save(LiveSaveRequest request) {
    // #8807: after a lost match this peer may still write its last agreed state. Take the simulation owner first (lock order:
    // state_mutex_ before mutex_) and capture before the publication lock, so the UI never waits on it for the capture.
    std::optional<core::Result<checkpoint::Checkpoint>> local;
    std::uint64_t local_tick{};
    const auto& driver = impl_->options_.step_driver;
    // A save already in flight, or a stopping session, refuses the request below: do not pay for a capture it would discard.
    const bool refused_early = [&] {
        const std::lock_guard lock(impl_->mutex_);
        return impl_->stopping_ || std::any_of(impl_->save_outcomes_.begin(), impl_->save_outcomes_.end(), [](const auto& row) {
            return row.second.phase == LiveSavePhase::requested || row.second.phase == LiveSavePhase::captured;
        });
    }();
    if (!refused_early && driver && !driver->may_save(request.seat) && driver->local_save_open()
        && !impl_->options_.saves.directory.empty() && save_detail::valid_name(request.name)) {
        const std::lock_guard state_lock(impl_->state_mutex_);
        local = impl_->capture_local_save(request);
        if (impl_->session_) local_tick = impl_->session_->completed_tick();
    }
    const std::lock_guard lock(impl_->mutex_);
    if (impl_->save_token_ >= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return 0;
    const auto token = ++impl_->save_token_;
    LiveSaveOutcome outcome{token, impl_->frame_.session_tick, request.name, LiveSavePhase::requested, {}};
    const bool busy = std::any_of(impl_->save_outcomes_.begin(), impl_->save_outcomes_.end(), [](const auto& row) {
        return row.second.phase == LiveSavePhase::requested || row.second.phase == LiveSavePhase::captured;
    });
    if (driver && !driver->may_save(request.seat)) {
        if (local && !busy && !impl_->stopping_) {
            outcome.local_continuation = true; outcome.completed_tick = local_tick;
            if (!*local) { outcome.phase = LiveSavePhase::failed; outcome.diagnostic = local->error(); }
            else {
                outcome.phase = LiveSavePhase::captured;
                impl_->queue_disk_save(token, std::move(request), std::move(*local).value());
            }
        } else {
            outcome.phase = LiveSavePhase::rejected;
            outcome.diagnostic = diagnostic("EAWR-PLATFORM-0600", "This seat cannot save the multiplayer campaign.");
        }
    } else if (impl_->stopping_ || impl_->ended_ || busy || impl_->options_.saves.directory.empty() || !save_detail::valid_name(request.name)) {
        outcome.phase = LiveSavePhase::rejected;
        outcome.diagnostic = diagnostic("EAWR-SAVE-0103", busy && !impl_->stopping_ && !impl_->ended_
            ? "Another save is still running. Wait until it has finished, then try again."
            : "Save unavailable: the game has ended, there is no save folder, or the name is not valid.");
    } else {
        impl_->order_inbox_.push_back({request.seat, galactic::SaveRequest{static_cast<std::int64_t>(token),
            request.quick, request.autosave, request.prebattle}, {}});
        impl_->save_requests_.emplace(token, std::move(request));
    }
    impl_->save_outcomes_.emplace(token, std::move(outcome));
    // Bound completed outcome history; never discard an in-flight request.
    while (impl_->save_outcomes_.size() > 128) {
        const auto old = std::find_if(impl_->save_outcomes_.begin(), impl_->save_outcomes_.end(), [](const auto& row) {
            return row.second.phase != LiveSavePhase::requested && row.second.phase != LiveSavePhase::captured;
        });
        if (old == impl_->save_outcomes_.end()) break;
        impl_->save_outcomes_.erase(old);
    }
    impl_->wake_.notify_all(); impl_->published_.notify_all(); return token;
}
bool LiveGameSession::cancel_save(const std::uint64_t token, std::string reason) {
    const std::lock_guard lock(impl_->mutex_);
    const auto found = impl_->save_outcomes_.find(token);
    if (found == impl_->save_outcomes_.end() || found->second.phase != LiveSavePhase::requested) return false;
    found->second.phase = LiveSavePhase::failed; found->second.diagnostic = diagnostic("EAWR-SAVE-0105", std::move(reason));
    impl_->save_requests_.erase(token);
    impl_->published_.notify_all();
    return true;
}
bool LiveGameSession::save_barrier_open() const {
    const auto& driver = impl_->options_.step_driver; // set once at construction; the driver answers from any thread
    return driver && driver->save_barrier_open();
}
bool LiveGameSession::leave_settled() const {
    const auto driver = impl_->options_.step_driver; // set once at construction; the driver's own state is mutex-guarded
    return !driver || driver->leave_settled();
}
std::vector<LiveSaveOutcome> LiveGameSession::save_outcomes() const {
    const std::lock_guard lock(impl_->mutex_); std::vector<LiveSaveOutcome> result;
    for (const auto& [token, outcome] : impl_->save_outcomes_) { (void)token; result.push_back(outcome); }
    return result;
}
bool LiveGameSession::wait_save(std::uint64_t token, std::chrono::milliseconds timeout) const {
    std::unique_lock lock(impl_->mutex_);
    const auto terminal = [&] {
        const auto found = impl_->save_outcomes_.find(token);
        return found != impl_->save_outcomes_.end() && found->second.phase != LiveSavePhase::requested
            && found->second.phase != LiveSavePhase::captured;
    };
    impl_->published_.wait_for(lock, timeout, [&] { return terminal() || impl_->failure_; }); return terminal();
}
core::Result<std::vector<LiveSaveSlot>> LiveGameSession::save_slots() const {
    return save_detail::list(impl_->options_.saves.directory);
}
core::Result<void> LiveGameSession::delete_save(std::string_view name) {
    return save_detail::erase(impl_->options_.saves.directory, name);
}
core::Result<std::unique_ptr<PreparedLiveRestore>> LiveGameSession::prepare_load(std::string_view name, bool player_load) const {
    using Result = core::Result<std::unique_ptr<PreparedLiveRestore>>;
    try {
        std::vector<std::uint8_t> bytes;
        auto read = save_detail::read(impl_->options_.saves.directory, name);
        if (!read) { return Result::failure(read.error()); }
        bytes = std::move(read).value();
        auto container = checkpoint::parse_checkpoint(bytes);
        if (!container) return Result::failure(container.error());
        // #10814: the queued input and the offer pool below are read with today's readers; name the version first.
        if ((container.value().header.flags & checkpoint::flag_galaxy) != 0)
            if (auto version = checkpoint::check_galaxy_save_version(container.value(), name); !version)
                return Result::failure(version.error());
        auto input = save_detail::decode_input(container.value());
        if (!input) return Result::failure(input.error());
        checkpoint::Identities identities;
        std::shared_ptr<const CampaignServiceConfiguration> services;
        std::vector<Options::Entry> entries;
        bool fog_off{};
        { const std::lock_guard lock(impl_->state_mutex_);
            if (!impl_->session_) return Result::failure(diagnostic("EAWR-SAVE-0104", "Ended campaign has no live load owner."));
            identities = checkpoint::game_identities(impl_->session_->galaxy().setup());
            services = impl_->options_.services; entries = impl_->options_.entries;
            fog_off = impl_->session_->fog_switched_off(); }
        // #10153: a save of this campaign started from another seed restores with services for the saved seed; they
        // become the loaded game's own. A different campaign keeps these and is refused by identity below.
        if (const auto& header = container.value().header; services && services->for_seed && header.seed != services->seed
            && header.identities.content == identities.content && header.identities.campaign == identities.campaign) {
            auto reseeded = services->for_seed(header.seed, bytes);
            if (!reseeded) return Result::failure(reseeded.error());
            services = std::move(reseeded).value();
        }
        auto options = services ? services->restore : checkpoint::GameLoadOptions{};
        bool legacy_no_native = false;
        if (services && services->restore_without_native) {
            const auto* section = container.value().find(checkpoint::SectionId::galactic_ai);
            if (!section) return Result::failure(diagnostic(galactic::diagnostic_codes::invalid_setup, "Saved galactic AI section is missing."));
            auto saved_ai = campaign::decode_galactic_ai_save(section->bytes);
            if (!saved_ai) return Result::failure(saved_ai.error());
            if (!saved_ai.value().state) {
                options = *services->restore_without_native;
                legacy_no_native = true;
            }
        }
        options.mounted_mods = impl_->options_.saves.mounted_mods_snapshot ? impl_->options_.saves.mounted_mods_snapshot() : impl_->options_.saves.mounted_mods;
        if (!options.configure_native_ai && services)
            options.configure_native_ai = services->configure_native_ai;
        if (options.content == nullptr && !entries.empty()) {
            if (std::all_of(entries.begin(), entries.end(), [](const auto& entry) {
                return entry.script_requirement == campaign::ScriptRequirement::none;
            })) options.script_requirement = campaign::ScriptRequirement::none;
            options.content = [entries](const campaign::ConflictRecord& conflict) {
                const auto at = std::find_if(entries.begin(), entries.end(), [&](const auto& e) { return e.conflict.id == conflict.id; });
                if (at == entries.end()) return core::Result<sim::tactical::TacticalContent>::failure(
                    diagnostic("EAWR-SAVE-0104", "Saved child content is unavailable."));
                return core::Result<sim::tactical::TacticalContent>::success(at->content);
            };
        }
        options.player_load = player_load;
        options.reserved_autosave = player_load && name == "Auto Save"; // WGS-64/142: marks the restore prologue
        // WST-42: the original keeps its fog switch out of the save, in the running program. A game that has it off keeps the
        // saved switch; one that has it on, as the campaign the menu starts for a load always has, turns it on.
        options.fog_on = player_load && !fog_off;
        const ThreadWorkerAdapter executor(impl_->options_.workers);
        auto restored = checkpoint::load_game_checkpoint(bytes, identities, options, executor, name);
        if (!restored) {
            auto refusal = restored.error();
            // #8648: a restore refused (config, settings, content) for a save another build wrote is a version difference.
            if (!refusal.source_id)
                if (const auto saved = checkpoint::parse_checkpoint(bytes, name); saved)
                    checkpoint::attribute_build(refusal, saved.value(), core::build_identity());
            return Result::failure(std::move(refusal));
        }
        {
            auto& session = restored.value().session;
            auto& destination = restored.value().load_notes;
            if (const auto* installed = session.modern_auto_resolver_inputs())
                note_changed_auto_resolve(session, *installed, destination);
            const auto notes = session.report_auto_resolver_notes(executor);
            destination.insert(destination.end(), notes.begin(), notes.end());
        }
        // #8171: a multiplayer restore settles an unenterable battle through the auto-resolver on every peer.
        if (restored.value().session.galaxy().multiplayer() && !restored.value().session.has_auto_resolver())
            return Result::failure(diagnostic("EAWR-SAVE-0104", "A multiplayer game needs an auto-resolver to settle a battle that cannot be entered."));
        auto retained = services ? std::make_shared<CampaignServiceConfiguration>(*services)
            : std::make_shared<CampaignServiceConfiguration>();
        // A legacy load must not discard the current native factory: the
        // restored live session can subsequently load a newer checkpoint.
        if (!legacy_no_native) retained->restore = std::move(options);
        return Result::success(std::unique_ptr<PreparedLiveRestore>(new PreparedLiveRestore(std::make_unique<PreparedLiveRestore::Impl>(
            std::move(restored).value(), std::move(input).value(), std::move(retained), impl_->options_.saves))));
    } catch (const std::exception& error) { return Result::failure(diagnostic("EAWR-SAVE-0104", error.what())); }
}
void LiveGameSession::submit(LiveGameOrder order) {
    { PublicationTiming timing("submit", impl_->options_.publication_timing_log); const std::lock_guard lock(impl_->mutex_); timing.acquired();
      if (impl_->stopping_ || impl_->ended_) return;
      impl_->order_inbox_.push_back(std::move(order)); }
    impl_->wake_.notify_all();
}
void LiveGameSession::submit_batch(std::vector<LiveGameOrder> orders) {
    if (orders.empty()) return;
    { PublicationTiming timing("submit-batch", impl_->options_.publication_timing_log); const std::lock_guard lock(impl_->mutex_); timing.acquired();
      if (impl_->stopping_ || impl_->ended_) return;
      std::move(orders.begin(), orders.end(), std::back_inserter(impl_->order_inbox_)); }
    impl_->wake_.notify_all();
}
sim::math::Fixed galactic_speed_step_factor(const std::uint32_t step) {
    namespace ui = presentation::ui;
    const auto index = std::min<std::size_t>(step, ui::speed_step_rates.size() - 1);
    return sim::math::Fixed::from_ratio(ui::speed_step_rates[index], ui::nominal_rate).value();
}
std::optional<std::uint32_t> galactic_start_speed_step(const GalacticStartSpeedInput& input) noexcept {
    if (!input.interactive || input.restored_save || input.start_tick != 0) return std::nullopt;
    if (input.multiplayer && !input.host) return std::nullopt;
    if (input.saved_step < 0 || input.saved_step >= static_cast<std::int64_t>(presentation::ui::speed_step_rates.size())) return std::nullopt;
    if (input.saved_step == presentation::ui::speed_step_default) return std::nullopt;
    return static_cast<std::uint32_t>(input.saved_step);
}
std::optional<std::uint32_t> galactic_options_speed_step(const std::int64_t before, const std::int64_t after) noexcept {
    if (after == before) return std::nullopt;
    if (after < 0 || after >= static_cast<std::int64_t>(presentation::ui::speed_step_rates.size())) return std::nullopt;
    return static_cast<std::uint32_t>(after);
}
void LiveGameSession::set_galactic_speed_step(const galactic::SeatId seat, const std::uint32_t step) {
    if (step >= presentation::ui::speed_step_rates.size()) return;
    submit(LiveGameOrder{seat, galactic::SetSpeed{false, galactic_speed_step_factor(step)}, {}});
}
void LiveGameSession::submit(galactic::GameCommand command) {
    { const std::lock_guard lock(impl_->mutex_); if (impl_->stopping_ || impl_->ended_) return; impl_->command_inbox_.push_back(std::move(command)); }
    impl_->wake_.notify_all();
}
void LiveGameSession::settle_campaign_switch() {
    { const std::lock_guard lock(impl_->mutex_); impl_->settle_switch_ = true; }
    impl_->wake_.notify_all();
}
void LiveGameSession::advance_to(const std::uint64_t tick) {
    { const std::lock_guard lock(impl_->mutex_); impl_->target_ = std::max(impl_->target_, tick); }
    impl_->wake_.notify_all();
}

UnattendedAdvance advance_unattended(LiveGameSession& live, const std::uint64_t tick, const std::chrono::milliseconds timeout,
    sim::EntityId& answered_conflict, const bool fight, const std::chrono::milliseconds stall_limit, UnattendedBattles* const battles) {
    using Clock = std::chrono::steady_clock;
    UnattendedAdvance out;
    live.advance_to(tick);
    const auto began = Clock::now();
    auto moved_at = began;
    auto last_tick = live.frame().session_tick;
    sim::EntityId readied{}, dismissed{};
    // Notes each child battle's start and end, and returns whether the running one is past its limit.
    const auto observe = [&](const LiveGameFrame& frame) {
        if (!battles) return false;
        auto& rows = battles->rows;
        if (!rows.empty() && !rows.back().ended_tick && (!frame.conflict || frame.conflict->id != rows.back().conflict)) {
            rows.back().ended_tick = frame.session_tick;
            if (frame.result && frame.result->conflict == rows.back().conflict) rows.back().winner = frame.result->winner;
        }
        if (!frame.conflict) return false;
        if (rows.empty() || rows.back().conflict != frame.conflict->id || rows.back().ended_tick)
            rows.push_back({frame.conflict->id, frame.session_tick, {}, {}});
        return battles->tick_limit != 0 && frame.session_tick - rows.back().loaded_tick > battles->tick_limit;
    };
    while (!(out.reached = live.wait_for(tick, std::chrono::milliseconds(200)))) {
        const auto now = Clock::now();
        if (now - began >= timeout) { out.timed_out = true; return out; }
        // #8589: a failed session never publishes again, and wait_for then returns at once without reaching the tick: without
        // this the loop spun hot until the timeout (30 minutes in the headless tool) before the failure was reported.
        if (live.failure()) return out;
        const auto frame = live.frame();
        if (frame.session_tick != last_tick) { last_tick = frame.session_tick; moved_at = now; }
        if (observe(frame)) { out.battle_over_limit = true; return out; }
        // A child battle waits at its tick zero, paused, until its viewer has loaded: nothing loads here, so do at once
        // what the viewer does then: open the seat's feed, unpause it and report the battle ready. The session may still
        // refuse the report (its campaign loading has not finished), so it is made until it holds.
        if (battles && frame.conflict && !live.battle_is_ready(frame.conflict->id) && frame.latest) {
            const auto conflict = frame.conflict->id;
            for (const auto& seat : frame.latest->seats()) {
                if (seat.kind != galactic::SeatKind::human || !seat.active) continue;
                const auto feed = live.battle_feed(conflict, seat.seat_id);
                if (!feed) continue;
                feed->set_paused(false);
                live.battle_ready(conflict);
                if (readied != conflict) {
                    if (const auto order = battle_ready_order(frame, seat.seat_id, conflict)) live.submit(*order);
                    readied = conflict;
                    moved_at = now;
                }
                break;
            }
        }
        const auto waiting = awaited_input(frame);
        if (!waiting) { moved_at = now; continue; }
        // The result dialog is dismissed as its button does.
        if (battles && waiting->kind == LiveAwaitedInput::Kind::battle_summary && waiting->conflict != dismissed && frame.latest) {
            dismissed = waiting->conflict;
            for (const auto& seat : frame.latest->seats())
                if (seat.kind == galactic::SeatKind::human && seat.active)
                    live.submit(LiveGameOrder{seat.seat_id, galactic::BattleSummaryAcknowledge{dismissed}, {}});
            moved_at = now;
            continue;
        } // running, or an auto-resolve in progress steps the paused galaxy itself
        if (waiting->kind == LiveAwaitedInput::Kind::conflict_choice && waiting->conflict != answered_conflict && frame.latest) {
            const auto shown = fight ? campaign::ForecastTicket{} : wait_for_battle_forecast(frame);
            const auto answer = [&](const bool tactical) {
                for (const auto& seat : frame.latest->seats()) {
                    if (const auto order = battle_choice_order(frame, seat.seat_id, waiting->conflict, tactical, shown)) {
                        live.submit(*order);
                        answered_conflict = waiting->conflict;
                        ++out.answered;
                        moved_at = now;
                        return true;
                    }
                }
                return false;
            };
            // The asked answer first. Resolve is refused for a forced-tactical conflict, a single-button alert and a queued
            // campaign conflict (resolve_admitted): that is answered with Fight instead of stalling the run (#7003). A refused
            // Fight is not retried as Resolve.
            // #14112: a land prompt has no Fight, so Resolve is its only answer.
            const bool land = frame.pending_conflict && frame.pending_conflict->land.active;
            if (answer(fight && !land) || (!fight && !land && answer(true))) continue; // otherwise an unadmitted choice falls through to the named stall below
        }
        // A forced battle nobody is asked about is set up by the session itself; its tick stands still meanwhile, which
        // for a large mod battle takes longer than a wait for input may.
        const bool setting_up = battles && frame.pending_conflict && !frame.pending_conflict->choice_ready && !frame.pending_conflict->zoom_wait
            && frame.pending_conflict->arbitration.route == campaign::ConflictRoute::tactical;
        if (now - moved_at >= (setting_up ? std::max(stall_limit, battles->setup_limit) : stall_limit)) {
            out.stalled = waiting;
            return out;
        }
    }
    if (out.reached && observe(live.frame())) { out.battle_over_limit = true; out.reached = false; }
    return out;
}
bool LiveGameSession::wait_for(const std::uint64_t tick, const std::chrono::milliseconds timeout) const {
    std::unique_lock lock(impl_->mutex_);
    impl_->published_.wait_for(lock, timeout, [&] { return impl_->frame_.session_tick >= tick || impl_->ended_ || impl_->stopping_ || impl_->failure_; });
    return impl_->frame_.session_tick >= tick;
}
bool LiveGameSession::wait_for_opening(const std::chrono::milliseconds limit) const {
    std::unique_lock lock(impl_->mutex_);
    const auto& frame = impl_->frame_;
    const auto over = [&] { return frame.session_tick >= opening_ticks; };
    if (impl_->options_.pacing == Pacing::driven || impl_->options_.step_driver
        || (impl_->options_.await_presentation && !impl_->opening_ && !impl_->presentation_ready_)) return over();
    impl_->published_.wait_for(lock, limit, [&] {
        return impl_->opening_boundary() || impl_->ended_ || impl_->stopping_ || impl_->failure_;
    });
    return over();
}
LiveGameFrame LiveGameSession::frame() const {
    impl_->publish_load_notes();
    const std::lock_guard lock(impl_->mutex_);
    auto result = impl_->frame_; result.campaign_end = impl_->default_end_; return result;
}
LiveGameFrame LiveGameSession::frame(galactic::SeatId observer) const {
    impl_->publish_load_notes();
    PublicationTiming timing("frame", impl_->options_.publication_timing_log);
    const std::lock_guard lock(impl_->mutex_);
    timing.acquired();
    auto result = impl_->frame_;
    result.campaign_end.reset();
    if (const auto at = impl_->campaign_end_publications_.find(observer); at != impl_->campaign_end_publications_.end())
        result.campaign_end = at->second;
    result.story_notices.reset();
    if (const auto at = impl_->story_notice_publications_.find(observer); at != impl_->story_notice_publications_.end())
        result.story_notices = at->second;
    if (result.auto_resolve_progress) result.auto_resolve_progress = auto_resolve_progress_for_observer(result, observer);
    result.hero_returns.reset(); result.invasion_offer.reset();
    if (const auto at = impl_->view_frames_.find(observer); at != impl_->view_frames_.end()) {
        result.previous = at->second.previous; result.latest = at->second.latest;
        result.hero_returns = at->second.hero_returns; result.invasion_offer = at->second.invasion_offer;
        result.pending_conflict = at->second.pending_conflict;
        // WAR-68: in multiplayer the existing result shell receives only an involved active seat's notice.
        if (impl_->multiplayer_arbitration_ && result.auto_resolve_outcome) {
            const auto seats = result.latest->seats();
            const auto seat = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == observer; });
            if (seat == seats.end() || !seat->active || seat->kind != galactic::SeatKind::human
                || (seat->player != result.auto_resolve_outcome->invader && seat->player != result.auto_resolve_outcome->defender)) {
                if (result.result && result.result->conflict == result.auto_resolve_outcome->result.conflict) {
                    result.result.reset(); result.result_conflict.reset();
                }
                result.auto_resolve_outcome.reset();
            }
        }
    } else return {};
    return result;
}
std::shared_ptr<const CampaignLoadingView> LiveGameSession::loading(sim::galactic::SeatId seat) const {
    const std::lock_guard lock(impl_->mutex_);
    const auto& frame = impl_->frame_;
    if (!frame.latest || !frame.conflict) return {};
    // #8821: nobody loads the battle until its join choice is decided; everyone then loads together.
    if (battle_join_open(frame)) return {};
    const auto seats = frame.latest->seats();
    const auto local = std::find_if(seats.begin(), seats.end(), [seat](const auto& row) { return row.seat_id == seat; });
    if (local == seats.end() || !local->active || local->kind != galactic::SeatKind::human) return {};
    const auto binding = std::find_if(frame.conflict->seats.begin(), frame.conflict->seats.end(),
        [seat](const auto& row) { return row.seat == seat; });
    // A seat that joined a side loads the same battle as the side's own seats (its battle player is the joined side).
    if (binding == frame.conflict->seats.end() || !binding->player) return {};
    return impl_->loading_.view();
}
LiveSaveMenuFacts LiveGameSession::save_menu_facts() const {
    const std::lock_guard lock(impl_->mutex_);
    return {static_cast<bool>(impl_->frame_.pending_conflict), static_cast<bool>(impl_->frame_.conflict)};
}
std::optional<LiveSaveOutcome> LiveGameSession::terminal_save_outcome(std::uint64_t token) const {
    const std::lock_guard lock(impl_->mutex_);
    const auto found = impl_->save_outcomes_.find(token);
    if (found == impl_->save_outcomes_.end() || found->second.phase == LiveSavePhase::requested
        || found->second.phase == LiveSavePhase::captured) return std::nullopt;
    return found->second;
}
LiveGalacticEvents LiveGameSession::galactic_events_after(const std::uint64_t cursor) const {
    const std::lock_guard lock(impl_->mutex_);
    LiveGalacticEvents result;
    result.through = impl_->galactic_cursor_;
    result.incomplete = !impl_->galactic_events_.empty() && cursor < impl_->galactic_events_.front().cursor - 1;
    for (const auto& event : impl_->galactic_events_) if (event.cursor > cursor) result.events.push_back(event);
    return result;
}
LiveGalacticEvents LiveGameSession::galactic_events_after(const std::uint64_t cursor, const galactic::SeatId seat) const {
    const std::lock_guard lock(impl_->mutex_);
    LiveGalacticEvents result; result.through = impl_->galactic_cursor_;
    result.incomplete = !impl_->galactic_events_.empty() && cursor < impl_->galactic_events_.front().cursor - 1;
    const auto view = impl_->view_frames_.find(seat);
    if (view == impl_->view_frames_.end() || !view->second.latest) return result;
    const auto player = view->second.latest->view_player();
    for (const auto& event : impl_->galactic_events_) {
        if (event.cursor <= cursor || (event.feedback && event.feedback->player != player)
            || (event.construction_options_player && *event.construction_options_player != player)) continue;
        using Kind = galactic::GalacticEventKind;
        if ((event.event.kind == Kind::planet_discovered || event.event.kind == Kind::discovery_feedback
            || event.event.kind == Kind::intelligence_refreshed) && event.event.value != player) continue;
        result.events.push_back(event);
    }
    return result;
}
LiveStoryPresentations LiveGameSession::story_presentation_after(const std::uint64_t cursor, const galactic::SeatId seat) const {
    const std::lock_guard lock(impl_->mutex_);
    const auto view = impl_->view_frames_.find(seat);
    if (view == impl_->view_frames_.end() || !view->second.latest) return impl_->story_feed_.after(cursor, std::nullopt);
    std::set<galactic::story::Player> humans;
    for (const auto& [seat_id, frame] : impl_->view_frames_) if (frame.latest) humans.insert(frame.latest->view_player());
    return impl_->story_feed_.after(cursor, view->second.latest->view_player(), humans);
}
LiveStoryPresentations LiveGameSession::read_story_presentation(const std::shared_ptr<LiveStoryTextWatch>& watch,
    const std::vector<std::uint64_t>& shown, const std::uint64_t cursor, const galactic::SeatId seat) {
    const std::lock_guard lock(impl_->mutex_);
    const auto view = impl_->view_frames_.find(seat);
    if (view == impl_->view_frames_.end() || !view->second.latest) return impl_->story_feed_.read(watch, shown, cursor, std::nullopt);
    std::set<galactic::story::Player> humans;
    for (const auto& [seat_id, frame] : impl_->view_frames_) if (frame.latest) humans.insert(frame.latest->view_player());
    return impl_->story_feed_.read(watch, shown, cursor, view->second.latest->view_player(), humans);
}
std::optional<LiveStoryMovie> LiveGameSession::story_movie() const {
    const std::lock_guard lock(impl_->mutex_);
    return impl_->story_feed_.movie();
}
void LiveGameSession::story_movie_finished(const std::uint64_t cursor) {
    { const std::lock_guard lock(impl_->mutex_);
      const auto movie = impl_->story_feed_.movie();
      if (!impl_->story_feed_.finish_movie(cursor)) return;
      // The host can finish the movie before the pacer reaches its presentation wait.
      impl_->opening_movie_finished_ = impl_->opening_;
      if (movie->movie == impl_->story_movie_) impl_->report_story_movie(); } // one that a newer movie replaced ends without a report
    impl_->wake_.notify_all();
}
bool LiveGameSession::story_movie_settling() const {
    const std::lock_guard lock(impl_->mutex_);
    return impl_->story_movie_reported_ != 0 && !impl_->stopping_ && !impl_->ended_;
}
LiveParticleAttaches LiveGameSession::particle_attaches_after(const std::uint64_t cursor) const {
    const std::lock_guard lock(impl_->mutex_);
    LiveParticleAttaches result{impl_->particle_cursor_, {}};
    for (const auto& row : impl_->particle_feed_)
        if (row.first > cursor) result.rows.push_back(row);
    return result;
}
std::uint64_t LiveGameSession::tray_refresh_epoch() const noexcept {
    return impl_->tray_refresh_epoch_.load(std::memory_order_relaxed);
}
bool LiveGameSession::story_listens_for_click(const std::string_view component) const {
    std::string wanted(component);
    for (auto& c : wanted) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    const std::lock_guard lock(impl_->mutex_);
    if (!impl_->click_listeners_) return false;
    return std::binary_search(impl_->click_listeners_->begin(), impl_->click_listeners_->end(), wanted);
}
std::vector<std::string> LiveGameSession::story_extra_text(const std::string_view subplot, const std::string_view event) const {
    const std::lock_guard lock(impl_->mutex_);
    if (impl_->story_extra_texts_)
        for (const auto& row : *impl_->story_extra_texts_) if (row.subplot == subplot && row.event == event) return row.tokens;
    return {};
}
std::shared_ptr<const sim::galactic::story::SpeechQueue> LiveGameSession::story_speech() const {
    const std::lock_guard lock(impl_->mutex_);
    return impl_->story_speech_;
}
std::shared_ptr<const LiveBattleStorySpeech> LiveGameSession::battle_story_speech() const {
    const std::lock_guard lock(impl_->mutex_);
    return impl_->battle_story_speech_;
}
std::shared_ptr<const campaign::PendingLandMission> LiveGameSession::pending_land_mission() const {
    const std::lock_guard lock(impl_->mutex_);
    return impl_->pending_land_mission_;
}
std::uint64_t LiveGameSession::completed_tick() const { return frame().session_tick; }
bool LiveGameSession::debug_used() const noexcept { return impl_->debug_used_.load(std::memory_order_relaxed); }
std::int64_t LiveGameSession::supported_tech_level() const noexcept { return impl_->maximum_tech_.load(std::memory_order_relaxed); }
bool LiveGameSession::debug_permitted() const noexcept { return impl_->debug_permitted_.load(std::memory_order_relaxed); }

core::perf_diag::SimFeed& LiveGameSession::perf_feed() noexcept { return impl_->feed_; }
std::vector<LiveTickCost> LiveGameSession::tick_costs_after(const std::uint64_t after) const {
    const std::lock_guard lock(impl_->mutex_);
    std::vector<LiveTickCost> costs;
    for (auto it = impl_->costs_.rbegin(); it != impl_->costs_.rend() && it->tick > after; ++it) costs.push_back(*it);
    std::reverse(costs.begin(), costs.end());
    return costs;
}
std::optional<core::Diagnostic> LiveGameSession::failure() const { const std::lock_guard lock(impl_->mutex_); return impl_->failure_; }
std::vector<core::Diagnostic> LiveGameSession::rejected_orders() const { const std::lock_guard lock(impl_->mutex_); return impl_->rejected_; }
std::size_t LiveGameSession::worker_count() const noexcept { return impl_->options_.workers; }
std::weak_ptr<const void> LiveGameSession::lifetime() const noexcept { return impl_; }
void LiveGameSession::stop() { impl_->stop(); }
void LiveGameSession::stop_for_retirement() { impl_->stop_for_retirement(); }
core::Result<std::shared_ptr<const CampaignEndView>> LiveGameSession::consume_campaign_result(
    galactic::SeatId observer, bool dialog_active, bool movie_playing) {
    try { return impl_->consume_campaign_result(observer, dialog_active, movie_playing); }
    catch (const std::exception& error) { return core::Result<std::shared_ptr<const CampaignEndView>>::failure(
        diagnostic(galactic::diagnostic_codes::worker_failure, error.what())); }
}
std::vector<std::string> LiveGameSession::tick_hashes() const {
    const std::lock_guard lock(impl_->state_mutex_);
    std::vector<std::string> result;
    result.reserve(impl_->hashes_.size());
    for (const auto& hash : impl_->hashes_) result.push_back(hash.get());
    // #8432: a skipped tick has no hash and the state moved on, but the current state is the last tick's state.
    if (!result.empty() && result.back().empty() && impl_->session_) result.back() = impl_->session_->state_sha256();
    return result;
}
galactic::GalacticReplay LiveGameSession::record() const {
    const std::lock_guard lock(impl_->state_mutex_);
    return impl_->ended_record_ ? *impl_->ended_record_ : impl_->session_->record();
}

} // namespace eawr::platform
