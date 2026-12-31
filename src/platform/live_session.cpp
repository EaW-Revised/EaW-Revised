#include "eawr/core/from_chars.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/core/sha256.hpp"
#include <stdexcept>
#include "eawr/platform/live_session.hpp"
#include "eawr/platform/collision_debug_overlay_build.hpp"
#include "eawr/platform/degradation_summary.hpp"

#include "eawr/platform/live_scripts.hpp"
#include "live_script_hide_requests.hpp"
#include "script_presentation.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/letter_box.hpp"
#include "eawr/script/authoritative/story_presentation.hpp"
#include "eawr/script/authoritative/tactical_bridge.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/core/perf_diag/feed_writer.hpp"
#include "eawr/core/perf_diag/sim_feed.hpp"
#include "eawr/core/perf_diag/thread_cpu.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <exception>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <system_error>
#include <thread>
#include <utility>

namespace eawr::platform {
namespace {

namespace tactical = sim::tactical;
using Clock = std::chrono::steady_clock;

// The tick profiler subtracts child scopes and worker barriers from their parents. Count the
// canonical barrier once alongside the exclusive serial phases, excluding hashing and publication.
double encoding_ms(const core::tick_profile::Recording& serial, std::span<const LivePhaseCost> workers) {
    double ms = 0.0;
    for (const auto& cost : workers)
        if (cost.name == "worker.canonical-records") ms += cost.ms;
    for (const auto& cost : serial.costs)
        if (cost.name == "serial.tactical.finish.records" || cost.name == "serial.tactical.finish.encoding"
            || cost.name.starts_with("serial.tactical.finish.section.") || cost.name == "land-canonical-state")
            ms += cost.ms;
    return ms;
}

// Scratch the measured executor reuses from tick to tick, so the feed path allocates nothing after warm-up (names are
// copied into the feed once, at their first barrier; the vectors keep their capacity).
struct MeasureScratch final {
    struct Name final { std::string name; core::perf_diag::PhaseId worker{}, maximum{}, sum{}; };
    struct Barrier final { core::perf_diag::PhaseId worker{}, maximum{}, sum{}; double elapsed{}, max_ms{}, sum_ms{}; };
    std::vector<Name> names;
    std::vector<double> partition_ms;
    std::vector<Barrier> barriers;
    core::tick_profile::Recording serial;
    MeasureScratch() {
        names.reserve(96);
        partition_ms.reserve(256);
        barriers.reserve(512);
        serial.costs.reserve(256);
    }
};

// Preserve the executor's dispatch policy and partition callbacks. Only the caller
// records completed barrier rows; workers write only their fixed callback/job slots.
// `legacy` keeps the string-labelled rows the perf trace reads (`phases`, `partition_costs`: they allocate); without it
// a barrier writes one fixed record into the scratch and nothing else.
class MeasuredExecutor final : public sim::PartitionExecutor {
public:
    explicit MeasuredExecutor(const sim::PartitionExecutor& executor, const bool detailed, const bool legacy,
        core::perf_diag::SimFeed& feed, MeasureScratch& scratch)
        : executor_(executor), detailed_(detailed), legacy_(legacy), feed_(feed), scratch_(scratch),
          origin_(detailed ? Clock::now() : Clock::time_point{}) {}
    std::size_t worker_count() const noexcept override { return executor_.worker_count(); }
    core::Result<void> execute(const std::size_t count,
        const std::function<void(std::size_t)>& partition) const override {
        return execute_phase({}, count, partition);
    }
    core::Result<void> execute_phase(const std::string_view name, const std::size_t count,
        const std::function<void(std::size_t)>& partition) const override {
        const auto run = [&] { return name.empty() ? executor_.execute(count, partition)
            : executor_.execute_phase(name, count, partition); };
        // Nested calls may originate on any worker. Keep their original inline
        // execution and count them inside the enclosing barrier, exactly once.
        if (std::this_thread::get_id() != owner_ || measuring_) return run();
        struct Reset final { bool& flag; ~Reset() { flag = false; } } reset{measuring_};
        measuring_ = true;
        // Each callback owns its partition slot. These wall samples distinguish
        // a long callback from the surrounding dispatch/join interval; they are
        // separate diagnostic rows, never additional worker barrier cost.
        auto& partition_ms = scratch_.partition_ms;
        partition_ms.assign(count, 0.0);
        const bool sample_jobs = legacy_ && (detailed_ || name == "plan-searches" || name == "script-instances");
        struct Callback final { Clock::time_point begin{}; std::size_t thread{}; };
        std::vector<Callback> callbacks(detailed_ && legacy_ ? count : 0);
        std::vector<core::tick_profile::Recording> job_recordings(sample_jobs ? count : 0);
        const auto job_count = core::tick_profile::active && legacy_
            ? std::exchange(core::tick_profile::active->pending_jobs, std::size_t{}) : 0;
        for (std::size_t index = 0; index < job_recordings.size(); ++index) {
            job_recordings[index].costs.reserve((index + 1) * job_count / count - index * job_count / count);
            if (name == "script-instances") job_recordings[index].auxiliary_costs = {{"memory-settle", 0.0}};
        }
        const auto started = Clock::now();
        auto result = [&] {
            const core::tick_profile::Pause pause;
            const auto sampled = [&](const std::size_t index) {
                const auto began = Clock::now();
                if (!callbacks.empty()) {
                    callbacks[index].begin = began;
                    callbacks[index].thread = std::hash<std::thread::id>{}(std::this_thread::get_id());
                }
                if (sample_jobs) {
                    // Job capture is independent of serial scopes; its vector
                    // was reserved on the caller thread before dispatch.
                    core::tick_profile::JobCapture capture(job_recordings[index]);
                    partition(index);
                } else partition(index);
                const auto ended = Clock::now();
                partition_ms[index] = std::chrono::duration<double, std::milli>(ended - began).count();
            };
            return name.empty() ? executor_.execute(count, sampled) : executor_.execute_phase(name, count, sampled);
        }();
        const double elapsed = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
        if (core::tick_profile::active) core::tick_profile::active->barriers_ms += elapsed;
        double maximum = 0.0, sum = 0.0;
        for (const auto sample : partition_ms) { maximum = std::max(maximum, sample); sum += sample; }
        if (scratch_.barriers.size() < scratch_.barriers.capacity()) {
            const auto& ids = ids_of(name);
            scratch_.barriers.push_back({ids.worker, ids.maximum, ids.sum, elapsed, maximum, sum});
        }
        if (!legacy_) return result;
        const std::string label = name.empty() ? std::string("unnamed") : std::string(name);
        const auto phase_index = phases.size();
        phases.push_back({"worker." + label, elapsed});
        if (detailed_) {
            const auto stamp = [&](const Clock::time_point point) {
                return std::to_string(std::chrono::duration_cast<std::chrono::nanoseconds>(point - origin_).count());
            };
            const auto prefix = "profile.barrier." + std::to_string(phase_index) + "." + label + "." + stamp(started);
            partition_costs.push_back({prefix, elapsed});
            for (std::size_t index = 0; index < callbacks.size(); ++index) {
                // Retain every callback, including empty ranges: gaps and overlap are observations.
                partition_costs.push_back({"profile.callback." + std::to_string(phase_index) + "." + label
                    + "." + std::to_string(index) + "." + std::to_string(callbacks[index].thread)
                    + "." + stamp(callbacks[index].begin), partition_ms[index]});
            }
        }
        partition_costs.push_back({"partition-max." + label, maximum});
        partition_costs.push_back({"partition-sum." + label, sum});
        for (std::size_t index = 0; index < job_recordings.size(); ++index) {
            partition_costs.push_back({"partition-callback." + label + "." + std::to_string(phase_index)
                + "." + std::to_string(index), partition_ms[index]});
            for (const auto& job : job_recordings[index].costs) {
                if (!job.name.starts_with("job.")) continue;
                if (detailed_) partition_costs.push_back({"profile.job." + label + "." + std::string(job.name.substr(4))
                    + "." + std::to_string(job.identity) + "." + std::to_string(job.type), job.ms});
                std::string job_label = "partition-job." + label + "." + std::to_string(phase_index)
                    + "." + std::to_string(index)
                    + "." + std::string(job.name.substr(4)) + "." + std::to_string(job.identity);
                // Fixed suffix: has-work, before, after, deadline, limit,
                // children, queries, leaves, narrow. Non-search jobs use zeros.
                job_label += job.work.deadline != 0 ? ".1" : ".0";
                for (const auto value : {job.work.before, job.work.after, job.work.deadline, job.work.limit,
                        job.work.children, job.work.queries, job.work.leaves, job.work.narrow})
                    job_label += "." + std::to_string(value);
                partition_costs.push_back({std::move(job_label), job.ms});
            }
            for (const auto& auxiliary : job_recordings[index].auxiliary_costs)
                partition_costs.push_back({"partition-aux." + label + "." + std::to_string(phase_index)
                    + "." + std::to_string(index) + "." + std::string(auxiliary.name), auxiliary.ms});
        }
        return result;
    }
    mutable std::vector<LivePhaseCost> phases;
    mutable std::vector<LivePhaseCost> partition_costs;
private:
    // First sight of a barrier name copies it (and its three row names) into the feed; later barriers only compare.
    const MeasureScratch::Name& ids_of(const std::string_view name) const {
        const std::string_view key = name.empty() ? std::string_view("unnamed") : name;
        for (const auto& known : scratch_.names) if (known.name == key) return known;
        MeasureScratch::Name added;
        added.name = std::string(key);
        added.worker = feed_.intern("worker." + added.name);
        added.maximum = feed_.intern("partition-max." + added.name);
        added.sum = feed_.intern("partition-sum." + added.name);
        scratch_.names.push_back(std::move(added));
        return scratch_.names.back();
    }
    const sim::PartitionExecutor& executor_;
    const std::thread::id owner_{std::this_thread::get_id()};
    mutable bool measuring_{};
    bool detailed_{};
    bool legacy_{};
    core::perf_diag::SimFeed& feed_;
    MeasureScratch& scratch_;
    Clock::time_point origin_{};
};

} // namespace

void LiveLandMotion::bind_landings(const std::uint64_t presented, const tactical::PlayerId player,
    const tactical::LandSessionContent& content, std::vector<LiveLandTransport>& output) const {
    output.clear();
    if (tick != presented) return;
    for (const auto& row : landings) {
        if (row.owner != player) continue;
        const auto binding = std::find_if(content.companies.begin(), content.companies.end(),
            [&](const auto& entry) { return entry.type == row.company; });
        if (binding == content.companies.end()) continue;
        const auto& transport = binding->company.landing;
        if (transport.present && !transport.type.empty() && !transport.model.empty())
            output.push_back({row, &transport});
    }
}

std::chrono::milliseconds LiveSession::tick_interval(const std::uint32_t target_rate) noexcept {
    const std::uint32_t rate = std::clamp<std::uint32_t>(target_rate, 1U, 1000U);
    return std::chrono::milliseconds(1000U / rate);
}

LiveEventLog::LiveEventLog(const Bounds bounds) noexcept : bounds_(bounds) {}

bool LiveEventLog::presented(const tactical::Event& event) noexcept {
    return event.kind == tactical::EventKind::unit_destroyed || event.kind == tactical::EventKind::hardpoint_destroyed
        || event.kind == tactical::EventKind::spin_away_started || event.kind == tactical::EventKind::spin_away_ended
        || event.kind == tactical::EventKind::reinforcement_unloaded || event.kind == tactical::EventKind::station_replaced
        // WBP-31: the sale consumer needs the sold child's identity after removal.
        || event.kind == tactical::EventKind::pad_structure_sold
        // Pad capture and construction cues use the XML-authored sounds in the audio consumer.
        || event.kind == tactical::EventKind::pad_captured
        // Lua Change_Owner: the selection consumer drops the previous owner's selection and control groups; no cue.
        || event.kind == tactical::EventKind::object_owner_changed
        || event.kind == tactical::EventKind::pad_construction_started
        || event.kind == tactical::EventKind::pad_construction_completed
        // Committed gifts notify the giving and receiving seats, including retained campaign battles.
        || (event.kind == tactical::EventKind::controller_changed && event.order == tactical::OrderKind::gift)
        // SND-65: the audio consumer plays the local player's "victory is near" line.
        || event.kind == tactical::EventKind::overwhelming_odds
        // WSW-33/34: the special weapon speech and pulse sounds are presented from these events.
        || event.kind == tactical::EventKind::special_weapon_fired || event.kind == tactical::EventKind::special_weapon_ready
        // TSW-15: the super weapon's speech, sounds, music, attack clip, explosion and debris props are presented from these.
        || event.kind == tactical::EventKind::tsw_approach_started || event.kind == tactical::EventKind::tsw_speech_threshold
        || event.kind == tactical::EventKind::tsw_in_range || event.kind == tactical::EventKind::tsw_power_up_started
        || event.kind == tactical::EventKind::tsw_attack_started || event.kind == tactical::EventKind::tsw_target_destroyed
        || event.kind == tactical::EventKind::tsw_debris_created || event.kind == tactical::EventKind::tsw_sequence_complete
        || (event.order == tactical::OrderKind::land_strike
            && (event.kind == tactical::EventKind::order_accepted || event.kind == tactical::EventKind::order_rejected))
        // #7190: a refused reinforcement carries the simulation's reason for the reinforcement pane (rare, one row each).
        || (event.kind == tactical::EventKind::order_rejected && event.order == tactical::OrderKind::reinforce);
}

bool LiveEventLog::presented(const tactical::CombatEvent& event) noexcept {
    // AB-66/WAD-38: retain override shots so the view associates their projectile look;
    // ordinary shots and acquisitions stay out.
    return event.kind == tactical::CombatEventKind::projectile_hit
        || event.kind == tactical::CombatEventKind::projectile_expired
        || event.kind == tactical::CombatEventKind::point_defence_zap
        || event.kind == tactical::CombatEventKind::heal_pulse
        || (event.kind == tactical::CombatEventKind::weapon_fired
            && (event.outcome & (tactical::fired_ability_shot | tactical::fired_barrage_shot | tactical::fired_maximum_firepower_shot)) != 0U);
}

std::size_t LiveEventLog::record_bytes(const LiveTickEvents& record) noexcept {
    std::size_t bytes = sizeof(LiveTickEvents) + record.events.size() * sizeof(tactical::Event)
        + record.combat_events.size() * sizeof(tactical::CombatEvent)
        + record.asteroid_impacts.size() * sizeof(tactical::AsteroidImpact)
        + record.base_attacks.size() * sizeof(LiveBaseAttack)
        + record.hardpoint_losses.size() * sizeof(LiveHardpointLoss)
        + record.damage_changes.size() * sizeof(tactical::DamageChange)
        + record.unit_losses.size() * sizeof(tactical::BattleLoss)
        + record.land_notices.size() * sizeof(tactical::LandNotice)
        + record.duel_wins.size() * sizeof(tactical::LandDuelWin);
    for (const auto& loss : record.hardpoint_losses) bytes += loss.standing.size() * sizeof(std::uint32_t);
    return bytes;
}

void LiveEventLog::record(const tactical::TacticalSnapshot& snapshot, const std::span<const tactical::AsteroidImpact> asteroid_impacts,
    const std::span<const tactical::TypeId> base_types, const std::span<const tactical::DamageChange> damage_changes,
    const std::span<const tactical::LandNotice> land_notices,
    const std::span<const tactical::LandDuelWin> duel_wins) {
    LiveTickEvents kept{snapshot.completed_tick(), {}, {}, {asteroid_impacts.begin(), asteroid_impacts.end()}, {}, {}};
    kept.damage_changes.assign(damage_changes.begin(), damage_changes.end());
    kept.land_notices.assign(land_notices.begin(), land_notices.end());
    kept.duel_wins.assign(duel_wins.begin(), duel_wins.end());
    // BA-65 / WBF-45: the append-only loss ledger is ordered by delivery tick.
    // Copy only the new suffix (logarithmic lookup, no live-world or lifetime scan).
    if (snapshot.completed_tick() > 0) {
        const auto losses = snapshot.losses();
        const auto tick = snapshot.completed_tick() - 1;
        const auto first = std::lower_bound(losses.begin(), losses.end(), tick,
            [](const auto& loss, const std::uint64_t value) { return loss.tick < value; });
        const auto last = std::upper_bound(first, losses.end(), tick,
            [](const std::uint64_t value, const auto& loss) { return value < loss.tick; });
        kept.unit_losses.assign(first, last);
    }
    bool ability_input = false;
    for (const tactical::Event& event : snapshot.events()) {
        if (presented(event)) kept.events.push_back(event);
        ability_input = ability_input || (event.kind == tactical::EventKind::order_accepted
            && event.order == tactical::OrderKind::ability);
    }
    // BA-64: retain the warning inputs before history eviction. Later losses in this
    // tick were still standing for an earlier notification; disabled is not destroyed.
    const auto destruction_events = snapshot.events();
    for (std::size_t at = 0; at < destruction_events.size(); ++at) {
        const auto& event = destruction_events[at];
        if (event.kind != tactical::EventKind::hardpoint_destroyed) continue;
        const auto instances = snapshot.instances();
        const auto parent = std::lower_bound(instances.begin(), instances.end(), event.unit,
            [](const auto& instance, const sim::EntityId id) { return instance.entity_id < id; });
        // WSD-04: self-destruct emits unit destruction and removes its parent before
        // publication. Missing parents therefore cannot produce hardpoint warnings.
        if (parent == instances.end() || parent->entity_id != event.unit || !parent->durability
            || parent->durability->hull <= sim::math::Fixed{}) continue;
        const auto& points = parent->durability->hardpoints;
        if (event.hardpoint >= points.size()) continue;
        LiveHardpointLoss loss;
        loss.unit = event.unit; loss.type = parent->type_id; loss.owner = parent->owner;
        loss.hardpoint = event.hardpoint;
        loss.weapon = points[event.hardpoint].role == tactical::HardpointRole::weapon;
        for (std::size_t index = 0; index < points.size(); ++index) {
            if (index == event.hardpoint) continue;
            const bool later_loss = std::any_of(destruction_events.begin() + static_cast<std::ptrdiff_t>(at + 1),
                destruction_events.end(), [&](const auto& later) {
                    return later.kind == tactical::EventKind::hardpoint_destroyed && later.unit == event.unit
                        && later.hardpoint == index;
                });
            if (points[index].state == tactical::HardpointState::destroyed && !later_loss) continue;
            loss.standing.push_back(static_cast<std::uint32_t>(index));
            loss.weapons_remaining = loss.weapons_remaining || points[index].role == tactical::HardpointRole::weapon;
        }
        loss.standing.shrink_to_fit();
        kept.hardpoint_losses.push_back(std::move(loss));
    }
    for (const tactical::CombatEvent& event : snapshot.combat_events()) {
        if (presented(event)) kept.combat_events.push_back(event);
        if (event.kind != tactical::CombatEventKind::weapon_fired || base_types.empty()) continue;
        const auto find = [&](const sim::EntityId id) -> const tactical::TacticalInstance* {
            const auto instances = snapshot.instances();
            const auto found = std::lower_bound(instances.begin(), instances.end(), id,
                [](const auto& instance, const sim::EntityId value) { return instance.entity_id < value; });
            return found != instances.end() && found->entity_id == id ? &*found : nullptr;
        };
        const auto* target = find(event.target);
        const auto* shooter = find(event.shooter);
        if (!target || !shooter || !std::binary_search(base_types.begin(), base_types.end(), target->type_id)) continue;
        kept.base_attacks.push_back({target->entity_id, target->type_id, target->owner, shooter->owner,
            {target->fixed_transform.rows[0][3], target->fixed_transform.rows[1][3], target->fixed_transform.rows[2][3]}});
    }
    // WHE-61/62: a countdown can expire without a combat event. Remember its sparse
    // presentation frame while the metadata is alive; bomb metadata may vanish on expiry.
    const auto tick = snapshot.completed_tick();
    for (const auto& spawn : snapshot.ability_spawns()) {
        if (spawn.detonated || spawn.due < tick || spawn.due == std::numeric_limits<std::uint64_t>::max()
            || spawn.due - tick >= bounds_.ticks) continue;
        const auto due = spawn.due + 1;
        if (!ability_due_ticks_.contains(due)) ability_due_ticks_.insert(due);
    }
    const bool ability_due = ability_due_ticks_.contains(tick);
    ability_due_ticks_.erase(ability_due_ticks_.begin(), ability_due_ticks_.upper_bound(tick));
    // WHE-63: accepted instant commands likewise need their frame retained, without
    // adding an authoritative event or scanning every unit for presentation state.
    if (ability_input || ability_due || !kept.events.empty() || !kept.combat_events.empty() || !kept.asteroid_impacts.empty() || !kept.base_attacks.empty() || !kept.damage_changes.empty() || !kept.unit_losses.empty()
        || !kept.land_notices.empty()
        || !kept.duel_wins.empty()) {
        if (record_bytes(kept) > bounds_.bytes) {
            // Larger than the whole bound: dropped at once, the older ticks kept.
            if (!dropped_from_) dropped_from_ = kept.tick;
            dropped_through_ = kept.tick;
        } else {
            kept.events.shrink_to_fit();
            kept.combat_events.shrink_to_fit();
            kept.damage_changes.shrink_to_fit();
            kept.unit_losses.shrink_to_fit();
            kept.asteroid_impacts.shrink_to_fit();
            kept.base_attacks.shrink_to_fit();
            kept.hardpoint_losses.shrink_to_fit();
            bytes_ += record_bytes(kept);
            records_.push_back(std::move(kept));
        }
    }
    while (!records_.empty()
           && (records_.front().tick + bounds_.ticks <= snapshot.completed_tick() || bytes_ > bounds_.bytes)) {
        drop_front();
    }
}

void LiveEventLog::drop_front() {
    if (!dropped_from_) dropped_from_ = records_.front().tick;
    dropped_through_ = records_.front().tick;
    bytes_ -= record_bytes(records_.front());
    records_.pop_front();
}

LiveEvents LiveEventLog::after(const std::uint64_t after, const std::uint64_t through) const {
    LiveEvents result;
    // A dropped tick is only the reader's loss when it lies in the asked range.
    if (dropped_through_ && after < *dropped_through_ && *dropped_from_ <= through && after < through) {
        result.lost_through = std::min(*dropped_through_, through);
    }
    const auto first = std::partition_point(records_.begin(), records_.end(),
        [after](const LiveTickEvents& record) { return record.tick <= after; });
    for (auto record = first; record != records_.end() && record->tick <= through; ++record) {
        result.ticks.push_back(*record);
    }
    return result;
}

class LiveSession::Impl {
public:
    // Exactly one of `session` and `scripted` is set: the world alone, or the world inside the
    // scripted session that runs the scripts beside it (#79).
    Impl(std::optional<tactical::TacticalSession> session,
        std::unique_ptr<script::authoritative::ScriptedTacticalSession> scripted, const Options& options,
        std::function<core::Result<tactical::TacticalSession>()> rebuild_world, bool launch = true,
        std::shared_ptr<const tactical::TacticalReplay> recording = {})
        : session_(std::move(session)), scripted_(std::move(scripted)), options_(options),
          recording_(std::move(recording)),
          event_log_({std::max(options.event_history, std::max<std::size_t>(options.history, 2)), options.event_bytes}),
          rebuild_world_(std::move(rebuild_world)) {
        options_.history = std::max<std::size_t>(options_.history, 2);
        // A lockstep driver reads each tick's hash for its per-tick rows and desync checks.
        if (options_.step_driver || options_.recorded_step_driver) options_.state_hash_policy = sim::StateHashPolicy::always;
        service_driver_ = options_.step_driver && !options_.recorded_step_driver;
        // #637: each tick's state hash is computed off the simulation thread.
        auto hasher = std::make_shared<ThreadStateHasher>();
        if (session_) {
            session_->set_state_hasher(std::move(hasher));
            session_->set_state_hash_policy(options_.state_hash_policy);
            session_->set_state_bytes_kept(static_cast<bool>(options_.step_driver));
        } else {
            scripted_->set_state_hasher(std::move(hasher));
            // #895: the live tick reads only the world's hash; the script hash is on request.
            scripted_->set_authoritative_hash(false);
            scripted_->set_state_hash_policy(options_.state_hash_policy);
            scripted_->set_state_bytes_kept(static_cast<bool>(options_.step_driver));
            // #957: the AI step and the Lua service are timed apart (cost phases "ai" and "lua").
            scripted_->set_step_clock([] {
                return static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
            });
        }
        options_.event_history = std::max(options_.event_history, options_.history);
        const auto zero = world().snapshot();
        history_.push_front(zero);
        if (auto motion = capture_land_motion()) land_motion_history_.push_front(std::move(*motion));
        if (auto fog = capture_fog()) fog_history_.push_front(std::move(fog));
        frame_ = {zero, zero, Clock::now()};
        interval_ = paced_interval(options_.target_rate);
        paused_ = options_.initially_paused;
        if (options_.pacing == Pacing::driven) target_ = world().completed_tick();
        if (launch) thread_ = std::thread([this] { run(); });
    }

    ~Impl() { stop(); }

    // Starts the simulation thread of an Impl built with launch = false.
    void launch() { thread_ = std::thread([this] { run(); }); }

    // Before launch(), for a session restored from a battle save at tick T: the tick hashes of ticks 1..T
    // are not known (empty entries keep tick_hashes() indexed by tick), and every issuer continues one
    // past the newest command key it was given, recorded or routed (the AI's routing cursors cover a
    // dropped reinforcement, SAE-10).
    core::Result<void> seed_restored() {
        hashes_.assign(static_cast<std::size_t>(world().completed_tick()), sim::StateHash{});
        for (const auto& command : scripted_->record().commands) {
            auto& sequence = sequences_[command.key.player_id];
            sequence = std::max(sequence, command.key.sequence + 1U);
        }
        auto saved = scripted_->save_scripts();
        if (!saved) return core::Result<void>::failure(saved.error());
        for (const auto& [player, key] : saved.value().last_keys) {
            auto& sequence = sequences_[player];
            sequence = std::max(sequence, key.second);
        }
        return core::Result<void>::success();
    }

    // Any thread: a player's save, taken by the simulation thread between two ticks (save_now).
    void request_save(SaveSink sink) {
        if (!sink) return;
        {
            const std::lock_guard lock(mutex_);
            save_request_ = std::move(sink);
        }
        wake_.notify_all();
    }

    std::uint64_t next_sequence(const tactical::PlayerId player) const {
        const std::lock_guard lock(session_mutex_);
        const auto found = sequences_.find(player);
        return found == sequences_.end() ? 0U : found->second;
    }

    core::Result<void> submit(LiveOrder order) {
        {
            const std::lock_guard lock(mutex_);
            if (const auto staging = recovery_admission_.lock(); staging && *staging) {
                core::Diagnostic error; error.code = "EAWR-PLATFORM-0600";
                error.message = "Order refused while recovery is catching up. Try again when play resumes.";
                submission_notice_ = error; rejected_.push_back(error);
                return core::Result<void>::failure(std::move(error));
            }
            submission_notice_.reset();
            order.issue_sequence.reset();
            if (!recording_ && !order.tick && options_.reserve_issue_sequence && tactical::paused_economy_payload(order.payload))
                order.issue_sequence = options_.reserve_issue_sequence();
            inbox_.push_back(std::move(order));
        }
        wake_.notify_all();
        return core::Result<void>::success();
    }

    std::optional<core::Diagnostic> submission_notice() const {
        const std::lock_guard lock(mutex_);
        return submission_notice_;
    }

    void advance_to(const std::uint64_t tick) {
        {
            const std::lock_guard lock(mutex_);
            target_ = std::max(target_, tick);
        }
        wake_.notify_all();
    }

    void set_paused(const bool paused) {
        {
            const std::lock_guard lock(mutex_);
            if (paused_ == paused) return;
            paused_ = paused;
            rebase_ = true;
        }
        wake_.notify_all();
    }

    [[nodiscard]] Clock::duration paced_interval(const std::uint32_t frames_per_second) const noexcept {
        return tick_interval(options_.max_rate != 0 ? std::min(frames_per_second, options_.max_rate) : frames_per_second);
    }

    void set_target_rate(const std::uint32_t frames_per_second) {
        {
            const std::lock_guard lock(mutex_);
            const Clock::duration interval = paced_interval(frames_per_second);
            if (interval == interval_) return;
            interval_ = interval;
            rebase_ = true;
        }
        wake_.notify_all();
    }

    bool paused() const {
        const std::lock_guard lock(mutex_);
        return paused_;
    }

    void halt_at(const std::uint64_t tick) {
        {
            const std::lock_guard lock(mutex_);
            halt_ = halt_ ? std::min(*halt_, tick) : tick;
        }
        wake_.notify_all();
    }

    std::optional<std::uint64_t> halt_tick() const {
        const std::lock_guard lock(mutex_);
        return halt_;
    }

    bool wait_for(const std::uint64_t tick, const std::chrono::milliseconds timeout) const {
        std::unique_lock lock(mutex_);
        return published_.wait_for(lock, timeout, [&] {
            return frame_.latest->completed_tick() >= tick || failure_ || stopping_;
        }) && frame_.latest->completed_tick() >= tick;
    }

    // #7251: the land members and their squad roots as of the newest published motion frame. A company that lands after tick
    // zero is part of it from the frame its members exist (a start-time list left it out).
    std::vector<std::pair<sim::EntityId, sim::EntityId>> land_roster() const {
        const std::lock_guard lock(mutex_);
        std::vector<std::pair<sim::EntityId, sim::EntityId>> roster;
        if (land_motion_history_.empty()) return roster;
        roster.reserve(land_motion_history_.front().members.size());
        for (const auto& member : land_motion_history_.front().members) roster.emplace_back(member.entity, member.squad_object);
        return roster;
    }

    // Keep local admission private to history. The render motion copy must not
    // expose passenger identities or let a watched player's perspective issue orders.
    struct HuntGroup {
        std::vector<sim::EntityId> holders;
        bool active{}, blocked{};
    };
    struct LandSample : LiveLandMotion {
        std::vector<std::pair<sim::EntityId, sim::EntityId>> deployable; // member, root
        std::map<sim::EntityId, HuntGroup> hunters;
    };

    bool land_deploy_allowed(std::uint64_t tick, sim::EntityId root, sim::EntityId member) const {
        const std::lock_guard lock(mutex_);
        for (const auto& sample : land_motion_history_) {
            if (sample.tick < tick) break;
            if (sample.tick == tick)
                return std::binary_search(sample.deployable.begin(), sample.deployable.end(), std::pair{member, root});
        }
        return false;
    }

    bool land_hunt_allowed(std::uint64_t tick, sim::EntityId root,
                           std::span<const sim::EntityId> holders, bool active) const {
        const std::lock_guard lock(mutex_);
        for (const auto& sample : land_motion_history_) {
            if (sample.tick < tick) break;
            if (sample.tick != tick) continue;
            const auto group = sample.hunters.find(root);
            return group != sample.hunters.end() && !group->second.blocked && group->second.active == active
                && std::ranges::equal(holders, group->second.holders);
        }
        return false;
    }

    // Caller holds session_mutex_ or is constructing before the thread starts.
    std::optional<LandSample> capture_land_motion() const {
        const auto* movement = world().land_movement();
        if (!movement) return {};
        LandSample result;
        result.tick = world().completed_tick();
        result.troop_drops = world().land_troop_drops();
        std::vector<sim::EntityId> landing;
        if (options_.land_landing_player || options_.local_land_player) {
            for (const auto& row : world().land_landings()) {
                if (row.owner == options_.local_land_player)
                    landing.insert(landing.end(), row.deployed.begin(), row.deployed.end());
                if (row.owner != options_.land_landing_player) continue;
                using Phase = LiveLandLanding::Phase;
                if (row.phase > static_cast<std::uint8_t>(Phase::departing)) continue;
                result.landings.push_back({row.owner, row.company, {row.position.x, row.position.y},
                    row.yaw, row.transport_z, row.created_frame, static_cast<Phase>(row.phase),
                    row.phase_frame, row.hold_until, row.phase_length, row.groups_done});
            }
        }
        const auto snapshot = world().snapshot();
        const auto instances = snapshot->instances();
        for (const auto& row : snapshot->land_beams())
            if (row.finish && (result.casts.empty() || result.casts.back().caster != row.caster)) result.casts.push_back(row);
        const auto deployable = [&](const tactical::LandMovingMember& member, const tactical::LandMovingSquad& squad,
                                    const tactical::TacticalInstance& body) {
            if (body.owner != options_.local_land_player || squad.has_formation || squad.generic_team) return false;
            const auto slot = std::ranges::find(body.abilities, tactical::AbilityKind::deploy, &tactical::AbilityStatus::kind);
            if (slot == body.abilities.end() || (!slot->active && !slot->ready)
                || std::ranges::find(landing, member.object) != landing.end()
                || std::ranges::find(landing, squad.object) != landing.end()) return false;
            const auto& pads = world().pads();
            if (const auto site = pads.find(member.object); site != pads.end()
                && (site->second.under_construction || site->second.constructed)) return false;
            const auto motion = world().land_ability_motion(member.object);
            if (!motion || motion->jump_phase || motion->deployed != slot->active) return false;
            // WLAB-02/17: allow cancellation during entry. Pack-up must finish before re-entry.
            if (slot->active) return movement->builder_locked(member.squad)
                && (member.state == tactical::LandWalkState::deploying || member.state == tactical::LandWalkState::deployed);
            if (member.gates.animation_prevents_movement || member.state >= tactical::LandWalkState::deploying) return false;
            const auto state = world().ability_state(member.object);
            return state && !state->special.service_cancelled;
        };
        const auto capture_hunt = [&](const tactical::LandMovingMember& member, sim::EntityId root,
                                      const tactical::TacticalInstance& body) {
            if (body.owner != options_.local_land_player) return;
            const auto slot = std::ranges::find(body.abilities, tactical::AbilityKind::hunt, &tactical::AbilityStatus::kind);
            if (slot == body.abilities.end()) return;
            // WLAB-03: catch a stale card roster before a partial group switch can clear a target.
            auto& group = result.hunters[root];
            if (!group.holders.empty() && group.active != slot->active) group.blocked = true;
            group.holders.push_back(member.object);
            group.active = slot->active;
            if (body.script_hidden || body.script_unselectable || body.arrival_hidden()
                || std::ranges::find(landing, member.object) != landing.end()
                || std::ranges::find(landing, root) != landing.end()) group.blocked = true;
            // WLAB-02: cancellation bypasses the activation gates. Cooldown is in the snapshot.
            if (slot->active || group.blocked) return;
            const auto* profile = world().abilities().find(body.type_id);
            const auto state = world().ability_state(member.object);
            const auto motion = world().land_ability_motion(member.object);
            group.blocked = !profile || !state || state->special.service_cancelled
                || tactical::ability_movement_disabled(*profile, *state)
                || !motion || motion->jump_phase || member.gates.animation_prevents_movement;
        };
        result.members.reserve(movement->members().size());
        for (std::size_t member_index = 0; member_index < movement->members().size(); ++member_index) {
            const auto& member = movement->members()[member_index];
            const auto& input = movement->member_motion_inputs()[member_index];
            const bool turning = member.squad < movement->squads().size() && movement->squads()[member.squad].turning
                && (!member.walker.pivot_ticks[0] || member.state != tactical::LandWalkState::stopped);
            sim::math::Vec2 target{};
            bool has_target = false;
            sim::math::Fixed team_speed{};
            const bool has_squad = member.squad < movement->squads().size();
            if (has_squad) team_speed = movement->squads()[member.squad].speed;
            if (has_squad) {
                const auto& squad = movement->squads()[member.squad];
                for (auto index = squad.next_node; index < squad.path.nodes.size(); ++index) {
                    if (squad.path.nodes[index] == member.position) continue;
                    target = squad.path.nodes[index]; has_target = true; break;
                }
            }
            // WLAB-12: even members without the switch share their company's spacing.
            const auto instance = std::ranges::lower_bound(instances, member.object, {}, &tactical::TacticalInstance::entity_id);
            bool spread_out = false;
            if (instance != instances.end() && instance->entity_id == member.object) {
                const auto slot = std::ranges::find(instance->abilities, tactical::AbilityKind::spread_out, &tactical::AbilityStatus::kind);
                spread_out = slot != instance->abilities.end() && slot->active;
                // Movement publishes in ascending member order.
                if (has_squad && deployable(member, movement->squads()[member.squad], *instance))
                    result.deployable.emplace_back(member.object, movement->squads()[member.squad].object);
                if (has_squad) capture_hunt(member, movement->squads()[member.squad].object, *instance);
            }
            const auto variant = member.walker.variant;
            const auto stop_step = variant || member.walker.pivot_rate.raw() > 0
                ? member.walker.steps[variant] : sim::math::Fixed{};
            const auto& pivot = member.walker.pivot;
            const auto held = pivot.clip && pivot.exit_after_step && pivot.elapsed == member.walker.pivot_ticks[pivot.clip - 1U];
            result.members.push_back({member.object, member.state, member.speed, member.speed_limit(),
                member.profile.turn_rate, member.facing, member.transition_frame, member.position, target,
                has_target, turning, spread_out, variant != 0, input.heading_error, input.turn_fraction, input.valid, input.turn_fraction_valid,
                team_speed, has_squad, has_squad ? movement->squads()[member.squad].object : sim::EntityId{},
                static_cast<std::uint64_t>(member.deployment_frame.raw() / sim::math::Fixed::scale),
                variant, member.walker.cursor, stop_step, pivot.clip, held ? pivot.elapsed - 1U : pivot.elapsed,
                world().land_duel_pose(member.object), input.recovering, input.recovery_started, member.deployment_frame,
                input.flight_path_started});
        }
        return result;
    }

    std::optional<LiveLandMotion> land_motion() const {
        const std::lock_guard lock(mutex_);
        if (land_motion_history_.empty()) return {};
        return land_motion_history_.front();
    }

    std::uint64_t land_reserved_population_at(const std::uint64_t tick, const tactical::PlayerId player,
        const tactical::LandSessionContent& content) const {
        const std::lock_guard lock(mutex_);
        if (options_.land_landing_player != player) return 0;
        // The rendered transports can lag the ledger and omit missing art.
        // Read just the private status rows, without copying member motion.
        for (const auto& frame : land_motion_history_) {
            if (frame.tick < tick) break;
            if (frame.tick != tick) continue;
            std::uint64_t reserved = 0;
            for (const auto& row : frame.landings) {
                if (row.owner != player || row.phase == LiveLandLanding::Phase::departing) continue;
                const auto binding = std::find_if(content.companies.begin(), content.companies.end(),
                    [&](const auto& entry) { return entry.type == row.company; });
                if (binding != content.companies.end()) reserved += binding->company.population_value.value_or(0);
            }
            return reserved;
        }
        return 0;
    }

    std::vector<LiveLandMotion> land_motion_after(const std::uint64_t tick) const {
        const std::lock_guard lock(mutex_);
        std::vector<LiveLandMotion> result;
        for (auto it = land_motion_history_.rbegin(); it != land_motion_history_.rend(); ++it)
            if (it->tick > tick) result.push_back(*it);
        return result;
    }

    std::size_t land_motion_through(const std::uint64_t after, const std::uint64_t through,
        std::vector<LiveLandMotion>& output, std::vector<sim::EntityId>* next_riders) const {
        if (next_riders) next_riders->clear();
        const std::lock_guard lock(mutex_);
        std::size_t count = 0;
        for (auto it = land_motion_history_.rbegin(); it != land_motion_history_.rend(); ++it) {
            if (it->tick <= after) continue;
            if (it->tick > through) {
                // #12814. The service at 'through' creates a group in the next completed
                // sample. Its rider IDs persist through landing, so only take the birth tick.
                if (next_riders && it->tick - through == 1) {
                    using Drop = tactical::LandTroopDrop;
                    for (const auto& drop : it->troop_drops) {
                        const auto elapsed = through - drop.started;
                        if (elapsed != Drop::first && elapsed != Drop::second && elapsed != Drop::third) continue;
                        for (const auto id : drop.riders) if (id) next_riders->push_back(id);
                    }
                }
                break;
            }
            if (count == output.size()) output.emplace_back();
            output[count++] = *it;
        }
        return count;
    }

    // Debug overlay (read-only): null when the lock is busy (the caller keeps its last copy) or the world is not land.
    std::uint32_t land_light() const {
        const std::lock_guard lock(session_mutex_);
        return world().land_light();
    }

    std::vector<sim::EntityId> land_garrison_units(const tactical::PlayerId player, const sim::EntityId host,
        const tactical::OrderKind order, const std::span<const sim::EntityId> selected) const {
        const std::lock_guard lock(session_mutex_);
        return world().land_garrison_units(player, host, order, selected);
    }

    bool land_passenger_exit_open(const sim::EntityId host, const sim::EntityId occupant) const {
        const std::lock_guard lock(session_mutex_);
        return world().land_passenger_exit_open(host, occupant);
    }

    std::optional<tactical::LandGarrisonPointer> land_garrison_pointer(const tactical::PlayerId player,
        const sim::EntityId host, const std::span<const sim::EntityId> selected) const {
        const std::unique_lock lock(session_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) return std::nullopt;
        return world().land_garrison_pointer(player, host, selected);
    }

    std::shared_ptr<const tactical::LandOverlayData> land_overlay() const {
        const std::unique_lock lock(session_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) return nullptr;
        const auto* movement = world().land_movement();
        if (movement == nullptr) return nullptr;
        return std::make_shared<const tactical::LandOverlayData>(tactical::build_land_overlay(*movement));
    }

    std::shared_ptr<const tactical::CollisionOverlayData> collision_overlay(const tactical::CollisionOverlayFilter filter,
        const std::optional<std::uint64_t> drawn_tick) const {
        const std::unique_lock lock(session_mutex_, std::try_to_lock);
        return lock.owns_lock() ? tactical::next_collision_overlay(world(), filter, drawn_tick) : nullptr;
    }

    std::shared_ptr<const tactical::LandNavOverlayData> land_nav_overlay(const tactical::LandNavLayer layer,
        const std::optional<std::uint64_t> drawn_revision) const {
        const std::unique_lock lock(session_mutex_, std::try_to_lock);
        return lock.owns_lock() ? tactical::next_land_nav_overlay(world(), layer, drawn_revision) : nullptr;
    }

    std::optional<tactical::LandNavLayer> land_nav_layer(const sim::EntityId object) const {
        const std::lock_guard lock(session_mutex_);
        return tactical::land_nav_layer(world(), object);
    }

    bool follow_land_nav_layer(const std::span<const sim::EntityId> selection, const bool wait,
        std::optional<tactical::LandNavLayer>& layer) const {
        std::unique_lock lock(session_mutex_, std::defer_lock);
        if (wait) lock.lock();
        else if (!lock.try_lock()) return false;
        tactical::follow_land_nav_layer(world(), selection, layer);
        return true;
    }

    LiveFrame frame() const {
        // #8058 P3: the wait for the mutex is a "ui.lock." phase like the other accessors (nothing without a recording).
        std::unique_lock lock(mutex_, std::defer_lock);
        { core::tick_profile::Scope wait("ui.lock.frame"); lock.lock(); }
        return frame_;
    }

    std::shared_ptr<const tactical::TacticalSnapshot> snapshot_at(const std::uint64_t tick) const {
        const std::lock_guard lock(mutex_);
        for (const auto& snapshot : history_) {
            if (snapshot->completed_tick() == tick) return snapshot;
        }
        return nullptr;
    }

    LiveSession::SnapshotHistory history_copy() const {
        const std::lock_guard lock(mutex_);
        return LiveSession::SnapshotHistory(history_.begin(), history_.end());
    }

    std::shared_ptr<const LiveFog> fog_at(const std::uint64_t tick) const {
        const std::lock_guard lock(mutex_);
        for (const auto& fog : fog_history_) {
            if (fog->tick == tick) return fog;
        }
        return nullptr;
    }

    LiveEvents events_after(const std::uint64_t after, const std::uint64_t through) const {
        const std::lock_guard lock(mutex_);
        return event_log_.after(after, through);
    }

    std::uint64_t completed_tick() const {
        const std::lock_guard lock(mutex_);
        return frame_.latest->completed_tick();
    }

    std::vector<LiveTickCost> tick_costs_after(const std::uint64_t after) const {
        std::unique_lock lock(mutex_, std::defer_lock);
        { core::tick_profile::Scope wait("ui.lock.tick-costs"); lock.lock(); }
        std::vector<LiveTickCost> costs;
        for (auto it = costs_.rbegin(); it != costs_.rend() && it->tick > after; ++it) costs.push_back(*it);
        std::reverse(costs.begin(), costs.end());
        return costs;
    }

    std::optional<core::Diagnostic> failure() const {
        const std::lock_guard lock(mutex_);
        return failure_;
    }

    std::vector<core::Diagnostic> rejected_orders() const {
        const std::lock_guard lock(mutex_);
        return rejected_;
    }

    std::size_t worker_count() const noexcept { return options_.workers; }

    void stop() {
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        published_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

    std::vector<std::string> tick_hashes() const {
        std::unique_lock lock(session_mutex_, std::defer_lock);
        { core::tick_profile::Scope wait("ui.lock.tick-hashes"); lock.lock(); }
        std::vector<std::string> hashes;
        hashes.reserve(hashes_.size());
        for (const auto& hash : hashes_) hashes.push_back(hash.get());
        // on_demand: the last tick's state is still the current state, so its hash is not lost.
        if (!hashes.empty() && hashes.back().empty() && hashes_.size() == world().completed_tick())
            hashes.back() = world().state_sha256();
        return hashes;
    }

    void require_tick_hashes() {
        const std::lock_guard lock(session_mutex_);
        options_.state_hash_policy = sim::StateHashPolicy::always;
        if (scripted_) scripted_->set_state_hash_policy(sim::StateHashPolicy::always);
        else session_->set_state_hash_policy(sim::StateHashPolicy::always);
    }

    tactical::TacticalReplay record() const {
        std::unique_lock lock(session_mutex_, std::defer_lock);
        { core::tick_profile::Scope wait("ui.lock.record"); lock.lock(); }
        return scripted_ ? scripted_->record() : session_->record();
    }

    LiveSession::ProductionView production_view(const tactical::PlayerId player, const tactical::TypeId type) const {
        std::unique_lock lock(session_mutex_, std::defer_lock);
        { core::tick_profile::Scope wait("ui.lock.production-view"); lock.lock(); }
        return {world().production_counts(player, type), world().snapshot()};
    }

    std::pair<LiveSession::ProductionView, bool> land_research_view(const tactical::PlayerId player,
        const sim::EntityId seller, const tactical::TypeId type, const LiveSession::PendingLandBuys& buys) const {
        std::unique_lock lock(session_mutex_, std::defer_lock);
        { core::tick_profile::Scope wait("ui.lock.production-view"); lock.lock(); }
        const auto pending = buys ? buys(world().completed_tick()) : std::vector<tactical::TypeId>{};
        return {{world().production_counts(player, type), world().snapshot()},
            world().build_allowed(player, seller, type, pending)};
    }

    std::optional<bool> reinforcement_point(const tactical::PlayerId player, const tactical::TypeId type,
        const sim::math::Vec3& point, const std::optional<sim::math::Fixed> facing_yaw) const {
        const std::unique_lock lock(session_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) return std::nullopt;
        const auto valid = world().reinforcement_point(player, type, point, nullptr, facing_yaw);
        return valid && valid.value();
    }

    bool reinforcement_point_wait(const tactical::PlayerId player, const tactical::TypeId type,
        const sim::math::Vec3& point, const std::optional<sim::math::Fixed> facing_yaw) const {
        std::unique_lock lock(session_mutex_, std::defer_lock);
        { core::tick_profile::Scope wait("ui.lock.reinforcement-drop"); lock.lock(); }
        const auto valid = world().reinforcement_point(player, type, point, nullptr, facing_yaw);
        return valid && valid.value();
    }

    std::optional<std::vector<tactical::DebugUseRecord>> debug_use_records(const std::uint64_t from) const {
        const std::unique_lock lock(session_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) return std::nullopt;
        return world().debug_use_records(from);
    }

    tactical::TacticalReplay failure_record() const {
        std::unique_lock lock(session_mutex_, std::defer_lock);
        { core::tick_profile::Scope wait("ui.lock.failure-record"); lock.lock(); }
        return world().record_through_next_tick();
    }

    diagnostics::MemoryCapacity memory_capacity() const {
        std::lock_guard lock(session_mutex_);
        auto result = world().memory_capacity();
        if (scripted_) result.append(scripted_->memory_capacity());
        else result.add("lua", "vm_gc_kib_bytes_lower_bound", 0, 0);
        result.add("sim", "completed_tick", 0, world().completed_tick());
        return result;
    }

    LiveScriptReport script_report() const {
        std::unique_lock lock(session_mutex_, std::defer_lock);
        { core::tick_profile::Scope wait("ui.lock.script-report"); lock.lock(); }
        return script_report_;
    }

    std::vector<LiveSubObjectHideRequest> take_sub_object_hide_requests() {
        const std::lock_guard lock(sub_object_hide_mutex_);
        return sub_object_hide_requests_.take();
    }

    std::vector<LiveStoryRequest> take_story_requests() {
        const std::lock_guard lock(story_mutex_);
        return std::exchange(story_requests_, {});
    }

    std::vector<LiveStoryPresentationRequest> take_story_presentation_requests() {
        const std::lock_guard lock(story_presentation_mutex_);
        return std::exchange(story_presentation_requests_, {});
    }

    // #10095: the audio calls stay queued for its own take (below), so the two takes are disjoint, as a campaign battle's two
    // queues are, and a sound waits until the battle audio asks for it.
    std::vector<LivePresentationCall> take_presentation_calls() {
        return take_calls_where([](const LivePresentationCall& call) { return !is_script_audio_call(call.name); });
    }

    std::vector<LivePresentationCall> take_audio_calls() {
        return take_calls_where([](const LivePresentationCall& call) { return is_script_audio_call(call.name); });
    }

    // Takes the pending calls that `wanted` accepts, in script order; the others stay queued in theirs.
    template <typename Wanted>
    std::vector<LivePresentationCall> take_calls_where(const Wanted& wanted) {
        const std::lock_guard lock(story_presentation_mutex_);
        auto first = std::stable_partition(presentation_calls_.begin(), presentation_calls_.end(),
            [&wanted](const LivePresentationCall& call) { return !wanted(call); });
        std::vector<LivePresentationCall> selected(std::make_move_iterator(first), std::make_move_iterator(presentation_calls_.end()));
        presentation_calls_.erase(first, presentation_calls_.end());
        return selected;
    }

private:
    [[nodiscard]] const tactical::TacticalSession& world() const {
        return scripted_ ? scripted_->world() : *session_;
    }

    // #494: immutable rows of Options::fog_player's cells; null without them.
    [[nodiscard]] std::shared_ptr<const LiveFog> capture_fog() const {
        const tactical::FogCells* cells = world().fog_cells();
        if (!options_.fog_player || cells == nullptr) return nullptr;
        const auto players = world().players();
        for (std::size_t index = 0; index < players.size(); ++index) {
            if (players[index].player_id != *options_.fog_player) continue;
            return std::make_shared<const LiveFog>(LiveFog{world().completed_tick(), cells->rules(),
                *options_.fog_player, cells->presented_rows(index), cells->fully_revealed(*options_.fog_player)});
        }
        return nullptr;
    }

    // The simulation thread's entry. Nothing may escape it (std::terminate would take the
    // viewer down): an exception becomes the session's failure and the thread ends, so
    // waiters wake and stop() still joins.
    void run() noexcept {
        const core::perf_diag::ThreadLabel sim_label("sim"); // a no-op without a telemetry feed
        try {
            loop();
        } catch (const std::exception& error) {
            fail_thread("an exception: ", error.what());
        } catch (...) {
            // Also what a std::exception thrown by code built without C++ exceptions
            // (_HAS_EXCEPTIONS=0, as the Godot extension is) arrives as.
            fail_thread("a non-standard exception", "");
        }
    }

    // Simulation thread only: it alone advances session_.
    void fail_thread(const char* cause, const char* what) noexcept {
        try {
            core::Diagnostic diagnostic;
            diagnostic.code = std::string(tactical::diagnostic_codes::worker_failure);
            diagnostic.message = "the simulation thread stopped before tick " + std::to_string(world().completed_tick())
                + " on " + cause + what;
            const std::lock_guard lock(mutex_);
            failure_ = std::move(diagnostic);
        } catch (...) {
            // Nothing is left to report with; waiters still wake below and time out otherwise.
        }
        published_.notify_all();
    }

    // Worker 0 of the pool. Only it touches session_ while running.
    void loop() {
        const ThreadWorkerAdapter executor(options_.workers, ThreadWorkerAdapter::Dispatch::by_cost, {}, "sim-worker");
        auto clock_start = Clock::now();
        std::uint64_t clock_tick = world().completed_tick();
        Clock::duration interval{};
        for (;;) {
            bool held = false;
            bool paused_now = false;
            std::uint64_t target = 0;
            SaveSink requested;
            {
                std::unique_lock lock(mutex_);
                // Paused, or at the halt tick: no tick may run (TM-07, BEP-02).
                const auto holding = [&] {
                    return paused_ || (halt_ && frame_.latest->completed_tick() >= *halt_);
                };
                const auto due = [&] {
                    if (stopping_ || failure_) return true;
                    if (!inbox_.empty() || rebase_ || save_request_) return true;
                    if (holding()) return false;
                    if (options_.pacing == Pacing::driven) return target_ > frame_.latest->completed_tick();
                    return false;
                };
                if (options_.pacing == Pacing::driven || holding()) {
                    if (service_driver_) wake_.wait_for(lock, std::chrono::milliseconds(2), due);
                    // #10201: the command source is polled while paused, to execute player economy commands.
                    else if (paused_ && options_.paused_command_source) wake_.wait_for(lock, std::chrono::milliseconds(16), due);
                    else wake_.wait(lock, due);
                } else {
                    const auto next = clock_start + interval_ * static_cast<std::int64_t>(
                        frame_.latest->completed_tick() + 1U - clock_tick);
                    // Network service has its own bounded wake cadence. A healthy
                    // lockstep match must receive/send between simulation deadlines too.
                    const auto service = service_driver_ ? std::min(next, Clock::now() + std::chrono::milliseconds(2)) : next;
                    wake_.wait_until(lock, service, due);
                }
                if (stopping_ || failure_) return;
                std::move(inbox_.begin(), inbox_.end(), std::back_inserter(held_));
                inbox_.clear();
                if (rebase_) {
                    // TP-01: a pause, resume or new rate restarts the clock at the current tick.
                    rebase_ = false;
                    clock_start = Clock::now();
                    clock_tick = frame_.latest->completed_tick();
                }
                interval = interval_;
                held = holding();
                paused_now = paused_;
                // Read with the inbox: a target set after this point may follow orders this pass has not taken (#13014).
                target = target_;
                requested = std::exchange(save_request_, {});
            }
            // Derived markers (write-only): pause, resume and speed changes seen between two ticks.
            if (feed_.enabled()) {
                const auto at = world().completed_tick();
                if (held != marked_held_) feed_.mark(held ? core::perf_diag::MarkerKind::pause : core::perf_diag::MarkerKind::resume, at);
                if (interval != marked_interval_ && marked_interval_ != Clock::duration{})
                    feed_.mark(core::perf_diag::MarkerKind::speed, at,
                        static_cast<std::int32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(interval).count()));
            }
            marked_held_ = held;
            marked_interval_ = interval;
            interval_ms_ = std::chrono::duration<double, std::milli>(interval).count();
            // A player's save runs here, between two ticks, also while the battle is paused.
            if (requested) save_now(std::move(requested));
            // Orders for a tick that already ran are refused now; the rest wait for their tick.
            submit_due(world().completed_tick(), false);
            // #10201: a purchase, cancel or call-in given while paused runs now, in the paused frame.
            if (paused_now) service_paused_frame();
            pacing_lag_ms_ = dropped_wall_ms_ = 0.0;
            clock_reset_ = false;
            if (held) {
                if (service_driver_ && !step(executor, false)) return;
                continue;
            }

            bool step_now = false;
            if (options_.pacing == Pacing::driven) {
                step_now = target > world().completed_tick();
            } else {
                const auto now = Clock::now();
                const auto elapsed = now - clock_start;
                const auto due_ticks = static_cast<std::uint64_t>(elapsed / interval);
                const std::uint64_t behind = clock_tick + due_ticks > world().completed_tick()
                    ? clock_tick + due_ticks - world().completed_tick() : 0U;
                // One clock read is already taken above: the lag costs a subtraction, so it is always kept.
                if (behind > 0U) {
                    const auto deadline = clock_start + interval * static_cast<std::int64_t>(
                        world().completed_tick() + 1U - clock_tick);
                    pacing_lag_ms_ = std::max(0.0,
                        std::chrono::duration<double, std::milli>(now - deadline).count());
                }
                if (behind > options_.max_catch_up) {
                    dropped_wall_ms_ = pacing_lag_ms_;
                    clock_reset_ = true;
                    if (feed_.enabled()) {
                        feed_.note_clock_reset();
                        feed_.mark(core::perf_diag::MarkerKind::clock_reset, world().completed_tick(),
                            static_cast<std::int32_t>(behind));
                    }
                    // Too slow for real time: drop the missed time rather than spiral.
                    clock_start = now - interval;
                    clock_tick = world().completed_tick();
                }
                step_now = behind > 0U;
            }
            if (!step_now) {
                if (service_driver_ && options_.pacing == Pacing::real_time && !step(executor, false)) return;
                continue;
            }
            submit_due(world().completed_tick(), true);
            const auto before = world().completed_tick();
            if (!step(executor)) return;
            if (!options_.step_driver) save_if_due();
            if (options_.step_driver && world().completed_tick() == before) {
                // A completeness wait must service I/O without a busy loop or sim time.
                std::unique_lock lock(mutex_);
                wake_.wait_for(lock, std::chrono::milliseconds(2), [&] { return stopping_; });
            }
        }
    }

    // A producer can be polled after the normal inbox drain. Include orders issued before
    // that poll, even if they arrived during the drain. Their reserved keys order the merge.
    void collect_issued_orders(const std::vector<tactical::PlayerCommand>& sourced) {
        if (!options_.reserve_issue_sequence || sourced.empty()) return;
        const auto last = std::max_element(sourced.begin(), sourced.end(),
            [](const auto& a, const auto& b) { return a.key.sequence < b.key.sequence; })->key.sequence;
        const std::lock_guard lock(mutex_);
        for (auto it = inbox_.begin(); it != inbox_.end();) {
            if (!it->issue_sequence || *it->issue_sequence > last) { ++it; continue; }
            held_.push_back(std::move(*it));
            it = inbox_.erase(it);
        }
    }

    // Merge only the untimed economy stream. Timed input, recordings and drivers retain
    // their existing admission contracts. Hand-back preserves the original issue position.
    static void visit_orders(std::vector<tactical::PlayerCommand>& sourced, std::vector<LiveOrder>& orders,
        const auto& from_source, const auto& from_inbox) {
        if (orders.empty() || sourced.empty()) {
            for (auto& command : sourced) from_source(command);
            for (auto& order : orders) from_inbox(order);
            return;
        }
        std::map<tactical::PlayerId, std::size_t> cursor;
        for (auto& command : sourced) {
            const auto player = command.key.player_id;
            auto& i = cursor[player];
            for (; i < orders.size(); ++i) {
                auto& order = orders[i];
                if (!order.issue_sequence || order.issuer != player) continue;
                if (*order.issue_sequence > command.key.sequence) break;
                from_inbox(order);
            }
            from_source(command);
        }
        for (std::size_t i = 0; i < orders.size(); ++i) {
            auto& order = orders[i];
            if (!order.issue_sequence || i >= cursor[order.issuer]) from_inbox(order);
        }
    }

    // Simulation thread only, while the battle is paused in a solo session: the economy commands waiting in the command
    // source and the held untimed ones run in the paused frame (#10201). Whatever the world cannot run there goes back
    // to where it came from and runs with the next tick.
    void service_paused_frame() {
        if (options_.step_driver || land_battle() || world().initial_setup().controllers) return;
        // The recording owns the first keys of this tick. Local input follows them at tick admission.
        if (recording_) {
            const auto next = std::lower_bound(recording_->commands.begin(), recording_->commands.end(), world().completed_tick(),
                [](const auto& command, const auto tick) { return command.key.tick < tick; });
            if (next != recording_->commands.end() && next->key.tick == world().completed_tick()) return;
        }
        std::vector<tactical::PlayerCommand> sourced;
        if (options_.paused_command_source) sourced = options_.paused_command_source(world().completed_tick());
        collect_issued_orders(sourced);
        std::vector<LiveOrder> orders;
        {
            const std::lock_guard lock(mutex_);
            for (auto order = held_.begin(); order != held_.end();) {
                if (!order->tick && tactical::paused_economy_payload(order->payload)) {
                    // Producers without a shared allocator expose their order at each poll.
                    if (!order->issue_sequence) order->issue_sequence = observed_issue_[order->issuer];
                    orders.push_back(std::move(*order));
                    order = held_.erase(order);
                } else ++order;
            }
        }
        if (sourced.empty() && orders.empty()) return;
        const auto tick = world().completed_tick();
        PausedCommandResult result;
        std::vector<LiveOrder> kept;
        bool changed = false;
        std::vector<core::Diagnostic> refused;
        {
            const std::lock_guard lock(session_mutex_);
            std::set<tactical::PlayerId> waiting;
            const auto attempt = [&](const tactical::PlayerCommand& command) -> std::optional<bool> {
                if (waiting.contains(command.key.player_id)) return false;
                auto serviced = scripted_ ? scripted_->execute_in_paused_frame(command) : session_->execute_in_paused_frame(command);
                if (!serviced) { refused.push_back(serviced.error()); return std::nullopt; }
                if (!serviced.value()) waiting.insert(command.key.player_id);
                return serviced.value();
            };
            visit_orders(sourced, orders, [&](auto& command) {
                auto& observed = observed_issue_[command.key.player_id];
                observed = std::max(observed, command.key.sequence + 1U);
                command.key.tick = tick;
                // Held orders and the producer can independently pick the same number.
                // Keep the reservation key intact and stamp the world copy at admission.
                auto admitted = command;
                auto& sequence = sequences_[command.key.player_id];
                admitted.key.sequence = std::max(sequence, command.key.sequence);
                const auto outcome = attempt(admitted);
                if (!outcome) result.refused.push_back(std::move(command));
                else if (*outcome) {
                    sequence = admitted.key.sequence + 1U;
                    result.next_sequence[command.key.player_id] = sequence;
                    result.ran.push_back(std::move(command));
                } else result.declined.push_back(std::move(command));
            }, [&](LiveOrder& order) {
                tactical::PlayerCommand command;
                auto& sequence = sequences_[order.issuer];
                command.key = {tick, order.issuer, sequence};
                command.units = order.units;
                command.payload = order.payload;
                const auto outcome = attempt(command);
                if (!outcome) return;
                if (*outcome) result.next_sequence[order.issuer] = ++sequence;
                else kept.push_back(std::move(order));
            });
            // Settle reservations before production_view or a published frame can expose the new ledger.
            changed = !result.next_sequence.empty();
            if (options_.paused_command_done) options_.paused_command_done(std::move(result));
        }
        if (!kept.empty()) {
            const std::lock_guard lock(mutex_);
            held_.insert(held_.begin(), std::make_move_iterator(kept.begin()), std::make_move_iterator(kept.end()));
        }
        if (!refused.empty()) {
            const std::lock_guard lock(mutex_);
            rejected_.insert(rejected_.end(), refused.begin(), refused.end());
        }
        if (changed) publish_paused_frame();
    }

    // Simulation thread only: the paused world changed without a tick, so the newest snapshot is replaced by the world's
    // current one (same tick). The frame keeps its previous snapshot and publication time: a paused picture holds, it does
    // not slide in again.
    void publish_paused_frame() {
        std::shared_ptr<const LiveFog> fog;
        std::shared_ptr<const tactical::TacticalSnapshot> snapshot;
        {
            const std::lock_guard lock(session_mutex_);
            snapshot = world().snapshot();
            fog = capture_fog();
        }
        const std::lock_guard lock(mutex_);
        frame_ = {frame_.previous, snapshot, frame_.latest_published};
        if (!history_.empty()) history_.front() = snapshot; else history_.push_front(snapshot);
        if (fog) {
            if (!fog_history_.empty() && fog_history_.front()->tick == fog->tick) fog_history_.front() = std::move(fog);
            else fog_history_.push_front(std::move(fog));
        }
        published_.notify_all();
    }

    [[nodiscard]] bool land_battle() const { return world().initial_setup().domain == tactical::BattleDomain::land; }

    // Attach PAUS only when its command enters the world, including driver and recovery installs.
    // A partial recording must never contain a marker for a future, unsubmitted command.
    core::Result<void> submit_world(const tactical::PlayerCommand& command) {
        auto accepted = session_->submit(command);
        if (accepted && recording_ && std::binary_search(recording_->paused_frame.begin(),
                recording_->paused_frame.end(), command.key))
            session_->mark_paused_frame(command.key);
        return accepted;
    }

    // The playback source interleaves recorded and live input. Only the recorded quit can pass
    // on playback. For live play use the selected human, independently of fog or landing visibility.
    bool land_quit_allowed(const tactical::PlayerCommand& command) const {
        if (options_.step_driver) return false;
        if (!recording_) return options_.local_land_player == command.key.player_id;
        const auto& commands = recording_->commands;
        const auto found = std::lower_bound(commands.begin(), commands.end(), command.key,
            [](const auto& entry, const auto& key) { return entry.key < key; });
        return found != commands.end() && *found == command;
    }

    // Timed orders claim their sequence only when due. For local solo input we assign
    // world keys in merged issue order, keeping the producer keys for reservation tracking.
    void submit_due(const std::uint64_t next_tick, const bool stepping) {
        std::vector<tactical::PlayerCommand> sourced;
        if (stepping && options_.command_source) sourced = options_.command_source(next_tick);
        if (stepping) collect_issued_orders(sourced);
        std::vector<LiveOrder> due;
        std::vector<LiveOrder> kept;
        for (auto& order : held_) {
            const bool now = order.tick ? (*order.tick < next_tick || (stepping && *order.tick == next_tick)) : stepping;
            if (now && !order.tick) order.tick = next_tick;
            (now ? due : kept).push_back(std::move(order));
        }
        held_ = std::move(kept);
        if (sourced.empty() && due.empty()) return;
        std::stable_sort(due.begin(), due.end(),
            [](const LiveOrder& a, const LiveOrder& b) { return *a.tick < *b.tick; });
        std::vector<core::Diagnostic> refused;
        {
            const std::lock_guard lock(session_mutex_);
            const auto refuse_quit = [&] {
                core::Diagnostic error;
                error.code = tactical::diagnostic_codes::invalid_issuer;
                error.message = "Only the local land skirmish player can issue Quit.";
                refused.push_back(std::move(error));
            };
            visit_orders(sourced, due, [&](auto& command) {
                if (!recording_ && !options_.step_driver && (options_.reserve_issue_sequence
                    || observed_issue_.contains(command.key.player_id)))
                    command.key.sequence = std::max(command.key.sequence, sequences_[command.key.player_id]);
                if (std::holds_alternative<tactical::QuitPayload>(command.payload) && land_battle()
                    && !land_quit_allowed(command)) {
                    refuse_quit();
                } else if (options_.step_driver) {
                    driver_input_.push_back(command);
                } else if (scripted_) {
                    // The scripted session submits it with the step; a refusal comes back then.
                    input_.push_back(command);
                    auto& sequence = sequences_[command.key.player_id];
                    sequence = std::max(sequence, command.key.sequence + 1U);
                } else if (auto submitted = submit_world(command); !submitted) {
                    refused.push_back(submitted.error());
                } else {
                    auto& sequence = sequences_[command.key.player_id];
                    sequence = std::max(sequence, command.key.sequence + 1U);
                }
            }, [&](LiveOrder& order) {
                if (std::holds_alternative<tactical::QuitPayload>(order.payload) && land_battle()) {
                    refuse_quit();
                    return;
                }
                tactical::PlayerCommand command;
                auto& sequence = sequences_[order.issuer];
                command.key = {*order.tick, order.issuer, sequence};
                command.units = std::move(order.units);
                command.payload = std::move(order.payload);
                if (options_.step_driver) {
                    driver_input_.push_back(std::move(command));
                } else if (scripted_) {
                    input_.push_back(std::move(command));
                    ++sequence;
                } else if (auto submitted = submit_world(command); !submitted) {
                    refused.push_back(submitted.error());
                } else {
                    ++sequence;
                }
            });
        }
        if (!refused.empty()) {
            const std::lock_guard lock(mutex_);
            rejected_.insert(rejected_.end(), refused.begin(), refused.end());
        }
    }

    bool step(const ThreadWorkerAdapter& executor, bool advance_allowed = true) {
        // Read once per tick on this thread. `legacy` is the start-time trace (string-labelled rows in costs_); `diag`
        // is the runtime feed (coarse); `fine` is the executor and scope timing for either of them. Off: one bool test.
        const bool legacy = options_.measure_phases;
        const bool diag = feed_.enabled();
        const bool fine = legacy || (diag && feed_.fine());
        const auto cpu_begin = diag ? core::perf_diag::thread_cpu_now() : core::perf_diag::ThreadCpuStamp{};
        MeasuredExecutor measured(executor, options_.detailed_profile, legacy, feed_, scratch_);
        auto& serial = scratch_.serial;
        if (fine) {
            serial.costs.clear(); serial.auxiliary_costs.clear(); serial.barriers_ms = 0.0; serial.pending_jobs = 0;
            scratch_.barriers.clear();
        }
        const sim::PartitionExecutor& step_executor = fine
            ? static_cast<const sim::PartitionExecutor&>(measured) : executor;
        std::vector<core::Diagnostic> script_refusals;
        std::shared_ptr<const LiveFog> fog;
        std::optional<LandSample> motion_copy;
        double step_ms = 0.0;
        double fog_ms = 0.0;
        double land_motion_ms = 0.0; // N5: the motion copy of a land session, apart from the fog and step phases
        bool land_motion_timed = false;
        double session_lock_ms = 0.0;
        bool held_tick = false;
        const auto lock_started = fine ? Clock::now() : Clock::time_point{};
        core::Result<tactical::TacticalTick> tick = [&]() -> core::Result<tactical::TacticalTick> {
            std::unique_lock driver_lock(session_mutex_);
            const auto started = Clock::now();
            if (fine)
                session_lock_ms = std::chrono::duration<double, std::milli>(started - lock_started).count();
            const auto local_step = [&] {
                const auto run = [&] { return scripted_ ? step_scripted(step_executor, script_refusals) : session_->step(step_executor); };
                if (!fine) return run();
                core::tick_profile::Capture capture(serial);
                // The caller capture admits inline path jobs; partition callbacks install their own slots.
                std::optional<core::tick_profile::JobCapture> jobs;
                if (options_.detailed_profile) jobs.emplace(serial);
                core::tick_profile::Scope scope("serial.session");
                return run();
            };
            if (options_.step_driver) {
                const auto driver_error = [](const char* message) {
                    core::Diagnostic error; error.code = "EAWR-PLATFORM-0600"; error.message = message; return error;
                };
                std::optional<tactical::TacticalTick> driver_tick;
                LiveStepContext context{advance_allowed,
                    [&] { return world().completed_tick(); },
                    [&] {
                        // The completed tick already queued these canonical bytes on the
                        // background hasher. Resolve that same result for LAN's per-tick row.
                        // Before advancement (including tick zero), preserve the current-state query.
                        auto hash = driver_tick ? driver_tick->state_hash.get() : world().state_sha256();
                        if (scripted_) {
                            // The driver runs between two phases, so the step's workers are free to encode the scripts.
                            auto scripts = scripted_->script_state_hash(step_executor);
                            if (!scripts) throw std::runtime_error(core::format_diagnostic(scripts.error()));
                            hash += scripts.value();
                        }
                        return core::sha256_hex({reinterpret_cast<const std::uint8_t*>(hash.data()), hash.size()});
                    },
                    {},
                    [&](std::span<const tactical::PlayerCommand> commands) -> core::Result<void> {
                        for (const auto& command : commands) {
                            if (scripted_) input_.push_back(command);
                            else {
                                auto accepted = submit_world(command);
                                if (!accepted) return core::Result<void>::failure(accepted.error());
                            }
                        }
                        return core::Result<void>::success();
                    }, [&] { return driver_tick ? driver_tick->snapshot : world().snapshot(); },
                    [&]() -> core::Result<void> {
                        if (!advance_allowed || driver_tick) return core::Result<void>::failure(driver_error("driver advanced a held tick or stepped twice"));
                        auto stepped = local_step();
                        if (!stepped) return core::Result<void>::failure(stepped.error());
                        driver_tick.emplace(std::move(stepped).value());
                        return core::Result<void>::success();
                    }, [&] { const auto controls = world().departure_controls();
                        return std::vector<tactical::DepartureControl>{controls.begin(), controls.end()}; },
                    [&]() -> core::Result<std::vector<std::uint8_t>> {
                        auto replay = world().record_last_tick();
                        if (replay.commands.empty() && replay.object_turns.empty()) return core::Result<std::vector<std::uint8_t>>::success({});
                        return tactical::write_replay(replay);
                    }, [this](std::uint32_t rate) { set_target_rate(rate); }};
                // #7556: keep the trace inputs on the stack while the driver reads the completed tick's bytes.
                const auto tick_bytes = [&]() -> const std::vector<std::uint8_t>* {
                    if (!driver_tick || !driver_tick->state_bytes) return nullptr;
                    const auto& bytes = *driver_tick->state_bytes;
                    if (legacy && !context.check_encoding)
                        context.check_encoding = LiveStepContext::EncodingCost{bytes.size(), encoding_ms(serial, measured.phases)};
                    return &bytes;
                };
                const auto canonical_state = [this, &executor, &tick_bytes] {
                    if (const auto* bytes = tick_bytes()) return *bytes;
                    return world().canonical_state_bytes(executor);
                };
                // MSVC's std::function has room for six capture pointers inline after its own overhead.
                static_assert(sizeof(canonical_state) <= 6 * sizeof(void*));
                context.canonical_state = canonical_state;
                // Same value state_hash() starts from; the scripts are only hashed for exchanged rows.
                context.rebase_pacing = [this] { const std::lock_guard lock(mutex_); rebase_ = true; };
                context.debug_uses = [&](const std::uint64_t from) { return world().debug_use_records(from); };
                context.world_hash = [&] { return driver_tick ? driver_tick->state_hash.get() : world().state_sha256(); };
                context.rebuild = [this, &executor, &driver_lock] {
                    driver_lock.unlock();
                    try { auto rebuilt = recovery_context(executor); driver_lock.lock(); return rebuilt; }
                    catch (...) { driver_lock.lock(); throw; }
                };
                auto commands = std::exchange(driver_input_, {});
                active_driver_lock_ = &driver_lock;
                struct ClearDriverLock { std::unique_lock<std::mutex>*& lock; ~ClearDriverLock() { lock = nullptr; } } clear_driver_lock{active_driver_lock_};
                auto driven = options_.step_driver(context, commands, static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count()));
                if (!driven) return core::Result<tactical::TacticalTick>::failure(driven.error());
                if (driven.value() != driver_tick.has_value()) return core::Result<tactical::TacticalTick>::failure(driver_error("driver advancement result disagrees with completed step"));
                if (!driver_tick) { held_tick = true; return core::Result<tactical::TacticalTick>::success({}); }
                driver_tick->state_bytes.reset();
                auto stepped = core::Result<tactical::TacticalTick>::success(std::move(*driver_tick));
                if (!scripted_) hashes_.push_back(stepped.value().state_hash);
                fog = capture_fog();
                const auto motion_started = Clock::now();
                motion_copy = capture_land_motion();
                land_motion_timed = motion_copy.has_value();
                if (land_motion_timed) land_motion_ms = std::chrono::duration<double, std::milli>(Clock::now() - motion_started).count();
                step_ms = std::chrono::duration<double, std::milli>(Clock::now() - started).count() - land_motion_ms;
                return stepped;
            }
            auto stepped = local_step();
            const auto stepped_at = Clock::now();
            if (stepped && !scripted_) hashes_.push_back(std::move(stepped.value().state_hash));
            if (stepped) {
                fog = capture_fog();
                const auto motion_started = Clock::now();
                motion_copy = capture_land_motion();
                land_motion_timed = motion_copy.has_value();
                if (land_motion_timed) land_motion_ms = std::chrono::duration<double, std::milli>(Clock::now() - motion_started).count();
            }
            const auto finished = Clock::now();
            step_ms = std::chrono::duration<double, std::milli>(stepped_at - started).count();
            fog_ms = std::chrono::duration<double, std::milli>(finished - stepped_at).count() - land_motion_ms;
            return stepped;
        }();
        if (held_tick) return true;
        if (!script_refusals.empty()) {
            const std::lock_guard lock(mutex_);
            rejected_.insert(rejected_.end(), script_refusals.begin(), script_refusals.end());
        }
        const auto publish_started = fine ? Clock::now() : Clock::time_point{};
        {
            const std::lock_guard lock(mutex_);
            if (!tick) {
                failure_ = tick.error();
            } else {
                rejected_.insert(rejected_.end(), tick.value().diagnostics.begin(), tick.value().diagnostics.end());
                frame_ = {frame_.latest, tick.value().snapshot, Clock::now()};
                if (const auto& outcome = tick.value().snapshot->outcome();
                    outcome && outcome->condition == tactical::VictoryCondition::intentional_quit) {
                    // WBF-43/48: departure results are immediate. Halt while publishing,
                    // before another tick can run while presentation catches up.
                    halt_ = halt_ ? std::min(*halt_, outcome->end_tick) : outcome->end_tick;
                }
                history_.push_front(tick.value().snapshot);
                if (history_.size() > options_.history) history_.pop_back();
                if (motion_copy) {
                    if (!land_motion_history_.empty() && motion_copy->tick <= land_motion_history_.front().tick)
                        land_motion_history_.clear();
                    land_motion_history_.push_front(std::move(*motion_copy));
                    if (land_motion_history_.size() > std::max<std::size_t>(options_.history, 256)) land_motion_history_.pop_back();
                }
                if (fog) {
                    fog_history_.push_front(std::move(fog));
                    if (fog_history_.size() > options_.history) fog_history_.pop_back();
                }
                event_log_.record(*tick.value().snapshot, tick.value().asteroid_impacts, options_.base_attack_types, tick.value().damage_changes,
                    tick.value().land_notices,
                    tick.value().duel_wins);
                // #558: presentation-only wall-clock cost, never read by the simulation.
                // #957: a scripted tick's AI step and Lua service are their own phases; "step" is the rest.
                // Detailed callback rows are large; bound diagnostic retention independently of sim history.
                LiveTickCost cost = next_tick_cost(costs_, options_.detailed_profile ? std::size_t{64} : tick_cost_history);
                cost.tick = tick.value().completed_tick;
                cost.total_ms = step_ms + fog_ms + land_motion_ms;
                cost.phases.push_back({"step", scripted_ ? std::max(0.0, step_ms - ai_ms_ - lua_ms_) : step_ms});
                if (scripted_) {
                    cost.phases.push_back({"ai", ai_ms_});
                    cost.phases.push_back({"lua", lua_ms_});
                }
                cost.phases.push_back({"fog", fog_ms});
                // N5: only a land session carries this phase, so a space trace keeps exactly its existing columns.
                if (land_motion_timed) cost.phases.push_back({"land-motion", land_motion_ms});
                if (options_.cadence_profile) {
                    cost.phases.push_back({"cadence.completed-steady-ms",
                        std::chrono::duration<double, std::milli>(frame_.latest_published.time_since_epoch()).count()});
                    cost.phases.push_back({"cadence.total-ms", cost.total_ms});
                    cost.phases.push_back({"cadence.clock-reset", dropped_wall_ms_ > 0.0 ? 1.0 : 0.0});
                }
                if (legacy) {
                    // Pacing lateness/discarded wall time are observations, not
                    // additional work and never inputs to the clock policy.
                    cost.phases.push_back({"pacing-lag", pacing_lag_ms_});
                    cost.phases.push_back({"pacing-discarded-wall", dropped_wall_ms_});
                    // Outside total_ms: lock admission and publication happen before/after
                    // the measured world/script step and fog capture, respectively.
                    cost.phases.push_back({"session-lock", session_lock_ms});
                    cost.phases.push_back({"publish-tail",
                        std::chrono::duration<double, std::milli>(Clock::now() - publish_started).count()});
                    double partition_ms = 0.0;
                    for (const auto& phase : measured.phases) partition_ms += phase.ms;
                    cost.phases.push_back({"worker-total", partition_ms});
                    cost.phases.push_back({"serial-remainder", std::max(0.0, step_ms - partition_ms)});
                    if (scripted_) cost.phases.push_back({"world", world_ms_});
                    cost.phases.insert(cost.phases.end(), measured.phases.begin(), measured.phases.end());
                    cost.phases.insert(cost.phases.end(), measured.partition_costs.begin(), measured.partition_costs.end());
                    for (const auto& phase : serial.costs) {
                        if (phase.name.starts_with("job.") && options_.detailed_profile)
                            cost.phases.push_back({"profile.job.inline." + std::string(phase.name.substr(4))
                                + "." + std::to_string(phase.identity) + "." + std::to_string(phase.type), phase.ms});
                        else cost.phases.push_back({std::string(phase.name), phase.ms});
                    }
                }
                costs_.push_back(std::move(cost));
            }
        }
        published_.notify_all();
        if (diag && tick) publish_diag(tick.value(), fine, publish_started, cpu_begin, step_ms, fog_ms, land_motion_ms, land_motion_timed, session_lock_ms);
        return static_cast<bool>(tick);
    }

    // Write-only diagnostics of one completed tick, after the lock is released: the tick record, its phases and the
    // derived markers go to the feed's rings (wait-free, no allocation once the barrier names are interned).
    void publish_diag(const tactical::TacticalTick& tick, const bool fine, const Clock::time_point publish_started,
        const core::perf_diag::ThreadCpuStamp& cpu_begin, const double step_ms, const double fog_ms,
        const double land_motion_ms, const bool land_motion_timed, const double session_lock_ms) {
        namespace pd = core::perf_diag;
        const auto completed = tick.completed_tick;
        if (!diag_ids_.ready) {
            diag_ids_.step = feed_.intern_static("step");
            diag_ids_.fog = feed_.intern_static("fog");
            diag_ids_.ai = feed_.intern_static("ai");
            diag_ids_.lua = feed_.intern_static("lua");
            diag_ids_.land_motion = feed_.intern_static("land-motion");
            diag_ids_.publish_tail = feed_.intern_static("publish-tail");
            diag_ids_.worker_total = feed_.intern_static("worker-total");
            diag_ids_.serial_remainder = feed_.intern_static("serial-remainder");
            diag_ids_.ready = true;
        }
        std::uint16_t phases = 0;
        const auto put = [&](const pd::PhaseId id, const double ms) { feed_.push_phase(completed, id, ms); ++phases; };
        if (scripted_) {
            put(diag_ids_.step, std::max(0.0, step_ms - ai_ms_ - lua_ms_));
            put(diag_ids_.ai, ai_ms_);
            put(diag_ids_.lua, lua_ms_);
        } else put(diag_ids_.step, step_ms);
        put(diag_ids_.fog, fog_ms);
        if (land_motion_timed) put(diag_ids_.land_motion, land_motion_ms);
        if (fine) {
            double worker_total = 0.0;
            for (const auto& barrier : scratch_.barriers) {
                worker_total += barrier.elapsed;
                put(barrier.worker, barrier.elapsed);
                put(barrier.maximum, barrier.max_ms);
                put(barrier.sum, barrier.sum_ms);
            }
            put(diag_ids_.publish_tail, std::chrono::duration<double, std::milli>(Clock::now() - publish_started).count());
            put(diag_ids_.worker_total, worker_total);
            put(diag_ids_.serial_remainder, std::max(0.0, step_ms - worker_total));
            for (const auto& cost : scratch_.serial.costs) put(feed_.intern(cost.name), cost.ms);
        }
        pd::TickRecord record;
        record.tick = completed;
        record.wall_us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            Clock::now().time_since_epoch()).count());
        record.total_ms = static_cast<float>(step_ms + fog_ms + land_motion_ms);
        record.pacing_lag_ms = static_cast<float>(pacing_lag_ms_);
        record.session_lock_ms = static_cast<float>(session_lock_ms);
        record.cpu_ratio = pd::thread_cpu_ratio(cpu_begin, pd::thread_cpu_now());
        record.interval_ms = static_cast<float>(interval_ms_);
        record.flags = static_cast<std::uint16_t>((clock_reset_ ? pd::TickFlags::clock_reset : 0)
            | (land_motion_timed ? pd::TickFlags::land : 0) | (scripted_ ? pd::TickFlags::scripted : 0));
        record.phase_count = phases;
        feed_.push_tick(record);
        if (!battle_started_) { battle_started_ = true; feed_.mark(pd::MarkerKind::battle_start, completed); }
        if (!battle_ended_ && tick.snapshot->outcome()) { battle_ended_ = true; feed_.mark(pd::MarkerKind::battle_end, completed); }
    }

    // Simulation thread only, between two ticks: the battle's save bytes, or why it cannot be saved.
    core::Result<std::vector<std::uint8_t>> save_bytes() {
        if (!scripted_ || !options_.scripts || !options_.scripts->save || options_.step_driver) {
            core::Diagnostic error; error.code = "EAWR-PLATFORM-0600";
            error.message = "This battle cannot be saved: it runs without the AI host that saves it.";
            return core::Result<std::vector<std::uint8_t>>::failure(std::move(error));
        }
        const std::lock_guard lock(session_mutex_);
        return options_.scripts->save(*scripted_);
    }

    // Simulation thread only, between two ticks: Options::save_at's save, handed to its sink once.
    void save_if_due() {
        if (!options_.save_at || save_done_ || world().completed_tick() != *options_.save_at) return;
        save_done_ = true;
        feed_.mark(core::perf_diag::MarkerKind::save, world().completed_tick());
        auto bytes = save_bytes();
        if (options_.save_sink) options_.save_sink(*options_.save_at, std::move(bytes));
    }

    // Simulation thread only, between two ticks: a request_save.
    void save_now(SaveSink sink) {
        const auto tick = world().completed_tick();
        feed_.mark(core::perf_diag::MarkerKind::save, tick);
        sink(tick, save_bytes());
    }

    core::Result<std::shared_ptr<LiveStepContext>> recovery_context(const ThreadWorkerAdapter& executor) {
        using Result = core::Result<std::shared_ptr<LiveStepContext>>;
        // Guard admission throughout building, replaying and publishing staging.
        // An abandoned/failed context expires the weak guard without touching its owner.
        auto admission = std::make_shared<bool>(true);
        { const std::lock_guard lock(mutex_); recovery_admission_ = admission; }
        auto rebuilt = rebuild_world_();
        if (!rebuilt) return Result::failure(rebuilt.error());
        std::optional<tactical::TacticalSession> session;
        std::unique_ptr<script::authoritative::ScriptedTacticalSession> scripted;
        if (options_.scripts && options_.scripts->wrap) {
            auto wrapped = options_.scripts->wrap(std::move(rebuilt).value());
            if (!wrapped) return Result::failure(wrapped.error());
            scripted = std::make_unique<script::authoritative::ScriptedTacticalSession>(std::move(wrapped).value());
        } else session.emplace(std::move(rebuilt).value());
        auto staging_options = options_;
        // A headless world must not retain the live admission/presentation owner.
        // Script factories remain immutable local content and are recreated above.
        staging_options.step_driver = {}; staging_options.command_source = {};
        auto staged = std::make_shared<Impl>(std::move(session), std::move(scripted), staging_options, rebuild_world_, false, recording_);
        auto context = std::make_shared<LiveStepContext>();
        context->completed_tick = [staged] { return staged->world().completed_tick(); };
        context->state_hash = [staged] {
            auto hash = staged->world().state_sha256();
            if (staged->scripted_) {
                auto scripts = staged->scripted_->script_state_hash();
                if (!scripts) throw std::runtime_error(core::format_diagnostic(scripts.error()));
                hash += scripts.value();
            }
            return core::sha256_hex({reinterpret_cast<const std::uint8_t*>(hash.data()), hash.size()});
        };
        context->world_hash = [staged] { return staged->world().state_sha256(); };
        context->canonical_state = [staged, &executor] { return staged->world().canonical_state_bytes(executor); };
        context->snapshot = [staged] { return staged->world().snapshot(); };
        context->departures = [staged] { const auto controls = staged->world().departure_controls();
            return std::vector<tactical::DepartureControl>{controls.begin(), controls.end()}; };
        context->install = [staged](std::span<const tactical::PlayerCommand> commands) -> core::Result<void> {
            for (const auto& command : commands) {
                if (staged->scripted_) staged->input_.push_back(command);
                else if (auto accepted = staged->submit_world(command); !accepted) return accepted;
            }
            return core::Result<void>::success();
        };
        // Executor is used only during this driver's synchronous catch-up. Activation
        // replaces these closures with the next live context before another normal tick.
        context->step = [this, staged, &executor]() -> core::Result<void> {
            // Readers keep using the immutable held live world while replay runs.
            // This pointer always names this pump's owner lock, never a prior context.
            auto* owner_lock = active_driver_lock_;
            if (!owner_lock) {
                core::Diagnostic error; error.code = "EAWR-PLATFORM-0600"; error.message = "catch-up has no simulation owner";
                return core::Result<void>::failure(std::move(error));
            }
            owner_lock->unlock();
            struct Relock { std::unique_lock<std::mutex>* lock; ~Relock() { lock->lock(); } } relock{owner_lock};
            std::vector<core::Diagnostic> refusals;
            auto tick = staged->scripted_ ? staged->step_scripted(executor, refusals) : staged->session_->step(executor);
            if (!tick) return core::Result<void>::failure(tick.error());
            if (!staged->scripted_) staged->hashes_.push_back(tick.value().state_hash);
            // N4: a replayed tick's motion is kept for the presenter, bounded as the live history is.
            if (auto motion = staged->capture_land_motion()) {
                staged->land_motion_history_.push_front(std::move(*motion));
                if (staged->land_motion_history_.size() > std::max<std::size_t>(staged->options_.history, 256))
                    staged->land_motion_history_.pop_back();
            }
            return core::Result<void>::success();
        };
        context->set_target_rate = [staged](std::uint32_t rate) { staged->options_.target_rate = rate; };
        context->activate = [this, staged, admission]() -> core::Result<void> {
            session_ = std::move(staged->session_); scripted_ = std::move(staged->scripted_);
            // The catch-up owner had no driver; this one's desync checks read each tick's encoding again (#7556).
            const bool kept = static_cast<bool>(options_.step_driver);
            if (scripted_) scripted_->set_state_bytes_kept(kept); else session_->set_state_bytes_kept(kept);
            hashes_ = std::move(staged->hashes_); script_report_ = std::move(staged->script_report_);
            // Preserve a sealed next tick already installed on the staging owner.
            input_ = std::move(staged->input_); driver_input_.clear();
            const auto snapshot = world().snapshot();
            auto fog = capture_fog();
            // N4: the motion of the replayed ticks was captured by the catch-up steps; a catch-up without a step still has the
            // activation tick's own.
            auto motion = capture_land_motion();
            { const std::lock_guard lock(mutex_);
              // Pre-staging orders retain their tick and follow normal stale-order
              // diagnostics. No order accepted before the guard is silently erased.
              *admission = false; history_.clear(); history_.push_front(snapshot);
              fog_history_.clear(); if (fog) fog_history_.push_front(std::move(fog));
              land_motion_history_ = std::move(staged->land_motion_history_);
              if (motion && (land_motion_history_.empty() || land_motion_history_.front().tick < motion->tick))
                  land_motion_history_.push_front(std::move(*motion));
              frame_ = {snapshot, snapshot, Clock::now()};
              event_log_ = LiveEventLog({options_.event_history, options_.event_bytes});
              interval_ = paced_interval(staged->options_.target_rate); rebase_ = true;
            }
            return core::Result<void>::success();
        };
        return Result::success(std::move(context));
    }

    // Under session_mutex_: one step of the scripted session with the queued input. Its world
    // hash is the tick hash; refused input and dropped script commands are refusals.
    core::Result<tactical::TacticalTick> step_scripted(const sim::PartitionExecutor& executor,
        std::vector<core::Diagnostic>& refusals) {
        std::vector<tactical::PlayerCommand> input = std::move(input_);
        input_.clear();
        auto stepped = scripted_->step(executor, input);
        if (!stepped) return core::Result<tactical::TacticalTick>::failure(stepped.error());
        auto& result = stepped.value();
        world_ms_ = static_cast<double>(result.timing.world_ns) / 1.0e6;
        hashes_.push_back(result.world.state_hash);
        ai_ms_ = static_cast<double>(result.timing.engine_ns) / 1.0e6;
        lua_ms_ = static_cast<double>(result.timing.service_ns) / 1.0e6;
        refusals = std::move(result.refused_input);
        // What the battle's scripts ran into goes to the degradation summary. Observation only.
        if (!result.scripts.diagnostics.empty()) script_faults_.record(result.scripts.tick, result.scripts.diagnostics);
        for (const auto& routed : result.script_input) {
            if (!routed.submitted) {
                refusals.push_back(routed.dropped);
                continue;
            }
            auto& sequence = sequences_[routed.key.player_id];
            sequence = std::max(sequence, routed.key.sequence + 1U);
        }
        publish_sub_object_hide(result.presentation);
        publish_story(result.presentation, result.world.completed_tick);
        publish_story_presentation(result.presentation, result.world.completed_tick);
        publish_presentation_calls(result.presentation, result.world.completed_tick);
        if (!options_.debug_story_lock.empty()) {
            std::vector<script::authoritative::ScriptCommand> injected;
            for (const auto& request : options_.debug_story_lock) {
                if (request.tick != result.world.completed_tick) continue;
                script::authoritative::ScriptCommand command;
                command.verb = std::string(script::foc::verb_lock_controls);
                command.arguments = {script::authoritative::Value{request.locked}};
                injected.push_back(std::move(command));
            }
            publish_story_presentation(injected, result.world.completed_tick);
        }
        if (!options_.debug_letterbox.empty()) {
            std::vector<script::authoritative::ScriptCommand> injected;
            for (const auto& request : options_.debug_letterbox) {
                if (request.tick != result.world.completed_tick) continue;
                script::authoritative::ScriptCommand command;
                command.verb = std::string(script::authoritative::verb_tactical_letter_box);
                char seconds[48]; // locale-free, as the script host writes them
                const auto written = std::to_chars(seconds, seconds + sizeof(seconds), request.seconds);
                if (written.ec != std::errc{}) continue;
                command.arguments = {script::authoritative::Value::text(request.in ? "in" : "out"),
                    script::authoritative::Value::text(std::string(seconds, written.ptr))};
                injected.push_back(std::move(command));
            }
            publish_story(injected, result.world.completed_tick);
        }
        if (!options_.debug_story.empty()) {
            std::vector<script::authoritative::ScriptCommand> injected;
            for (const auto& call : options_.debug_story) {
                if (call.tick != result.world.completed_tick) continue;
                script::authoritative::ScriptCommand command;
                command.verb = call.verb;
                for (const auto& argument : call.arguments) command.arguments.push_back(script::authoritative::Value::text(argument));
                injected.push_back(std::move(command));
            }
            publish_story(injected, result.world.completed_tick);
        }
        std::int64_t load = 0;
        for (const auto& entry : result.scripts.loads) load += entry.instructions;
        ++script_report_.ticks;
        script_report_.max_instructions = std::max(script_report_.max_instructions, load);
        script_report_.total_instructions += load;
        for (const auto& diagnostic : result.scripts.diagnostics) {
            std::string line = diagnostic.code + " " + diagnostic.message;
            if (script_report_.diagnostics.size() < 64 && seen_diagnostics_.insert(line).second) {
                script_report_.diagnostics.push_back(std::move(line));
            }
        }
        return core::Result<tactical::TacticalTick>::success(std::move(result.world));
    }

    void publish_sub_object_hide(const std::vector<script::authoritative::ScriptCommand>& commands) {
        std::vector<LiveSubObjectHideRequest> made;
        for (const auto& command : commands) {
            const bool sub_object = command.verb == script::foc::verb_hide_sub_object;
            if ((!sub_object && command.verb != script::foc::verb_hide_sound)
                || command.arguments.size() != (sub_object ? 3U : 2U)) continue;
            const auto* object = std::get_if<script::authoritative::Handle>(&command.arguments[0].data);
            const auto* hidden = std::get_if<bool>(&command.arguments[1].data);
            const auto* name = sub_object ? std::get_if<std::string>(&command.arguments[2].data) : nullptr;
            if (object && hidden && (!sub_object || name)) made.push_back({object->id, *hidden, name ? *name : std::string{}, sub_object});
        }
        if (made.empty()) return;
        const std::lock_guard lock(sub_object_hide_mutex_);
        for (auto& request : made) sub_object_hide_requests_.add(std::move(request));
    }

    // The story cinematic, fade and environment calls (the three story verbs) and the letterbox calls (legacy #6634); one that does
    // not read back is dropped.
    void publish_story(const std::vector<script::authoritative::ScriptCommand>& commands, const std::uint64_t tick) {
        auto made = script_presentation::story(commands, tick);
        if (made.empty()) return;
        const std::lock_guard lock(story_mutex_);
        story_requests_.insert(story_requests_.end(), std::make_move_iterator(made.begin()), std::make_move_iterator(made.end()));
        // A viewer that never takes them (headless runs) cannot grow the list without bound: the newest are the ones that count.
        constexpr std::size_t keep = 256;
        if (story_requests_.size() > keep)
            story_requests_.erase(story_requests_.begin(), story_requests_.end() - static_cast<std::ptrdiff_t>(keep));
    }

    void publish_story_presentation(const std::vector<script::authoritative::ScriptCommand>& commands, std::uint64_t tick) {
        auto made = script_presentation::lock_controls(commands, tick);
        if (made.empty()) return;
        const std::lock_guard lock(story_presentation_mutex_);
        story_presentation_requests_.insert(story_presentation_requests_.end(), made.begin(), made.end());
        constexpr std::size_t keep = 256;
        if (story_presentation_requests_.size() > keep)
            story_presentation_requests_.erase(story_presentation_requests_.begin(), story_presentation_requests_.end() - static_cast<std::ptrdiff_t>(keep));
    }

    // The object-presentation calls (verb_presentation_call): the call name, then its words. One whose first word is missing is dropped.
    void publish_presentation_calls(const std::vector<script::authoritative::ScriptCommand>& commands, std::uint64_t tick) {
        auto made = script_presentation::calls(commands, tick);
        if (made.empty()) return;
        const std::lock_guard lock(story_presentation_mutex_);
        // Preserve other pending verbs when sound requests fill the bounded queue (sounds are taken separately).
        constexpr std::size_t keep = 256;
        for (auto& call : made) {
            if (presentation_calls_.size() == keep) {
                const auto sound = std::find_if(presentation_calls_.begin(), presentation_calls_.end(),
                    [](const auto& pending) { return pending.name == "Play_SFX_Event"; });
                if (sound != presentation_calls_.end()) presentation_calls_.erase(sound);
                else if (call.name == "Play_SFX_Event") continue;
                else presentation_calls_.erase(presentation_calls_.begin());
            }
            presentation_calls_.push_back(std::move(call));
        }
    }

    std::unique_lock<std::mutex>* active_driver_lock_{};
    std::vector<tactical::PlayerCommand> driver_input_;
    std::deque<LandSample> land_motion_history_;
    std::optional<tactical::TacticalSession> session_;
    std::unique_ptr<script::authoritative::ScriptedTacticalSession> scripted_;
    // Scripted mode: the commands for the next step, submitted by it; the scripts' report.
    std::vector<tactical::PlayerCommand> input_;
    LiveScriptReport script_report_;
    std::mutex sub_object_hide_mutex_;
    LiveScriptHideRequests sub_object_hide_requests_;
    std::mutex story_mutex_; // guards story_requests_ only, so the UI never waits for a step
    std::vector<LiveStoryRequest> story_requests_;
    std::mutex story_presentation_mutex_;
    std::vector<LiveStoryPresentationRequest> story_presentation_requests_;
    std::vector<LivePresentationCall> presentation_calls_; // guarded by story_presentation_mutex_ too
    double ai_ms_{}; // #957: the last scripted step's AI step and Lua service, for the cost phases
    double lua_ms_{};
    ScriptFaultLedger script_faults_; // simulation thread only
    double world_ms_{};
    std::set<std::string> seen_diagnostics_;
    Options options_;
    // A step driver with a transport behind it, serviced every 2 ms also between ticks and while held; a recorded journal
    // (step_driver taken from recorded_step_driver) is called for due ticks only.
    bool service_driver_{};
    std::shared_ptr<const tactical::TacticalReplay> recording_;
    // Guards session_ and hashes_ against record() and tick_hashes() from other threads.
    mutable std::mutex session_mutex_;
    std::vector<sim::StateHash> hashes_; // resolved by tick_hashes()
    // Per issuer: one past the last sequence the session accepted, from either path.
    std::map<tactical::PlayerId, std::uint64_t> sequences_;
    bool save_done_{}; // simulation thread only: Options::save_at has been handled
    SaveSink save_request_; // guarded by mutex_: a player's save the simulation thread has not taken yet
    // Simulation thread only: taken orders waiting for their tick, in arrival order.
    std::map<tactical::PlayerId, std::uint64_t> observed_issue_;
    std::vector<LiveOrder> held_;

    mutable std::mutex mutex_;
    mutable std::condition_variable published_;
    std::condition_variable wake_;
    std::vector<LiveOrder> inbox_;
    std::weak_ptr<bool> recovery_admission_; // Read/write only under mutex_.
    std::optional<core::Diagnostic> submission_notice_;
    std::uint64_t target_{};
    // #459 time controls and #453's halt.
    bool paused_{};
    bool rebase_{};
    Clock::duration interval_{};
    std::optional<std::uint64_t> halt_;
    bool stopping_{};
    std::optional<core::Diagnostic> failure_;
    std::vector<core::Diagnostic> rejected_;
    LiveFrame frame_;
    std::deque<std::shared_ptr<const tactical::TacticalSnapshot>> history_;
    // #494: Options::fog_player's cells beside the snapshot history, newest first.
    std::deque<std::shared_ptr<const LiveFog>> fog_history_;
    // The presentation event log (Options::event_history, Options::event_bytes).
    LiveEventLog event_log_;
    std::function<core::Result<tactical::TacticalSession>()> rebuild_world_;
    // #558: the newest ticks' cost, oldest first.
    std::deque<LiveTickCost> costs_;
    double pacing_lag_ms_{}, dropped_wall_ms_{}; // simulation-thread diagnostics only
    // #8058: diagnostics feed and the simulation thread's scratch for it. Write-only; never read by the simulation.
    core::perf_diag::SimFeed feed_;
    // #8058 P6: with a telemetry feed running, the writer drains feed_ (declared after it: detached before it dies).
    core::perf_diag::FeedAttachment feed_attachment_{feed_, "tactical", options_.workers};
    MeasureScratch scratch_;
    struct DiagIds final {
        core::perf_diag::PhaseId step{}, fog{}, ai{}, lua{}, land_motion{}, publish_tail{}, worker_total{}, serial_remainder{};
        bool ready{};
    } diag_ids_;
    bool clock_reset_{}, marked_held_{}, battle_started_{}, battle_ended_{};
    Clock::duration marked_interval_{};
    double interval_ms_{};
    std::thread thread_;
public:
    core::perf_diag::SimFeed& perf_feed() noexcept { return feed_; }
};

std::size_t LiveSession::game_worker_count() noexcept {
    const std::size_t hardware = ThreadWorkerAdapter::hardware_worker_count();
    return hardware > 3 ? hardware - 2 : 1;
}

core::Result<std::unique_ptr<LiveSession>> LiveSession::start(
    const tactical::TacticalSetup& setup,
    const std::span<const tactical::SensorProfile> sensors,
    const tactical::DurabilityTable& durability,
    const tactical::MotionTable& motion,
    const tactical::CombatTable& combat,
    const Options options,
    const tactical::VictoryRules& victory,
    const std::optional<tactical::FogRules>& fog,
    const tactical::AbilityTable& abilities,
    const tactical::EconomyRules& economy,
    const tactical::MapBox& map_box) {
    tactical::TacticalContent content;
    content.sensors.assign(sensors.begin(), sensors.end());
    content.durability = durability; content.motion = motion; content.combat = combat;
    content.victory = victory; content.fog = fog; content.abilities = abilities;
    content.economy = economy; content.map_box = map_box;
    return start_impl(setup, content, options, nullptr);
}

core::Result<std::unique_ptr<LiveSession>> LiveSession::start_impl(
    const tactical::TacticalSetup& setup, const tactical::TacticalContent& content,
    Options options, const tactical::TacticalReplay* replay) {
    using StartResult = core::Result<std::unique_ptr<LiveSession>>;
    if (options.workers == 0 || options.workers > ThreadWorkerAdapter::max_worker_count) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::string(tactical::diagnostic_codes::worker_failure);
        diagnostic.message = "live session worker count must be 1 to 256";
        return StartResult::failure(std::move(diagnostic));
    }
    if (replay) {
        if (auto valid = tactical::validate_replay(*replay); !valid) return StartResult::failure(valid.error());
        if (options.step_driver || (options.scripts && options.scripts->wrap)) {
            core::Diagnostic error;
            error.code = "EAWR-PLATFORM-0600";
            error.message = "Replay playback cannot attach live scripts or an external step driver.";
            return StartResult::failure(std::move(error));
        }
    }
    if (options.save_at && (options.step_driver || options.recorded_step_driver || *options.save_at == 0)) {
        core::Diagnostic error; error.code = "EAWR-PLATFORM-0600";
        error.message = "A battle save needs a solo session and a save tick of 1 or later.";
        return StartResult::failure(std::move(error));
    }
    if (!replay && options.recorded_step_driver) {
        core::Diagnostic error; error.code = "EAWR-PLATFORM-0600";
        error.message = "A recorded session driver requires replay playback.";
        return StartResult::failure(std::move(error));
    }
    if (replay) options.step_driver = options.recorded_step_driver; // both set: a journal, no transport to service
    // Retain the same initializer for recovery as for the original start. Replay
    // input is owned here, so a caller may release its parsed file after start().
    const auto recording = replay ? std::make_shared<const tactical::TacticalReplay>(*replay) : nullptr;
    auto rebuild_world = [setup, rules = content, recording](core::LoadNoteBuffer* load_notes = nullptr) {
        if (recording) {
            // Restore every non-player stream through the shared initializer.
            // Player commands enter at their ticks so live input can precede a
            // recording's future keys, just as in an ordinary live session.
            auto initial = *recording;
            initial.commands.clear();
            // PAUS references those commands. The complete recording was validated above. Keep
            // tick-indexed searches and object turns, then restore the markers on every rebuild.
            initial.paused_frame.clear();
            if (setup.domain == tactical::BattleDomain::land) return tactical::TacticalSession::from_replay(initial, rules, load_notes);
            return tactical::TacticalSession::from_replay(initial,
                rules.sensors, rules.durability, rules.motion, rules.fog, rules.combat,
                rules.victory, rules.abilities, rules.economy, rules.map_box, load_notes);
        }
        if (setup.domain == tactical::BattleDomain::land) return tactical::TacticalSession::create(setup, rules, load_notes);
        return tactical::TacticalSession::create(setup, rules.sensors, rules.durability, rules.motion,
            rules.fog, rules.combat, rules.victory, rules.abilities, rules.economy, rules.map_box, load_notes);
    };
    core::LoadNoteBuffer load_notes;
    auto session = rebuild_world(&load_notes);
    if (options.load_note_sink) {
        core::LoadNoteCollector collected;
        for (const auto& note : content.load_notes) collected.append(note);
        collected.merge(load_notes);
        const auto notes = collected.snapshot();
        options.load_note_sink(notes);
    }
    if (!session) return StartResult::failure(session.error());
    if (recording) {
        options.command_source = [recording, local = std::move(options.command_source)](const std::uint64_t tick) {
            std::vector<tactical::PlayerCommand> commands;
            auto at = std::lower_bound(recording->commands.begin(), recording->commands.end(), tick,
                [](const auto& command, const std::uint64_t due) { return command.key.tick < due; });
            for (; at != recording->commands.end() && at->key.tick == tick; ++at) commands.push_back(*at);
            if (local) {
                auto taken = local(tick);
                commands.insert(commands.end(), std::make_move_iterator(taken.begin()), std::make_move_iterator(taken.end()));
            }
            return commands;
        };
    }
    if (options.scripts && options.scripts->wrap) {
        core::load_profile::Scope lua_scope(core::load_profile::Phase::lua);
        auto scripted = options.scripts->wrap(std::move(session).value());
        if (!scripted) return StartResult::failure(scripted.error());
        return StartResult::success(std::unique_ptr<LiveSession>(new LiveSession(std::make_unique<Impl>(std::nullopt,
            std::make_unique<script::authoritative::ScriptedTacticalSession>(std::move(scripted).value()), options, rebuild_world))));
    }
    return StartResult::success(std::unique_ptr<LiveSession>(
        new LiveSession(std::make_unique<Impl>(std::move(session).value(), nullptr, options, rebuild_world, true,
            recording))));
}

core::Result<std::unique_ptr<LiveSession>> LiveSession::start(
    const tactical::TacticalSetup& setup, const tactical::TacticalContent& content, Options options) {
    return start_impl(setup, content, std::move(options), nullptr);
}

core::Result<std::unique_ptr<LiveSession>> LiveSession::start(
    const tactical::TacticalReplay& replay, const tactical::TacticalContent& content, Options options) {
    return start_impl(replay.setup, content, std::move(options), &replay);
}

core::Result<std::unique_ptr<LiveSession>> LiveSession::start(const std::span<const std::uint8_t> checkpoint,
    const tactical::TacticalSetup& setup, const tactical::TacticalContent& content, Options options) {
    using StartResult = core::Result<std::unique_ptr<LiveSession>>;
    const auto refuse = [](std::string message) {
        core::Diagnostic error; error.code = "EAWR-PLATFORM-0600"; error.message = std::move(message);
        return StartResult::failure(std::move(error));
    };
    if (options.workers == 0 || options.workers > ThreadWorkerAdapter::max_worker_count)
        return refuse("live session worker count must be 1 to 256");
    if (!options.scripts || !options.scripts->restore || !options.scripts->wrap)
        return refuse("Loading a battle save needs the battle's AI host.");
    if (options.step_driver || options.recorded_step_driver)
        return refuse("A battle save loads only into a solo session.");
    if (options.save_at && *options.save_at == 0) return refuse("A battle save needs a save tick of 1 or later.");
    // The same initializer as a fresh start (start_impl's rebuild_world), from the saved battle's log.
    const LiveWorldFactory world = [content](const tactical::TacticalReplay& log) {
        if (log.setup.domain == tactical::BattleDomain::land) return tactical::TacticalSession::from_replay(log, content);
        return tactical::TacticalSession::from_replay(log, content.sensors, content.durability, content.motion,
            content.fog, content.combat, content.victory, content.abilities, content.economy, content.map_box);
    };
    std::optional<script::authoritative::ScriptedTacticalSession> restored;
    {
        core::load_profile::Scope lua_scope(core::load_profile::Phase::lua);
        // A direct state load runs no ticks; the executor only serves the re-simulation path, never taken here.
        const sim::InlineExecutor executor;
        auto loaded = options.scripts->restore(checkpoint, setup, world, executor);
        if (!loaded) return StartResult::failure(loaded.error());
        restored.emplace(std::move(loaded).value());
    }
    if (options.load_note_sink) {
        core::LoadNoteCollector collected;
        for (const auto& note : content.load_notes) collected.append(note);
        const auto notes = collected.snapshot();
        options.load_note_sink(notes);
    }
    // Recovery rebuilds a lockstep battle from tick zero; a loaded solo battle has none.
    const auto no_recovery = []() -> core::Result<tactical::TacticalSession> {
        core::Diagnostic error; error.code = "EAWR-PLATFORM-0600";
        error.message = "A loaded battle cannot be rebuilt from tick zero.";
        return core::Result<tactical::TacticalSession>::failure(std::move(error));
    };
    auto impl = std::make_unique<Impl>(std::nullopt,
        std::make_unique<script::authoritative::ScriptedTacticalSession>(std::move(*restored)), options, no_recovery, false);
    if (auto seeded = impl->seed_restored(); !seeded) return StartResult::failure(seeded.error());
    impl->launch();
    return StartResult::success(std::unique_ptr<LiveSession>(new LiveSession(std::move(impl))));
}

core::Result<std::vector<std::string>> headless_tick_hashes(
    const tactical::TacticalReplay& replay,
    const std::span<const tactical::SensorProfile> sensors,
    const tactical::DurabilityTable& durability,
    const tactical::MotionTable& motion,
    const tactical::CombatTable& combat,
    const tactical::VictoryRules& victory,
    const std::optional<tactical::FogRules>& fog, const tactical::AbilityTable& abilities,
    const tactical::EconomyRules& economy,
    const tactical::MapBox& map_box) {
    using HashResult = core::Result<std::vector<std::string>>;
    auto session = tactical::TacticalSession::from_replay(
        replay, sensors, durability, motion, fog, combat, victory, abilities, economy, map_box);
    if (!session) return HashResult::failure(session.error());
    const sim::InlineExecutor executor;
    std::vector<std::string> hashes;
    while (session.value().completed_tick() < replay.final_tick_count) {
        auto tick = session.value().step(executor);
        if (!tick) return HashResult::failure(tick.error());
        hashes.push_back(std::move(tick.value().state_sha256));
    }
    return HashResult::success(std::move(hashes));
}

core::Result<std::vector<std::string>> headless_tick_hashes(
    const tactical::TacticalReplay& replay, const tactical::TacticalContent& content) {
    if (replay.setup.domain == tactical::BattleDomain::land) {
        using Result = core::Result<std::vector<std::string>>;
        auto session = tactical::TacticalSession::from_replay(replay, content);
        if (!session) return Result::failure(session.error());
        std::vector<std::string> hashes;
        while (session.value().completed_tick() < replay.final_tick_count) {
            auto tick = session.value().step(sim::InlineExecutor{});
            if (!tick) return Result::failure(tick.error());
            hashes.push_back(std::move(tick.value().state_sha256));
        }
        return Result::success(std::move(hashes));
    }
    return headless_tick_hashes(replay, content.sensors, content.durability, content.motion, content.combat,
        content.victory, content.fog, content.abilities, content.economy, content.map_box);
}

LiveSession::LiveSession(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
LiveSession::~LiveSession() = default;

core::Result<void> LiveSession::submit(LiveOrder order) { return impl_->submit(std::move(order)); }
std::optional<core::Diagnostic> LiveSession::submission_notice() const { return impl_->submission_notice(); }
void LiveSession::advance_to(const std::uint64_t tick) { impl_->advance_to(tick); }
void LiveSession::set_paused(const bool paused) { impl_->set_paused(paused); }
void LiveSession::set_target_rate(const std::uint32_t frames_per_second) { impl_->set_target_rate(frames_per_second); }
bool LiveSession::paused() const { return impl_->paused(); }
void LiveSession::halt_at(const std::uint64_t tick) { impl_->halt_at(tick); }
std::optional<std::uint64_t> LiveSession::halt_tick() const { return impl_->halt_tick(); }
bool LiveSession::wait_for(const std::uint64_t tick, const std::chrono::milliseconds timeout) const {
    return impl_->wait_for(tick, timeout);
}
LiveFrame LiveSession::frame() const { return impl_->frame(); }
std::shared_ptr<const sim::tactical::LandOverlayData> LiveSession::land_overlay() const { return impl_->land_overlay(); }
std::shared_ptr<const sim::tactical::CollisionOverlayData> LiveSession::collision_overlay(
    const sim::tactical::CollisionOverlayFilter filter, const std::optional<std::uint64_t> drawn_tick) const {
    return impl_->collision_overlay(filter, drawn_tick);
}
std::shared_ptr<const sim::tactical::LandNavOverlayData> LiveSession::land_nav_overlay(const sim::tactical::LandNavLayer layer,
    const std::optional<std::uint64_t> drawn_revision) const {
    return impl_->land_nav_overlay(layer, drawn_revision);
}
std::optional<sim::tactical::LandNavLayer> LiveSession::land_nav_layer(const sim::EntityId object) const {
    return impl_->land_nav_layer(object);
}
bool LiveSession::follow_land_nav_layer(const std::span<const sim::EntityId> selection, const bool wait,
    std::optional<sim::tactical::LandNavLayer>& layer) const {
    return impl_->follow_land_nav_layer(selection, wait, layer);
}
std::vector<std::pair<sim::EntityId, sim::EntityId>> LiveSession::land_roster() const { return impl_->land_roster(); }
std::vector<sim::EntityId> LiveSession::land_garrison_units(const tactical::PlayerId player, const sim::EntityId host,
    const tactical::OrderKind order, const std::span<const sim::EntityId> selected) const {
    return impl_->land_garrison_units(player, host, order, selected);
}
bool LiveSession::land_passenger_exit_open(const sim::EntityId host, const sim::EntityId occupant) const {
    return impl_->land_passenger_exit_open(host, occupant);
}
std::optional<tactical::LandGarrisonPointer> LiveSession::land_garrison_pointer(const tactical::PlayerId player,
    const sim::EntityId host, const std::span<const sim::EntityId> selected) const {
    return impl_->land_garrison_pointer(player, host, selected);
}
std::uint32_t LiveSession::land_light() const { return impl_->land_light(); }
std::optional<LiveLandMotion> LiveSession::land_motion() const { return impl_->land_motion(); }
std::uint64_t LiveSession::land_reserved_population_at(const std::uint64_t tick, const tactical::PlayerId player,
    const tactical::LandSessionContent& content) const {
    return impl_->land_reserved_population_at(tick, player, content);
}
std::vector<LiveLandMotion> LiveSession::land_motion_after(const std::uint64_t tick) const { return impl_->land_motion_after(tick); }
std::size_t LiveSession::land_motion_through(const std::uint64_t after, const std::uint64_t through,
    std::vector<LiveLandMotion>& output, std::vector<sim::EntityId>* next_riders) const {
    return impl_->land_motion_through(after, through, output, next_riders);
}
bool LiveSession::land_deploy_allowed(std::uint64_t tick, sim::EntityId root, sim::EntityId member) const {
    return impl_->land_deploy_allowed(tick, root, member);
}
bool LiveSession::land_hunt_allowed(std::uint64_t tick, sim::EntityId root,
                                    std::span<const sim::EntityId> holders, bool active) const {
    return impl_->land_hunt_allowed(tick, root, holders, active);
}
std::optional<bool> LiveSession::reinforcement_point(const tactical::PlayerId player, const tactical::TypeId type,
    const sim::math::Vec3& point, const std::optional<sim::math::Fixed> facing_yaw) const {
    return impl_->reinforcement_point(player, type, point, facing_yaw);
}

bool LiveSession::reinforcement_point_wait(const tactical::PlayerId player, const tactical::TypeId type,
    const sim::math::Vec3& point, const std::optional<sim::math::Fixed> facing_yaw) const {
    return impl_->reinforcement_point_wait(player, type, point, facing_yaw);
}

LiveSession::ProductionView LiveSession::production_view(const tactical::PlayerId player, const tactical::TypeId type) const {
    return impl_->production_view(player, type);
}
std::pair<LiveSession::ProductionView, bool> LiveSession::land_research_view(const tactical::PlayerId player,
    const sim::EntityId seller, const tactical::TypeId type, const LiveSession::PendingLandBuys& buys) const {
    return impl_->land_research_view(player, seller, type, buys);
}
std::shared_ptr<const tactical::TacticalSnapshot> LiveSession::snapshot_at(const std::uint64_t tick) const {
    return impl_->snapshot_at(tick);
}
LiveSession::SnapshotHistory LiveSession::history_copy() const { return impl_->history_copy(); }
std::shared_ptr<const tactical::TacticalSnapshot> LiveSession::snapshot_in(
    const SnapshotHistory& history, const std::uint64_t tick) noexcept {
    // The same scan as snapshot_at(): a tick is kept once.
    for (const auto& snapshot : history) {
        if (snapshot->completed_tick() == tick) return snapshot;
    }
    return nullptr;
}
std::shared_ptr<const LiveFog> LiveSession::fog_at(const std::uint64_t tick) const { return impl_->fog_at(tick); }
LiveEvents LiveSession::events_after(const std::uint64_t after, const std::uint64_t through) const {
    return impl_->events_after(after, through);
}
std::uint64_t LiveSession::completed_tick() const { return impl_->completed_tick(); }
std::vector<LiveTickCost> LiveSession::tick_costs_after(const std::uint64_t after) const {
    return impl_->tick_costs_after(after);
}
std::optional<core::Diagnostic> LiveSession::failure() const { return impl_->failure(); }
std::vector<core::Diagnostic> LiveSession::rejected_orders() const { return impl_->rejected_orders(); }
std::size_t LiveSession::worker_count() const noexcept { return impl_->worker_count(); }
core::perf_diag::SimFeed& LiveSession::perf_feed() noexcept { return impl_->perf_feed(); }
std::uint64_t LiveSession::next_sequence(const tactical::PlayerId player) const { return impl_->next_sequence(player); }
void LiveSession::request_save(SaveSink sink) { impl_->request_save(std::move(sink)); }
std::optional<std::vector<sim::tactical::DebugUseRecord>> LiveSession::debug_use_records(const std::uint64_t from_ordinal) const {
    return impl_->debug_use_records(from_ordinal);
}
diagnostics::MemoryCapacity LiveSession::memory_capacity() const { return impl_->memory_capacity(); }
LiveScriptReport LiveSession::script_report() const { return impl_->script_report(); }
std::vector<LiveSubObjectHideRequest> LiveSession::take_sub_object_hide_requests() { return impl_->take_sub_object_hide_requests(); }
std::vector<LiveStoryRequest> LiveSession::take_story_requests() { return impl_->take_story_requests(); }

std::vector<LiveStoryPresentationRequest> LiveSession::take_story_presentation_requests() { return impl_->take_story_presentation_requests(); }
std::vector<LivePresentationCall> LiveSession::take_presentation_calls() { return impl_->take_presentation_calls(); }
std::vector<LivePresentationCall> LiveSession::take_audio_calls() { return impl_->take_audio_calls(); }
void LiveSession::stop() { impl_->stop(); }
std::vector<std::string> LiveSession::tick_hashes() const { return impl_->tick_hashes(); }
void LiveSession::require_tick_hashes() { impl_->require_tick_hashes(); }
tactical::TacticalReplay LiveSession::record() const { return impl_->record(); }

tactical::TacticalReplay LiveSession::failure_record() const { return impl_->failure_record(); }

} // namespace eawr::platform
