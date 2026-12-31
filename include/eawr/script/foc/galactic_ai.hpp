#pragma once

#include <cstdlib>

// WGA-01..05, GFD-A01..08: the retained manager consumes copied campaign
// inputs; queries never advance it. Action admission and world progress have
// separate boundaries. Missing capabilities fail explicitly.
#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/authoritative/galactic_bridge.hpp"
#include "eawr/script/foc/galactic_ai_write_probe.hpp"
#include "eawr/sim/galactic/ai_funding.hpp"
#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/production.hpp"

#include <algorithm>
#include <array>
#include <exception>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::script::foc::galactic_ai {
namespace gc = sim::galactic;
// Process-local diagnostic sink; never read by a decision or included in native state.
using PerceptionFailureObserver = void(*)(std::string_view, gc::PlayerId, gc::PlanetId, std::span<const std::string>);
void observe_perception_failures(PerceptionFailureObserver) noexcept;

// Native encoders preserve Number.repr as an unsigned 64-bit binary64
// interchange word, little endian, without host floating-point conversion.
using Number = numeric::LuaNumber;
enum class Mode : std::uint8_t { none, galactic, space, land };
enum class Service : std::uint8_t { perception, goals, planning, execution, learning, templates };
inline constexpr std::size_t service_count = 6;
// GFC-A01..06: deterministic session configuration, in synchronization frames.
using ServicePeriods = std::array<std::uint64_t, service_count>;
inline constexpr ServicePeriods retail_service_periods{300, 1, 3, 3, 300, 1};
struct Clocks {
    std::uint64_t synchronization{};
    std::uint64_t mode{};
    bool operator==(const Clocks&) const = default;
};
// Async AI schedule. The AI processes `batch_ticks` (K) virtual ticks per snapshot and
// the slice of virtual tick j is applied at the end of tick snapshot + apply_delay (D) + j - 1. K=1, D=0 is the in-barrier
// ordering of today and is the test-only synchronous reference; the standard schedule becomes the only production behaviour
// with the batch driver. Constants of the build, never a user setting.
struct AsyncSchedule {
    std::uint32_t batch_ticks{1};
    std::uint32_t apply_delay{0};
    // Async step 3b: the world adopts a window's output (its batch and publication) at the AI tick s + adopt_delay (H).
    // 0 adopts it as the window ends (the production value); a test schedule sets 1 to save and resume between the window's finish
    // and its adoption. At most min(batch_ticks, apply_delay): adopted before the next window starts and before its first apply.
    std::uint32_t adopt_delay{0};
    // Async step 3 exit (the M2 gate): test schedule "late inline". The window is cut at s (inbox, snapshot, pending slices, identities)
    // but its body runs at the AI tick s + K - 1, from that cut alone; the output is adopted at s + K. Needs adopt_delay == K. The
    // production schedule since async step 4 (lane_async_schedule below); never saved: a save, a battle entry or any read of the AI
    // state finishes the body first (the body is a function of its cut), so a saved byte never depends on when the body ran.
    bool late_inline{false};
    bool operator==(const AsyncSchedule&) const = default;
};
inline constexpr AsyncSchedule synchronous_reference_schedule{1, 0};
inline constexpr AsyncSchedule standard_async_schedule{15, 30};
// Async step 4 (the lane thread): the window is cut at s, its body runs from that cut alone at s + K - 1 (on the lane thread when one is
// on, else on the main thread with the same results) and the world adopts its output at s + K; its slices still apply from s + D.
inline constexpr AsyncSchedule lane_async_schedule{15, 30, 15, true};
// Clocks of virtual tick j (1..K) of a batch whose snapshot is at `snapshot`; j = 1 is the snapshot tick itself.
[[nodiscard]] constexpr Clocks virtual_clocks(const Clocks& snapshot, std::uint32_t j) noexcept {
    return Clocks{snapshot.synchronization + (j - 1U), snapshot.mode + (j - 1U)};
}
// The tick whose tail applies the slice of virtual tick j of a batch with the given snapshot tick.
[[nodiscard]] constexpr std::uint64_t apply_tick(const AsyncSchedule& schedule, std::uint64_t snapshot_tick, std::uint32_t j) noexcept {
    return snapshot_tick + schedule.apply_delay + (j - 1U);
}
// Snapshot phase (ticks) of the stream of the player at `rank` among `count` AI players: streams spread over the K ticks.
[[nodiscard]] constexpr std::uint64_t stream_phase(const AsyncSchedule& schedule, std::size_t rank, std::size_t count) noexcept {
    return count == 0 ? 0 : (static_cast<std::uint64_t>(rank) * schedule.batch_ticks) / count;
}
struct Admission {
    Mode active_mode{Mode::galactic};
    bool processing{true};
    bool auto_resolve{};
    bool operator==(const Admission&) const = default;
};
struct TargetInput {
    gc::PlanetId planet{};
    gc::PlayerId owner{};
    sim::math::Vec3 position{};
    std::map<std::string, Number, std::less<>> tokens;
};
struct ProducerInput {
    sim::EntityId producer{};
    gc::PlanetId planet{};
    gc::PlayerId player{};
    gc::TypeId type{};
    gc::ProductionDomain domain{};
    gc::ProductionAdmission admission{gc::ProductionAdmission::unavailable};
    sim::math::Fixed cost{}, build_seconds{}, queue_seconds{}, travel_seconds{};
    std::uint32_t base_level{}, required_level{}, logical_fps{30};
    bool reachable{};
    Number distance{}, hyperspace_speed{}, faction_speed_factor{}, technology_weight{};
};
// Completed views share the large producer domain. Any fixture/producer write
// detaches first, so a retained earlier view remains immutable.
class ProducerInputs {
public:
    using Rows = std::vector<ProducerInput>;
    using Query = std::function<core::Result<Rows>(gc::PlayerId, gc::PlanetId, std::span<const gc::TypeId>, bool)>;
    ProducerInputs() : rows_(std::make_shared<std::vector<ProducerInput>>()) {}
    ProducerInputs(std::initializer_list<ProducerInput> rows)
        : rows_(std::make_shared<std::vector<ProducerInput>>(rows)) {}
    ProducerInputs& operator=(std::initializer_list<ProducerInput> rows) {
        lazy_.reset(); rows_ = std::make_shared<std::vector<ProducerInput>>(rows); return *this;
    }
    [[nodiscard]] auto begin() const { return readable().cbegin(); }
    [[nodiscard]] auto end() const { return readable().cend(); }
    [[nodiscard]] auto begin() { return writable().begin(); }
    [[nodiscard]] auto end() { return writable().end(); }
    [[nodiscard]] const ProducerInput* data() const { return readable().data(); }
    [[nodiscard]] std::size_t size() const { return readable().size(); }
    [[nodiscard]] bool empty() const { return readable().empty(); }
    [[nodiscard]] const ProducerInput& front() const { return readable().front(); }
    [[nodiscard]] ProducerInput& front() { return writable().front(); }
    [[nodiscard]] const ProducerInput& operator[](std::size_t index) const { return readable()[index]; }
    [[nodiscard]] ProducerInput& operator[](std::size_t index) { return writable()[index]; }
    void reserve(std::size_t size) { writable().reserve(size); }
    void push_back(ProducerInput row) { writable().push_back(std::move(row)); }
    void clear() { lazy_.reset(); rows_ = std::make_shared<Rows>(); }
    operator std::span<const ProducerInput>() const { return readable(); }
    void set_query(Query query) { rows_.reset(); lazy_ = std::make_shared<Lazy>(std::move(query)); }
    [[nodiscard]] core::Result<Rows> read(gc::PlayerId player, gc::PlanetId planet = 0,
        std::span<const gc::TypeId> types = {}, bool first_allowed = false) const {
        if (lazy_) return lazy_->query(player, planet, types, first_allowed);
        Rows result;
        for (const auto& row : readable()) {
            if ((player && row.player != player) || (planet && row.planet != planet)
                || (!types.empty() && std::find(types.begin(), types.end(), row.type) == types.end())) continue;
            if (first_allowed && row.admission != gc::ProductionAdmission::allowed) continue;
            result.push_back(row);
            if (first_allowed) break;
        }
        return core::Result<Rows>::success(std::move(result));
    }
private:
    struct Lazy {
        explicit Lazy(Query value) : query(std::move(value)) {}
        Query query;
        mutable std::once_flag materialize;
        mutable Rows rows;
    };
    const Rows& readable() const {
        if (rows_) return *rows_;
        std::call_once(lazy_->materialize, [&] {
            auto result = lazy_->query(0, 0, {}, false);
            if (!result) throw std::runtime_error(result.error().message);
            lazy_->rows = std::move(result).value();
        });
        return lazy_->rows;
    }
    std::vector<ProducerInput>& writable() {
        if (lazy_) { rows_ = std::make_shared<Rows>(readable()); lazy_.reset(); }
        if (rows_.use_count() != 1) rows_ = std::make_shared<std::vector<ProducerInput>>(*rows_);
        return *rows_;
    }
    std::shared_ptr<std::vector<ProducerInput>> rows_;
    std::shared_ptr<Lazy> lazy_;
};
struct WorldInput {
    Clocks clocks;
    std::vector<TargetInput> targets; // canonical planet order
    ProducerInputs producers; // canonical player/planet/domain/type order
    std::map<gc::PlayerId, sim::math::Fixed> credits;
};
struct QueryContext {
    gc::PlayerId self{};
    std::optional<gc::PlayerId> enemy, human;
    std::optional<gc::PlanetId> target, source;
    Mode manager{Mode::galactic};
};
class Queries {
public:
    virtual ~Queries() = default;
    [[nodiscard]] virtual std::shared_ptr<const WorldInput> copy_world() const = 0;
    [[nodiscard]] virtual core::Result<Number> equation(std::string_view, const QueryContext&) const = 0;
    [[nodiscard]] virtual std::optional<gc::PlanetId> containing_planet(sim::EntityId) const = 0;
};
enum class ActionKind : std::uint8_t { produce, move, invade, raid, land, launch, regroup, magic, give_money };
enum class MovementReach : std::uint8_t {
    friendly_only, friendly_ignore_threat, enemy_destination, enemy_undefended, single_hop_disconnected, any
};
struct ActionRequest {
    ActionKind kind{};
    gc::PlayerId player{};
    std::uint64_t plan{}, taskforce{}, block{};
    sim::EntityId object{};
    gc::PlanetId target{};
    gc::TypeId type{};
    Number amount{};
    MovementReach reach{MovementReach::friendly_only};
    std::vector<sim::EntityId> members; // retained TaskForce joining order
};
struct ActionReceipt {
    bool admitted{};
    std::uint64_t request{};
    // Admission does not imply completion or a coroutine resume (GFD-A05/07).
};
class Actions {
public:
    virtual ~Actions() = default;
    [[nodiscard]] virtual bool supports(ActionKind) const noexcept = 0;
    [[nodiscard]] virtual core::Result<ActionReceipt> admit(const ActionRequest&) = 0;
};
enum class NoticeKind : std::uint8_t { fiscal, windfall, marked, billed, cancelled, completed, battle_enter, battle_release, battle_return };
struct FundingNotice {
    authoritative::EventKey key;
    NoticeKind kind{};
    gc::PlayerId player{};
    gc::funding::GoalId goal{};
    sim::math::Fixed amount{}, actual_credits{}, interval_seconds{};
};
struct FundingTransaction {
    gc::PlayerId player{};
    gc::funding::GoalRequest request;
    bool activation{};
};
template<class T> struct Setting {
    T value{};
    int priority{};
    bool operator==(const Setting&) const = default;
};
struct TemplatePolicy {
    std::map<std::string, Setting<std::string>, std::less<>> equations;
    std::map<std::string, Setting<Number>, std::less<>> allowances;
    std::map<std::string, Setting<bool>, std::less<>> goal_categories, goal_types;
    std::map<std::string, Setting<bool>, std::less<>> plan_categories, plan_types, plan_names;
    bool operator==(const TemplatePolicy&) const = default;
};
class Funding {
public:
    virtual ~Funding() = default;
    [[nodiscard]] virtual core::Result<void> notify(const FundingNotice&) = 0;
    [[nodiscard]] virtual core::Result<bool> feasible(const FundingTransaction&) const = 0;
    [[nodiscard]] virtual core::Result<void> reserve(const FundingTransaction&) = 0;
    [[nodiscard]] virtual std::shared_ptr<const gc::funding::Ledger> ledger(gc::PlayerId) const = 0;
};
// F owns the whole-game container and fixup order. Each lane contributes a
// versioned component at the same completed boundary; no legacy reader.
// Component encoders use little-endian integer/raw Fixed/Number words, explicit
// length framing and canonical map-key order. Include the component domain and
// version in its bytes. Hashes are lowercase, 64-hex-digit SHA-256 digests of
// those canonical bytes; the whole-game owner composes them with Lua/world state.
// 2: the galactic-async component (batch phase and the slices decided but not applied yet).
inline constexpr std::uint32_t native_state_version = 2;
struct NativeState {
    std::uint32_t version{native_state_version};
    std::map<std::string, std::vector<std::uint8_t>, std::less<>> components;
};
class StateContributor {
public:
    virtual ~StateContributor() = default;
    [[nodiscard]] virtual core::Result<NativeState> capture() const = 0;
    [[nodiscard]] virtual core::Result<void> restore(const NativeState&) = 0;
    // #8952: a restore may drop retained state the world no longer holds (noted to the player, EAWR-LOAD-1241). The components it
    // changed, by name, with the bytes a capture right after that restore holds: the saved bytes with exactly that drop applied.
    // The whole-game integrity check compares the recaptured section against them. Empty when the restore changed nothing.
    [[nodiscard]] virtual std::map<std::string, std::vector<std::uint8_t>> restored_components() const { return {}; }
    [[nodiscard]] virtual core::Result<std::string> state_hash() const = 0;
    // The opt-in per-tick correctness trace (EAWR_GALACTIC_NATIVE_ORACLE) captures the full AI state. Async AI step 2c-3: on the async
    // schedule that read belongs to the ticks where the AI ran (its windows), so the lifecycle owner says whether `completed_tick` is one.
    // Every other contributor, and the synchronous reference schedule, capture on every tick.
    [[nodiscard]] virtual bool oracle_capture_due(std::uint64_t completed_tick) const noexcept { static_cast<void>(completed_tick); return true; }
    // Cheap per-tick composition. Unqualified contributors retain the full path.
    [[nodiscard]] virtual core::Result<std::string> sync_hash() const { return state_hash(); }
    // Empty opts an external contributor into canonical payload fingerprinting.
    // Native owners maintain record sums at their write boundaries. The cold
    // option reconstructs those sums independently for the per-tick oracle.
    [[nodiscard]] virtual core::Result<std::string> record_sync_hash(bool cold = false) const {
        static_cast<void>(cold); return core::Result<std::string>::success({});
    }
    // A conservative canonical payload size. Crossing the estimate triggers
    // exact capture validation; it never narrows the archive's accepted limit.
    [[nodiscard]] virtual std::size_t record_byte_upper_bound() const noexcept { return 0; }
    [[nodiscard]] core::Result<void> verify_record_sync_hash() const {
        bool verify{};
#ifndef NDEBUG
        verify = true;
#elif defined(_MSC_VER)
        char* option{}; std::size_t length{};
        if (_dupenv_s(&option, &length, "EAWR_VERIFY_GALACTIC_HASH") == 0 && option) verify = std::string_view(option) == "1";
        std::free(option);
#else
        const auto* option = std::getenv("EAWR_VERIFY_GALACTIC_HASH"); verify = option && std::string_view(option) == "1";
#endif
        if (!verify) return core::Result<void>::success();
        auto warm = record_sync_hash(); if (!warm) return core::Result<void>::failure(warm.error());
        if (warm.value().empty()) return core::Result<void>::success();
        auto cold = record_sync_hash(true); if (!cold) return core::Result<void>::failure(cold.error());
        if (warm.value() == cold.value()) return core::Result<void>::success();
        core::Diagnostic error; error.code = "EAWR-GCAI-STATE-0001"; error.message = "native record sum differs from independent cold reconstruction";
        return core::Result<void>::failure(std::move(error));
    }
    // Absent means external/untracked writes: the compositor must recapture.
    // Epochs are process-local work metadata, excluded from saves and hashes.
    [[nodiscard]] virtual std::optional<std::uint64_t> state_revision() const noexcept { return {}; }
};
class TrackedStateContributor : public StateContributor {
public:
    [[nodiscard]] std::optional<std::uint64_t> state_revision() const noexcept override { return revision_; }
    void mark_state_changed() const noexcept {
        if (write_probe_) write_probe_->note(GalacticAiWriteProbe::Writer::tracked);
        if (++revision_ == 0) std::terminate();
    }
    // Observer only: counts writes outside the async window body (the step 2 exit counter).
    void bind_write_probe(std::shared_ptr<GalacticAiWriteProbe> probe) noexcept { write_probe_ = std::move(probe); }
private:
    mutable std::uint64_t revision_{1};
    std::shared_ptr<GalacticAiWriteProbe> write_probe_;
};
struct ServiceInput {
    gc::PlayerId player{};
    Service service{};
    Clocks clocks;
    std::shared_ptr<const WorldInput> world;
    std::shared_ptr<const TemplatePolicy> policy;
};
enum class PolicyWrite : std::uint8_t { initial, reversal, ordinary };
class Services {
public:
    virtual ~Services() = default;
    // Initialization installs template policy before initializing the ledger.
    [[nodiscard]] virtual core::Result<void> initialize(gc::PlayerId) = 0;
    // WGA-103/104: every departure clears category equations once, even if
    // surviving replay reproduces identical policy. The retained funding
    // consumer resets equation priorities and marks equations changed.
    [[nodiscard]] virtual core::Result<void> clear_equations(gc::PlayerId) = 0;
    // WGA-68: deliver the authored funding setters on immediate activation,
    // including equal values/priorities and rejected lower-priority writes.
    // Only equations/allowances are populated; selected context evaluation
    // belongs to the retained funding adapter. Switch-only activation omits it.
    [[nodiscard]] virtual core::Result<void> apply_funding_writes(gc::PlayerId, const TemplatePolicy&) = 0;
    // Initial/reversal policy supplies all final funding rows; ordinary policy
    // updates supply native goal/plan gates after the explicit setter writes.
    [[nodiscard]] virtual core::Result<void> apply_policy(gc::PlayerId, const TemplatePolicy&, PolicyWrite) = 0;
    [[nodiscard]] virtual core::Result<void> run(const ServiceInput&, authoritative::ScriptScheduler&) = 0;
    [[nodiscard]] virtual core::Result<void> finish_barrier(authoritative::ScriptScheduler&) { return core::Result<void>::success(); }
    [[nodiscard]] virtual core::Result<void> after_service(authoritative::ServiceReport&) { return core::Result<void>::success(); }
};
struct Capabilities {
    std::shared_ptr<const Queries> queries;
    std::shared_ptr<Actions> actions;
    std::shared_ptr<Funding> funding;
    std::shared_ptr<Services> services;
    std::shared_ptr<StateContributor> state;
    // Ordered barrier preparation refreshes the provider before copying rows.
    std::function<core::Result<void>(const sim::PartitionExecutor&, const gc::GalacticSession&, const gc::GalacticTick&)> prepare;
    // Explicit plan/freestore budget for the owner-thread native action set.
    // Reconstruct this runtime provider before attaching/resuming Lua instances.
    std::shared_ptr<authoritative::ImmediateEffectHost> immediate_effects;
    std::size_t immediate_instance_limit{};
    std::set<gc::PlayerId> human_profiles{}; // assigned AI type, no computer service row
};

struct PlayerSelection {
    gc::PlayerId player{};
    std::string player_type, difficulty{"NORMAL"};
    std::optional<gc::PlayerId> enemy, human;
    bool operator==(const PlayerSelection&) const = default;
};
struct PlanInput {
    std::string name;
    std::vector<std::string> goals;
};
struct LifecycleSetup {
    std::vector<PlayerSelection> players;
    std::map<std::string, std::string, std::less<>> xml;
    std::map<std::string, gc::funding::CategoryId, std::less<>> categories;
    std::function<std::optional<Number>(std::string_view, std::string_view)> converters;
    // Empty selects required_xml(); explicit closure is useful for mod/fixture hosts.
    std::vector<std::string> xml_paths;
    std::vector<PlanInput> plans; // definitions loaded by the shared plan host
    ServicePeriods service_periods{retail_service_periods};
    AsyncSchedule schedule{synchronous_reference_schedule}; // not part of the configuration digest; the saved outbox records it and a restore refuses a different schedule
};
struct PlayerLifecycle {
    PlayerSelection selected;
    bool initialized{};
    std::array<std::uint64_t, service_count> deadlines{};
    std::vector<bool> active_templates;
    std::vector<std::size_t> activation_order;
    std::size_t template_cursor{};
    TemplatePolicy policy;
    bool operator==(const PlayerLifecycle&) const = default;
};
enum class NativeProviderFault : std::uint8_t { result = 1, deterministic_exception = 2 };
struct LifecycleState {
    std::uint32_t version{3}; // 3: deadlines and clocks are virtual-time values of the batch driver (2 is refused)
    Clocks clocks;
    Admission admission;
    std::vector<PlayerLifecycle> players; // ascending player identity
    ServicePeriods service_periods{retail_service_periods};
    std::map<gc::PlayerId, NativeProviderFault> retired_providers; // optional compatible native tail, sorted owner identity
    // WGA-496: players whose fresh free store's starting units have not yet been through its added hook (false) or whose starting
    // batch is submitted but not yet run (true); their perception has no value meanwhile. Optional compatible tail, sorted owner.
    std::map<gc::PlayerId, bool> startup_windows;
    // WGS-P10: players whose faction the AI does not control now (a human took it over); the AI does nothing for them. Optional
    // compatible tail, ascending owner.
    std::set<gc::PlayerId> stood_down;
    bool operator==(const LifecycleState&) const = default;
};
// Process-local work counters for the immutable per-player policy snapshots that
// service inputs share. Never saved or hashed.
struct PolicySnapshotStats {
    std::uint64_t builds{}, reuses{};
    bool operator==(const PolicySnapshotStats&) const = default;
};
struct ServiceTrace {
    gc::PlayerId player{};
    Service service{};
    Clocks clocks;
    bool operator==(const ServiceTrace&) const = default;
};

[[nodiscard]] std::vector<std::string> required_xml();
// The mounted files beyond the stock-named closure that load with it (parse and convert); the rest are
// named in `skipped` with the reason, as the debug build's per-file loader would report them.
[[nodiscard]] std::vector<std::string> loadable_extra_xml(const LifecycleSetup&, const std::vector<std::string>& extras,
                                                          std::vector<std::string>& skipped);
// WGA-01..05/09, GFSA-02/03. Bounded player/template coordination remains ordered;
// providers partition their immutable per-planet/producer preparation separately.
inline constexpr std::string_view lifecycle_component = "galactic-ai-lifecycle";
// Reads the lifecycle row of a saved native state without the configuration-digest check a restore makes (a read-only report
// of a save, e.g. which providers it holds retired). Fails on a missing or malformed lifecycle component.
[[nodiscard]] core::Result<LifecycleState> inspect_lifecycle_native_state(const NativeState&);
class Manager final : public authoritative::GalacticScriptEngine, public TrackedStateContributor {
public:
    class PhaseSavepoint {
    public:
        struct Work { std::size_t player_copies{}, trace_intents{}; };
        ~PhaseSavepoint();
        PhaseSavepoint(const PhaseSavepoint&) = delete;
        PhaseSavepoint& operator=(const PhaseSavepoint&) = delete;
        [[nodiscard]] Work work() const noexcept;
        [[nodiscard]] core::Result<void> commit();
        [[nodiscard]] core::Result<void> rollback();
    private:
        struct Saved;
        explicit PhaseSavepoint(std::unique_ptr<Saved>);
        std::unique_ptr<Saved> saved_;
        friend class Manager;
    };
    // Bounded serial coordination slices, copied only on their first write.
    // Manager must outlive the token; native service owners enlist separately.
    [[nodiscard]] core::Result<std::unique_ptr<PhaseSavepoint>> begin_phase();
    [[nodiscard]] static core::Result<std::shared_ptr<Manager>> create(LifecycleSetup, Capabilities);
    ~Manager() override;
    [[nodiscard]] core::Result<void> service(Clocks, Admission, authoritative::ScriptScheduler&);
    // One frozen world copy at `snapshot`, serviced for admissions.size() virtual ticks (clocks virtual_clocks(snapshot, j)).
    // service() is the one-tick window.
    // first_virtual_tick: the batch position (1-based) of the first admission; the batch driver services one tick at a time.
    [[nodiscard]] core::Result<void> service_window(Clocks snapshot, std::span<const Admission> admissions, authoritative::ScriptScheduler&,
        std::uint32_t first_virtual_tick = 1);
    // Batch driver: the virtual tick (1-based) before_service serves next.
    void set_virtual_tick(std::uint32_t) noexcept;
    // The mode (frame) clock of the current virtual tick over the snapshot's `real_mode`: real + (j - 1), but never behind
    // the lifecycle's last served frame (a paused galaxy keeps its frame while the AI keeps serving batches).
    [[nodiscard]] std::uint64_t virtual_mode(std::uint64_t real_mode) const noexcept;
    [[nodiscard]] AsyncSchedule schedule() const noexcept;
    [[nodiscard]] core::Result<authoritative::ServiceOptions> before_service(
        const sim::PartitionExecutor&, const gc::GalacticSession&, const gc::GalacticTick&, authoritative::ScriptScheduler&) override;
    // Async step 3 (a): the AI window body's form. The galactic frame is the window input's; the session is not read (and the
    // capabilities' prepare hook, which takes the session, is not called: the galactic runtime prepares its own inputs).
    [[nodiscard]] core::Result<authoritative::ServiceOptions> before_window_service(
        const sim::PartitionExecutor&, std::uint64_t galactic_frame, const gc::GalacticTick&, authoritative::ScriptScheduler&);
    [[nodiscard]] bool admits_service(const gc::GalacticTick&) const noexcept override;
    [[nodiscard]] bool perception_due(std::uint64_t synchronization) const noexcept;
    // True when this barrier will run `service` for `player`: the player is initialized, processing is admitted
    // in galactic mode and the service deadline has passed (the same test service() applies).
    [[nodiscard]] bool service_due(gc::PlayerId player, Service service, std::uint64_t synchronization) const noexcept;
    // WGA-496: the player has an AI here that has not initialized yet (its first service does it, one player after another), so an
    // evaluator script asking for its perception gets no value. The count tells when any answer of that kind can change.
    [[nodiscard]] bool ai_pending(gc::PlayerId) const noexcept;
    [[nodiscard]] std::size_t ai_pending_count() const noexcept;
    [[nodiscard]] ServicePeriods service_periods() const noexcept;
    [[nodiscard]] core::Result<void> after_service(authoritative::ServiceReport&) override;
    void set_admission(Admission) noexcept;
    // The lifecycle's current admission (default {galactic, processing, no auto-resolve}). Nothing in a production run sets another one
    // (set_admission is used by tests only; pause, battle and held ticks reach the AI through the world's tick), which the async runtime counts.
    [[nodiscard]] Admission admission() const noexcept;
    [[nodiscard]] LifecycleState lifecycle() const;
    [[nodiscard]] bool provider_retired(gc::PlayerId) const noexcept;
    // WGS-P10: the faction's controller is not the AI (a human took it over). Unlike a retirement this ends when the last human leaves.
    [[nodiscard]] bool player_stood_down(gc::PlayerId) const noexcept;
    // Whether the AI serves this player at all: neither retired nor stood down.
    [[nodiscard]] bool player_served(gc::PlayerId) const noexcept;
    // Only between windows, never while serving or in a phase. Refuses a player the manager does not run.
    [[nodiscard]] core::Result<void> set_stood_down(gc::PlayerId, bool);
    [[nodiscard]] std::optional<gc::PlayerId> faulted_provider() const noexcept;
    [[nodiscard]] bool provider_threw() const noexcept;
    [[nodiscard]] core::Result<void> retire_provider(gc::PlayerId, NativeProviderFault);
    // WGA-496 free-store startup window: opened at a fresh free-store attach, marked delivered with the free store's first service
    // batch (the starting units' added hooks), closed once the scripts have run that batch. Saved with the lifecycle.
    [[nodiscard]] bool startup_window_open(gc::PlayerId) const noexcept;
    void open_startup_window(gc::PlayerId);
    void deliver_startup_window(gc::PlayerId);
    void close_delivered_startup_windows();
    // #6917 (the control-switch reward): the player's current AI player type, upper case; empty for a player the manager does not run.
    [[nodiscard]] std::string player_type(gc::PlayerId) const;
    // Whether the loaded data defines this AI player type (any case) with every galactic template it names.
    [[nodiscard]] bool knows_player_type(std::string_view) const;
    // Replaces one player's AI with a fresh instance of `type` (the same level): the lifecycle row restarts (uninitialized, deadlines,
    // templates, policy), so the next service initializes it like a new manager. Only between windows, never while serving or in a phase.
    // Refuses an unknown type or player and leaves the row unchanged.
    [[nodiscard]] core::Result<void> replace_player_type(gc::PlayerId, std::string_view type);
    [[nodiscard]] std::vector<core::LoadNote> retirement_notes() const;
    [[nodiscard]] core::Result<void> restore_lifecycle(const LifecycleState&);
    [[nodiscard]] core::Result<std::string> lifecycle_hash() const;
    [[nodiscard]] core::Result<NativeState> capture() const override;
    [[nodiscard]] core::Result<std::string> record_sync_hash(bool cold = false) const override;
    [[nodiscard]] std::size_t record_byte_upper_bound() const noexcept override;
    [[nodiscard]] core::Result<void> restore(const NativeState&) override;
    [[nodiscard]] core::Result<std::string> state_hash() const override;
    [[nodiscard]] bool oracle_capture_due(std::uint64_t completed_tick) const noexcept override;
    [[nodiscard]] const std::vector<ServiceTrace>& trace() const noexcept;
    [[nodiscard]] std::uint64_t trace_dropped() const noexcept;
    [[nodiscard]] PolicySnapshotStats policy_snapshot_stats() const noexcept;
    [[nodiscard]] std::string_view freestore(gc::PlayerId) const noexcept;
    [[nodiscard]] std::vector<std::pair<std::string, std::string>> goal_functions(gc::PlayerId) const;
    [[nodiscard]] bool goal_enabled(gc::PlayerId, std::string_view category, std::string_view type) const;
    [[nodiscard]] bool plan_enabled(gc::PlayerId, std::string_view category, std::string_view type, std::string_view name) const;
private:
    struct Impl;
    explicit Manager(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
} // namespace eawr::script::foc::galactic_ai
