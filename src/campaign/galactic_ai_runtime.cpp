#include "galactic_ai_runtime.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/script/program_identity.hpp"
#include "eawr/vfs/vfs.hpp"
#include "galactic_ai_usability.hpp"
#include "galactic_ai_lane_inbox.hpp"
#include "campaign_battle_globals.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/campaign/mp_lobby_catalog.hpp"
#include "../script/foc/ai_script_evaluators.hpp"
#include "../script/foc/discrete_distribution.hpp"
#include "eawr/sim/replay.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/campaign/story_gui_request.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/ui/command_bar.hpp"
#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/gc_ai_stats.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/core/host_probe.hpp"
#include "../script/foc/galactic_ai.hpp"
#include "../script/foc/galactic_ai_intent_commit.hpp"
#include "../script/foc/galactic_ai_intent_refusal.hpp"
#include "../script/foc/galactic_ai_outbox.hpp"
#include "../script/foc/galactic_ai_outbox_state.hpp"
#include "eawr/script/foc/galactic_ai_pass.hpp"
#include "../script/foc/tactical_ai_internal.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/ai_selection_content.hpp"
#include "eawr/campaign/ai_perception_content.hpp"
#include "galactic_object_perception.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/sync_digest.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/script/foc/galactic_ai_lane_role.hpp"

#include <atomic>
#include <condition_variable>
#include <future>
#include <cstdlib>
#include <string>
#include <mutex>
#include <thread>
#include <functional>
#include <set>
#include <algorithm>
#include <exception>
#include <iterator>
#include <utility>
#include <map>
#include <cstring>
#include <chrono>
#include <new>
#include <optional>
#include <span>
#include <system_error>
#include <variant>

namespace eawr::campaign {
namespace ga = script::foc::galactic_ai;
namespace ai = script::foc::ai;
namespace auth = script::authoritative;
namespace foc = script::foc;
namespace {
template<class T> core::Result<T> absent(std::string name) {
    core::Diagnostic error; error.code = "EAWR-GCAI-RUNTIME-0001";
    error.message = "galactic AI provider absent: " + std::move(name);
    return core::Result<T>::failure(std::move(error));
}
using foc::LaneRole;
// Async step 4: where the lane thread's own worker pool comes from (the platform registers it; the campaign layer has no pool of its own).
GalacticAiLaneExecutorFactory& lane_executor_factory() { static GalacticAiLaneExecutorFactory factory; return factory; }
// Preparations may run beside one another (one ahead of Start): registration and reads of the factory are serialized.
std::mutex& lane_executor_factory_mutex() { static std::mutex mutex; return mutex; }
std::function<bool()>& lane_start_test_hook() { static std::function<bool()> hook; return hook; }
// EAWR_GCAI_LANE=off (or 0) keeps the window bodies on the main thread (same schedule, same results); anything else leaves the lane thread on.
bool lane_thread_requested() {
    const std::string text = foc::galactic_ai_lane_setting();
    return !(text == "off" || text == "0" || text == "false" || text == "no");
}
// Async step 4: the lane's worker pool runs the window body's partitions on its own threads. Those threads are lane threads too: every
// partition runs marked as the lane, so a LaneRole field resolves to the lane's copy there (not the sim's: a worker that read the sim's
// copy would reach the live session while the sim steps it).
class LaneExecutor final : public sim::PartitionExecutor {
public:
    explicit LaneExecutor(std::shared_ptr<const sim::PartitionExecutor> inner) : inner_(std::move(inner)) {}
    [[nodiscard]] std::size_t worker_count() const noexcept override { return inner_->worker_count(); }
    [[nodiscard]] core::Result<void> execute(std::size_t count, const std::function<void(std::size_t)>& partition) const override {
        return inner_->execute(count, marked(partition));
    }
    [[nodiscard]] core::Result<void> execute_phase(std::string_view phase, std::size_t count,
        const std::function<void(std::size_t)>& partition) const override {
        return inner_->execute_phase(phase, count, marked(partition));
    }
private:
    struct Mark {
        const bool lane_before{foc::galactic_ai_lane_thread}, ai_before{gc_profile::in_ai}, role_before{gc_profile::on_lane};
        Mark() noexcept { foc::galactic_ai_lane_thread = true; gc_profile::in_ai = true; gc_profile::on_lane = true; }
        ~Mark() { foc::galactic_ai_lane_thread = lane_before; gc_profile::in_ai = ai_before; gc_profile::on_lane = role_before; }
        Mark(const Mark&) = delete; Mark& operator=(const Mark&) = delete;
    };
    static std::function<void(std::size_t)> marked(const std::function<void(std::size_t)>& partition) {
        return [&partition](std::size_t index) { const Mark mark; partition(index); };
    }
    std::shared_ptr<const sim::PartitionExecutor> inner_;
};
// Async step 4: the one AI lane thread. It runs one job at a time (a window body) and marks itself as the lane for its whole life, so
// every LaneRole field resolves to the lane's copy on it.
class LaneThread {
public:
    LaneThread() = default;
    LaneThread(const LaneThread&) = delete;
    LaneThread& operator=(const LaneThread&) = delete;
    ~LaneThread() { stop(); }
    // False: the thread could not start (the runtime then keeps the body inline).
    [[nodiscard]] bool start() noexcept {
        try { if (lane_start_test_hook() && !lane_start_test_hook()()) return false; thread_ = std::thread([this] { loop(); }); return true; } catch (...) { return false; }
    }
    // One job at a time: the caller waits for the previous one (wait) before it submits the next.
    [[nodiscard]] bool submit(std::function<void()> job) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!thread_.joinable() || stopping_ || running_) return false;
            job_ = std::move(job); running_ = true;
        }
        wake_.notify_one();
        return true;
    }
    // Blocks until the submitted job has finished; true when it had to wait.
    bool wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!running_) return false;
        done_.wait(lock, [this] { return !running_; });
        return true;
    }
    void stop() noexcept {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_one();
        if (thread_.joinable()) thread_.join();
    }
private:
    void loop() {
        foc::galactic_ai_lane_thread = true;
        gc_profile::in_ai = true;
        gc_profile::on_lane = true; // the thread role of every scope that runs here (diagnostic label)
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [this] { return stopping_ || (running_ && job_); });
                if (!job_) return; // stopping with nothing to run
                job = std::move(job_); job_ = nullptr;
            }
            foc::galactic_ai_lane_running.store(true, std::memory_order_relaxed);
            try { job(); } catch (...) {}
            foc::galactic_ai_lane_running.store(false, std::memory_order_relaxed);
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                running_ = false;
            }
            done_.notify_all();
        }
    }
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::function<void()> job_;
    bool running_{}, stopping_{};
    std::thread thread_;
};
class MeasuredState final : public ga::StateContributor {
public:
    MeasuredState(std::shared_ptr<ComposedGalacticAiState> owner, std::shared_ptr<GalacticAiDigestWork> work)
        : owner_(std::move(owner)), work_(std::move(work)) {}
    core::Result<ga::NativeState> capture() const override { return owner_->capture(); }
    core::Result<void> restore(const ga::NativeState& state) override { return owner_->restore(state); }
    std::map<std::string, std::vector<std::uint8_t>> restored_components() const override { return owner_->restored_components(); }
    core::Result<std::string> state_hash() const override { return hash(false); }
    core::Result<std::string> sync_hash() const override { return hash(true); }
private:
    core::Result<std::string> hash(bool sync) const {
        const auto generations = sync ? owner_->sync_generations() : owner_->digest_generations();
        const auto sync_encodes = owner_->sync_encodes();
        const auto core_encodes = owner_->owner_encodes(); const auto external_encodes = owner_->external_encodes();
        const auto begin = std::chrono::steady_clock::now();
        auto result = sync ? owner_->sync_hash() : owner_->state_hash();
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - begin).count();
        work_->last_nanoseconds = static_cast<std::uint64_t>(elapsed); work_->nanoseconds += work_->last_nanoseconds;
        work_->maximum_nanoseconds = std::max(work_->maximum_nanoseconds, work_->last_nanoseconds); ++work_->requests;
        work_->last_changed = (sync ? owner_->sync_generations() : owner_->digest_generations()) != generations;
        work_->owner_encodes = owner_->owner_encodes(); work_->external_encodes = owner_->external_encodes();
        work_->last_encoded = core_encodes != work_->owner_encodes || external_encodes != work_->external_encodes;
        if (sync) {
            constexpr std::array<std::string_view, 6> names{"galactic-ai-lifecycle", "GALACTIC_PERCEPTION", "galactic-goals", "funding", "galactic-execution", "galactic-production"};
            auto counts = owner_->sync_encodes(); work_->last_encoded = counts != sync_encodes;
            for (std::size_t i = 0; i < names.size(); ++i) {
                const auto at = counts.find(std::string(names[i])); work_->owner_encodes[i] = at == counts.end() ? 0 : at->second;
                if (at != counts.end()) counts.erase(at);
            }
            work_->external_encodes = std::move(counts);
        }
        work_->includes_internal_oracle = owner_->full_verification_enabled();
        if (!result) return result;
        // Benchmark processes disable the compositor's internal oracle. The
        // observation adapter independently proves each requested digest after
        // stopping the clock, without changing production verification policy.
        auto captured = owner_->capture();
        if (!captured) return core::Result<std::string>::failure(captured.error());
        work_->native_bytes = 4 + std::string_view("eawr-galactic-ai-native").size() + 4 + 8;
        for (const auto& [name, bytes] : captured.value().components) work_->native_bytes += 12 + name.size() + bytes.size();
        auto full = sync ? owner_->record_sync_hash(true) : ga::native_state_hash(captured.value());
        if (!full) return full;
        if (full.value() != result.value()) return absent<std::string>("observed native digest differs from cold reconstruction");
        return result;
    }
private:
    std::shared_ptr<ComposedGalacticAiState> owner_;
    std::shared_ptr<GalacticAiDigestWork> work_;
};
// Async step 3 (a): the window's input. Outside an AI window it reads the live session as it stands. At the window cut (sim thread,
// after the due slices applied and before the inbox drain) it copies what the window body reads of the world: the galactic frame,
// the completed tick, the graph, the setup, the snapshot and the identity frontiers. Until the phase ends the body reads those
// copies, or, while the window's lane barrier is open on the reading thread, that barrier's own view (the world plus what the
// window decided so far, which is what the session itself returns then). The window's identity reservation advances the copied
// frontiers with the world's. With the observation oracle on, every read is compared with the live session's read.
class WindowInput final : public GalacticAiWorldReader, public ga::NativeActions::WorldReader {
public:
    using Session = ga::gc::GalacticSession;
    WindowInput(Session* const& live, const std::unique_ptr<Session::NativeActionBarrier>& barrier) noexcept : live_(live), barrier_(barrier) {}
    WindowInput(const WindowInput&) = delete;
    WindowInput& operator=(const WindowInput&) = delete;
    void open(const Session& session, bool verify, std::shared_ptr<const std::vector<sim::EntityId>> hero_scripts) {
        cut_.emplace(Cut{session.snapshot(), session.graph(), &session.setup(), session.completed_tick(), session.clock().galactic_frame,
            session.next_entity_id(), session.next_native_invasion_id(), session.clock().pause_depth, std::move(hero_scripts)});
        verify_ = verify;
    }
    void close() noexcept { cut_.reset(); parked_.reset(); }
    // Late inline: between a window's cut and its body the cut waits, and every read goes to the live session as it does outside a window.
    void park() noexcept { parked_ = std::move(cut_); }
    void unpark() noexcept { if (parked_) { cut_ = std::move(parked_); parked_.reset(); } }
    // Async step 4: the cut moves to the lane thread's own input; this one reads the live session again.
    void hand_cut_to(WindowInput& other) noexcept { other.cut_ = std::move(cut_); cut_.reset(); other.parked_.reset(); other.verify_ = verify_; }
    [[nodiscard]] bool is_open() const noexcept { return cut_.has_value(); }
    // The window reserved its identity blocks: the world's counters moved to these ends.
    void reserved(sim::EntityId next, std::uint64_t next_invasion) noexcept {
        if (cut_) { cut_->next_entity_id = next; cut_->next_invasion_id = next_invasion; }
    }
    [[nodiscard]] std::shared_ptr<const ga::gc::GalacticSnapshot> snapshot() const override {
        if (!cut_) { foc::galactic_ai_sim_trip(); return live_->snapshot(); }
        const auto* view = barrier_view();
        if (view) { reads_.fetch_add(1, std::memory_order_relaxed); return view->snapshot(); }
        return note(cut_->snapshot, [&] { return live_->snapshot(); });
    }
    [[nodiscard]] const ga::gc::PlanetGraph* graph() const override {
        return cut_ ? note(cut_->graph, [&] { return live_->graph(); }) : (foc::galactic_ai_sim_trip(), live_->graph());
    }
    [[nodiscard]] std::uint64_t completed_tick() const override {
        return cut_ ? note(cut_->completed_tick, [&] { return live_->completed_tick(); }) : (foc::galactic_ai_sim_trip(), live_->completed_tick());
    }
    [[nodiscard]] sim::EntityId next_entity_id() const override {
        if (!cut_) { foc::galactic_ai_sim_trip(); return live_->next_entity_id(); }
        const auto* view = barrier_view();
        if (view) { reads_.fetch_add(1, std::memory_order_relaxed); return view->next_entity_id(); }
        return note(cut_->next_entity_id, [&] { return live_->next_entity_id(); });
    }
    [[nodiscard]] std::uint64_t next_native_invasion_id() const {
        if (!cut_) { foc::galactic_ai_sim_trip(); return live_->next_native_invasion_id(); }
        const auto* view = barrier_view();
        if (view) { reads_.fetch_add(1, std::memory_order_relaxed); return view->next_native_invasion_id(); }
        return note(cut_->next_invasion_id, [&] { return live_->next_native_invasion_id(); });
    }
    [[nodiscard]] std::uint64_t galactic_frame() const {
        return cut_ ? note(cut_->galactic_frame, [&] { return live_->clock().galactic_frame; }) : (foc::galactic_ai_sim_trip(), live_->clock().galactic_frame);
    }
    // The campaign setup is immutable; its address is part of the cut.
    [[nodiscard]] const ga::gc::GalacticSetup& setup() const override {
        return cut_ ? *note(cut_->setup, [&] { return &live_->setup(); }) : (foc::galactic_ai_sim_trip(), live_->setup());
    }
    [[nodiscard]] std::uint64_t pause_depth() const override {
        return cut_ ? note(cut_->pause_depth, [&] { return static_cast<std::uint64_t>(live_->clock().pause_depth); })
                    : static_cast<std::uint64_t>(live_->clock().pause_depth);
    }
    // WGA-489: the free-store objects whose hero runs its own object script, as the window cut saw them; null outside a window.
    // Object scripts are serviced on the sim thread, so the lane never reads their scheduler.
    [[nodiscard]] std::shared_ptr<const std::vector<sim::EntityId>> hero_scripts() const { return cut_ ? cut_->hero_scripts : nullptr; }
    void drain(GalacticAiApplyTally& tally) noexcept {
        tally.window_input_reads += reads_.exchange(0, std::memory_order_relaxed);
        tally.window_input_mismatches += mismatches_.exchange(0, std::memory_order_relaxed);
    }
private:
    struct Cut {
        std::shared_ptr<const ga::gc::GalacticSnapshot> snapshot;
        const ga::gc::PlanetGraph* graph{};
        const ga::gc::GalacticSetup* setup{};
        std::uint64_t completed_tick{}, galactic_frame{};
        sim::EntityId next_entity_id{};
        std::uint64_t next_invasion_id{};
        std::uint64_t pause_depth{};
        std::shared_ptr<const std::vector<sim::EntityId>> hero_scripts;
    };
    [[nodiscard]] const Session::NativeActionShadow* barrier_view() const noexcept { return barrier_ ? barrier_->view() : nullptr; }
    template<class T, class Live> T note(T value, const Live& live) const {
        reads_.fetch_add(1, std::memory_order_relaxed);
        if (verify_ && !(value == live())) mismatches_.fetch_add(1, std::memory_order_relaxed);
        return value;
    }
    Session* const& live_;
    const std::unique_ptr<Session::NativeActionBarrier>& barrier_;
    // A cut that is always a constructed value plus a flag, not std::optional<Cut>: GCC 14 cannot prove the optional's storage
    // initialised on the shared_ptr destroy path once this is inlined into start_lane (-Werror=maybe-uninitialized on Linux).
    class Held {
    public:
        void emplace(Cut&& next) noexcept { value_ = std::move(next); engaged_ = true; }
        void reset() noexcept { value_ = Cut{}; engaged_ = false; }
        Held& operator=(Held&& other) noexcept {
            if (this != &other) { value_ = std::move(other.value_); engaged_ = other.engaged_; other.reset(); }
            return *this;
        }
        explicit operator bool() const noexcept { return engaged_; }
        [[nodiscard]] bool has_value() const noexcept { return engaged_; }
        Cut* operator->() noexcept { return &value_; }
        const Cut* operator->() const noexcept { return &value_; }
    private:
        Cut value_{};
        bool engaged_{};
    };
    Held cut_, parked_;
    bool verify_{};
    mutable std::atomic<std::uint64_t> reads_{}, mismatches_{};
};
class Runtime final : public ga::Services, public std::enable_shared_from_this<Runtime> {
public:
    ~Runtime() { quiesce_lane(); }
    std::shared_ptr<const GalacticAiRuntimeSetup> setup;
    GalacticAiRuntimeProviders providers;
    std::shared_ptr<GalacticStoryLink> story_link; // the story scripts' route into the plot engine, bound at install
    GalacticAiRuntimeProviders::ChildScripts child_scripts;
    GameSession::ChildTimelineReaderFactory child_timeline_factory;
    std::vector<std::pair<ModeId, std::shared_ptr<GameSession::ChildTimelineValueReader>>> pending_child_timelines;
    GalacticAiRuntimeProviders::BattleListener battle;
    std::shared_ptr<foc::detail::Host> host = std::make_shared<foc::detail::Host>();
    std::shared_ptr<ai::GalacticWorld> world;
    std::shared_ptr<ai::Engine> engine;
    std::shared_ptr<ai::GoalStateContributor> goals;
    LaneRole<bool> phase_active{};
    std::optional<ga::gc::PlayerId> tail_fault_provider;
    std::shared_ptr<ai::GalacticFunding> funding = std::make_shared<ai::GalacticFunding>();
    std::weak_ptr<ga::Manager> manager;
    std::weak_ptr<ComposedGalacticAiState> native_state;
    std::shared_ptr<ga::NativeActions> actions;
    std::unique_ptr<ga::gc::GalacticSession::NativeActionBarrier> native_actions_barrier;
    std::optional<ga::gc::GalacticSession> lane_shell;
    // #9790: the lane shell is a pure function of the live setup (which never changes for what the shell reads), so install builds it
    // on its own thread from a copy of that setup; the first window cut takes it instead of paying for it on the sim thread. A failed or
    // absent build falls back to the lazy build at the first cut, exactly as before.
    std::future<core::Result<ga::gc::GalacticSession>> prepared_shell;
    ga::LaneIdentities cut_identities{};
    std::vector<std::pair<ga::gc::PlayerId, ga::IntentRecord>> cut_intents;
    ga::LaneIdentities cut_decided_frontier{};
    std::optional<std::vector<std::uint8_t>> cut_world_state; // observer only, never saved or hashed
    std::unique_ptr<ga::gc::GalacticSession::NativeOutputPhase> cut_output_guard; // sim-side diagnostic latch, outside the lane body
    // Async AI A2.2: the barrier decides, it does not commit. The players' intents are retained per virtual
    // tick in the outbox and the world takes them through the ordered readmit at their apply tick.
    ga::IntentOutbox outbox{ga::synchronous_reference_schedule};
    // Async step 3b: the open window's batch, built by the lane (open while the body decides; closed while the window is finished
    // and not adopted). With a nonzero adoption delay the window's publication (which carries its diagnostics and load notes) waits
    // beside it; the world adopts both at H (adopt_finished). The cut copies what the batch starts from (the adopted frontier and
    // floor, the billing log end).
    LaneRole<ga::OutboxBatch> lane_batch{ga::OutboxBatch(ga::synchronous_reference_schedule)};
    struct FinishedWindow {
        std::uint64_t adopt_at{};
        std::optional<GalacticAiBillingPublication> publication;
    };
    LaneRole<std::optional<FinishedWindow>> finished;
    LaneRole<std::uint64_t> finished_generation{};
    // Late inline test schedule (AsyncSchedule::late_inline): a window cut at the AI tick `start` runs its body at start + K - 1 from that
    // cut alone. The cut keeps what the body reads of the sim side (the tick, a copy of the outbox the world goes on applying from);
    // `body_isolated` makes the body's readers use those copies. A save or a child entry finishes the body first (ScriptEngine::settle);
    // its report waits in `held_report` for the tick the body would have run at.
    struct PendingWindow {
        std::uint64_t start{};
        ga::gc::GalacticTick tick;
    };
    std::optional<PendingWindow> pending_window;
    // Async step 4: while a window is open (its cut taken, its body not finished) the world's applies run the AI's intent hooks on the sim
    // thread, and those read and write the AI's own purchase and movement rows, which the window body changes (on the lane thread, or at
    // the body tick). Their effects wait here and run at the end of the body tick, the same in every mode (sim thread only).
    std::vector<std::function<core::Result<void>()>> deferred_hooks;
    bool defer_hooks{};
    std::uint64_t defer_hooks_until{}; // the AI tick whose end runs them
    core::Result<void> flush_deferred_hooks() {
        defer_hooks = false;
        auto waiting = std::move(deferred_hooks); deferred_hooks.clear();
        for (auto& effect : waiting) if (auto done = effect(); !done) return done;
        return core::Result<void>::success();
    }
    std::optional<ga::IntentOutbox> cut_outbox;
    std::optional<ga::LaneIdentities> late_start; // the lane batch's start, taken at the cut
    LaneRole<bool> body_isolated{}, body_barrier_begun{};
    LaneRole<std::optional<ga::gc::GalacticTick>> body_tick; // the tick a late body runs for (the cut's), while it runs
    struct HeldReport {
        std::uint64_t at{};
        auth::ServiceReport report;
    };
    std::optional<HeldReport> held_report;
    // Async step 4: the late window body on its own thread. `lane_enabled` is the setting; it is cleared for the rest of the session when the
    // thread cannot start (the body then runs inline at its tick, as the late inline schedule does).
    std::shared_ptr<const sim::PartitionExecutor> lane_executor; // the lane's own worker pool, never the sim's
    std::function<core::Result<auth::ServiceReport>(const sim::PartitionExecutor&)> lane_runner; // one service of the AI scheduler
    bool lane_enabled{}, lane_in_flight{}, lane_failure_noted{};
    bool diag_skip_apply{}; // EAWR_GCAI_DIAG=noapply (race hunt): no slice apply while a body is in flight
    std::uint32_t diag_delay_ms{}; // EAWR_GCAI_DIAG=delay:N (race hunt): the game thread sleeps this long after it starts the body
    std::uint64_t lane_mode_n{}; // diagnostic: "step:N", "tick:N", "end:N" let the lane overlap N whole ticks more before the join
    std::string lane_mode; // diagnostic join points: "sync" (wait at the cut), "step" (wait at the next session step), "tick" (wait at the next AI service tick)
    std::uint64_t lane_tick_cache{}; // the AI scheduler's completed tick while the lane owns the scheduler
    std::optional<core::Result<auth::ServiceReport>> lane_result;
    std::unique_ptr<LaneThread> lane_thread;
    std::atomic<std::uint64_t> lane_windows{}, lane_waits{}, lane_wait_micros{};
    std::uint64_t lane_started_ai_ticks{}; // sim thread only: ai_ticks when the body was handed to the lane (the game ticks the lane had at the join)
    std::chrono::steady_clock::time_point lane_started_clock{}; // sim thread only: when the body was handed to the lane (diagnostics, set only with the profile on)
    void note_lane_off(std::string_view why) {
        if (std::exchange(lane_failure_noted, true)) return;
        setup->load_diagnostics.push_back("EAWR-GCAI-LANE-0001 [warning]: the AI lane thread is off for this session (" + std::string(why)
            + "); the AI window bodies run on the main thread");
    }
    [[nodiscard]] bool lane_ready() {
        if (!lane_enabled || !lane_executor || !lane_runner || !lane_shell) return false;
        if (!lane_thread) {
            auto made = std::make_unique<LaneThread>();
            if (!made->start()) { lane_enabled = false; note_lane_off("the thread could not start"); return false; }
            lane_thread = std::move(made);
        }
        return true;
    }
    // A restore or the end of the session: finish the body the lane runs and drop what it produced.
    void await_lane_discard() noexcept {
        if (lane_thread) lane_thread->wait();
        if (actions) actions->end_probe_view(); // the lane is idle again: the sim thread owns the store alone (#8599)
        if (!lane_in_flight) return;
        lane_in_flight = false; lane_result.reset();
        finished.lane_side().reset(); lane_batch.lane_side().abandon(); stage_losses.lane_side().abandon_batch();
        window_diagnostics.lane_side().clear(); window_load_notes.lane_side().clear(); plot_buffer.lane_side().clear();
        lane_input.close();
    }
    void quiesce_lane() noexcept {
        if (lane_thread) { lane_thread->stop(); lane_thread.reset(); }
        if (actions) actions->end_probe_view();
        lane_in_flight = false;
    }
    // The notes the world raised up to a late window's cut belong to that window's publication; the ones raised after it (the phases in
    // between) wait in the live lists for the next window, as they do when the body runs at the cut.
    std::vector<std::string> cut_diagnostics;
    std::vector<core::LoadNote> cut_load_notes;
    [[nodiscard]] bool late_inline() const noexcept { return outbox.schedule().late_inline; }
    // The outbox the body's readers see: the world goes on applying slices between a late window's cut and its body, so the body reads
    // the copy taken at the cut (what an early body reads at the same moment); the world's own reads stay on the live outbox.
    [[nodiscard]] const ga::IntentOutbox& outbox_view() const noexcept { return body_isolated.get() && cut_outbox ? *cut_outbox : outbox; }
    ga::LaneIdentities cut_frontier{};
    std::uint64_t cut_floor{}, cut_log_end{};
    // Batch driver. ai_ticks counts the admitted AI service ticks (a held or blocked AI neither snapshots nor applies);
    // ai_index is the current one. A batch of schedule.batch_ticks virtual ticks starts every batch_ticks-th admitted
    // tick, executed inline on the sim thread; its slices apply at ai_index = snapshot + delay + (j - 1).
    std::uint64_t ai_ticks{};
    LaneRole<std::uint64_t> ai_index{};
    LaneRole<std::uint32_t> virtual_offset{}; // 0-based virtual tick being served
    // The frame the AI lives in during the current virtual tick (monotone even while the galaxy's frame is paused).
    [[nodiscard]] std::uint64_t virtual_frame() const {
        const auto real = win().galactic_frame();
        const auto lifecycle = manager.lock();
        return lifecycle ? lifecycle->virtual_mode(real) : real + virtual_offset.get();
    }
    std::vector<auth::ScriptCommand> released_commands; // commands of applied slices, handed to the tick's report
    // A2.1 sim->AI inbox. On an async schedule a world delivery outside the AI window is queued and applied at the next window start
    // (drain_inbox), so the window reads the events of the world steps before it and nothing else. Inside the window (the AI's own
    // barrier work) and on the synchronous reference schedule a delivery applies at once.
    GalacticAiLaneInbox inbox;
    GalacticAiBillingView billing_view; // W1 S3: the AI budget the world bills against between windows (async only)
    // W1 S6 (async): the plot edits of the running attempt (published with its commit), the session's real plot applier, and the
    // "not applied" notes of the plot edits that became due this tick.
    LaneRole<std::vector<sim::galactic::story::PlotCommand>> plot_buffer;
    std::function<core::Result<void>(const sim::galactic::story::PlotCommand&)> apply_plot;
    std::vector<core::LoadNote> due_plot_notes;
    LaneRole<std::vector<std::string>> window_diagnostics; // W1 S6: diagnostics raised inside an async window, published with its commit
    LaneRole<std::vector<core::LoadNote>> window_load_notes; // W1 S6 (review #6425): the runtime load notes of that window, published likewise
    std::map<ga::gc::PlayerId, sim::math::Fixed> credit_multipliers; // each selected AI player's difficulty credit multiplier
    // #6917 (the control-switch story reward). live_players is the selection the first barrier creates the engine's players from: the
    // authored one with the types the switches set. live_multipliers is the table the world-side Give_Money reads.
    std::vector<ga::PlayerSelection> live_players;
    std::shared_ptr<std::map<ga::gc::PlayerId, sim::math::Fixed>> live_multipliers = std::make_shared<std::map<ga::gc::PlayerId, sim::math::Fixed>>();
    [[nodiscard]] const ga::PlayerSelection* live_player(ga::gc::PlayerId player) const {
        const auto found = std::find_if(live_players.begin(), live_players.end(), [&](const auto& row) { return row.player == player; });
        return found == live_players.end() ? nullptr : &*found;
    }
    // The credit multiplier of a type's difficulty adjustment for the session's level (CGS-26: a type that authors none plays the dummy).
    [[nodiscard]] core::Result<sim::math::Fixed> credit_multiplier_of(std::string_view type, std::string_view level) const {
        if (type == "HUMAN") return core::Result<sim::math::Fixed>::success(sim::math::Fixed::from_raw(sim::math::Fixed::scale));
        const auto found = data.players.find(ai::upper_case(std::string(type)));
        if (found == data.players.end()) return absent<sim::math::Fixed>("control-switch player type");
        return script::numeric::to_fixed(ai::resolve_difficulty(data, &found->second, level).credit_multiplier);
    }
    // Sim thread only: the billing readers of one player follow its new type (the world-side tables and the native actions' refund
    // and cash multiplier).
    core::Result<void> set_switched_type(ga::gc::PlayerId player, const std::string& type) {
        const auto* row = live_player(player);
        if (!row) return core::Result<void>::success();
        auto multiplier = credit_multiplier_of(type, row->difficulty);
        if (!multiplier) return core::Result<void>::failure(multiplier.error());
        // Human stands down the existing service. Keep its valid type for the dormant lifecycle row.
        if (type != "HUMAN") for (auto& live : live_players) if (live.player == player) live.player_type = type;
        credit_multipliers.insert_or_assign(player, multiplier.value());
        live_multipliers->insert_or_assign(player, multiplier.value());
        if (actions) actions->set_multiplier(player, multiplier.value());
        return core::Result<void>::success();
    }
    // The window's pre-cut (sim thread, before the lane drains its inbox): the billing readers of every queued switch that will apply
    // change here, keyed off the queued entry, so the lane's own drain writes nothing the world reads. A switch the drain will refuse
    // (a player without an AI instance, a type the data does not define) changes nothing here either.
    core::Result<void> pre_cut_type_switches() {
        const auto lifecycle = manager.lock();
        for (const auto& entry : inbox.entries()) {
            const auto* change = std::get_if<GalacticAiTypeSwitch>(&entry);
            if (!change || !lifecycle || !live_player(change->player)) continue;
            const auto type = ai::upper_case(change->type);
            if (type != "HUMAN" && !lifecycle->knows_player_type(change->type)) continue;
            if (auto set = set_switched_type(change->player, type); !set) return set;
            inbox.note_type(change->player, type);
        }
        return core::Result<void>::success();
    }
    // After a restore the saved record of the applied switches is the source of the world-side tables.
    core::Result<void> rebuild_switched_types() {
        for (const auto& [player, type] : inbox.applied_types())
            if (auto set = set_switched_type(player, type); !set) return set;
        return core::Result<void>::success();
    }
    // The synchronous reference schedule (and a switch inside the AI's own window): pre-cut and lane side in one step.
    core::Result<void> apply_type_switch_at_once(const GalacticAiTypeSwitch& change) {
        const auto type = ai::upper_case(change.type);
        if (auto set = set_switched_type(change.player, type); !set) return set;
        inbox.note_type(change.player, type);
        return apply_type_switch(change);
    }
    // A fresh instance of `type` for one player: the old one's plans are abandoned, the lifecycle row restarts uninitialized.
    core::Result<void> replace_instance(ga::gc::PlayerId player, const std::string& type, const std::string& level, const std::string& label) {
        const auto lifecycle = manager.lock();
        if (!lifecycle) return absent<void>("lifecycle owner of an AI instance replacement");
        if (engine->galactic_players_ready()) {
            if (!retained_scripts) return absent<void>("script scheduler of an AI instance replacement");
            engine->set_galactic_funding(funding); // the abandonment refunds through the retained funding owner
            try {
                if (auto replaced = engine->replace_galactic_player_type(player, type, level, *retained_scripts); !replaced) return replaced;
            } catch (const std::exception& thrown) {
                return absent<void>(label + ": the engine replacement threw: " + thrown.what());
            }
        }
        if (auto replaced = lifecycle->replace_player_type(player, type); !replaced) return replaced;
        for (auto& live : live_players) if (live.player == player) live.player_type = type;
        return core::Result<void>::success();
    }
    // WGS-P10 / WGS-P04: the AI plays a faction only while the faction's controller is the AI, the rule its issuer seat follows
    // (a campaign without the seat-control policy keeps every AI player). Ascending player order.
    [[nodiscard]] std::vector<ga::gc::PlayerId> players_not_ai(const ga::gc::GalacticSession& world) const {
        std::vector<ga::gc::PlayerId> players;
        const auto& types = inbox.applied_types();
        if (!world.seat_control() && types.empty()) return players;
        for (const auto player : lane_players()) {
            if (const auto type = types.find(player); type != types.end() && type->second == "HUMAN") {
                players.push_back(player);
                continue;
            }
            if (world.seat_control()) for (const auto& row : world.seat_control()->control.controllers)
                if (row.player == player && row.kind != ga::gc::FactionControl::ai) { players.push_back(player); break; }
        }
        return players;
    }
    std::vector<ga::gc::PlayerId> cut_not_ai; // players_not_ai at the window's cut; the body reads it, the next cut rewrites it
    GalacticAiTakeovers takeovers;     // sim thread only: a seat command writes it, wherever the lane is
    GalacticAiTakeovers cut_takeovers; // the same at the window's cut, for the body
    // Whose orders and script commands of a slice cut at AI tick `snapshot` are void: the players the AI does not play now, and those a
    // human took after the slice was decided, whoever plays them now.
    [[nodiscard]] std::vector<ga::gc::PlayerId> void_players(const std::vector<ga::gc::PlayerId>& not_ai, const GalacticAiTakeovers& taken,
        const std::uint64_t snapshot) const {
        auto players = lane_players();
        std::erase_if(players, [&](const auto player) { return !std::binary_search(not_ai.begin(), not_ai.end(), player) && !taken.voids(player, snapshot); });
        return players;
    }
    // A human took the faction and left it again since the last cut: no cut saw them, but the AI's plans from before end all the same.
    [[nodiscard]] bool starts_over_at_cut(ga::gc::PlayerId player) const {
        const auto lifecycle = manager.lock();
        return lifecycle && !lifecycle->player_stood_down(player) && !std::binary_search(cut_not_ai.begin(), cut_not_ai.end(), player)
            && cut_takeovers.since_previous_cut(player, ai_index.get(), outbox.schedule().batch_ticks);
    }
    [[nodiscard]] bool stands_down_at_cut() const {
        const auto lifecycle = manager.lock();
        if (!lifecycle) return false;
        const auto players = lane_players();
        return std::any_of(cut_not_ai.begin(), cut_not_ai.end(), [&](const auto player) { return !lifecycle->player_stood_down(player); })
            || std::any_of(players.begin(), players.end(), [&](const auto player) { return starts_over_at_cut(player); });
    }
    // The lane side, at the cut: a faction a human took over loses its running plans and is served no more; when the AI controls it
    // again, the same type at the same level starts over as a fresh instance.
    core::Result<void> follow_controllers() {
        const auto lifecycle = manager.lock();
        if (!lifecycle) return absent<void>("lifecycle owner of the faction controllers");
        for (const auto player : lane_players()) {
            const bool stood_down = std::binary_search(cut_not_ai.begin(), cut_not_ai.end(), player);
            const bool starts_over = starts_over_at_cut(player);
            if (lifecycle->player_stood_down(player) == stood_down && !starts_over) continue;
            const auto* row = live_player(player);
            const std::string label = "AI player " + std::to_string(player);
            if ((stood_down || starts_over) && row && !lifecycle->provider_retired(player)) {
                if (native_actions_barrier)
                    if (auto selected = native_actions_barrier->select_player(player); !selected) return selected;
                if (auto replaced = replace_instance(player, lifecycle->player_type(player), row->difficulty, label); !replaced) return replaced;
            }
            if (starts_over) { note_diagnostic(label + " starts over: a human controlled its faction for a moment"); continue; }
            if (auto set = lifecycle->set_stood_down(player, stood_down); !set) return set;
            note_diagnostic(label + (stood_down ? " stands down: a human controls its faction" : " plays its faction again"));
        }
        return core::Result<void>::success();
    }
    // The lane side of a switch, at the window start (or at once on the synchronous reference schedule): the lifecycle row and the
    // engine's player are replaced by a fresh instance of the new type. The player's next lifecycle service initializes it.
    core::Result<void> apply_type_switch(const GalacticAiTypeSwitch& change) {
        if (ai::upper_case(change.type) == "HUMAN") return core::Result<void>::success(); // follow_controllers retires its plans
        const auto lifecycle = manager.lock();
        if (!lifecycle) return absent<void>("lifecycle owner of a control switch");
        const auto* row = live_player(change.player);
        const std::string label = "AI control change for player " + std::to_string(change.player) + " to " + change.type;
        if (!row) { note_diagnostic(label + " not applied: the player has no native AI instance"); return core::Result<void>::success(); }
        if (!lifecycle->knows_player_type(change.type)) {
            note_diagnostic(label + " not applied: the AI player type is not defined (the player keeps " + lifecycle->player_type(change.player) + ")");
            return core::Result<void>::success();
        }
        const auto type = ai::upper_case(change.type);
        if (lifecycle->player_type(change.player) == type) return core::Result<void>::success(); // the same type: the instance is reused
        if (auto replaced = replace_instance(change.player, type, row->difficulty, label); !replaced) return replaced;
        note_diagnostic(label + " applied");
        return core::Result<void>::success();
    }
    // #6378: the rules of the world-side immediate host (story scripts; the object scripts of #6345 bind the same host).
    [[nodiscard]] GalacticWorldImmediateRules world_immediate_rules() const {
        GalacticWorldImmediateRules rules;
        rules.placement = providers.shadow_placement;
        for (const auto& selected : setup->lifecycle.players) rules.ai_players.insert(selected.player);
        rules.credit_multipliers = credit_multipliers;
        rules.live_credit_multipliers = live_multipliers;
        rules.executor = [executor = setup->executor] { return executor.get(); };
        // A Spawn_Unit the AI could not take (a type its selection content cannot represent) is refused before the world changes.
        rules.birth_probe = [weak = std::weak_ptr<ga::NativeActions>(actions)](const auto& base, const auto& shadow, auto births,
            const auto& workers) {
            const auto owner = weak.lock();
            return owner ? owner->probe_births(base, shadow, births, workers) : core::Result<void>::success();
        };
        return rules;
    }
    GalacticStoryGlobals story_globals; // W1 S5: the story-owned GlobalValue store (async only; the AI's registry is its replica)
    // #6337: the actors the async stage lost that the world has not applied yet (saved after the story globals).
    LaneRole<GalacticAiStageLosses> stage_losses;
    [[nodiscard]] auto stage_loss_pending() const { // used within one full expression: Pending views the returned callable
        return [this](const GalacticAiStageLosses::Source& source) {
            return lane_batch.get().holds_slice(source.snapshot_tick, source.virtual_tick) || outbox_view().holds_slice(source.snapshot_tick, source.virtual_tick);
        };
    }
    [[nodiscard]] std::uint32_t adopt_delay() const noexcept { return outbox.schedule().adopt_delay; }
    // Step 3b: the lane's identities and pending work as the outbox holds them once the open or finished batch is adopted (what the
    // readers saw while the batch was built on the outbox itself).
    [[nodiscard]] ga::LaneIdentities lane_frontier() const noexcept {
        // A late body prepares its inputs before its barrier begins: as when the batch began after that, the frontier is the outbox's still.
        return lane_batch.get().active() && !(body_isolated.get() && !body_barrier_begun.get()) ? lane_batch.get().contents().frontier : outbox_view().frontier();
    }
    [[nodiscard]] std::uint64_t lane_floor() const noexcept { return lane_batch.get().active() ? lane_batch.get().contents().floor : outbox_view().lane_floor(); }
    [[nodiscard]] std::uint64_t lane_invasion_floor() const noexcept {
        const auto batch = lane_batch.get().lowest_invasion(), adopted = outbox_view().lane_invasion_floor();
        return !batch ? adopted : !adopted ? batch : std::min(batch, adopted);
    }
    [[nodiscard]] bool lane_holds_invasion(std::uint64_t handle) const noexcept {
        return lane_batch.get().holds_invasion(handle) || outbox_view().holds_invasion(handle);
    }
    // Whether a decided-but-unapplied intent finishes (cancels) this queued build.
    [[nodiscard]] bool lane_holds_finish(sim::EntityId build) const noexcept {
        return lane_batch.get().holds_finish(build) || outbox_view().holds_finish(build); // through the lane roles, as lane_holds_invasion
    }
    // A faulted attempt drops what its batch decided; a closed (finished) batch is final and stays.
    void abandon_open_batch() {
        if (lane_batch.get().open()) lane_batch.get().abandon();
        stage_losses.get().abandon_batch();
    }
    // Step 3b: the world adopts a finished window's output at the start of the AI tick H, before that tick applies or publishes.
    void adopt_finished() {
        if (lane_batch.get().closed()) outbox.adopt(lane_batch.get().take());
        stage_losses.get().adopt_batch();
        if (!finished.get()) return;
        if (finished.get()->publication) billing_view.capture(std::move(*finished.get()->publication));
        finished.get().reset(); ++finished_generation.get();
    }
    // A load diagnostic: inside an async window it waits for the window's publication (the world appends it when that becomes
    // visible); anywhere else it is appended at once.
    void note_diagnostic(std::string line) {
        if (outbox.schedule().apply_delay != 0 && window_open.get()) window_diagnostics.get().push_back(std::move(line));
        else setup->load_diagnostics.push_back(std::move(line));
    }
    // The degradation ledger (design row 10) counts what the AI's runtime lines say it refused or skipped. The lines land in
    // `setup->load_diagnostics` on the serial side only (a window's own lines are merged when it becomes visible); the
    // serial side of each tick forwards the new ones. Observation only: the cursor is never saved or hashed, and a rollback
    // that shortens the list just moves it back.
    std::size_t ledger_cursor{};
    void drain_degradation_ledger() {
        const auto& lines = setup->load_diagnostics;
        if (ledger_cursor > lines.size()) ledger_cursor = lines.size();
        if (ledger_cursor == lines.size()) return;
        const auto source = core::degradation::campaign_source();
        for (; ledger_cursor < lines.size(); ++ledger_cursor) core::degradation::record_runtime_line(lines[ledger_cursor], source);
    }
    // What the AI says once per session. Whether a line was already said is session memory, never saved, so a loaded session says it
    // again: it may not reach a window's own lines (note_diagnostic), which are saved and hashed with the publication. It waits here for
    // the degradation ledger instead. Said on the sim thread and on the lane thread.
    struct SessionLines {
        std::mutex mutex;
        IsolatedFaultOnce faults;
        std::vector<std::string> waiting;
    } session_lines;
    void note_session_line(std::string line) {
        const std::scoped_lock lock(session_lines.mutex);
        session_lines.waiting.push_back(std::move(line));
    }
    // Everything of the AI that goes to the ledger, with the lane thread on or off: the once-per-session lines, the refused offers
    // (WGEP-18), the selections the hang guard ended, the path-coefficient notes (raised by every rebuild of the unsaved
    // coefficients, so also by a load) and the runtime lines that became visible. Sim thread, between window bodies, so the lines do not depend on how far a lane body got.
    void forward_to_ledger() {
        if (lane_in_flight) return;
        const auto source = core::degradation::campaign_source();
        std::vector<std::string> lines;
        {
            const std::scoped_lock lock(session_lines.mutex);
            lines.swap(session_lines.waiting);
        }
        for (const auto& line : lines)
            if (!core::degradation::record_runtime_line(line, source)) // a fiscal refusal that carries another owner's code (arithmetic)
                core::degradation::record("EAWR-GCFUND-0001", source, line, line);
        for (const auto& type : world->take_refused_offers())
            core::degradation::record("EAWR-GCAI-OFFER-0001", source, type,
                type + ": its adjusted build time is negative on at least one planet, so the AI cannot buy it there");
        if (engine) for (const auto& plan : engine->take_endless_selections())
            core::degradation::record("EAWR-GCAI-SELECT-0001", source, plan,
                "plan " + plan + ": choosing its units would never end, so the choice was stopped and the plan refused");
        for (const auto& note : world->take_path_coefficient_diagnostics()) core::degradation::record("EAWR-GCAI-PATH-0001", source, note, note);
        drain_degradation_ledger();
    }
    bool reported_missing_digest{}; // EAWR-GCAI-ASYNC-0006 is said once per session; never saved or hashed
    // CGS-19: a fiscal cycle one AI player's ledger refused is skipped for that player (the session goes on); say it once per
    // player and refusal for the session, not every cycle (session_lines.faults). Never saved or hashed.
    struct FaultReporter final : ai::GalacticFunding::FaultObserver {
        explicit FaultReporter(std::weak_ptr<Runtime> owner_) : owner(std::move(owner_)) {}
        void isolated_fault(ga::gc::PlayerId player, const core::Diagnostic& fault) override {
            if (const auto locked = owner.lock()) locked->report_isolated_fault(player, fault);
        }
        std::weak_ptr<Runtime> owner;
    };
    std::shared_ptr<FaultReporter> fault_reporter;
    void report_isolated_fault(ga::gc::PlayerId player, const core::Diagnostic& fault) {
        {
            const std::scoped_lock lock(session_lines.mutex); // reachable from both threads (audit S2)
            if (!session_lines.faults.first(player, fault)) return;
        }
        note_session_line((fault.code.empty() ? std::string("EAWR-GCFUND-0001") : fault.code) + " [warning]: AI player " + std::to_string(player)
            + " skipped a fiscal cycle its funding ledger refused: " + fault.message);
    }
    LaneRole<bool> window_open{};
    LaneRole<bool> applying_slices{}; // the world is applying due slices: what it delivers meanwhile arrives at this tick's cut
    [[nodiscard]] bool defers_deliveries() const noexcept { return outbox.schedule().apply_delay != 0 && !window_open.get(); }
    // Arrival tags of the queued entries (sequence, AI tick count at arrival), for the apply tally only: never saved or hashed.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> inbox_tags;
    std::uint64_t delivery_sequence{}, drained_sequence{};
    void queue(GalacticAiLaneInbox::Entry entry) {
        // An entry queued while a due slice applies arrives at this tick, and the cut that follows the apply
        // drains it at this tick; between phases the next serviced tick is `ai_ticks`.
        inbox.push(std::move(entry)); inbox_tags.emplace_back(++delivery_sequence, applying_slices.get() ? ai_index.get() : ai_ticks); ++apply_tally->queued;
    }
    // #12990: a refusal of a slice applied inside a window joins the queue when the window's body tick ends (release_held_refusals), whenever
    // its hook ran. One raised at a window's first tick, before the cut, is drained by that cut and queues at once.
    void queue_refusal(ga::refusal::Consequence consequence) {
        if (ai_index.get() % outbox.schedule().batch_ticks == 0) queue(std::move(consequence));
        else inbox.hold(std::move(consequence));
    }
    void release_held_refusals() {
        for (auto& consequence : inbox.take_held()) queue(std::move(consequence));
    }
    core::Result<void> deliver_battle(GalacticAiBattleFacts facts) {
        if (defers_deliveries()) { queue(std::move(facts)); return core::Result<void>::success(); }
        ++apply_tally->delivered_at_once;
        return battle ? battle(facts) : core::Result<void>::success();
    }
    core::Result<void> drain_inbox() {
        if (inbox.empty()) return core::Result<void>::success();
        const auto tags = std::move(inbox_tags); inbox_tags.clear();
        const auto entries = inbox.take();
        for (std::size_t index = 0; index < entries.size(); ++index) {
            const auto& entry = entries[index];
            ++apply_tally->drained;
            if (index < tags.size() && tags[index].first) {
                const auto [tag_sequence, arrival] = tags[index];
                if (tag_sequence <= drained_sequence) ++apply_tally->out_of_order;
                if (ai_index.get() < arrival || ai_index.get() - arrival >= outbox.schedule().batch_ticks) ++apply_tally->late;
                drained_sequence = tag_sequence;
            }
            if (const auto* facts = std::get_if<GalacticAiBattleFacts>(&entry)) {
                // No battle listener is bound (no AI player with one): as at once, the notice has no reader.
                if (!battle) continue;
                if (auto delivered = battle(*facts); !delivered) return delivered;
            } else if (const auto* credit = std::get_if<ga::gc::GalacticSession::CreditNotification>(&entry)) {
                if (auto applied = actions->apply_credit(*credit); !applied) return applied;
            } else if (const auto* bill = std::get_if<GalacticAiRecordedBill>(&entry)) {
                if (auto applied = actions->apply_bill_effect(bill->build, bill->effect); !applied) return applied;
            } else if (const auto* refusal = std::get_if<ga::refusal::Consequence>(&entry)) {
                // The world refused a hop or a purchase while a slice applied; the consequence reaches the AI's rows here, at its window start.
                if (auto applied = ga::refusal::apply(*actions, *refusal); !applied) return core::Result<void>::failure(applied.error());
            } else if (const auto* change = std::get_if<GalacticAiTypeSwitch>(&entry)) {
                if (native_actions_barrier)
                    if (auto selected = native_actions_barrier->select_player(change->player); !selected) return selected;
                if (auto applied = apply_type_switch(*change); !applied) return applied;
            } else {
                const auto& delivery = std::get<ga::NativeActions::Delivery>(entry);
                const auto* batch = std::get_if<ga::NativeActions::ActorChangesDelivery>(&delivery);
                if (batch && !stage_losses.get().empty()) {
                    // #6337: the world's notices about an actor the stage already lost are reconciled with that pending loss.
                    ga::NativeActions::ActorChangesDelivery adjusted{stage_losses.get().reconcile(batch->changes, stage_loss_pending(),
                        [&](sim::EntityId actor) { return actions->qualified_freestore().facts(actor) != nullptr; }), batch->facts};
                    if (auto applied = actions->apply_delivery(ga::NativeActions::Delivery{std::move(adjusted)}); !applied) return applied;
                } else if (auto applied = actions->apply_delivery(delivery); !applied) return applied;
            }
        }
        check_billing_view();
        return core::Result<void>::success();
    }
    // Right after a drain the AI must hold the newest publication with the logged credits and bills replayed (the AI decides
    // nothing between windows). Observation only: a difference is counted, never refused.
    void check_billing_view() {
        if (!billing_view.active()) return;
        const auto expected = billing_view.latest_replayed();
        bool equal = static_cast<bool>(expected) && actions->bill_rows() == expected.value().second;
        if (equal) for (const auto& selected : setup->lifecycle.players) {
            const auto held = funding->ledger(selected.player);
            const auto at = expected.value().first.find(selected.player);
            if ((held != nullptr) != (at != expected.value().first.end()) || (held && *held != at->second)) { equal = false; break; }
        }
        if (!equal) ++apply_tally->billing_view_mismatch;
    }
    // The window's publication, taken after its commit; the world bills against it from the window's first apply tick, and the
    // per-tick hashes read its AI digests from then on (W1 S4: the AI-owned native components and the AI scheduler).
    core::Result<void> capture_publication(std::uint64_t visible_at, auth::ScriptScheduler& scripts, const sim::PartitionExecutor& executor) {
        const auto begin = std::chrono::steady_clock::now();
        GalacticAiBillingPublication publication;
        publication.visible_at = visible_at; publication.log_cut = finished.get() && win().is_open() ? cut_log_end : billing_view.log_end();
        for (const auto& selected : setup->lifecycle.players)
            if (const auto ledger = funding->ledger(selected.player)) publication.ledgers.emplace(selected.player, *ledger);
        publication.rows = actions->bill_rows();
        // The billing part is the view's own cost (R5); the digests below replace the per-tick AI hashing they come from.
        note_billing_time(begin);
        const auto state = native_state.lock();
        if (!state) return absent<void>("native state owner for the window publication");
        auto digests = state->sync_digests();
        if (!digests) return core::Result<void>::failure(digests.error());
        // The observation oracle (benchmarks and tests that observe the runtime) checks the published digests cold here, once;
        // per tick it then checks only the live lane part (MeasuredState through record_sync_hash(true)).
        if (providers.observe) {
            auto cold = state->cold_sync_digests();
            if (!cold) return core::Result<void>::failure(cold.error());
            if (cold.value() != digests.value()) return absent<void>("published native digests differ from cold reconstruction");
        }
        for (auto& [name, digest] : digests.value())
            if (name != async_lane_component) publication.ai_digests.emplace(name, std::move(digest));
        auto scheduler = scripts.sync_hash(executor, state->full_verification_enabled());
        if (!scheduler) return core::Result<void>::failure(scheduler.error());
        publication.scheduler_digest = std::move(scheduler).value();
        publication.plot_commands = std::move(plot_buffer.get()); plot_buffer.get().clear();
        publication.diagnostics = std::move(window_diagnostics.get()); window_diagnostics.get().clear();
        publication.load_notes = std::move(window_load_notes.get()); window_load_notes.get().clear();
        publication.global_writes = engine->take_global_writes();
        // Step 3b: a window's publication waits with its finished output when the world adopts it later.
        if (finished.get() && win().is_open()) { finished.get()->publication = std::move(publication); ++finished_generation.get(); }
        else billing_view.capture(std::move(publication));
        return core::Result<void>::success();
    }
    void note_billing_time(std::chrono::steady_clock::time_point begin) {
        apply_tally->billing_nanoseconds += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - begin).count());
    }
    template<class T> core::Result<T> checked_native(core::Result<T> result) {
        if (!result && !phase_active.get()) { native_actions_barrier.reset(); abandon_open_batch(); }
        return result;
    }
    // Async window overlay: the world as it will be once the lane's still-pending slices are applied. Built once per window
    // (virtual offset 0) before prepare(), which reads its snapshot; the lane barrier's root then continues it.
    std::optional<ga::gc::GalacticSession::NativeActionShadow> window_overlay;
    std::shared_ptr<const ga::gc::GalacticSnapshot> window_snapshot;
    struct OverlayCounters {
        std::uint64_t builds{};
        ga::gc::GalacticSession::NativeOverlayStats work;
    } overlay_counters;
    std::shared_ptr<GalacticAiApplyTally> apply_tally = std::make_shared<GalacticAiApplyTally>();
    // Async step 2 exit counter (observer only): AI-state writes made while the window body is not open.
    std::shared_ptr<script::foc::GalacticAiWriteProbe> write_probe = std::make_shared<script::foc::GalacticAiWriteProbe>();
    // The window body's scope: opens the probe's body and closes it again on every exit; the apply of due slices closes it for its own
    // duration (the world's writes while it applies are the ones the counter exists to find).
    struct ProbeBody {
        explicit ProbeBody(script::foc::GalacticAiWriteProbe& value, const bool open) : probe(value), previous(value.body_open()) { probe.body(open); }
        ~ProbeBody() { probe.body(previous); }
        ProbeBody(const ProbeBody&) = delete; ProbeBody& operator=(const ProbeBody&) = delete;
        script::foc::GalacticAiWriteProbe& probe; bool previous;
    };
    std::shared_ptr<GalacticAiRetirementLog> retirement_log = std::make_shared<GalacticAiRetirementLog>();
    [[nodiscard]] std::vector<ga::gc::PlayerId> lane_players() const {
        std::vector<ga::gc::PlayerId> players;
        for (const auto& selected : setup->lifecycle.players) players.push_back(selected.player);
        std::sort(players.begin(), players.end());
        return players;
    }
    core::Result<void> build_window_overlay(const sim::PartitionExecutor& executor) {
        window_overlay.reset(); window_snapshot.reset();
        if (virtual_offset.get() || (cut_intents.empty() && (outbox.schedule().apply_delay == 0 || outbox_view().pending_slices().empty())))
            return core::Result<void>::success();
        const auto players = lane_players();
        if (players.empty()) return core::Result<void>::success();
        // The order and the stale floor of the NEXT apply, shared with commit_ordered_intents (plan_slice, slice_step_refused).
        ga::IntentCommitOptions options; options.refuse_stale_identities = true; options.identity_floor = lane_floor();
        options.invasion_floor = lane_invasion_floor();
        std::vector<ga::gc::GalacticSession::NativeOverlayRecord> records;
        for (const auto& slice : outbox_view().pending_slices()) {
            options.stood_down = void_players(cut_not_ai, cut_takeovers, slice.snapshot_tick);
            for (const auto& step : ga::plan_slice(slice.intents)) {
                if (ga::slice_step_refused(lane_session(), *step.intent, options)) continue;
                records.push_back({step.intent->player, &step.intent->record});
            }
        }
        for (const auto& [player, record] : cut_intents) records.push_back({player, &record});
        const auto refused_before = overlay_counters.work.refused;
        auto built = lane_session().build_native_overlay(players.front(), records, executor, overlay_counters.work);
        if (!built) return core::Result<void>::failure(built.error());
        ++overlay_counters.builds;
        apply_tally->overlay_refused += overlay_counters.work.refused - refused_before;
        window_overlay.emplace(std::move(built).value());
        window_snapshot = window_overlay->snapshot();
        return core::Result<void>::success();
    }
    // Inbox delivery precedes the recoverable body attempt. Native cleanup it requests is a retained prefix, so a body retry
    // cannot drop it: later overlay construction replays it and each attempt prepends its records to its first slice.
    core::Result<void> begin_cut_deliveries(const sim::PartitionExecutor& executor) {
        // Other deliveries update AI rows only. A type switch or a faction a human took can abandon plans and emit native cleanup requests.
        if (!stands_down_at_cut() && std::none_of(inbox.entries().begin(), inbox.entries().end(), [](const auto& entry) {
                return std::holds_alternative<GalacticAiTypeSwitch>(entry);
            })) return core::Result<void>::success();
        if (auto overlaid = build_window_overlay(executor); !overlaid) return overlaid;
        ga::gc::GalacticSession::NativeBarrierOptions options;
        ga::OutboxBatch reservation(outbox.schedule());
        const auto start = reservation.begin(ai_index.get(), cut_frontier, cut_floor, cut_identities);
        options.first_id = start.id; options.first_invasion = start.invasion;
        options.lane = true; options.overlay = std::move(window_overlay); window_overlay.reset(); window_snapshot.reset();
        if (outbox.schedule().apply_delay) {
            options.id_end = reservation.contents().frontier.id; options.invasion_end = reservation.contents().frontier.invasion;
        }
        cut_decided_frontier = start;
        options.intent_sink = [this](auto player, ga::IntentRecord record) {
            cut_decided_frontier.id = std::max(cut_decided_frontier.id, record.next_id);
            cut_decided_frontier.invasion = std::max(cut_decided_frontier.invasion, record.next_invasion);
            cut_intents.emplace_back(player, std::move(record));
        };
        const auto players = lane_players();
        auto begun = lane_session().begin_native_barrier(players, ga::gc::galactic_max_commands, std::move(options));
        if (!begun) return core::Result<void>::failure(begun.error());
        native_actions_barrier = std::move(begun).value();
        return core::Result<void>::success();
    }
    // The first virtual tick of a batch opens the lane barrier; later ones open their turn over what the batch decided.
    core::Result<void> begin_native_actions_barrier() {
        if (virtual_offset.get()) {
            if (!native_actions_barrier) return core::Result<void>::success();
            lane_batch.get().begin_virtual_tick(virtual_offset.get() + 1);
            return native_actions_barrier->begin_turn();
        }
        if (native_actions_barrier) return absent<void>("completed preceding native action barrier");
        const auto players = lane_players();
        // A late window began its batch at the cut (its floor and identity block hold for the world's applies in between); a failed
        // attempt dropped it, and the next attempt begins it again over the same cut.
        const auto start = late_start && lane_batch.get().open() ? *late_start : lane_batch.get().begin(ai_index.get(), cut_frontier, cut_floor, cut_identities);
        body_barrier_begun.get() = true;
        if (!stage_losses.get().in_batch()) stage_losses.get().begin_batch();
        ga::gc::GalacticSession::NativeBarrierOptions options;
        options.first_id = std::max(start.id, cut_decided_frontier.id);
        options.first_invasion = std::max(start.invasion, cut_decided_frontier.invasion);
        options.intent_sink = lane_batch.get().sink(); options.lane = true;
        options.overlay = std::move(window_overlay); window_overlay.reset(); window_snapshot.reset();
        // An asynchronous window owns a fixed identity block from its start (the outbox frontier is the block's end).
        const bool blocked = outbox.schedule().apply_delay != 0;
        if (blocked) {
            options.id_end = lane_batch.get().contents().frontier.id; options.invasion_end = lane_batch.get().contents().frontier.invasion;
            // The sim keeps allocating between the slices' apply ticks, so the whole block is reserved in the WORLD once, at the
            // sim cut (prepare_lane_cut, GFS-A28), before the barrier opens: no sim allocation can take an identity a pending slice
            // still owns, whatever the window ends up using; each slice is then readmitted with the world counter rewound to its
            // own first identity (GalacticSession::readmit_native_*). The cut then refreshes this window's shell from the world, so
            // the shell's counters already stand at the block end and the call below is a no-op (equal counters) in the normal
            // case. It stays as the guard that the barrier's block (the outbox frontier) is reserved on the shell it opens on: it
            // reserves only if the shell lags the block, and fails if the frontiers disagree. The invasion counter's block is the
            // same. The barrier accepts a first identity inside the block it was told is reserved.
            if (auto reserved = lane_session().reserve_native_frontiers(lane_session().next_entity_id(), options.id_end,
                    lane_session().next_native_invasion_id(), options.invasion_end); !reserved) {
                abandon_open_batch(); return reserved;
            }
            win().reserved(options.id_end, options.invasion_end);
        }
        auto begun = lane_session().begin_native_barrier(players, ga::gc::galactic_max_commands, std::move(options));
        if (!begun) { abandon_open_batch(); return core::Result<void>::failure(begun.error()); }
        native_actions_barrier = std::move(begun).value();
        lane_batch.get().begin_virtual_tick(1);
        const auto sink = lane_batch.get().sink();
        for (const auto& [player, record] : cut_intents) sink(player, record);
        return core::Result<void>::success();
    }
    // The world takes every slice due at ai_index through the ordered readmit; their commands go to the tick's report.
    core::Result<void> apply_due_slices() {
        const ProbeBody world_side(*write_probe, false);
        // The world applies a slice: what it delivers to the AI meanwhile (loss notices, bills, credits, refusal consequences) waits in
        // the inbox for the AI's next window start; the AI state is written inside its window only.
        struct DeferScope {
            Runtime& owner; bool previous, previous_applying;
            const ga::NativeActions::WorldReader* previous_reader;
            ga::gc::GalacticSession* previous_session;
            explicit DeferScope(Runtime& value) : owner(value), previous(value.window_open.get()), previous_applying(value.applying_slices.get()) {
                previous_reader = owner.actions->bind_world_reader(nullptr);
                previous_session = owner.actions->bind_lane_session(nullptr);
                owner.window_open.get() = false; owner.applying_slices.get() = true;
            }
            ~DeferScope() {
                owner.actions->bind_world_reader(previous_reader);
                owner.actions->bind_lane_session(previous_session);
                owner.window_open.get() = previous; owner.applying_slices.get() = previous_applying;
            }
            DeferScope(const DeferScope&) = delete; DeferScope& operator=(const DeferScope&) = delete;
        } defer_scope(*this);
        ga::IntentCommitOptions options; options.refuse_stale_identities = outbox.schedule().apply_delay != 0;
        options.identity_floor = lane_floor(); // read before take_due empties the outbox
        if (options.refuse_stale_identities) options.invasion_floor = lane_invasion_floor();
        const auto not_ai = players_not_ai(live());
        const sim::InlineExecutor inline_executor;
        const auto& executor = active_executor.get() ? *active_executor.get() : static_cast<const sim::PartitionExecutor&>(inline_executor);
        auto due = outbox.take_due(ai_index.get());
        // The lane took these effects' notifications when it decided them; the readmission must not deliver them again.
        std::optional<ga::gc::GalacticSession::PreparedNotifications> prepared;
        if (!due.empty()) prepared.emplace(live());
        // The setup's players by identity slot, not through the engine: the lane may run it now.
        std::vector<ga::gc::PlayerId> slots;
        if (!due.empty()) for (const auto& player : host->setup.players) slots.push_back(player.player);
        for (auto& slice : due) {
            options.stood_down = void_players(not_ai, takeovers, slice.snapshot_tick); // decided before a human took the faction: no longer the AI's to give
            if (!slice.intents.empty()) {
                auto committed = ga::commit_ordered_intents(live(), std::move(slice.intents), executor, options);
                if (!committed) return core::Result<void>::failure(committed.error());
                apply_tally->stale += committed.value().stale;
                for (const auto& outcome : committed.value().outcomes)
                    if (outcome.fate == ga::IntentFate::refused && static_cast<std::size_t>(outcome.kind) < apply_tally->refused.size())
                        ++apply_tally->refused[static_cast<std::size_t>(outcome.kind)];
            }
            ga::drop_stood_down_commands(slice.commands, options.stood_down, slots); // nor are its plans' script commands (WGS-P10)
            if (auto gone = ga::apply_script_despawns(live(), slice.commands); !gone) return gone;
            released_commands.insert(released_commands.end(), std::make_move_iterator(slice.commands.begin()),
                std::make_move_iterator(slice.commands.end()));
        }
        return core::Result<void>::success();
    }
    // The decisions of the batch are final: drop the barrier (its effects live on as intents), close the
    // batch and apply what is due (the synchronous reference applies the batch in its own tick).
    core::Result<void> finish_native_lane() {
        if (native_actions_barrier) {
            auto discarded = native_actions_barrier->discard(); native_actions_barrier.reset();
            if (!discarded) return discarded;
            if (auto settled = actions->settle_movement_cursors(); !settled) return settled;
        }
        lane_batch.get().end();
        stage_losses.get().end_batch();
        // Step 3b: with an adoption delay the finished batch waits for H (a window's own batch only); otherwise the world adopts it now.
        // The batch's stage losses wait and join the set with it.
        if (adopt_delay() != 0 && win().is_open()) {
            if (!finished.get()) { finished.get() = FinishedWindow{}; finished.get()->adopt_at = ai_index.get() + adopt_delay(); ++finished_generation.get(); }
        } else {
            if (lane_batch.get().closed()) outbox.adopt(lane_batch.get().take());
            stage_losses.get().adopt_batch();
        }
        // The identity block was reserved when the window began (begin_native_actions_barrier). The world applies slices on the sim thread only.
        if (foc::galactic_ai_lane_thread) return core::Result<void>::success();
        return apply_due_slices();
    }
    core::Result<void> select_native_player(ga::gc::PlayerId player) {
        return native_actions_barrier ? native_actions_barrier->select_player(player) : core::Result<void>::success();
    }
    std::shared_ptr<ga::LiveExecutionStateContributor> execution;
    std::shared_ptr<ga::FreestoreInput> pool = std::make_shared<ga::FreestoreInput>();
    std::shared_ptr<const ai::galactic_goals::MaterializedPlanCatalog> plans;
    ai::GalacticFreestoreSelectionProvider freestore_selection;
    std::shared_ptr<ai::SelectionInputCache> selection_cache = ai::make_selection_input_cache(); // #7056: the pure part of the selector inputs
    ga::ExecutionRetainedState retained;
    std::map<ga::gc::PlayerId, ga::ExecutionRoutes> routes;
    ai::AiData data;
    ga::gc::GalacticSession* galaxy_{};
    // Async step 3 (a): what the window body reads of the world (see WindowInput).
    WindowInput window_input{galaxy_, native_actions_barrier};
    // Async step 4: the lane thread's own window input (its cut is handed over from window_input at the end of the cut).
    WindowInput lane_input{galaxy_, native_actions_barrier};
    [[nodiscard]] WindowInput& win() noexcept { return foc::galactic_ai_lane_thread ? lane_input : window_input; }
    [[nodiscard]] const WindowInput& win() const noexcept { return foc::galactic_ai_lane_thread ? lane_input : window_input; }
    // The live session for the runtime's own reads outside the window body (install, restore, the world's apply of due slices, the
    // world-side billing). A read here while a window input is open, outside the apply, is a body read that bypasses the input:
    // counted (body_live_reads), must stay 0.
    ga::gc::GalacticSession& live() {
        foc::galactic_ai_sim_trip();
        if (win().is_open() && !applying_slices.get()) ++apply_tally->body_live_reads;
        return *galaxy_;
    }
    // The window's overlay, local identity reservation, native barrier and publication latch belong to its private shell.
    ga::gc::GalacticSession& lane_session() {
        if (win().is_open()) ++apply_tally->lane_session_calls;
        return *lane_shell;
    }
    core::Result<void> prepare_lane_cut(ga::gc::GalacticSession& parent) {
        cut_intents.clear(); cut_decided_frontier = {}; cut_not_ai = players_not_ai(parent); cut_takeovers = takeovers;
        cut_frontier = outbox.frontier(); cut_floor = outbox.lane_floor();
        cut_identities = {parent.next_entity_id(), parent.next_native_invasion_id()};
        if (outbox.schedule().apply_delay) {
            ga::OutboxBatch reservation(outbox.schedule());
            static_cast<void>(reservation.begin(ai_index.get(), cut_frontier, cut_floor, cut_identities));
            const auto end = reservation.contents().frontier;
            // GFS-A28: the one sim-cut world write, before the lane body. Preserve world allocation identities until H.
            if (auto reserved = parent.reserve_native_frontiers(cut_identities.id, end.id, cut_identities.invasion, end.invasion); !reserved)
                return reserved;
        }
        if (!lane_shell) {
            std::optional<core::Result<ga::gc::GalacticSession>> prebuilt;
            if (prepared_shell.valid()) prebuilt.emplace(prepared_shell.get());
            auto created = prebuilt && *prebuilt ? std::move(*prebuilt) : ga::gc::GalacticSession::create_lane_shell(parent);
            if (!created) return core::Result<void>::failure(created.error());
            lane_shell.emplace(std::move(created).value());
        }
        {
            const gc_profile::Scope refresh_scope(gc_profile::Phase::ai_cut_lane_refresh);
            if (auto refreshed = lane_shell->refresh_lane(parent); !refreshed) return refreshed;
        }
        actions->capture_conflict_inputs();
        // A late body checks the world (the observation oracle) and the publication latch from its own start, not from the cut.
        if (late_inline()) return core::Result<void>::success();
        return begin_body_guard(parent);
    }
    // The observation oracle's world bytes and the sim-side latch that a body publishes nothing outside its shell, from the body's start.
    core::Result<void> begin_body_guard(ga::gc::GalacticSession& parent) {
        if (providers.observe) cut_world_state = parent.canonical_state_bytes();
        auto guard = parent.begin_native_output_phase();
        if (!guard) return core::Result<void>::failure(guard.error());
        cut_output_guard = std::move(guard).value();
        return core::Result<void>::success();
    }
    // True when the body wrote the live world (the cut's publication latch is set); the fault is recorded on the cut's guard. A phase
    // counts a recorded fault once whoever asks (NativeOutputPhase::record_fault keeps a flag, covered by the production state test),
    // so a caller that records the same guard again after this (the commit failure path) never double counts.
    bool reject_live_publication() noexcept {
        if (!cut_output_guard || !cut_output_guard->published()) return false;
        cut_output_guard->record_fault();
        return true;
    }
    void check_body_world() {
        if (cut_world_state && *cut_world_state != galaxy_->canonical_state_bytes()) ++apply_tally->body_live_writes;
    }
    std::uint64_t sequence{};
    LaneRole<auth::ScriptScheduler*> active_scripts{};
    // Borrowed from the installed GameSession parent. Native listeners die with
    // that session; fresh install and checkpoint reconstruction both rebind it.
    auth::ScriptScheduler* retained_scripts{}; // Survives native phase cleanup.
    auth::ScriptScheduler* object_scripts{}; // The world objects' scripts, borrowed the same way; sim thread only.
    // WGA-489: a finished script keeps its attachment and loses its instance. An object the scheduler has not attached yet
    // counts as running: the original attaches at creation.
    [[nodiscard]] std::shared_ptr<const std::vector<sim::EntityId>> read_hero_scripts(const ga::gc::GalacticSnapshot& snapshot) const {
        auto out = std::make_shared<std::vector<sim::EntityId>>();
        if (!object_scripts || !setup->content) return out;
        const auto* movement = snapshot.movement();
        std::optional<std::vector<std::uint64_t>> instances;
        std::vector<auth::ObjectScript> attached;
        *out = ai::hero_script_holders(*setup->content, snapshot.actor_records(),
            movement ? std::span<const ga::gc::MovementContents>(movement->contents) : std::span<const ga::gc::MovementContents>{}, [&](sim::EntityId hero) {
            if (!instances) { instances = object_scripts->instances(); attached = object_scripts->object_scripts(); }
            const auto id = GalacticObjectScripts::instance_base + hero;
            if (std::binary_search(instances->begin(), instances->end(), id)) return true;
            const auto at = std::lower_bound(attached.begin(), attached.end(), id, [](const auto& row, auto key) { return row.instance < key; });
            return at == attached.end() || at->instance != id;
        });
        return out;
    }
    LaneRole<const sim::PartitionExecutor*> active_executor{};
    // S9b: a player's decision chain (run()) is handed pass_executor, never the pool: bulk work it needs and
    // can share is built before the first player by prepare_path_tables(), the rest is player-owned and
    // runs inline, as it will inside a player partition.
    ga::DecisionPassExecutor pass_executor;
    inline static thread_local const Runtime* decision_owner_{};
    inline static thread_local ga::gc::PlayerId decision_player_{};
    struct PathTable {
        std::uint64_t frame{};
        ga::ExecutionRouteInput input; // A: what the build read at the barrier start
        ga::ExecutionRouteBuild build;
    };
    const sim::PartitionExecutor& workers() const noexcept {
        return decision_owner_ == this ? static_cast<const sim::PartitionExecutor&>(pass_executor) : *setup->executor;
    }
    [[nodiscard]] const sim::PartitionExecutor* current_executor() const noexcept {
        return decision_owner_ == this ? &pass_executor : active_executor.get();
    }
    class DecisionPass {
    public:
        explicit DecisionPass(Runtime& owner, ga::gc::PlayerId player)
            : previous_(decision_owner_), previous_player_(decision_player_), actions_(owner.actions.get(), &owner.pass_executor) {
            decision_owner_ = &owner; decision_player_ = player;
        }
        DecisionPass(const DecisionPass&) = delete;
        DecisionPass& operator=(const DecisionPass&) = delete;
        ~DecisionPass() { decision_owner_ = previous_; decision_player_ = previous_player_; }
    private:
        const Runtime* previous_{};
        ga::gc::PlayerId previous_player_{};
        ga::NativeActions::ExecutorScope actions_;
    };
    std::shared_ptr<const ai::GalacticConnectivity> connectivity{std::make_shared<const ai::GalacticConnectivity>()};
    std::shared_ptr<const ai::GalacticConnectivity> route_source, combined_routes;
    struct RoutePublication {
        std::uint64_t revision{};
        const ai::GalacticExecutionRoute* source{};
        std::shared_ptr<const std::vector<ai::GalacticExecutionRoute>> rows{};
    };
    std::map<ga::gc::PlayerId, RoutePublication> route_publications;
    struct EconomyCopy {
        std::mutex economy_mutex;
        std::shared_ptr<const std::vector<ai::GalacticBudgetPlayer>> budget_players;
        std::optional<std::uint64_t> budget_players_revision;
        std::weak_ptr<const ai::GalacticEconomyRuntime> last_economy;
        std::uint64_t economy_revision{};
        std::uint64_t economy_tick{};
        std::uint64_t economy_engine_revision{};
        std::optional<std::uint64_t> economy_production_revision;
        bool economy_production_present{}, economy_build_tasks_ready{};
        bool build_budgets_cached{};
        std::uint64_t build_engine_revision{}, build_funding_revision{};
        std::optional<std::uint64_t> build_production_revision;
        GalacticAiRuntimeProviders::BuildBudgetPublication copied_build_budgets;
    };
    struct PlayerRuntimeState {
        std::shared_ptr<foc::tactical_ai_detail::ScriptEvaluators> evaluators;
        std::map<ga::gc::PlayerId, std::vector<ai::EvaluatedFundingTemplate>> initial;
        std::map<ga::gc::PlayerId, PathTable> path_tables;
        // A mod can query another player's perception during its own decision chain. Keep that reader's
        // projection separate, including human/neutral readers which have no native AI PlayerState.
        std::map<ga::gc::PlayerId, EconomyCopy> economy;
    };
    // Key zero is the serial boundary/battle-reader copy; decision chains own their selected-player entry.
    std::map<ga::gc::PlayerId, PlayerRuntimeState> player_runtime;
    bool build_tasks_ready{};
    void clear_path_tables() {
        for (auto& [player, slice] : player_runtime) { static_cast<void>(player); slice.path_tables.clear(); }
    }

    core::Result<std::shared_ptr<const ai::GalacticEconomyRuntime>> copy_economy() {
        using Result = core::Result<std::shared_ptr<const ai::GalacticEconomyRuntime>>;
        if (!galaxy_ || !world->available()) return absent<std::shared_ptr<const ai::GalacticEconomyRuntime>>("completed economy world");
        auto& memo = player_runtime.at(decision_owner_ == this ? decision_player_ : 0).economy.at(engine->build_budget_reader());
        auto& economy_mutex = memo.economy_mutex;
        auto& budget_players = memo.budget_players;
        auto& budget_players_revision = memo.budget_players_revision;
        auto& last_economy = memo.last_economy;
        auto& economy_revision = memo.economy_revision;
        auto& economy_tick = memo.economy_tick;
        auto& economy_engine_revision = memo.economy_engine_revision;
        auto& economy_production_revision = memo.economy_production_revision;
        auto& economy_production_present = memo.economy_production_present;
        auto& economy_build_tasks_ready = memo.economy_build_tasks_ready;
        auto& build_budgets_cached = memo.build_budgets_cached;
        auto& build_engine_revision = memo.build_engine_revision;
        auto& build_funding_revision = memo.build_funding_revision;
        auto& build_production_revision = memo.build_production_revision;
        auto& copied_build_budgets = memo.copied_build_budgets;

        const auto lock = [&] {
            gc_profile::Scope wait_scope(gc_profile::Phase::economy_lock_wait);
            return std::unique_lock(economy_mutex);
        }();
        const auto tick = world->completed_tick(); const auto revision = funding->state_revision();
        const auto engine_revision = engine->native_state_revision();
        const auto production_revision = actions ? actions->state_revision() : std::optional<std::uint64_t>{};
        const auto task_revision = engine->galactic_build_tasks_revision();
        const auto purchase_revision = actions ? std::optional<std::uint64_t>{actions->build_state_revision()} : std::nullopt;
        const bool production_present = static_cast<bool>(actions);
        const bool tracked_production = !production_present || production_revision.has_value();
        if (tracked_production && tick == economy_tick && revision == economy_revision && engine_revision == economy_engine_revision
            && production_revision == economy_production_revision && production_present == economy_production_present
            && build_tasks_ready == economy_build_tasks_ready)
            if (auto previous = last_economy.lock()) return Result::success(std::move(previous));
        auto next = std::make_shared<ai::GalacticEconomyRuntime>();
        const auto& saved = funding->state();
        next->completed_tick = tick; next->timeline = saved.timeline;
        next->base_credits.clear();
        const auto& fiscal = win().setup().fiscal;
        const auto& abilities = win().setup().ability_host;
        const auto economy_snapshot = win().snapshot();
        const auto* control = economy_snapshot->control();
        if (fiscal) for (const auto& at : fiscal->planets) {
            auto credits = at.credits;
            if (control && abilities) {
                const auto surface = std::find_if(control->planets.begin(), control->planets.end(),
                    [&](const auto& row) { return row.planet == at.planet; });
                if (surface != control->planets.end() && surface->destroyed) {
                    const auto ruined = std::find_if(abilities->ruined_income.begin(), abilities->ruined_income.end(),
                        [&](const auto& row) { return row.planet == at.planet; });
                    if (ruined != abilities->ruined_income.end()) credits = ruined->credits;
                }
            }
            // WGA-449: copy the existing fiscal/destruction owner's base
            // getter, before modifiers, and retain its native integer value.
            next->base_credits.emplace(at.planet, static_cast<std::int32_t>(script::numeric::from_fixed(credits)));
        }
        // Clock changes publish only this small header. Retained budget records
        // and the producer's immutable build heads are shared across boundaries.
        if (!budget_players || budget_players_revision != revision) {
            auto rows = std::make_shared<std::vector<ai::GalacticBudgetPlayer>>();
            rows->reserve(setup->perception.players.size());
            for (const auto& player : setup->perception.players) {
                ai::GalacticBudgetPlayer out; out.player = player.player;
                const auto ledger = saved.find(out.player);
                out.income = script::numeric::from_fixed(ledger == saved.end() ? saved.constructor_income : ledger->second.last_service_income);
                if (ledger != saved.end()) for (const auto& [category, values] : ledger->second.categories)
                    out.categories[category] = {script::numeric::from_fixed(values.income), script::numeric::from_fixed(values.cash),
                        script::numeric::from_fixed(values.share)};
                rows->push_back(std::move(out));
            }
            budget_players = std::move(rows); budget_players_revision = revision;
        }
        next->budget_publication = budget_players;
        next->build_tasks_complete = false;
        if (build_tasks_ready && actions && providers.build_budgets) {
            if (!build_budgets_cached || build_engine_revision != task_revision
                || build_funding_revision != revision || build_production_revision != purchase_revision) {
                auto builds = providers.build_budgets(*engine, *actions, *funding);
                if (!builds) return Result::failure(builds.error());
                if (!builds.value()) return absent<std::shared_ptr<const ai::GalacticEconomyRuntime>>("immutable complete build-head publication");
                copied_build_budgets = std::move(builds).value(); build_budgets_cached = true;
                build_engine_revision = task_revision; build_funding_revision = revision;
                build_production_revision = purchase_revision;
            }
            next->build_publication = copied_build_budgets;
            next->build_tasks_complete = true;
        } else {
            build_budgets_cached = false; copied_build_budgets.reset();
        }
        economy_revision = revision; economy_tick = tick; last_economy = next;
        economy_engine_revision = engine_revision; economy_production_revision = production_revision;
        economy_production_present = production_present; economy_build_tasks_ready = build_tasks_ready;
        return Result::success(std::move(next));
    }
    core::Result<void> publish_economy() {
        auto copied = copy_economy();
        return copied ? world->bind_economy_runtime(std::move(copied).value()) : core::Result<void>::failure(copied.error());
    }

    core::Result<void> publish_freestore() {
        return providers.publish_freestore
            ? providers.publish_freestore(*actions, *pool, *win().snapshot(), workers()) : core::Result<void>::success();
    }

    // The execution copy is archival. Readers use their player's native pool and
    // Engine reservations; copy changed archival rows only after the Lua/native commit.
    core::Result<void> synchronize_reservations() {
        gc_profile::Scope profile_scope(gc_profile::Phase::prepare_reservations);
        std::optional<ga::ExecutionRetainedState> state;
        std::map<sim::EntityId, std::uint64_t> reservations;
        const bool fixture = !pool->pool->qualified;
        for (const auto& selection : setup->lifecycle.players) {
            // Engine initialization precedes fresh route initialization.
            const auto row = retained.find(selection.player);
            if (row == retained.end()) continue;
            auto copied = engine->galactic_execution_reservations(selection.player);
            if (!copied) return core::Result<void>::failure(copied.error());
            if (row->second.reservations != copied.value()) {
                if (!state) state = retained;
                state->at(selection.player).reservations = copied.value();
            }
            if (fixture) for (const auto& [object, plan] : copied.value())
                if (!reservations.emplace(object, plan).second) return absent<void>("unique execution reservation owner");
        }
        if (state) if (auto replaced = execution->replace_retained(std::move(*state)); !replaced) return replaced;
        // Qualified membership and reservation lifetime belong to NativeActions.
        // E retains its own Engine associations; its copied map cannot reseed a pool.
        if (!pool->pool->qualified && pool->pool->reservations != reservations) {
            auto copied = std::make_shared<ga::FreestorePool>(*pool->pool);
            copied->reservations = std::move(reservations); pool->pool = std::move(copied);
        }
        return providers.publish_freestore
            ? providers.publish_freestore(*actions, *pool, *win().snapshot(), workers()) : core::Result<void>::success();
    }

    std::shared_ptr<const ai::GalacticConnectivity> route_publication() {
        bool changed = route_source != connectivity || route_publications.size() != routes.size();
        for (auto at = route_publications.begin(); at != route_publications.end(); )
            if (!routes.contains(at->first)) at = route_publications.erase(at); else ++at;
        for (const auto& [player, route] : routes) {
            auto& memo = route_publications[player];
            if (!memo.rows || memo.revision != route.revision || memo.source != route.rows.data()) {
                memo.revision = route.revision; memo.source = route.rows.data();
                memo.rows = std::make_shared<const std::vector<ai::GalacticExecutionRoute>>(route.rows);
                changed = true;
            }
        }
        if (!changed && combined_routes) return combined_routes;
        auto published = std::make_shared<ai::GalacticConnectivity>(*connectivity);
        published->execution_routes.clear(); published->player_routes.clear();
        published->execution_available = !routes.empty();
        // The publication keeps the base connectivity revision: route generations do not enter it. It is the key on which the
        // world drops its cached connectivity rows (bind_connectivity), and those rows read only the base publication (trade
        // and radius neighbourhood, island paths), never execution routes. On the async schedule a route refresh lands in a
        // player frontier only; folding it in made the root drop at the next window start, which the reference schedule never
        // does and a load cannot reproduce.
        for (const auto& [player, route] : routes) {
            published->execution_available = published->execution_available && route.available;
            published->player_routes.emplace(player, route_publications.at(player).rows);
        }
        route_source = connectivity; combined_routes = std::move(published);
        return combined_routes;
    }
    core::Result<void> publish_routes(const sim::PartitionExecutor& executor) {
        gc_profile::Scope profile_scope(gc_profile::Phase::publish_routes);
        const auto lifecycle = manager.lock();
        if (lifecycle) world->set_perception_period(lifecycle->service_periods()[static_cast<std::size_t>(ga::Service::perception)]);
        return world->bind_publication(win().snapshot(), route_publication(), executor, win().completed_tick(), win().next_entity_id(),
            lifecycle && lifecycle->perception_due(win().completed_tick() + virtual_offset.get()));
    }
    // WGA-80 (GalacticAiRuntimeSetup::human_perception): the part of the AI's window that perception needs, without a deciding player.
    // The world's notices reach their stamps, the world binds the completed galaxy and the engine holds its planets as targets. No
    // lifecycle, funding or free store service runs, no script starts, nothing is drawn and no identity is reserved in the galaxy.
    [[nodiscard]] bool human_perception_due(std::uint64_t completed_tick) const {
        return !engine->galactic_players_ready() || completed_tick % outbox.schedule().batch_ticks == 0;
    }
    core::Result<void> publish_human_perception(const sim::PartitionExecutor& executor, auth::ScriptScheduler& scripts) {
        struct Scope { // what the world delivers applies at once, as inside an AI window
            Runtime& owner;
            Scope(Runtime& value, const sim::PartitionExecutor& workers) : owner(value) {
                owner.window_open.get() = true; owner.active_executor.get() = &workers;
            }
            ~Scope() { owner.window_open.get() = false; owner.active_executor.get() = nullptr; }
            Scope(const Scope&) = delete; Scope& operator=(const Scope&) = delete;
        } scope(*this, executor);
        if (auto drained = drain_inbox(); !drained) return drained;
        if (story_globals.active()) engine->replace_globals(story_globals.values()); // what an evaluator script reads
        auto prepared = prepare_connectivity(win(), executor);
        if (!prepared) return core::Result<void>::failure(prepared.error());
        connectivity = std::move(prepared).value();
        if (auto published = publish_routes(executor); !published) return published;
        sequence = 0;
        return engine->begin_galactic_barrier(*world, {win().completed_tick(), win().galactic_frame()}, scripts, sequence, {});
    }
    // WGA-80, #13520: the live galaxy for the questions of the battle in progress. It keeps the last connectivity publication: a new one
    // would spend the AI's own producer cadence. Only the stealth fleets, which a bind reads from it, are those of this galaxy, so a
    // machine that ran on and one that loaded bind the same.
    core::Result<void> bind_battle_galaxy(const sim::PartitionExecutor& executor) {
        if (!connectivity) return core::Result<void>::success(); // no AI step yet: nothing answers
        const auto snapshot = win().snapshot();
        std::set<sim::EntityId> stealth;
        for (const auto& fleet : snapshot->fleets()) {
            const auto skipped = snapshot->fleet_combat_skip(fleet.id);
            if (!skipped) return core::Result<void>::failure(skipped.error());
            if (skipped.value()) stealth.insert(fleet.id);
        }
        auto publication = route_publication();
        if (publication->stealth_fleets != stealth) {
            auto updated = std::make_shared<ai::GalacticConnectivity>(*publication);
            updated->stealth_fleets = std::move(stealth); publication = std::move(updated);
        }
        return world->bind_publication(snapshot, std::move(publication), executor, win().completed_tick(), win().next_entity_id());
    }
    core::Result<void> publish_refreshed_routes(const sim::PartitionExecutor& executor) {
        const auto published = route_publication();
        auto routes_published = world->publish_execution_route_generations(published->execution_available, published->revision, published->player_routes);
        if (!routes_published) return routes_published;
        return world->publish_path_coefficients(executor);
    }
    // The reader must outlive the provider's use of it (the provider keeps it for its phase reads): the runtime passes its input.
    core::Result<std::shared_ptr<const ai::GalacticConnectivity>> prepare_connectivity(
        const GalacticAiWorldReader& parent, const sim::PartitionExecutor& executor) {
        if (providers.prepare_connectivity_publication)
            return providers.prepare_connectivity_publication(parent, *world, *engine, executor);
        auto prepared = providers.prepare_connectivity(parent, *world, *engine, executor);
        using Result = core::Result<std::shared_ptr<const ai::GalacticConnectivity>>;
        return prepared ? Result::success(std::make_shared<const ai::GalacticConnectivity>(std::move(prepared).value()))
            : Result::failure(prepared.error());
    }
    // Standalone deadline phase: the caller supplies the prepass executor. No
    // active service/partition is needed; run() uses the same seam in the current
    // sequential player chain to retain its exact perception-read boundary.
    core::Result<void> prepare_path_table(ga::gc::PlayerId player, std::uint64_t frame, const sim::PartitionExecutor& executor) {
        const auto reads = world->owner_reads();
        const auto route = routes.find(player);
        if (route == routes.end()) return absent<void>("initialized execution finder");
        if (route->second.next_refresh > frame) return core::Result<void>::success();
        return update_routes(player, frame, false, executor);
    }
    // The execution graph of a refresh: the player's planets in their retained order (WGA-27/77). It reads the
    // snapshot, the player's usability and its cached enemy-space perception, and writes only those caches.
    // `read_only` reads the same facts without writing the perception cache or visibility rows (the prepass and
    // the diagnostic reads; only the player's own refresh in its chain may write them, in its sequential order).
    core::Result<ga::ExecutionRouteInput> refresh_input(ga::gc::PlayerId player, const ga::ExecutionRetainedPlayer& row, bool read_only) {
        const auto snapshot = win().snapshot();
        auto source = read_only ? providers.execution_input_read_only(player, *snapshot, *world, *engine)
            : providers.execution_input(player, *snapshot, *world, *engine, nullptr);
        if (!source) return core::Result<ga::ExecutionRouteInput>::failure(source.error());
        auto input = std::move(source).value();
        if (input.player != player) return absent<ga::ExecutionRouteInput>("execution input player identity");
        if (!row.initialized || input.planets.size() != row.node_order.size()) return absent<ga::ExecutionRouteInput>("retained execution node domain");
        auto ordered = ga::retained_execution_order(input.planets, row.node_order);
        if (!ordered) return absent<ga::ExecutionRouteInput>("retained execution node identity");
        input.planets = std::move(*ordered); input.maximum_distance = row.maximum_distance;
        return core::Result<ga::ExecutionRouteInput>::success(std::move(input));
    }
    // Bit-exact equality of two path-table inputs (the build is a pure function of the input).
    static bool same_input(const ga::ExecutionRouteInput& a, const ga::ExecutionRouteInput& b) {
        if (a.player != b.player || a.maximum_distance.repr != b.maximum_distance.repr || a.trade_routes != b.trade_routes
            || a.planets.size() != b.planets.size()) return false;
        for (std::size_t i = 0; i < a.planets.size(); ++i) {
            const auto& x = a.planets[i]; const auto& y = b.planets[i];
            if (x.planet != y.planet || !(x.position == y.position) || x.layer_z_adjust.repr != y.layer_z_adjust.repr
                || x.enemy_space_power.repr != y.enemy_space_power.repr
                || x.nonallied_starbase_power.repr != y.nonallied_starbase_power.repr || x.usable != y.usable) return false;
        }
        return true;
    }
    // S9b prepass over S_t, before the first player's chain: the path table of every player whose execution
    // service runs this barrier and whose own deadline has passed, built from the barrier-start input A (read
    // without writing the perception cache). The build is the bulk part of a refresh. The chain still reads its
    // input at the point GFS-A02 always read it (update_routes) and installs the prebuilt table only when that
    // input equals A bit for bit; otherwise it builds from its own input as before, so the result never depends
    // on the prepass. A player whose perception service runs in the same barrier is left to its own chain (that
    // service refreshes the cache the table reads). A refusal here is left to the player's own service, which
    // reports it at the same point as before.
    core::Result<void> prepare_path_tables(const sim::PartitionExecutor& executor, const ga::gc::GalacticTick& tick) {
        clear_path_tables();
        const auto lifecycle = manager.lock();
        if (!lifecycle || !providers.execution_input_read_only) return core::Result<void>::success();
        const auto frame = virtual_frame();
        const auto sync = tick.completed_tick + virtual_offset.get();
        for (const auto& [player, route] : routes) {
            auto& path_tables = player_runtime.at(player).path_tables;
            const auto row = retained.find(player);
            if (row == retained.end() || route.next_refresh > frame || !lifecycle->service_due(player, ga::Service::execution, sync)
                || lifecycle->service_due(player, ga::Service::perception, sync)) continue;
            gc_profile::Scope profile_scope(gc_profile::Phase::path_table_prepass); // one call per table built
            auto input = refresh_input(player, row->second, true);
            if (!input) continue;
            auto built = ga::build_execution_routes(input.value(), executor, route.memo);
            if (!built) continue;
            path_tables.insert_or_assign(player, PathTable{frame, std::move(input).value(), std::move(built).value()});
        }
        return core::Result<void>::success();
    }
    core::Result<void> update_routes(ga::gc::PlayerId player, std::uint64_t frame, bool initialize, const sim::PartitionExecutor& executor) {
        auto& path_tables = player_runtime.at(player).path_tables;
        // Route writes validate archival reservations against the live Engine.
        // A goal may have released its holds earlier in this barrier.
        if (auto synchronized = synchronize_reservations(); !synchronized) return synchronized;
        auto state = retained;
        auto& row = state[player];
        const auto prepared = initialize ? path_tables.end() : path_tables.find(player);
        auto source = providers.execution_input(player, *win().snapshot(), *world, *engine, nullptr);
        if (!source) return core::Result<void>::failure(source.error());
        auto input = std::move(source).value();
        if (input.player != player) return absent<void>("execution input player identity");
        if (!initialize) {
            if (!row.initialized || input.planets.size() != row.node_order.size()) return absent<void>("retained execution node domain");
            auto ordered = ga::retained_execution_order(input.planets, row.node_order);
            if (!ordered) return absent<void>("retained execution node identity");
            input.planets = std::move(*ordered); input.maximum_distance = row.maximum_distance;
        }
        const bool offered = prepared != path_tables.end() && prepared->second.frame == frame;
        const bool prebuilt = offered && same_input(prepared->second.input, input);
        const auto existing = routes.find(player);
        auto staged = existing == routes.end() ? ga::ExecutionRoutes{} : existing->second;
        const auto producer = [&, previous = staged.memo](const sim::PartitionExecutor& workers_) -> core::Result<std::optional<ga::ExecutionRouteBuild>> {
            using Built = core::Result<std::optional<ga::ExecutionRouteBuild>>;
            if (prebuilt) return Built::success(std::move(prepared->second.build));
            auto built = ga::build_execution_routes(input, workers_, previous);
            if (!built) return Built::failure(built.error());
            return Built::success(std::move(built).value());
        };
        if (initialize) {
            const auto& players = setup->perception.players;
            const auto found = std::find_if(players.begin(), players.end(), [player](const auto& p) { return p.player == player; });
            if (found == players.end()) return absent<void>("execution player index");
            const auto count = static_cast<std::uint32_t>(std::count_if(players.begin(), players.end(), [](const auto& p) { return !p.human; }));
            if (auto initialized = ga::initialize_execution_matrix(staged, frame, count,
                static_cast<std::uint32_t>(found - players.begin()), executor, producer); !initialized) return initialized;
            row.initialized = row.finder_present = true; row.maximum_distance = input.maximum_distance;
            row.node_order.clear(); for (const auto& planet : input.planets) row.node_order.push_back(planet.planet);
        } else {
            auto refreshed = ga::publish_execution_routes(staged, frame, true, executor, producer);
            if (!refreshed) return core::Result<void>::failure(refreshed.error());
            if (!refreshed.value()) return core::Result<void>::success();
        }
        row.next_refresh = staged.next_refresh;
        if (auto replaced = execution->replace_retained(std::move(state)); !replaced) return replaced;
        execution->replace_route(player, std::move(staged));
        if (prepared != path_tables.end()) path_tables.erase(prepared);
        return publish_refreshed_routes(executor);
    }

    core::Result<std::vector<ai::EvaluatedFundingTemplate>> evaluate(ga::gc::PlayerId player, const ga::TemplatePolicy& policy) {
        const DecisionPass decision_pass(*this, player);
        std::map<int, ai::EvaluatedFundingTemplate> grouped;
        const auto selected = std::find_if(setup->lifecycle.players.begin(), setup->lifecycle.players.end(),
            [player](const auto& row) { return row.player == player; });
        if (selected == setup->lifecycle.players.end()) return absent<std::vector<ai::EvaluatedFundingTemplate>>("selected funding player");
        const auto queries = ai::GalacticQueries(*engine, *world);
        const ga::QueryContext context{player, selected->enemy, selected->human, {}, {}, ga::Mode::galactic};
        const auto current = funding->ledger(player);
        std::vector<ai::FundingEquationOutput> outputs;
        std::vector<std::pair<int, std::size_t>> evaluated;
        for (const auto& [name, setting] : policy.equations) {
            auto& row = grouped[setting.priority]; row.priority = setting.priority;
            const auto category = data.goal_categories.find(name);
            if (category == data.goal_categories.end()) return absent<std::vector<ai::EvaluatedFundingTemplate>>("funding category " + name);
            if (!setting.value.empty()) {
                auto value = queries.equation(setting.value, context);
                // WGA-421: this consumer initializes the equation output from
                // the current share and ignores failed evaluation. Fresh
                // categories start at zero; query/Lua failure stays distinct.
                outputs.push_back({category->second, value ? std::optional{value.value()} : std::nullopt});
                evaluated.emplace_back(setting.priority, row.equations.size());
            }
            row.equations.push_back({category->second, std::nullopt});
        }
        auto converted = ai::funding_equation_weights(current.get(), outputs);
        if (!converted) return core::Result<std::vector<ai::EvaluatedFundingTemplate>>::failure(converted.error());
        for (std::size_t index = 0; index < evaluated.size(); ++index)
            grouped.at(evaluated[index].first).equations.at(evaluated[index].second).weight = converted.value()[index];
        for (const auto& [name, setting] : policy.allowances) {
            auto& row = grouped[setting.priority]; row.priority = setting.priority;
            const auto category = data.goal_categories.find(name);
            if (category == data.goal_categories.end()) return absent<std::vector<ai::EvaluatedFundingTemplate>>("allowance category " + name);
            auto fixed = script::numeric::to_fixed(setting.value);
            if (!fixed) return core::Result<std::vector<ai::EvaluatedFundingTemplate>>::failure(fixed.error());
            row.allowances.push_back({category->second, fixed.value()});
        }
        std::vector<ai::EvaluatedFundingTemplate> result;
        for (auto& [priority, row] : grouped) { static_cast<void>(priority); result.push_back(std::move(row)); }
        return core::Result<std::vector<ai::EvaluatedFundingTemplate>>::success(std::move(result));
    }
    core::Result<void> initialize(ga::gc::PlayerId player) override {
        auto& initial = player_runtime.at(player).initial;
        if (auto selected = select_native_player(player); !selected) return selected;
        const auto* account = world->account(player);
        if (!account || !initial.contains(player)) return absent<void>("initial template/account");
        // #6917: a player whose AI type a control switch replaced already holds its ledger, routes and qualified free store. The new
        // instance starts from the new type's initial template on that ledger (its equations and allowances start over) and creates only
        // the new type's own free store script.
        const bool retyped = funding->ledger(player) != nullptr;
        auto result = [&]() -> core::Result<void> {
            if (!retyped) return funding->initialize(player, initial.at(player), account->credits);
            if (auto cleared = funding->clear_equations(player); !cleared) return cleared;
            for (const auto& row : initial.at(player)) if (auto applied = funding->apply_template(player, row); !applied) return applied;
            return core::Result<void>::success();
        }();
        if (result) {
            initial.erase(player);
            const auto lifecycle = manager.lock();
            if (!active_scripts.get() || !lifecycle) return absent<void>("fresh freestore host");
            if (!retyped)
                if (auto initialized = update_routes(player, virtual_frame(), true, *current_executor()); !initialized) return initialized;
            const auto module = lifecycle->freestore(player);
            if (!module.empty()) {
                // Player identities occupy the freestore instance domain; plans
                // use the shared engine's separate first_plan_instance domain.
                bool syntax_error = false;
                if (auto created = active_scripts.get()->create_instance(player, "Data/Scripts/FreeStore/" + std::string(module) + ".lua", &syntax_error); !created) {
                    // Owner rule 12-08 (never stricter than retail; audit S1): a freestore script that cannot load for any cause of its
                    // own content (syntax, bytecode, a failing root chunk, a module outside the manifest, a missing file, a spent
                    // budget) leaves that player without a freestore and the game goes on, exactly as for a syntax error. Only the
                    // host's own refusals (session_abort, invalid_request, ...) still end the session.
                    if (!syntax_error && !auth::codes::is_script_content_fault(created.error().code)) return created;
                    note_diagnostic("galactic freestore disabled for player " + std::to_string(player) + ": " + created.error().message);
                } else if (auto attached = ga::attach_freestore(*active_scripts.get(), {player, player}, true); !attached) return attached;
                else if (!retyped) lifecycle->open_startup_window(player); // WGA-496: the starting units arrive before the AI is initialized
            }
            if (providers.initialize_freestore && !retyped) {
                if (auto initialized = providers.initialize_freestore(player, *actions, *win().snapshot(), *current_executor()); !initialized) return initialized;
                if (providers.publish_freestore)
                    if (auto published = providers.publish_freestore(*actions, *pool, *win().snapshot(), *current_executor()); !published) return published;
            }
        }
        return result;
    }
    core::Result<void> clear_equations(ga::gc::PlayerId player) override {
        if (auto selected = select_native_player(player); !selected) return selected;
        return funding->clear_equations(player);
    }
    core::Result<void> apply_funding_writes(ga::gc::PlayerId player, const ga::TemplatePolicy& policy) override {
        if (auto selected = select_native_player(player); !selected) return selected;
        auto rows = evaluate(player, policy);
        if (!rows) return core::Result<void>::failure(rows.error());
        for (const auto& row : rows.value()) if (auto applied = funding->apply_template(player, row); !applied) return applied;
        return core::Result<void>::success();
    }
    core::Result<void> apply_policy(ga::gc::PlayerId player, const ga::TemplatePolicy& policy, ga::PolicyWrite write) override {
        auto& initial = player_runtime.at(player).initial;
        if (auto selected = select_native_player(player); !selected) return selected;
        if (auto applied = engine->apply_galactic_policy(player, policy); !applied) return applied;
        if (write == ga::PolicyWrite::ordinary) return core::Result<void>::success();
        auto rows = evaluate(player, policy);
        if (!rows) return core::Result<void>::failure(rows.error());
        if (write == ga::PolicyWrite::initial) initial[player] = std::move(rows).value();
        else for (const auto& row : rows.value()) if (auto applied = funding->apply_template(player, row); !applied) return applied;
        return core::Result<void>::success();
    }
    core::Result<void> run(const ga::ServiceInput& input, auth::ScriptScheduler& scripts) override {
        if (auto selected = select_native_player(input.player); !selected) return selected;
        const auto reads = world->owner_reads();
        const auto* barrier_executor = active_executor.get();
        if (input.service == ga::Service::execution && !barrier_executor) return absent<void>("admitted execution worker adapter");
        const DecisionPass decision_pass(*this, input.player);
        if (auto published = publish_freestore(); !published) return published;
        if (input.service == ga::Service::execution) {
            // The table is the prepass's (prepare_path_tables). A refresh it did not take builds here and keeps the
            // barrier executor: the one right after this player's own initialization in the campaign's first
            // barrier (initialization is its own serial step) and the one in a barrier where the player's
            // perception service also runs (see prepare_path_tables).
            if (auto refreshed = prepare_path_table(input.player, input.clocks.mode, *barrier_executor); !refreshed) return refreshed;
            // WGA-405: execution assignment precedes cleanup/native landing.
            if (auto assigned = engine->service_galactic_system(input.player, input.service, scripts, sequence); !assigned) return assigned;
            const auto lifecycle = manager.lock();
            if (!lifecycle) return absent<void>("live freestore manager");
            if (!lifecycle->freestore(input.player).empty()) {
                // GFS-A04/A11, GFC-A04/A11: the admitted native execution
                // frontier precedes Lua's separately authored rate checks.
                const auto native_frontier = pool->pool;
                if (native_frontier->qualified) {
                    for (const auto& actor : native_frontier->objects) {
                        const auto* facts = actions->qualified_freestore().facts(actor.id);
                        if (actor.owner != input.player || !facts || !facts->tracked_movement
                            || !actions->qualified_freestore().contains(input.player, actor.id)) continue;
                        if (auto cleaned = actions->service_freestore_movement(input.player, actor.id); !cleaned) return cleaned;
                    }
                    if (providers.publish_freestore)
                        if (auto published = providers.publish_freestore(*actions, *pool, *win().snapshot(), *current_executor()); !published) return published;
                    if (auto landed = actions->service_freestore_landing(input.player, *pool->pool, *current_executor()); !landed) return landed;
                    if (providers.publish_freestore)
                        if (auto published = providers.publish_freestore(*actions, *pool, *win().snapshot(), *current_executor()); !published) return published;
                }
                const auto instances = scripts.instances();
                if (std::find(instances.begin(), instances.end(), input.player) != instances.end()) {
                    auto serviced = ga::service_freestore(scripts, {input.player, input.player}, *pool->pool, input.clocks.mode,
                        pool->pool->qualified ? &actions->qualified_freestore() : nullptr);
                    if (!serviced) return serviced;
                    lifecycle->deliver_startup_window(input.player); // the starting units' added hooks are in this batch
                }
            }
        }
        if (input.service != ga::Service::execution)
            if (auto serviced = engine->service_galactic_system(input.player, input.service, scripts, sequence); !serviced) return serviced;
        return core::Result<void>::success();
    }
    core::Result<void> finish_barrier(auth::ScriptScheduler& scripts) override {
        // Deferred attaches and commands inherit every player layer. This is an
        // explicit serial tail; its final publication follows after_service.
        if (native_actions_barrier) if (auto tail = native_actions_barrier->begin_tail(); !tail) return tail;
        const auto reads = world->owner_reads();
        if (auto committed = engine->commit_galactic_events(scripts, sequence); !committed) return committed;
        world->finish_perception_queries();
        return core::Result<void>::success();
    }
    core::Result<void> after_service(auth::ServiceReport& report) override {
        if (native_actions_barrier) if (auto tail = native_actions_barrier->begin_tail(); !tail) return tail;
        const auto reads = world->owner_reads();
        // Merge evaluator diagnostics in chain order with the outer scheduler's instance-ordered lines.
        const auto previous = report.diagnostics.size();
        for (auto& [player, slice] : player_runtime) if (slice.evaluators) {
            for (auto& line : slice.evaluators->take_faction_errors()) {
                line.instance = player;
                line.tick = report.tick;
                report.diagnostics.push_back(std::move(line));
            }
        }
        if (previous != report.diagnostics.size())
            std::inplace_merge(report.diagnostics.begin(), report.diagnostics.begin() + previous, report.diagnostics.end(),
                [](const auto& a, const auto& b) { return a.instance < b.instance; });
        if (auto serviced = engine->after_service(report); !serviced) return serviced;
        if (const auto lifecycle = manager.lock()) lifecycle->close_delivered_startup_windows(); // the scripts ran the starting batch
        std::vector<auth::ScriptCommand> kept;
        kept.reserve(report.commands.size());
        for (auto& command : report.commands) {
            if (command.verb != ga::verb_freestore_move) { kept.push_back(std::move(command)); continue; }
            tail_fault_provider = static_cast<ga::gc::PlayerId>(engine->galactic_chain_owner(command.issuer));
            auto committed = actions->commit_freestore_move(command);
            if (!committed) return core::Result<void>::failure(committed.error());
        }
        tail_fault_provider.reset();
        report.commands = std::move(kept);
        if (auto synchronized = synchronize_reservations(); !synchronized) return synchronized;
        // They leave the AI at the slice's apply tick, with its intents (a batch that is not open passes them through).
        static_cast<void>(lane_batch.get().add_commands(report.commands));
        if (native_actions_barrier && !phase_active.get())
            if (auto finished = finish_native_lane(); !finished) return finished;
        return core::Result<void>::success();
    }
    core::Result<void> prepare(const sim::PartitionExecutor& executor, const ga::gc::GalacticTick& tick) {
        const auto reads = world->owner_reads();
        // Later virtual ticks of a batch read the same frozen world: the connectivity and the freestore copy are the
        // batch's. Only the publication is bound again (perception may fall due inside the batch).
        if (virtual_offset.get()) return publish_routes(executor);
        gc_profile::Scope profile_scope(gc_profile::Phase::runtime_prepare);
        {
            gc_profile::Scope freestore_scope(gc_profile::Phase::prepare_freestore);
            // The freestore pool a window validates against is the overlaid world's (the lane's pending slices included).
            const auto live_base = window_snapshot ? nullptr : win().snapshot();
            const auto& base = window_snapshot ? *window_snapshot : *live_base;
            if (providers.publish_freestore) {
                if (auto published = providers.publish_freestore(*actions, *pool, base, executor); !published) return published;
            } else {
                auto copied = ga::copy_freestore(base, providers.freestore_types, executor);
                if (!copied) return core::Result<void>::failure(copied.error());
                pool->pool = std::make_shared<const ga::FreestorePool>(std::move(copied).value());
            }
        }
        auto prepared = [&] {
            gc_profile::Scope connectivity_scope(gc_profile::Phase::prepare_connectivity);
            return prepare_connectivity(win(), executor);
        }();
        if (!prepared) return core::Result<void>::failure(prepared.error());
        connectivity = std::move(prepared).value();
        static_cast<void>(tick);
        return publish_routes(executor);
    }
};
// Async AI: the batch phase, the slices that are decided but not applied yet and the sim->AI inbox (native component
// "galactic-async"; the inbox block follows the outbox state and is absent while the inbox is empty).
// An external contributor of the composed native state: it restores with the other qualified owners and enters the
// per-tick digest through a revision-cached fingerprint, so a tick without new work does not encode the slices again.
class AsyncLaneState final : public ga::StateContributor {
public:
    static constexpr std::string_view component = async_lane_component;
    explicit AsyncLaneState(std::weak_ptr<Runtime> owner) : owner_(std::move(owner)) {}
    core::Result<ga::NativeState> capture() const override {
        const auto owner = owner_.lock();
        if (!owner) return absent<ga::NativeState>("async lane owner");
        if (foc::galactic_ai_lane_thread) { // the sim-owned lane component is not the window body's to read; its digest is never published
            ga::NativeState empty; empty.components.emplace(std::string(component), std::vector<std::uint8_t>{});
            return core::Result<ga::NativeState>::success(std::move(empty));
        }
        auto bytes = ga::encode_outbox_state(owner->outbox, owner->ai_ticks);
        if (!bytes) return core::Result<ga::NativeState>::failure(bytes.error());
        owner->inbox.encode(bytes.value());
        if (auto view = owner->billing_view.encode(bytes.value()); !view) return core::Result<ga::NativeState>::failure(view.error());
        owner->story_globals.encode(bytes.value());
        owner->stage_losses.get().encode(bytes.value());
        if (auto window = encode_finished(*owner, bytes.value()); !window) return core::Result<ga::NativeState>::failure(window.error());
        owner->takeovers.encode(bytes.value());
        ga::NativeState state; state.components.emplace(std::string(component), std::move(bytes).value());
        return core::Result<ga::NativeState>::success(std::move(state));
    }
    core::Result<void> restore(const ga::NativeState& state) override {
        const auto owner = owner_.lock();
        if (!owner) return absent<void>("async lane owner");
        owner->await_lane_discard();
        const auto found = state.components.find(std::string(component));
        if (state.version != ga::native_state_version || found == state.components.end()) return absent<void>("async lane component");
        auto decoded = ga::decode_outbox_state(found->second, true);
        if (!decoded) return core::Result<void>::failure(decoded.error());
        const auto& schedule = owner->outbox.schedule();
        if (decoded.value().schedule.batch_ticks != schedule.batch_ticks || decoded.value().schedule.apply_delay != schedule.apply_delay)
            return absent<void>("async lane schedule of this build");
        const auto tail = std::span<const std::uint8_t>(decoded.value().tail);
        auto inbox = owner->inbox.restore_prefix(tail);
        if (!inbox) return core::Result<void>::failure(inbox.error());
        auto view = owner->billing_view.restore_prefix(tail.subspan(inbox.value()));
        if (!view) return core::Result<void>::failure(view.error());
        const auto rest = tail.subspan(inbox.value() + view.value());
        auto globals = owner->story_globals.restore_prefix(rest);
        if (!globals) return core::Result<void>::failure(globals.error());
        auto losses = owner->stage_losses.get().restore_prefix(rest.subspan(globals.value()));
        if (!losses) return core::Result<void>::failure(losses.error());
        std::optional<GalacticAiFinishedWindow> window;
        auto finished = restore_finished_window_prefix(rest.subspan(globals.value() + losses.value()), schedule, window);
        if (!finished) return core::Result<void>::failure(finished.error());
        auto takeovers = owner->takeovers.restore_prefix(rest.subspan(globals.value() + losses.value() + finished.value()));
        if (!takeovers) return core::Result<void>::failure(takeovers.error());
        if (globals.value() + losses.value() + finished.value() + takeovers.value() != rest.size()) return absent<void>("async lane state framing (unknown trailing block)");
        owner->lane_batch.get().abandon(); owner->finished.get().reset(); ++owner->finished_generation.get();
        owner->pending_window.reset(); owner->cut_outbox.reset(); owner->late_start.reset(); owner->held_report.reset();
        owner->deferred_hooks.clear(); owner->defer_hooks = false;
        owner->body_isolated.get() = false; owner->body_tick.get().reset(); owner->win().close(); owner->lane_input.close();
        if (window) {
            owner->lane_batch.get().restore_closed(std::move(window->batch));
            owner->finished.get().emplace(Runtime::FinishedWindow{window->adopt_at, std::move(window->publication)});
        }
        // Saved inside a window (its cut taken, its body tick not over): the refusals in the block still wait for that tick.
        if (decoded.value().ai_ticks % schedule.batch_ticks != 0) owner->inbox.hold_restored_refusals();
        owner->inbox_tags.assign(owner->inbox.entries().size(), {});
        if (auto rebuilt = owner->rebuild_switched_types(); !rebuilt) return rebuilt;
        owner->ai_ticks = decoded.value().ai_ticks;
        owner->outbox.restore(decoded.value().frontier, decoded.value().floor, std::move(decoded.value().slices));
        return core::Result<void>::success();
    }
    core::Result<std::string> state_hash() const override {
        auto saved = capture();
        if (!saved) return core::Result<std::string>::failure(saved.error());
        return ga::native_state_hash(saved.value());
    }
    core::Result<std::string> record_sync_hash(bool cold = false) const override {
        const auto owner = owner_.lock();
        if (!owner) return absent<std::string>("async lane owner");
        if (foc::galactic_ai_lane_thread) return core::Result<std::string>::success(core::sync_state_digest(std::vector<std::uint8_t>{0x6c, 0x61, 0x6e, 0x65}));
        if (cold || cached_.empty() || generation_ != owner->outbox.generation() || inbox_generation_ != owner->inbox.generation()
            || view_generation_ != owner->billing_view.generation() || globals_generation_ != owner->story_globals.generation()
            || losses_generation_ != owner->stage_losses.get().generation() || finished_generation_ != owner->finished_generation.get()
            || takeovers_generation_ != owner->takeovers.generation()) {
            // The batch counter is hashed apart from the slices, so only a change of the slices or the inbox encodes them.
            auto bytes = ga::encode_outbox_state(owner->outbox, 0);
            if (!bytes) return core::Result<std::string>::failure(bytes.error());
            owner->inbox.encode_hashed(bytes.value());
            if (auto view = owner->billing_view.encode(bytes.value()); !view) return core::Result<std::string>::failure(view.error());
            owner->story_globals.encode(bytes.value());
            // A window's output enters what the world hashes at its adoption: the per-tick hash holds neither the finished window nor
            // its stage losses (both are saved), so it does not depend on when the window body ran.
            owner->stage_losses.get().encode_adopted(bytes.value());
            owner->takeovers.encode(bytes.value());
            cached_ = core::sync_state_digest(bytes.value()); bytes_ = bytes.value().size();
            generation_ = owner->outbox.generation(); inbox_generation_ = owner->inbox.generation();
            view_generation_ = owner->billing_view.generation(); globals_generation_ = owner->story_globals.generation();
            losses_generation_ = owner->stage_losses.get().generation(); finished_generation_ = owner->finished_generation.get();
            takeovers_generation_ = owner->takeovers.generation();
        }
        std::vector<std::uint8_t> head(cached_.begin(), cached_.end());
        for (unsigned i = 0; i < 8; ++i) head.push_back(static_cast<std::uint8_t>(owner->ai_ticks >> (i * 8U)));
        return core::Result<std::string>::success(core::sync_state_digest(head));
    }
    std::size_t record_byte_upper_bound() const noexcept override { return bytes_ + 64; }
private:
    // Step 3b: a window finished and not adopted is saved behind the stage losses (nothing while none waits).
    static core::Result<void> encode_finished(const Runtime& owner, std::vector<std::uint8_t>& bytes) {
        if (!owner.finished.get()) return core::Result<void>::success();
        return encode_finished_window(bytes, owner.finished.get()->adopt_at, owner.lane_batch.get().contents(), owner.finished.get()->publication);
    }
    std::weak_ptr<Runtime> owner_;
    mutable std::string cached_;
    mutable std::uint64_t generation_{}, inbox_generation_{}, view_generation_{}, globals_generation_{}, losses_generation_{};
    mutable std::uint64_t finished_generation_{}, takeovers_generation_{};
    mutable std::size_t bytes_{};
};
// Runtime holds a weak manager; the manager's services retain its other owners.
class Services final : public ga::Services {
public:
    explicit Services(std::shared_ptr<Runtime> owner) : owner_(std::move(owner)) {}
    core::Result<void> initialize(ga::gc::PlayerId p) override { return owner_->checked_native(owner_->initialize(p)); }
    core::Result<void> clear_equations(ga::gc::PlayerId p) override { return owner_->checked_native(owner_->clear_equations(p)); }
    core::Result<void> apply_funding_writes(ga::gc::PlayerId p, const ga::TemplatePolicy& v) override { return owner_->checked_native(owner_->apply_funding_writes(p, v)); }
    core::Result<void> apply_policy(ga::gc::PlayerId p, const ga::TemplatePolicy& v, ga::PolicyWrite w) override { return owner_->checked_native(owner_->apply_policy(p, v, w)); }
    core::Result<void> run(const ga::ServiceInput& input, auth::ScriptScheduler& scripts) override {
        return owner_->checked_native(owner_->run(input, scripts));
    }
    core::Result<void> finish_barrier(auth::ScriptScheduler& s) override { return owner_->checked_native(owner_->finish_barrier(s)); }
    core::Result<void> after_service(auth::ServiceReport& r) override { return owner_->checked_native(owner_->after_service(r)); }
private:
    std::shared_ptr<Runtime> owner_;
};
// One service attempt retains changed rows inside their actual owning writers.
// No native archive or entity-domain inventory is captured here.
struct NativePhaseAttempt {
    Runtime& owner;
    std::shared_ptr<ga::Manager> manager;
    std::unique_ptr<ga::gc::GalacticSession::NativeOutputPhase> output;
    std::unique_ptr<auth::ScriptScheduler::PhaseSavepoint> scripts;
    std::unique_ptr<ga::Manager::PhaseSavepoint> lifecycle;
    std::unique_ptr<ai::GalacticWorld::PhaseSavepoint> perception;
    std::unique_ptr<ai::GoalStateContributor::PhaseSavepoint> goals;
    std::unique_ptr<ai::GalacticFunding::PhaseSavepoint> funding;
    std::unique_ptr<ga::NativeActions::PhaseSavepoint> actions;
    std::unique_ptr<ga::LiveExecutionStateContributor::PhaseSavepoint> execution;
    std::unique_ptr<foc::AiJournal::PhaseSavepoint> journal;
    std::vector<std::unique_ptr<foc::tactical_ai_detail::ScriptEvaluators::PhaseSavepoint>> evaluators;
    std::vector<std::pair<std::shared_ptr<GalacticAiUsabilityProvider>, std::unique_ptr<GalacticAiUsabilityProvider::PhaseSavepoint>>> usability;
    decltype(Runtime::connectivity) connectivity, route_source, combined;
    decltype(Runtime::route_publications) route_publications;
    std::map<ga::gc::PlayerId, decltype(Runtime::PlayerRuntimeState::initial)> initial;
    std::uint64_t sequence{};
    std::size_t diagnostics{}, window_diagnostics{}, window_load_notes{};
    bool build_tasks{}, recoverable_external{true};

    NativePhaseAttempt(Runtime& runtime, std::shared_ptr<ga::Manager> retained_manager)
        : owner(runtime), manager(std::move(retained_manager)), connectivity(runtime.connectivity), route_source(runtime.route_source),
          combined(runtime.combined_routes), route_publications(runtime.route_publications), sequence(runtime.sequence),
          diagnostics(runtime.setup->load_diagnostics.size()), window_diagnostics(runtime.window_diagnostics.get().size()),
          window_load_notes(runtime.window_load_notes.get().size()),
          build_tasks(runtime.build_tasks_ready) {
        // Mod/player coordination headers, never a world-entity domain.
        for (const auto& [player, slice] : owner.player_runtime) initial.emplace(player, slice.initial);
        owner.phase_active.get() = true; owner.tail_fault_provider.reset(); owner.engine->reset_native_fault_context();
    }
    ~NativePhaseAttempt() {
        owner.native_actions_barrier.reset(); // unsettled attempts preserve the existing terminal refusal
        owner.abandon_open_batch();
        owner.phase_active.get() = false; owner.active_scripts.get() = nullptr; owner.active_executor.get() = nullptr;
        owner.actions->set_executor(owner.setup->executor.get()); owner.clear_path_tables();
    }
    core::Result<void> begin(auth::ScriptScheduler& scheduler, const sim::PartitionExecutor& executor) {
        const auto enlist = [](auto& token, auto begun) -> core::Result<void> {
            if (!begun) return core::Result<void>::failure(begun.error());
            token = std::move(begun).value(); return core::Result<void>::success();
        };
        if (auto result = enlist(output, owner.lane_session().begin_native_output_phase()); !result) return result;
        if (auto result = enlist(scripts, scheduler.begin_phase(executor)); !result) return result;
        if (auto result = enlist(lifecycle, manager->begin_phase()); !result) return result;
        if (auto result = enlist(perception, owner.world->begin_phase(executor)); !result) return result;
        if (auto result = enlist(goals, owner.goals->begin_phase()); !result) return result;
        if (auto result = enlist(funding, owner.funding->begin_phase()); !result) return result;
        if (auto result = enlist(actions, owner.actions->begin_phase()); !result) return result;
        // Custom providers may retain legacy external execution writers. Their
        // healthy path remains supported, but no sparse rollback can account
        // for writes that bypass this participant's owned mutators.
        if (owner.providers.execution_writers_tracked) {
            if (auto result = enlist(execution, owner.execution->begin_phase()); !result) return result;
        } else recoverable_external = false;
        if (owner.host->setup.journal) journal = owner.host->setup.journal->begin_phase();
        for (const auto& [player, slice] : owner.player_runtime) {
            static_cast<void>(player);
            if (slice.evaluators) {
                auto begun = slice.evaluators->begin_phase(executor);
                if (!begun) return core::Result<void>::failure(begun.error());
                evaluators.push_back(std::move(begun).value());
            }
        }
        for (const auto& [name, contributor] : owner.providers.external) {
            static_cast<void>(name);
            auto stock = std::dynamic_pointer_cast<GalacticAiUsabilityProvider>(contributor);
            if (!stock) { recoverable_external = false; continue; }
            auto begun = stock->begin_phase(); if (!begun) return core::Result<void>::failure(begun.error());
            usability.emplace_back(std::move(stock), std::move(begun).value());
        }
        for (auto& [provider, token] : usability) {
            static_cast<void>(token);
            if (auto rebuilt = provider->rebuild_phase_inputs(*owner.engine, executor); !rebuilt) return rebuilt;
        }
        return core::Result<void>::success();
    }
    core::Result<void> commit() {
        owner.check_body_world();
        if (owner.reject_live_publication()) return absent<void>("AI lane body published outside its shell");
        // All deterministic service callbacks have completed. The ordered
        // world publication may itself call external observers; failure here
        // remains infrastructure refusal and never retries.
        if (owner.native_actions_barrier) {
            auto committed = owner.finish_native_lane();
            if (!committed) { output->record_fault(); return committed; }
        }
        if (auto result = scripts->commit(); !result) return result;
        if (auto result = funding->commit(); !result) return result;
        if (auto result = actions->commit(); !result) return result;
        if (execution) if (auto result = execution->commit(); !result) return result;
        if (auto result = perception->commit(); !result) return result;
        for (auto& [provider, token] : usability) { static_cast<void>(provider); if (auto result = token->commit(); !result) return result; }
        for (auto& evaluator : evaluators) if (auto result = evaluator->commit(); !result) return result;
        if (auto result = goals->commit(); !result) return result;
        if (auto result = lifecycle->commit(); !result) return result;
        if (journal) journal->commit();
        return core::Result<void>::success();
    }
    core::Result<void> rollback() {
        owner.check_body_world();
        if (output->published() || !recoverable_external) return absent<void>("unpublished complete native rollback ownership");
        if (owner.native_actions_barrier) {
            if (auto result = owner.native_actions_barrier->discard(); !result) return result;
            owner.native_actions_barrier.reset();
        }
        owner.abandon_open_batch();
        if (auto result = funding->rollback(); !result) return result;
        if (auto result = actions->rollback(); !result) return result;
        if (execution) if (auto result = execution->rollback(); !result) return result;
        if (auto result = perception->rollback(); !result) return result;
        owner.host->view = owner.world->view();
        if (auto result = goals->rollback(); !result) return result;
        if (auto result = lifecycle->rollback(); !result) return result;
        for (auto& evaluator : evaluators) if (auto result = evaluator->rollback(); !result) return result;
        for (auto& [provider, token] : usability) { static_cast<void>(provider); if (auto result = token->rollback(); !result) return result; }
        if (auto result = scripts->rollback(); !result) return result;
        if (journal) journal->rollback();
        owner.connectivity = std::move(connectivity); owner.route_source = std::move(route_source); owner.combined_routes = std::move(combined);
        owner.route_publications = std::move(route_publications); owner.sequence = sequence; owner.build_tasks_ready = build_tasks;
        foc::galactic_ai_sim_trip(); // audit S3: the lane shrinks the game thread's shared list
        owner.setup->load_diagnostics.resize(diagnostics); owner.window_diagnostics.get().resize(window_diagnostics);
        owner.window_load_notes.get().resize(window_load_notes);
        for (auto& [player, slice] : owner.player_runtime) {
            slice.initial = std::move(initial.at(player)); slice.path_tables.clear();
            for (auto& [reader, memo] : slice.economy) {
                static_cast<void>(reader); memo.budget_players.reset(); memo.budget_players_revision.reset();
                memo.last_economy.reset(); memo.build_budgets_cached = false;
            }
        }
        return core::Result<void>::success();
    }
};

// The AI scheduler's engine of a campaign that serves only a human's perception. Its scheduler stays empty, and its hash is the one it has
// without an engine; the step comes once per window length of the AI's schedule, counted in completed ticks, so nothing of it is saved.
class HumanPerceptionEngine final : public auth::GalacticScriptEngine {
public:
    explicit HumanPerceptionEngine(std::shared_ptr<Runtime> owner) : owner_(std::move(owner)) {}
    core::Result<auth::ServiceReport> service_phase(const sim::PartitionExecutor& executor, ga::gc::GalacticSession& parent,
        const ga::gc::GalacticTick& tick, auth::ScriptScheduler& scripts,
        const std::function<core::Result<auth::ServiceReport>()>& run) override {
        if (owner_->galaxy_ != &parent) return absent<auth::ServiceReport>("human perception's galaxy");
        if (owner_->human_perception_due(tick.completed_tick))
            if (auto published = owner_->publish_human_perception(executor, scripts); !published)
                return core::Result<auth::ServiceReport>::failure(published.error());
        return run();
    }
    core::Result<auth::ServiceOptions> before_service(const sim::PartitionExecutor&, const ga::gc::GalacticSession&,
        const ga::gc::GalacticTick&, auth::ScriptScheduler&) override { return core::Result<auth::ServiceOptions>::success({}); }
private:
    std::shared_ptr<Runtime> owner_;
};
class ScriptEngine final : public auth::GalacticScriptEngine {
public:
    ScriptEngine(std::shared_ptr<Runtime> owner, std::shared_ptr<ga::Manager> manager)
        : owner_(std::move(owner)), manager_(std::move(manager)) {}
    bool uses_sync_hash() const noexcept override { return true; }
    std::uint64_t frame_offset() const noexcept override {
        const auto real = owner_->win().galactic_frame();
        return manager_->virtual_mode(real) - real;
    }
    // The frame the AI's service runs on: its window cut's (virtual tick included) while a window input is open, so a late body does not
    // read the world's frame at the call; the world's frame plus the offset otherwise.
    std::uint64_t service_frame(const std::uint64_t world_frame) const noexcept override {
        return owner_->win().is_open() ? manager_->virtual_mode(owner_->win().galactic_frame()) : world_frame + frame_offset();
    }
    bool verifies_sync_hash() const noexcept override {
        const auto state = owner_->native_state.lock();
        return state && state->full_verification_enabled();
    }
    // W1 S4: the AI scheduler's sync hash as the newest visible publication holds it (async), instead of the live scheduler.
    std::optional<std::string> published_ai_sync_hash() const override {
        if (owner_->outbox.schedule().apply_delay == 0) return std::nullopt;
        switch (owner_->billing_view.scheduler_digest_state()) {
        case GalacticAiBillingView::SchedulerDigest::none_visible:
            // Bootstrap: no window has become visible yet, so the bridge hashes the live AI scheduler on the sim thread (counted).
            ++owner_->apply_tally->live_hash_fallbacks;
            return std::nullopt;
        case GalacticAiBillingView::SchedulerDigest::missing:
            // Step 2c: once a window is visible the live scheduler is never read. A publication without its digest (an invariant
            // the lane keeps) degrades to a fixed marker every peer hashes alike, is counted, and is reported once per session; the
            // game goes on.
            ++owner_->apply_tally->live_hash_fallbacks_after_bootstrap;
            if (!std::exchange(owner_->reported_missing_digest, true))
                owner_->note_session_line("EAWR-GCAI-ASYNC-0006: the visible async AI window publication carries no scheduler digest; "
                    "the per-tick hash uses a fixed marker instead");
            return std::string(GalacticAiBillingView::missing_scheduler_digest_marker);
        case GalacticAiBillingView::SchedulerDigest::published: break;
        }
        return owner_->billing_view.visible()->scheduler_digest;
    }
    bool admits_service(const ga::gc::GalacticTick& tick) const noexcept override {
        ++owner_->apply_tally->admission_reads;
        if (manager_->admission() != ga::Admission{}) ++owner_->apply_tally->admission_non_default;
        return manager_->admits_service(tick);
    }
    core::Result<auth::ServiceReport> service_phase(const sim::PartitionExecutor& executor,
        ga::gc::GalacticSession& parent, const ga::gc::GalacticTick& world_tick, auth::ScriptScheduler& scripts,
        const std::function<core::Result<auth::ServiceReport>()>& run) override {
        using Result = core::Result<auth::ServiceReport>;
        if (owner_->lane_in_flight && owner_->lane_mode == "tick" && owner_->ai_ticks >= owner_->pending_window->start + 1 + owner_->lane_mode_n) {
            if (auto joined = join_lane(scripts); !joined) return Result::failure(joined.error());
        }
        const auto service = [&]() -> Result {
        if (owner_->phase_active.get() || owner_->galaxy_ != &parent) return absent<auth::ServiceReport>("idle native service phase owner");
        // Admitted AI tick `ai_index`. A deferred schedule applies what is due first, so the batch snapshot sees it; the
        // synchronous reference applies its own batch at the end of this phase. Held ticks never reach this point.
        const auto& schedule = owner_->outbox.schedule();
        owner_->ai_index.get() = owner_->ai_ticks++;
        owner_->takeovers.prune(owner_->ai_index.get(), schedule);
        // Async step 3b: a finished window whose adoption tick has come joins the world first, before anything applies or publishes.
        if (owner_->finished.get() && owner_->ai_index.get() >= owner_->finished.get()->adopt_at) {
            const gc_profile::Scope adopt_scope(gc_profile::Phase::ai_adopt);
            owner_->adopt_finished();
        }
        owner_->forward_to_ledger();
        owner_->released_commands.clear();
        owner_->active_executor.get() = &executor;
        const bool late = schedule.late_inline;
        const bool starts_window = owner_->ai_index.get() % schedule.batch_ticks == 0;
        // Late inline: a window is cut at its start tick s (below) and its body runs at s + K - 1, from that cut alone.
        const bool runs_body = late ? owner_->pending_window && owner_->ai_index.get() == owner_->pending_window->start + schedule.batch_ticks - 1
                                    : starts_window;
        // A body the lane thread runs is joined at this tick instead (below): the tick serves nothing itself.
        const std::uint32_t window = runs_body && !owner_->lane_in_flight ? schedule.batch_ticks : 0;
        // From here to the end of the phase the AI's own work runs: deliveries apply at once (the guard reopens the inbox on exit).
        struct WindowGuard {
            Runtime& owner;
            explicit WindowGuard(Runtime& value) : owner(value) { owner.window_open.get() = true; }
            ~WindowGuard() { owner.window_open.get() = false; }
        } window_guard(*owner_);
        // A2.1 cut: a window first applies what the world delivered during the steps before it, in arrival order, before the due
        // slices and before its own decisions (the order the deliveries had when they applied at once).
        GalacticAiDueOutput due;
        owner_->due_plot_notes.clear();
        // Step 5 timing (diagnostic only): the apply side of the window schedule, from the due publication to the last plot edit.
        std::optional<gc_profile::Scope> apply_scope;
        if (schedule.apply_delay != 0) apply_scope.emplace(gc_profile::Phase::ai_apply);
        if (schedule.apply_delay != 0) {
            // W1 S3: the first serviced tick publishes the AI budget as it stands (nothing logged yet); later windows publish
            // theirs from their first apply tick. Before the drain, so a drain is always checked against a publication.
            const auto begin = std::chrono::steady_clock::now();
            const bool bootstrap = !owner_->billing_view.active() && !owner_->billing_view.has_pending();
            if (bootstrap) if (auto captured = owner_->capture_publication(owner_->ai_index.get(), scripts, executor); !captured) {
                owner_->active_executor.get() = nullptr; return Result::failure(captured.error());
            }
            if (auto published = owner_->billing_view.publish_due(owner_->ai_index.get(), &due); !published) {
                owner_->active_executor.get() = nullptr; return Result::failure(published.error());
            }
            // The window's own load notes come first (they were raised in it). W1 S5: then the AI's GlobalValue writes of the
            // windows visible now reach the story store, so this tick's registry rebuild (window start) already holds them.
            for (auto& note : due.load_notes) owner_->due_plot_notes.push_back(std::move(note));
            if (owner_->story_globals.active()) owner_->story_globals.merge(due.global_writes, owner_->due_plot_notes);
            // Credits the world queued before the lane's first serviced tick are not in that first publication: log them, so the
            // view stays the AI's budget once the drain applies them. (No bill can be queued before it: the AI has no purchase yet.)
            if (bootstrap) for (const auto& entry : owner_->inbox.entries())
                if (const auto* credit = std::get_if<ga::gc::GalacticSession::CreditNotification>(&entry))
                    if (auto logged = owner_->billing_view.credit(*credit); !logged) {
                        owner_->active_executor.get() = nullptr; return Result::failure(logged.error());
                    }
            owner_->note_billing_time(begin);
        }
        std::optional<Runtime::ProbeBody> body_scope; // the window body: from the inbox cut to the end of the phase
        // Async step 3 (a): from the cut to the end of the phase the body reads the world through its window input.
        struct InputScope {
            Runtime& owner; bool open{}, park{}, handoff{};
            std::function<void()> after; // async step 4: starts the lane thread once the cut has been handed over
            explicit InputScope(Runtime& value) : owner(value) {}
            ~InputScope() {
                owner.cut_output_guard.reset();
                if (open) {
                    owner.actions->bind_world_reader(nullptr);
                    owner.actions->bind_lane_session(nullptr);
                    const auto live = owner.actions->take_body_live_accesses();
                    owner.apply_tally->body_live_reads += live.reads;
                    owner.apply_tally->body_live_writes += live.writes;
                    owner.apply_tally->native_window_reads += live.window_reads;
                    // A late window's cut waits for its body: the input and the cut intents stay, the world reads live meanwhile.
                    if (handoff) owner.win().hand_cut_to(owner.lane_input);
                    else if (park) owner.win().park();
                    else { owner.cut_world_state.reset(); owner.cut_intents.clear(); owner.win().close(); }
                    owner.win().drain(*owner.apply_tally);
                    if (handoff && after) after();
                }
            }
            InputScope(const InputScope&) = delete; InputScope& operator=(const InputScope&) = delete;
        } input_scope(*owner_);
        owner_->write_probe->arm(schedule.apply_delay != 0);
        if (schedule.apply_delay != 0) {
            auto applied = owner_->diag_skip_apply && owner_->lane_in_flight ? core::Result<void>::success() : owner_->apply_due_slices();
            owner_->active_executor.get() = nullptr;
            if (!applied) return Result::failure(applied.error());
            // W1 S6: the plot edits of the windows that became visible now, after their world actions (the window's order: decided
            // actions, then the plan scripts' plot edits). An edit the plot engine refuses is a runtime note, as when it applied at once.
            for (auto& line : due.diagnostics) owner_->setup->load_diagnostics.push_back(std::move(line));
            for (const auto& plot : due.plot_commands) {
                if (!owner_->apply_plot) break;
                if (auto done = owner_->apply_plot(plot); !done) {
                    core::LoadNote note; note.code = "EAWR-LOAD-1400";
                    note.object = "Get_Story_Plot:" + plot.subplot; note.tag = "Get_Story_Plot"; note.phase = core::LoadPhase::runtime;
                    note.action = core::LoadAction::runtime_degraded;
                    note.diagnostic_code = std::string(auth::codes::unsupported_api);
                    note.message = "story plot request not applied: " + done.error().message;
                    owner_->due_plot_notes.push_back(std::move(note));
                }
            }
        }
        apply_scope.reset();
        std::optional<gc_profile::Scope> cut_scope;
        if (starts_window) cut_scope.emplace(gc_profile::Phase::ai_cut);
        if (starts_window) {
            // The pre-cut of queued control switches (sim-side billing tables) runs right before the cut, after the apply, so it sees every queued entry.
            if (schedule.apply_delay != 0)
                if (auto noted = owner_->pre_cut_type_switches(); !noted) { owner_->active_executor.get() = nullptr; return Result::failure(noted.error()); }
            // Late inline: the world goes on applying slices until the body runs; the body reads the outbox as it stands now.
            if (late) owner_->cut_outbox = owner_->outbox;
            if (auto prepared = owner_->prepare_lane_cut(parent); !prepared) { owner_->active_executor.get() = nullptr; return Result::failure(prepared.error()); }
            body_scope.emplace(*owner_->write_probe, true);
            owner_->win().open(parent, static_cast<bool>(owner_->providers.observe), owner_->read_hero_scripts(*parent.snapshot())); input_scope.open = true;
            owner_->actions->bind_world_reader(&owner_->win());
            owner_->actions->bind_lane_session(&*owner_->lane_shell);
            owner_->cut_log_end = owner_->billing_view.log_end();
            // Async step 2: the cut comes AFTER the due slices applied, so what the world delivered while they applied (queued, in arrival
            // order after the notices of the steps before) is in this window's cut, the order the AI saw them in when they applied at once.
            owner_->active_executor.get() = &executor;
            if (auto begun = owner_->begin_cut_deliveries(executor); !begun) { owner_->active_executor.get() = nullptr; return Result::failure(begun.error()); }
            if (auto drained = owner_->drain_inbox(); !drained) { owner_->active_executor.get() = nullptr; return Result::failure(drained.error()); }
            if (auto followed = owner_->follow_controllers(); !followed) { owner_->active_executor.get() = nullptr; return Result::failure(followed.error()); }
            if (owner_->native_actions_barrier) {
                if (auto discarded = owner_->native_actions_barrier->discard(); !discarded) { owner_->active_executor.get() = nullptr; return Result::failure(discarded.error()); }
                owner_->native_actions_barrier.reset();
            }
            // W1 S5: the AI's registry for this window = the story store (story writes up to now, AI writes visible up to now) with the
            // AI's own writes that are published but not visible yet replayed on top: it sees its own writes at once, the story's now.
            if (owner_->story_globals.active()) {
                auto replica = owner_->story_globals.values();
                for (auto& [key, value] : owner_->billing_view.pending_global_writes()) {
                    if (value) replica.insert_or_assign(std::move(key), std::move(*value)); else replica.erase(key);
                }
                owner_->engine->replace_globals(std::move(replica));
            }
            if (schedule.apply_delay != 0) owner_->active_executor.get() = nullptr;
            if (late) {
                // The window's batch begins at its cut: its identity block, floor and frontier are what the world's applies meet from
                // now on, as when the body ran at once. The body begins its barrier over this start.
                owner_->late_start = owner_->lane_batch.get().begin(owner_->ai_index.get(), owner_->cut_frontier, owner_->cut_floor, owner_->cut_identities);
                owner_->stage_losses.get().begin_batch();
                owner_->pending_window.emplace(Runtime::PendingWindow{owner_->ai_index.get(), world_tick});
                owner_->defer_hooks = true; owner_->defer_hooks_until = owner_->ai_index.get() + schedule.batch_ticks - 1;
                owner_->cut_diagnostics = std::move(owner_->window_diagnostics.get()); owner_->window_diagnostics.get().clear();
                owner_->cut_load_notes = std::move(owner_->window_load_notes.get()); owner_->window_load_notes.get().clear();
                // Async step 4: with the lane thread on, the cut goes to the lane's own input and the body starts on the lane at the end of
                // this phase; otherwise it waits parked for its tick (late inline on the main thread).
                if (owner_->lane_ready()) { input_scope.handoff = true; input_scope.after = [this, &scripts] { start_lane(scripts); }; }
                else input_scope.park = true;
            }
        }
        std::optional<LateBody> late_body;
        if (late && runs_body) {
            if (owner_->lane_in_flight) {
                // Async step 4: the body the lane thread runs is joined here (the sim waits when it is not done; counted).
                if (auto joined = join_lane(scripts); !joined) { owner_->active_executor.get() = nullptr; return Result::failure(joined.error()); }
            } else {
                late_body.emplace(*owner_, parent);
                if (auto begun = late_body->begin(); !begun) { owner_->active_executor.get() = nullptr; return Result::failure(begun.error()); }
            }
        }
        cut_scope.reset();
        if (!window) {
            auth::ServiceReport idle; idle.tick = owner_->lane_in_flight ? owner_->lane_tick_cache : scripts.completed_tick();
            idle.commands = std::move(owner_->released_commands); owner_->released_commands.clear();
            idle.load_notes = std::move(owner_->due_plot_notes); owner_->due_plot_notes.clear();
            return Result::success(std::move(idle));
        }
        return run_window(executor, scripts, run, window);
        };
        try {
            auto result = service();
            // Diagnostic (EAWR_GCAI_LANE=end:N): the lane overlaps whole ticks and the sim waits for it at the end of the (N+1)th tick service.
            if (result && owner_->lane_in_flight && owner_->lane_mode == "end" && owner_->ai_ticks >= owner_->pending_window->start + 2 + owner_->lane_mode_n) {
                if (auto joined = join_lane(scripts); !joined) result = Result::failure(joined.error());
            }
            // The body tick is over (the lane joined or the body ran): the hook effects that waited for it run now, in arrival order.
            if (result && owner_->defer_hooks && owner_->ai_index.get() >= owner_->defer_hooks_until) {
                if (auto flushed = owner_->flush_deferred_hooks(); !flushed) result = Result::failure(flushed.error());
            }
            // The window's last tick, on every schedule and also when a save ran the body and its hooks earlier.
            if (result && owner_->ai_index.get() % owner_->outbox.schedule().batch_ticks == owner_->outbox.schedule().batch_ticks - 1)
                owner_->release_held_refusals();
            if (!result) report_failure(result.error(), scripts.completed_tick(), "unrecoverable-result");
            else if (owner_->held_report && owner_->ai_index.get() >= owner_->held_report->at) {
                // A body a save finished early reports at the tick it would have run.
                merge_report(result.value(), owner_->held_report->report); owner_->held_report.reset();
            }
            return result;
        } catch (const std::exception& error) {
            core::Diagnostic diagnostic; diagnostic.code = auth::codes::session_abort; diagnostic.message = error.what();
            report_failure(diagnostic, scripts.completed_tick(), "exception");
            throw; // observation never changes exception classification or recovery
        }
    }
private:
    // One window body: the native attempt over the batch's virtual ticks (retrying after a provider retirement), commit and publication.
    core::Result<auth::ServiceReport> run_window(const sim::PartitionExecutor& executor, auth::ScriptScheduler& scripts,
        const std::function<core::Result<auth::ServiceReport>()>& run, const std::uint32_t window) {
        using Result = core::Result<auth::ServiceReport>;
        const auto& schedule = owner_->outbox.schedule();
        std::vector<core::LoadNote> notes;
        for (std::size_t attempt_index = 0; attempt_index <= owner_->setup->lifecycle.players.size(); ++attempt_index) {
            const gc_profile::Scope attempt_scope(gc_profile::Phase::ai_window_body);
            // Diagnostics only (async AI step 1): the window's per-faction sums, its body time and the AI Lua engine's size, read here because
            // this thread owns the scripts while the body runs.
            struct AttemptStats {
                const bool on{gc_profile::enabled.load(std::memory_order_relaxed)};
                auth::ScriptScheduler& scripts; std::size_t attempt;
                std::chrono::steady_clock::time_point start{on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}};
                const gc_profile::LuaTotals lua_start{gc_profile::lua_totals}; // the lane thread's script-engine time before the attempt
                AttemptStats(auth::ScriptScheduler& s, std::size_t a) : scripts(s), attempt(a) {
                    if (on) try { gc_profile::AiStats::instance().window_begin(); } catch (...) {}
                }
                ~AttemptStats() {
                    if (!on) return;
                    try {
                        const auto took = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
                        auto& stats = gc_profile::AiStats::instance();
                        stats.window_end(took > 0 ? static_cast<std::uint64_t>(took) : 0, attempt, gc_profile::lua_totals.ns - lua_start.ns,
                            gc_profile::lua_totals.calls - lua_start.calls);
                        const auto capacity = scripts.memory_capacity();
                        if (capacity.count) stats.engine(capacity.rows[0].elements, capacity.rows[0].bytes);
                    } catch (...) {}
                }
            } attempt_stats(scripts, attempt_index);
            NativePhaseAttempt attempt(*owner_, manager_);
            owner_->plot_buffer.get().clear(); // a retried attempt republishes only its own plot edits
            owner_->engine->clear_global_writes(); // and only its own GlobalValue writes
            {
                const gc_profile::WindowPhaseTimer begin_timer(gc_profile::WindowPhase::begin);
                if (auto begun = attempt.begin(scripts, executor); !begun) return Result::failure(begun.error());
            }
            bool infrastructure{};
            auto reason = ga::NativeProviderFault::result;
            const auto failure = [](std::string message) {
                core::Diagnostic diagnostic; diagnostic.code = auth::codes::session_abort; diagnostic.message = std::move(message);
                return Result::failure(std::move(diagnostic));
            };
            const auto serve_window = [&]() -> Result {
                auth::ServiceReport total;
                for (std::uint32_t offset = 0; offset < window; ++offset) {
                    owner_->virtual_offset.get() = offset; manager_->set_virtual_tick(offset + 1);
                    auto served = [&] { const gc_profile::StepScope step_scope; return run(); }(); // diagnostics only: closes one AI step in the counters
                    if (!served) { owner_->virtual_offset.get() = 0; manager_->set_virtual_tick(1); return served; }
                    auto& one = served.value();
                    total.tick = one.tick;
                    const auto append = [](auto& to, auto& from) { to.insert(to.end(), std::make_move_iterator(from.begin()), std::make_move_iterator(from.end())); };
                    append(total.commands, one.commands); append(total.diagnostics, one.diagnostics);
                    append(total.observer_notices, one.observer_notices);
                    append(total.removed_instances, one.removed_instances); append(total.loads, one.loads);
                    append(total.managed_releases, one.managed_releases); append(total.load_notes, one.load_notes);
                    total.managed_handles.objects += one.managed_handles.objects; total.managed_handles.edges += one.managed_handles.edges;
                    total.managed_handles.entries += one.managed_handles.entries; total.managed_handles.host_values += one.managed_handles.host_values;
                    total.managed_handles.censuses += one.managed_handles.censuses; total.managed_handles.released += one.managed_handles.released;
                    total.managed_handles.nanoseconds += one.managed_handles.nanoseconds;
                    total.managed_handles.service_nanoseconds += one.managed_handles.service_nanoseconds;
                }
                owner_->virtual_offset.get() = 0; manager_->set_virtual_tick(1);
                return Result::success(std::move(total));
            };
            auto result = [&]() -> Result {
                const gc_profile::WindowPhaseTimer serve_timer(gc_profile::WindowPhase::serve);
                try { return serve_window(); }
                catch (const foc::tactical_ai_detail::EvaluatorInfrastructureError& error) { infrastructure = true; return failure(error.what()); }
                catch (const std::bad_alloc& error) { infrastructure = true; return failure(error.what()); }
                catch (const std::system_error& error) { infrastructure = true; return failure(error.what()); }
                catch (const std::exception& error) { reason = ga::NativeProviderFault::deterministic_exception; return failure(error.what()); }
                catch (...) { infrastructure = true; return failure("unknown native service infrastructure exception"); }
            }();
            owner_->virtual_offset.get() = 0; manager_->set_virtual_tick(1);
            if (result) {
                const gc_profile::WindowPhaseTimer commit_timer(gc_profile::WindowPhase::commit); // commit, retirement flush and the publication capture
                if (auto committed = attempt.commit(); !committed) {
                    // Each guard counts one fault: commit() may have recorded either already (reject_live_publication, the finish
                    // failure), and a second record on the same phase is a no-op.
                    attempt.output->record_fault();
                    if (owner_->cut_output_guard) owner_->cut_output_guard->record_fault();
                    return Result::failure(committed.error());
                }
                // A later virtual tick can discard every report in an attempt.
                // Publish retirements only into the report of the committed window.
                owner_->retirement_log->flush(result.value());
                result.value().load_notes.insert(result.value().load_notes.end(), notes.begin(), notes.end());
                if (schedule.apply_delay != 0) {
                    // W1 S6 (review #6425): the window's own load notes (its scripts' notes, native provider retirements) reach the
                    // world with its publication, at its apply tick; the report carries only the notes due now.
                    auto& window_notes = owner_->window_load_notes.get();
                    window_notes.insert(window_notes.end(), std::make_move_iterator(result.value().load_notes.begin()),
                        std::make_move_iterator(result.value().load_notes.end()));
                    result.value().load_notes.clear();
                    if (auto captured = owner_->capture_publication(owner_->ai_index.get() + schedule.apply_delay, scripts, executor); !captured)
                        return Result::failure(captured.error());
                }
                if (!foc::galactic_ai_lane_thread) { // the lane thread leaves the sim's own lists to the sim's service ticks
                    result.value().load_notes.insert(result.value().load_notes.end(), owner_->due_plot_notes.begin(), owner_->due_plot_notes.end());
                    owner_->due_plot_notes.clear();
                    auto& released = owner_->released_commands;
                    result.value().commands.insert(result.value().commands.end(), std::make_move_iterator(released.begin()),
                        std::make_move_iterator(released.end()));
                    released.clear();
                }
                return result;
            }
            // A callback is publication even when it fails or throws. Nothing
            // rolls back or reruns once that output is observable.
            if (owner_->reject_live_publication() || attempt.output->published()) { attempt.output->record_fault(); return result; }
            const auto& diagnostic = result.error();
            infrastructure = infrastructure || diagnostic.code == sim::diagnostic_codes::worker_failure
                || diagnostic.code == ga::gc::diagnostic_codes::worker_failure || diagnostic.code == sim::tactical::diagnostic_codes::worker_failure
                || diagnostic.code == auth::codes::save_refused || diagnostic.code == auth::codes::load_rejected;
            auto faulted = manager_->faulted_provider();
            if (!faulted) faulted = owner_->engine->native_fault_provider();
            if (!faulted) faulted = owner_->tail_fault_provider;
            if (infrastructure || !attempt.recoverable_external || !faulted || !*faulted || manager_->provider_retired(*faulted)) return result;
            if (manager_->provider_threw() || owner_->engine->native_provider_threw()) reason = ga::NativeProviderFault::deterministic_exception;
            if (auto restored = attempt.rollback(); !restored) {
                auto error = restored.error();
                error.message += " (recovering from: " + diagnostic.message + ")";
                return Result::failure(std::move(error));
            }
            if (auto retired = manager_->retire_provider(*faulted, reason); !retired) return Result::failure(retired.error());
            if (auto retired = owner_->engine->retire_galactic_provider(*faulted, scripts); !retired) return Result::failure(retired.error());
            for (auto& note : manager_->retirement_notes())
                if (note.object == "native galactic player " + std::to_string(*faulted)) notes.push_back(std::move(note));
            {
                // #6338: record the line (no output here: the window is the AI's own work); the successful window commit writes it. The retirement
                // itself (retire, not recover) is unchanged.
                std::string faction;
                for (const auto& selected : owner_->setup->perception.players) if (selected.player == *faulted) faction = selected.faction;
                owner_->retirement_log->record(*faulted, faction, scripts.completed_tick(),
                    reason == ga::NativeProviderFault::result ? "result" : "deterministic-exception", diagnostic);
            }
            // The completed attempt goes out of scope before any participant
            // begins again. Successful siblings recompute from the same root.
        }
        return absent<auth::ServiceReport>("bounded native provider retirement progress");
    }
    static void merge_report(auth::ServiceReport& into, auth::ServiceReport& from) {
        const auto append = [](auto& to, auto& source) { to.insert(to.end(), std::make_move_iterator(source.begin()), std::make_move_iterator(source.end())); };
        append(into.commands, from.commands); append(into.diagnostics, from.diagnostics); append(into.observer_notices, from.observer_notices);
        append(into.log, from.log); append(into.removed_instances, from.removed_instances); append(into.loads, from.loads);
        append(into.managed_releases, from.managed_releases); append(into.load_notes, from.load_notes); append(into.thread_failures, from.thread_failures);
        into.managed_handles.objects += from.managed_handles.objects; into.managed_handles.edges += from.managed_handles.edges;
        into.managed_handles.entries += from.managed_handles.entries; into.managed_handles.host_values += from.managed_handles.host_values;
        into.managed_handles.censuses += from.managed_handles.censuses; into.managed_handles.released += from.managed_handles.released;
        into.managed_handles.nanoseconds += from.managed_handles.nanoseconds;
        into.managed_handles.service_nanoseconds += from.managed_handles.service_nanoseconds;
    }
    // The late window body's scope (the tick it runs at, or a save that finishes it): the cut input is read again, the body's readers use
    // the copies the cut took, and everything the body left in the runtime is closed on every exit.
    struct LateBody {
        Runtime& owner; ga::gc::GalacticSession& parent;
        std::uint64_t index{}; bool window_was_open{}; bool begun{};
        std::optional<Runtime::ProbeBody> probe;
        std::vector<std::string> later_diagnostics;
        std::vector<core::LoadNote> later_notes;
        LateBody(Runtime& value, ga::gc::GalacticSession& world) : owner(value), parent(world) {}
        LateBody(const LateBody&) = delete; LateBody& operator=(const LateBody&) = delete;
        core::Result<void> begin() {
            const auto& pending = *owner.pending_window;
            index = owner.ai_index.get(); owner.ai_index.get() = pending.start;
            window_was_open = owner.window_open.get(); owner.window_open.get() = true;
            owner.win().unpark();
            owner.actions->bind_world_reader(&owner.win());
            owner.actions->bind_lane_session(&*owner.lane_shell);
            probe.emplace(*owner.write_probe, true);
            owner.body_isolated.get() = true; owner.body_tick.get() = pending.tick;
            later_diagnostics = std::move(owner.window_diagnostics.get()); owner.window_diagnostics.get() = std::move(owner.cut_diagnostics);
            later_notes = std::move(owner.window_load_notes.get()); owner.window_load_notes.get() = std::move(owner.cut_load_notes);
            owner.cut_diagnostics.clear(); owner.cut_load_notes.clear();
            begun = true;
            return owner.begin_body_guard(parent);
        }
        ~LateBody() {
            if (!begun) return;
            owner.cut_output_guard.reset();
            owner.actions->bind_world_reader(nullptr);
            owner.actions->bind_lane_session(nullptr);
            const auto live = owner.actions->take_body_live_accesses();
            owner.apply_tally->body_live_reads += live.reads;
            owner.apply_tally->body_live_writes += live.writes;
            owner.apply_tally->native_window_reads += live.window_reads;
            owner.cut_world_state.reset(); owner.cut_intents.clear();
            owner.win().close(); owner.win().drain(*owner.apply_tally);
            probe.reset();
            owner.body_isolated.get() = false; owner.body_barrier_begun.get() = false; owner.body_tick.get().reset();
            owner.pending_window.reset(); owner.cut_outbox.reset(); owner.late_start.reset();
            owner.window_diagnostics.get().insert(owner.window_diagnostics.get().end(), std::make_move_iterator(later_diagnostics.begin()), std::make_move_iterator(later_diagnostics.end()));
            owner.window_load_notes.get().insert(owner.window_load_notes.get().end(), std::make_move_iterator(later_notes.begin()), std::make_move_iterator(later_notes.end()));
            owner.window_open.get() = window_was_open; owner.ai_index.get() = index;
        }
    };
public:
    ~ScriptEngine() override { owner_->quiesce_lane(); }
    void bind_lane_runner(std::function<core::Result<auth::ServiceReport>(const sim::PartitionExecutor&)> runner) override {
        owner_->lane_runner = std::move(runner);
    }
    [[nodiscard]] bool body_in_flight() const noexcept override { return owner_->lane_in_flight; }
    core::Result<void> before_step(auth::ScriptScheduler& scripts) override {
        if (owner_->lane_in_flight && owner_->lane_mode == "step" && owner_->ai_ticks >= owner_->pending_window->start + 1 + owner_->lane_mode_n)
            return join_lane(scripts);
        return core::Result<void>::success();
    }
    // Async step 4: starts the window body on the lane thread. The cut is already in lane_input (handed over at the end of the cut), the
    // cut-time lists are the lane's to take. When the thread does not take the window the body runs inline at its tick as before.
    void start_lane(auth::ScriptScheduler& scripts) noexcept {
        Runtime& o = *owner_;
        bool started = false;
        try {
            if (o.pending_window && o.lane_ready()) {
                const auto start = o.pending_window->start;
                const auto tick = o.pending_window->tick;
                const auto window = o.outbox.schedule().batch_ticks;
                o.lane_tick_cache = scripts.completed_tick();
                o.lane_started_ai_ticks = o.ai_ticks;
                o.lane_result.reset();
                o.lane_started_clock = gc_profile::enabled.load(std::memory_order_relaxed) ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                o.lane_in_flight = true;
                o.actions->begin_probe_view(); // #8599: the sim thread's Spawn_Unit probe reads this copy while the body runs
                started = o.lane_thread->submit([this, &scripts, start, tick, window] { lane_main(scripts, start, tick, window); });
                if (!started) { o.lane_in_flight = false; o.actions->end_probe_view(); }
                // Diagnostic (EAWR_GCAI_LANE=sync): the body runs on the lane thread but the sim waits for it at once, so the two threads never overlap.
                else if (o.lane_mode == "sync") o.lane_thread->wait();
                else if (o.diag_delay_ms) std::this_thread::sleep_for(std::chrono::milliseconds(o.diag_delay_ms));
            }
        } catch (...) { o.lane_in_flight = false; started = false; if (o.actions) o.actions->end_probe_view(); }
        if (started) { o.lane_windows.fetch_add(1, std::memory_order_relaxed); return; }
        o.lane_enabled = false; o.note_lane_off("the lane thread did not take the window body");
        o.lane_input.hand_cut_to(o.window_input); o.window_input.park();
    }
    // Sim thread: waits for the lane's body, then takes over what it produced (the finished window, the batch, the stage losses). The body's
    // report is held for the tick the body would have run at, as for a save that finishes a late body early.
    core::Result<void> join_lane(auth::ScriptScheduler& scripts) {
        Runtime& o = *owner_;
        const auto start = o.pending_window->start;
        const auto window = o.outbox.schedule().batch_ticks;
        const auto begun = std::chrono::steady_clock::now();
        std::optional<gc_profile::Scope> wait_scope; // a wait on the lane thread is main-thread time (the tick trace's ai_lane_wait)
        wait_scope.emplace(gc_profile::Phase::ai_lane_wait);
        const bool waited = o.lane_thread->wait();
        o.actions->end_probe_view(); // #8599: the body is joined, the lane idle: the live store is the sim thread's again
        if (waited) {
            o.lane_waits.fetch_add(1, std::memory_order_relaxed);
            o.lane_wait_micros.fetch_add(static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begun).count()), std::memory_order_relaxed);
        }
        if (gc_profile::enabled.load(std::memory_order_relaxed)) try { // diagnostics only: the join's wait, for the window counters
            const auto sim_ns = [](auto from, auto to) {
                const auto took = std::chrono::duration_cast<std::chrono::nanoseconds>(to - from).count();
                return took > 0 ? static_cast<std::uint64_t>(took) : std::uint64_t{};
            };
            // A window started while the profile was off (the switch flips at runtime) has no start clock: no lane time is reported for it.
            const bool started_on = o.lane_started_clock != std::chrono::steady_clock::time_point{};
            // The game ticks the lane had: the sim thread's admitted AI ticks from the start to the join (the lane modes join at other ticks
            // than the window's last one). The scheduler's own tick (lane_tick_cache) advances once per virtual step of the window, so it
            // would always read K (#8749 item 1).
            gc_profile::AiStats::instance().join(waited, sim_ns(begun, std::chrono::steady_clock::now()),
                started_on ? sim_ns(o.lane_started_clock, begun) : 0, o.ai_ticks > o.lane_started_ai_ticks ? o.ai_ticks - o.lane_started_ai_ticks : 0);
            o.lane_started_clock = {};
        } catch (...) {}
        wait_scope.reset();
        o.lane_in_flight = false;
        auto outcome = std::move(o.lane_result); o.lane_result.reset();
        o.finished.sim_side() = std::move(o.finished.lane_side()); o.finished.lane_side().reset();
        ++o.finished_generation.sim_side();
        std::swap(o.lane_batch.sim_side(), o.lane_batch.lane_side()); o.lane_batch.lane_side().abandon();
        o.stage_losses.sim_side().take_batch_from(o.stage_losses.lane_side());
        o.window_diagnostics.lane_side().clear(); o.window_load_notes.lane_side().clear(); o.plot_buffer.lane_side().clear();
        o.pending_window.reset(); o.cut_outbox.reset(); o.late_start.reset();
        o.lane_tick_cache = 0;
        static_cast<void>(scripts);
        if (!outcome) return absent<void>("the lane window body result");
        if (!*outcome) return core::Result<void>::failure(outcome->error());
        o.held_report = Runtime::HeldReport{start + window - 1, std::move(*outcome).value()};
        return core::Result<void>::success();
    }
    // Lane thread: the window body over the cut in lane_input. Every field both threads touch is a LaneRole: this thread sets and reads its
    // own copies; the sim thread installs the output at the join.
    void lane_main(auth::ScriptScheduler& scripts, std::uint64_t start, ga::gc::GalacticTick tick, std::uint32_t window) {
        using Outcome = core::Result<auth::ServiceReport>;
        Runtime& o = *owner_;
        std::optional<Outcome> outcome;
        try {
            o.ai_index.get() = start; o.window_open.get() = true; o.virtual_offset.get() = 0; o.phase_active.get() = false;
            o.body_isolated.get() = true; o.body_barrier_begun.get() = false; o.body_tick.get() = tick;
            o.window_diagnostics.get() = std::move(o.cut_diagnostics); o.window_load_notes.get() = std::move(o.cut_load_notes);
            o.cut_diagnostics.clear(); o.cut_load_notes.clear();
            o.actions->bind_world_reader(&o.lane_input); o.actions->bind_lane_session(&*o.lane_shell);
            const sim::PartitionExecutor& executor = *o.lane_executor;
            const auto run = [&]() -> Outcome { return o.lane_runner(executor); };
            outcome = run_window(executor, scripts, run, window);
        } catch (const std::exception& error) {
            core::Diagnostic diagnostic; diagnostic.code = auth::codes::session_abort; diagnostic.message = std::string("the AI lane thread failed: ") + error.what();
            outcome = Outcome::failure(std::move(diagnostic));
        } catch (...) {
            core::Diagnostic diagnostic; diagnostic.code = auth::codes::session_abort; diagnostic.message = "the AI lane thread failed";
            outcome = Outcome::failure(std::move(diagnostic));
        }
        try {
            o.actions->bind_world_reader(nullptr); o.actions->bind_lane_session(nullptr);
            const auto live = o.actions->take_body_live_accesses();
            o.apply_tally->body_live_reads += live.reads; o.apply_tally->body_live_writes += live.writes; o.apply_tally->native_window_reads += live.window_reads;
        } catch (...) {}
        o.cut_world_state.reset(); o.cut_intents.clear();
        o.lane_input.close(); o.lane_input.drain(*o.apply_tally);
        o.body_isolated.get() = false; o.body_barrier_begun.get() = false; o.body_tick.get().reset();
        o.window_open.get() = false; o.ai_index.get() = 0;
        o.lane_result = std::move(outcome);
    }
    core::Result<void> settle(ga::gc::GalacticSession& parent, auth::ScriptScheduler& scripts,
        const std::function<core::Result<auth::ServiceReport>(const sim::PartitionExecutor&)>& run_with) override {
        if (!owner_->pending_window) return owner_->flush_deferred_hooks();
        if (owner_->lane_in_flight) {
            // Async step 4: a save, a battle entry or any read of the AI state waits for the lane's body (counted) and installs its output.
            if (auto joined = join_lane(scripts); !joined) { report_failure(joined.error(), scripts.completed_tick(), "unrecoverable-result"); return joined; }
            return owner_->flush_deferred_hooks();
        }
        if (owner_->phase_active.get() || owner_->galaxy_ != &parent || !owner_->setup->executor)
            return absent<void>("idle native service phase owner for a late window body");
        const auto& executor = *owner_->setup->executor;
        const auto start = owner_->pending_window->start;
        const auto window = owner_->outbox.schedule().batch_ticks;
        {
            LateBody body(*owner_, parent);
            if (auto begun = body.begin(); !begun) return begun;
            const auto run = [&] { return run_with(executor); };
            auto report = run_window(executor, scripts, run, window);
            if (!report) { report_failure(report.error(), scripts.completed_tick(), "unrecoverable-result"); return core::Result<void>::failure(report.error()); }
            owner_->held_report = Runtime::HeldReport{start + window - 1, std::move(report).value()};
        }
        // After the body's scope: inside it a hook would write the AI's rows at once instead of queueing its consequence, as after a lane join.
        return owner_->flush_deferred_hooks();
    }
public:
    core::Result<auth::ServiceOptions> before_service(const sim::PartitionExecutor& executor,
        const ga::gc::GalacticSession& parent, const ga::gc::GalacticTick& world_tick, auth::ScriptScheduler& scripts) override {
        // A late window body runs for the tick of its cut, not the world's tick at the call.
        const auto& tick = owner_->body_tick.get() ? *owner_->body_tick.get() : world_tick;
        const auto reads = owner_->world->owner_reads();
        const auto native_record_write = owner_->engine->native_record_scope();
        auto cleanup = std::make_shared<NativeBarrierCleanup>(owner_);
        owner_->active_executor.get() = &executor;
        owner_->actions->set_executor(&executor);
        if (auto overlaid = owner_->checked_native(owner_->build_window_overlay(executor)); !overlaid)
            return core::Result<auth::ServiceOptions>::failure(overlaid.error());
        static_cast<void>(parent); // async step 3 (a): the window body reads the world through owner_->win()
        if (auto prepared = owner_->prepare(executor, tick); !prepared) return core::Result<auth::ServiceOptions>::failure(prepared.error());
        const ga::Clocks clocks{tick.completed_tick + owner_->virtual_offset.get(), owner_->virtual_frame()};
        if (auto begun = owner_->checked_native(owner_->begin_native_actions_barrier()); !begun)
            return core::Result<auth::ServiceOptions>::failure(begun.error());
        cleanup->barrier = owner_->native_actions_barrier.get();
        owner_->sequence = 0; // EventKey sequence is local to this synchronization barrier.
        core::Result<void> begun = [&] {
            gc_profile::Scope begin_scope(gc_profile::Phase::barrier_begin);
            return owner_->engine->begin_galactic_barrier(*owner_->world, clocks, scripts, owner_->sequence,
                owner_->live_players, &owner_->pass_executor);
        }();
        if (!begun) {
            if (!owner_->phase_active.get()) { owner_->native_actions_barrier.reset(); owner_->abandon_open_batch(); }
            return core::Result<auth::ServiceOptions>::failure(begun.error());
        }
        owner_->engine->set_galactic_funding(owner_->funding);
        owner_->engine->defer_galactic_effects(true); // S9a: the players' engine effects commit once, at finish_barrier
        if (auto tables = owner_->prepare_path_tables(executor, tick); !tables)
            return core::Result<auth::ServiceOptions>::failure(tables.error());
        if (owner_->native_actions_barrier) {
            auto started = owner_->checked_native(owner_->native_actions_barrier->begin_players());
            if (!started) return core::Result<auth::ServiceOptions>::failure(started.error());
        }
        owner_->active_scripts.get() = &scripts;
        auto options = owner_->checked_native(manager_->before_window_service(executor, owner_->win().galactic_frame(), tick, scripts));
        if (!options) return options;
        // The bridge can return on scheduler refusal without after_service.
        // Its local options retain this cleanup through both hooks and unwind.
        // S9a: each AI player's scripts run as a chain of their own over their own immediate-effect shadow.
        options.value().chain_of = [engine = owner_->engine](std::uint64_t instance) { return engine->galactic_chain_owner(instance); };
        auto paced = std::move(options.value().host_paced);
        options.value().host_paced = [paced = std::move(paced), cleanup = std::move(cleanup)](std::uint64_t instance) {
            static_cast<void>(cleanup);
            return paced && paced(instance);
        };
        return options;
    }
    core::Result<void> after_service(auth::ServiceReport& report) override {
        const auto native_record_write = owner_->engine->native_record_scope();
        auto result = owner_->checked_native(manager_->after_service(report));
        for (auto& row : report.diagnostics) {
            const auto player = owner_->engine->galactic_chain_owner(row.instance);
            std::string faction = "unknown";
            for (const auto& selected : owner_->setup->perception.players) if (selected.player == player) faction = selected.faction;
            row.message = "player=" + std::to_string(player) + " faction=" + faction + " tick=" + std::to_string(row.tick)
                + " reason=script diagnostic=" + row.code + ": " + row.message;
        }
        if (!foc::galactic_ai_lane_thread) owner_->drain_degradation_ledger(); // a lane body's lines: forward_to_ledger, on the sim thread
        if (!owner_->phase_active.get()) {
            owner_->clear_path_tables();
            owner_->active_executor.get() = nullptr; owner_->actions->set_executor(owner_->setup->executor.get());
        }
        return result;
    }
private:
    void report_failure(const core::Diagnostic& fault, std::uint64_t tick, std::string_view reason) const {
        const auto player = manager_->faulted_provider().value_or(
            owner_->engine->native_fault_provider().value_or(owner_->tail_fault_provider.value_or(0)));
        std::string faction = "unknown";
        for (const auto& selected : owner_->setup->perception.players) if (selected.player == player) faction = selected.faction;
        core::Diagnostic failure; failure.code = "EAWR-GCAI-INTERNAL-0001";
        failure.message = "AI internal error; player=" + std::to_string(player) + " faction=" + faction
            + " tick=" + std::to_string(tick) + " reason=" + std::string(reason) + " diagnostic=" + fault.code + ": " + fault.message;
        core::degradation::record(failure.code, core::degradation::campaign_source(),
            "native galactic player " + std::to_string(player), failure.message, core::Severity::error);
        std::fprintf(stderr, "%s\n", core::format_diagnostic(failure).c_str());
    }
    struct NativeBarrierCleanup {
        std::shared_ptr<Runtime> owner;
        const ga::gc::GalacticSession::NativeActionBarrier* barrier{};
        explicit NativeBarrierCleanup(std::shared_ptr<Runtime> runtime) : owner(std::move(runtime)) {}
        ~NativeBarrierCleanup() {
            if (owner->phase_active.get()) return;
            if (owner->native_actions_barrier && owner->native_actions_barrier.get() != barrier) return;
            owner->native_actions_barrier.reset();
            owner->clear_path_tables();
            owner->active_executor.get() = nullptr;
            owner->actions->set_executor(owner->setup->executor.get());
        }
    };
    std::shared_ptr<Runtime> owner_;
    std::shared_ptr<ga::Manager> manager_;
};
} // namespace

void set_galactic_ai_lane_executor_factory(GalacticAiLaneExecutorFactory factory) {
    const std::lock_guard lock(lane_executor_factory_mutex());
    lane_executor_factory() = std::move(factory);
}
GalacticAiLaneExecutorFactory galactic_ai_lane_executor_factory() {
    const std::lock_guard lock(lane_executor_factory_mutex());
    return lane_executor_factory();
}
void set_galactic_ai_lane_start_test_hook(std::function<bool()> hook) { lane_start_test_hook() = std::move(hook); }

core::Result<ga::ExecutionRouteInput> copy_stock_execution_input(const GalacticAiRuntimeSetup& setup,
    ga::gc::PlayerId player, const ga::gc::GalacticSnapshot& snapshot, const ai::GalacticWorld& world,
    const ai::Engine& engine, const GalacticAiUsability& usable, const ai::DerivedExecutionRestore* reconstruction, bool read_only) {
    using Result = core::Result<ga::ExecutionRouteInput>;
    if (!usable || !setup.perception.maximum_fleet_distance) return absent<ga::ExecutionRouteInput>("qualified execution usability/movement limit");
    const auto selected = std::find_if(setup.lifecycle.players.begin(), setup.lifecycle.players.end(),
        [player](const auto& row) { return row.player == player; });
    if (selected == setup.lifecycle.players.end() || !snapshot.control() || !snapshot.production())
        return absent<ga::ExecutionRouteInput>("selected execution player/control/production facts");
    // WGA-129: raw category-unbound perception, retaining B's cache semantics.
    auto equation = ai::parse_equation("EXECUTION_ENEMY_SPACE", "Variable_Target.EnemyForce.SpaceTotalUnnormalized", {});
    if (!equation) return Result::failure(equation.error());
    ga::ExecutionRouteInput out; out.player = player; out.maximum_distance = *setup.perception.maximum_fleet_distance;
    out.trade_routes.assign(snapshot.routes().begin(), snapshot.routes().end());
    ai::AiRandom unused_random;
    // One index per joined list: the refresh reads every planet for every AI player.
    const auto targets = engine.object_targets();
    const auto productions = ga::first_rows(std::span<const ga::gc::PlanetProduction>(snapshot.production()->planets),
        [](const auto& row) { return row.planet; });
    for (const auto& planet : snapshot.planets()) {
        const auto z = setup.route_z_adjust.find(planet.id);
        if (z == setup.route_z_adjust.end()) return absent<ga::ExecutionRouteInput>("qualified source planet Layer_Z_Adjust");
        auto usability = usable(player, snapshot, planet.id);
        if (!usability) return Result::failure(usability.error());
        const auto* target = targets.find(planet.id);
        if (!target) return absent<ga::ExecutionRouteInput>("retained execution planet target");
        const ai::Context context{player, selected->enemy, selected->human, target->second};
        const auto power = reconstruction ? world.reconstruction_enemy_space(*reconstruction, context)
            : read_only ? world.perception_read_only(engine, equation.value(), context, unused_random)
            : world.perception(engine, equation.value(), context, unused_random);
        if (!power) return absent<ga::ExecutionRouteInput>("cached enemy space total unnormalized");
        const auto relation = std::find_if(snapshot.control()->relations.begin(), snapshot.control()->relations.end(),
            [&](const auto& row) { return row.player == player && row.other == planet.owner; });
        if (relation == snapshot.control()->relations.end()) return absent<ga::ExecutionRouteInput>("execution planet alliance relation");
        ai::Real starbase{};
        const auto* production = productions.find(planet.id);
        if (!production) return absent<ga::ExecutionRouteInput>("current execution starbase fact");
        if (!relation->allied && production->second->starbase_type) {
            const auto type = std::find_if(setup.perception.force_types.begin(), setup.perception.force_types.end(),
                [&](const auto& row) { return row.type == production->second->starbase_type; });
            if (type == setup.perception.force_types.end()) return absent<ga::ExecutionRouteInput>("current original starbase metric");
            starbase = type->power;
        }
        out.planets.push_back({planet.id, planet.position, z->second, *power, starbase, usability.value()});
    }
    return Result::success(std::move(out));
}

std::optional<sim::galactic::PlayerId> shared_story_local_player(const CampaignSetupPlan& plan) {
    if (plan.mode() == CampaignSetupMode::multiplayer && plan.rules_flavour() == CampaignRulesFlavour::single_player
        && plan.human_observers().size() == 1)
        return plan.human_observers().front();
    return std::nullopt;
}

bool story_player_human(const CampaignSetupPlan& plan, sim::galactic::PlayerId player) {
    const auto& seats = plan.galaxy().seats;
    return std::any_of(seats.begin(), seats.end(), [&](const auto& seat) {
        return seat.player == player && seat.kind == sim::galactic::SeatKind::human;
    });
}

namespace {
bool active_seat(const CampaignSetupPlan& plan, sim::galactic::PlayerId id, sim::galactic::SeatKind kind) {
    return std::any_of(plan.galaxy().seats.begin(), plan.galaxy().seats.end(), [&](const auto& seat) {
        return seat.active && seat.player == id && seat.kind == kind;
    });
}
// A binding the AI selection considers: active, held by an active AI seat, and by no human seat.
bool ai_seated(const CampaignSetupPlan& plan, const CampaignPlayerBinding& binding) {
    const auto id = binding.player.player_id;
    return binding.active && active_seat(plan, id, sim::galactic::SeatKind::ai) && !active_seat(plan, id, sim::galactic::SeatKind::human);
}
// The controller type an AI-seated faction acquires, or empty when it acquires none: the shared choice the lobby's row
// caption also reads (ai_controller_choice). Neutral seat metadata does not create a galactic goal owner (the native goal
// checkpoint contract excludes neutral players), and an ambient faction retains the campaign's authored assignment or its
// absence. Refuses an unknown faction and a playable multiplayer faction with neither an AI_Player_Control row nor Basic_AI.
core::Result<std::string_view> galactic_ai_controller_type(const data::galactic::GalacticData& data,
    const data::galactic::Campaign& campaign, const CampaignSetupPlan& plan, std::string_view faction_name) {
    const auto choice = ai_controller_choice(data, campaign, plan.rules_flavour(), faction_name);
    if (!choice.missing.empty()) return absent<std::string_view>(std::string(choice.missing));
    return core::Result<std::string_view>::success(choice.type);
}
// #8290: the entries a player type runs at per level (Easy, Normal, Hard), as the galactic runtime finds them: an entry whose
// adjustment the mounted difficulty data does not define plays as the dummy adjustment, so it is left out (the battle entry
// reads its player types the same way, so the galactic and the tactical side agree on every level).
MpLevelEntries mp_level_entries(const ai::AiData& loaded, const std::string_view type_name) {
    MpLevelEntries entries;
    const auto type = loaded.players.find(ai::upper_case(type_name));
    if (type == loaded.players.end()) return entries;
    constexpr std::array<const char*, 3> levels{"EASY", "NORMAL", "HARD"};
    for (std::size_t i = 0; i < levels.size(); ++i) {
        const auto named = type->second.difficulty.find(levels[i]);
        if (named != type->second.difficulty.end() && loaded.difficulties.contains(named->second)) entries[i] = named->second;
    }
    return entries;
}
} // namespace

bool galactic_ai_selects_any_player(const data::galactic::GalacticData& data, const CampaignSetupPlan& plan) {
    const auto* campaign = data.campaign(plan.campaign_name());
    for (const auto& binding : plan.player_bindings()) {
        if (!ai_seated(plan, binding)) continue;
        if (!campaign) return true; // the selection refuses the missing campaign
        const auto type = galactic_ai_controller_type(data, *campaign, plan, binding.faction);
        if (!type || !type.value().empty()) return true;
    }
    return false;
}

namespace {
// The types the campaign assigns to the factions of the active human seats.
std::vector<std::string_view> assigned_human_types(const data::galactic::GalacticData& data, const CampaignSetupPlan& plan) {
    std::vector<std::string_view> types;
    const auto* campaign = data.campaign(plan.campaign_name());
    if (!campaign) return types;
    for (const auto& binding : plan.player_bindings()) {
        if (!binding.active || !active_seat(plan, binding.player.player_id, sim::galactic::SeatKind::human)) continue;
        if (const auto type = campaign_assigned_ai_type(*campaign, binding.faction); !type.empty()) types.push_back(type);
    }
    return types;
}
} // namespace

bool galactic_ai_assigns_any_human(const data::galactic::GalacticData& data, const CampaignSetupPlan& plan, const ai::AiData& defined) {
    const auto types = assigned_human_types(data, plan);
    return std::any_of(types.begin(), types.end(), [&](const auto type) { return defined.players.contains(ai::upper_case(type)); });
}

core::Result<bool> campaign_serves_human_perception(const vfs::Vfs& files, const data::Catalog& catalog,
    const data::galactic::GalacticData& data, const CampaignSetupPlan& plan) {
    if (assigned_human_types(data, plan).empty()) return core::Result<bool>::success(false);
    const auto definitions = shared_galactic_ai_definitions(files, catalog);
    if (!definitions) return core::Result<bool>::failure(definitions.error());
    return core::Result<bool>::success(galactic_ai_assigns_any_human(data, plan, definitions.value()->data));
}

core::Result<std::vector<ga::PlayerSelection>> select_live_galactic_ai_players(
    const data::galactic::GalacticData& data, const CampaignSetupPlan& plan, const ai::AiData& loaded,
    std::string_view authored_difficulty) {
    std::vector<ga::PlayerSelection> selected;
    // WGA-02 / WGS-08: single-player selection uses authored campaign pairs.
    // GCMP-AI-01 is the project's multiplayer AI extension, not retail parity.
    // Both paths select only active AI controllers; difficulty names remain authored.
    const auto* campaign = data.campaign(plan.campaign_name());
    if (!campaign) return absent<std::vector<ga::PlayerSelection>>("authored campaign AI selection");
    std::string level;
    bool ambiguous = false;
    const bool multiplayer = plan.rules_flavour() == CampaignRulesFlavour::multiplayer;
    const auto authored_adjustment = ai::upper_case(authored_difficulty);
    const auto human = [&](sim::galactic::PlayerId id) { return active_seat(plan, id, sim::galactic::SeatKind::human); };
    const auto enemies = starting_enemies(data, plan);
    if (!enemies) return core::Result<std::vector<ga::PlayerSelection>>::failure(enemies.error());
    std::optional<sim::galactic::PlayerId> human_player;
    for (const auto& binding : plan.player_bindings())
        if (binding.active && human(binding.player.player_id)) { human_player = binding.player.player_id; break; }
    for (const auto& binding : plan.player_bindings()) {
        const auto id = binding.player.player_id;
        if (!ai_seated(plan, binding)) continue;
        auto controller = galactic_ai_controller_type(data, *campaign, plan, binding.faction);
        if (!controller) return core::Result<std::vector<ga::PlayerSelection>>::failure(controller.error());
        const std::string_view player_type = controller.value();
        if (player_type.empty()) continue;
        const auto type = loaded.players.find(ai::upper_case(player_type));
        if (type == loaded.players.end()) return absent<std::vector<ga::PlayerSelection>>("authored AI player type");
        if (!multiplayer) for (const auto& [candidate, adjustment] : type->second.difficulty) if (adjustment == authored_adjustment) {
            if (!level.empty() && level != candidate) ambiguous = true;
            if (level.empty()) level = candidate;
        }
        // The level is one setting for every AI player; each type maps it to its own adjustment (a mod's minor and
        // story players author their own names), so a type that does not author the chosen adjustment still plays at
        // the chosen level. It is applied to all players below, once the level is known.
        ga::PlayerSelection player{id, std::string(player_type), level, {}, human_player};
        if (const auto enemy = enemies.value().find(id); enemy != enemies.value().end()) player.enemy = enemy->second; // WGA-431
        selected.push_back(std::move(player));
    }
    // Retail has no name matching: a player's difficulty is one of Easy/Normal/Hard (the game's difficulty setting) and its type
    // maps that level to an adjustment, or to the dummy adjustment when it authors none. The adjustment name this session carries
    // therefore finds its level through the types that author it; a campaign whose types author other names (a mod's own) falls
    // back to the level one of the three stock names stands for (Easy_Default, Normal_Default, Hard_Default: exactly these,
    // the names the lobby offers) instead of refusing the start (#6858). A room (multiplayer rules) takes the level branch below.
    if (multiplayer && !selected.empty()) {
        // #8290 (the galactic twin of the battle entry's #8172 mapping): the room's one agreed adjustment name stands for a LEVEL,
        // found through the campaign's own lobby list, then through the player types that author the name, then the stock names;
        // a name none of them knows plays Normal. Every AI player then runs the entry ITS type authors for that level (its Normal
        // entry when it has none for the level, else the dummy adjustment). Nothing is refused over a difficulty name, and
        // nothing is matched by name across player types.
        std::vector<MpLevelEntries> all_types;
        for (const auto& [name, type] : loaded.players) { (void)type; all_types.push_back(mp_level_entries(loaded, name)); }
        const LobbyAiLevels type_levels = [&](const std::string_view name) { return mp_level_entries(loaded, name); };
        const auto agreed = agreed_mp_level(authored_difficulty, campaign_difficulty_entries(data, plan.campaign_name(), type_levels), all_types);
        for (auto& player : selected)
            player.difficulty = ai::upper_case(sim::tactical::to_string(
                choose_mp_ai_difficulty(mp_level_entries(loaded, player.player_type), agreed.level).level));
        return core::Result<std::vector<ga::PlayerSelection>>::success(std::move(selected));
    }
    if ((level.empty() || ambiguous) && !selected.empty() && !multiplayer) {
        for (const char* stock : {"EASY", "NORMAL", "HARD"})
            if (authored_adjustment == std::string(stock) + "_DEFAULT") { level = stock; ambiguous = false; break; }
    }
    if (ambiguous) return absent<std::vector<ga::PlayerSelection>>("unambiguous authored difficulty level");
    if (level.empty() && !selected.empty()) return absent<std::vector<ga::PlayerSelection>>("authored difficulty level");
    for (auto& player : selected) player.difficulty = level;
    return core::Result<std::vector<ga::PlayerSelection>>::success(std::move(selected));
}

std::vector<std::string> mounted_galactic_ai_required_xml(const vfs::Vfs& files) {
    // The game keeps no fixed list of AI files: it reads the AI XML its mounted view holds. A stock name of the closure that no
    // mounted archive or folder holds (a mod whose manifest leaves out the expansion's Config archive, #10403) is simply not
    // part of the closure; one that is mounted but unreadable still refuses the start when it is read.
    std::vector<std::string> paths;
    for (auto& path : ga::required_xml()) {
        if (const auto mounted = files.stat(path); !mounted && mounted.error().code == vfs::diagnostic_codes::not_found) continue;
        paths.push_back(std::move(path));
    }
    return paths;
}

core::Result<GalacticAiDefinitions> load_galactic_ai_definitions(const vfs::Vfs& files) {
    using Result = core::Result<GalacticAiDefinitions>;
    GalacticAiDefinitions out;
    ga::LifecycleSetup setup;
    std::optional<core::gc_load::DetailScope> phase(std::in_place, "prep.ai_runtime.lifecycle_xml");
    const auto read = [&](const std::string& path) -> core::Result<void> {
        const auto bytes = files.open(path);
        if (!bytes) return core::Result<void>::failure(bytes.error());
        std::string text(bytes.value().size(), '\0');
        if (!text.empty()) std::memcpy(text.data(), bytes.value().data(), bytes.value().size());
        setup.xml.emplace(path, std::move(text));
        return core::Result<void>::success();
    };
    setup.xml_paths = mounted_galactic_ai_required_xml(files);
    for (const auto& path : setup.xml_paths) if (auto done = read(path); !done) return Result::failure(done.error());
    // The selected mode closure includes authored None and its templates.
    const auto players = files.enumerate("data/xml/ai/players", ".xml");
    if (!players) return Result::failure(players.error());
    for (const auto& asset : players.value()) {
        if (setup.xml.contains(asset.canonical_path)) continue;
        if (auto done = read(asset.canonical_path); !done) return Result::failure(done.error());
        setup.xml_paths.push_back(asset.canonical_path);
    }
    // AI-16: every mounted AI directory participates, including templates whose owning
    // files are not in the initial closure. Successful equation parsing is not a discovery gate.
    for (const auto folder : {"perceptualequations", "goalfunctions", "goals", "templates"}) {
        const auto mounted = files.enumerate(std::string("data/xml/ai/") + folder, ".xml");
        if (!mounted) return Result::failure(mounted.error());
        for (const auto& asset : mounted.value())
            if (!setup.xml.contains(asset.canonical_path))
                if (auto done = read(asset.canonical_path); !done) return Result::failure(done.error());
    }
    out.skipped_files = ga::include_mounted_ai_files(setup);
    phase.emplace("prep.ai_runtime.load_data");
    auto loaded = ga::load_data(setup);
    if (!loaded) return Result::failure(loaded.error());
    out.data = std::move(loaded).value();
    out.xml_paths = std::move(setup.xml_paths);
    out.xml = std::move(setup.xml);
    phase.emplace("prep.ai_runtime.modules");
    const auto scripts = files.enumerate("data/scripts", ".lua");
    if (!scripts) return Result::failure(scripts.error());
    for (const auto& asset : scripts.value()) {
        const auto& path = asset.canonical_path;
        if (!path.starts_with("data/scripts/library/") && !path.starts_with("data/scripts/freestore/")
            && !path.starts_with("data/scripts/evaluators/") && !ai::galactic_goals::plan_directory_index(path)) continue;
        auto script = script::read_script(files, path);
        if (!script) return Result::failure(script.error());
        out.modules.emplace(path, std::move(script).value());
    }
    // RGC-163: the plan files of all five directories are read; one registry serves every mode, so a plan joins the galactic
    // catalog when it names a galactic goal type (the first directory keeps every plan that loads). Keep the frozen
    // module inventory: an admitted plan can require a helper at definition time or later, including computed paths.
    phase.emplace("prep.ai_runtime.plan_catalog");
    auto plans = ai::galactic_goals::load_campaign_plan_catalog({}, out.modules, out.data);
    if (!plans) return Result::failure(plans.error());
    out.plans = std::move(plans).value();
    return Result::success(std::move(out));
}

core::Result<std::shared_ptr<const GalacticAiDefinitions>> shared_galactic_ai_definitions(const vfs::Vfs& files,
    const data::Catalog& catalog) {
    using Result = core::Result<std::shared_ptr<const GalacticAiDefinitions>>;
    struct Last {
        std::uint64_t catalog{};
        std::string view;
        std::shared_ptr<const GalacticAiDefinitions> definitions;
    };
    static std::mutex mutex;
    static Last last;
    const auto view = data::tag_trace::enabled() ? std::nullopt : files.view_identity();
    // Held across the load: a second asker of the same pair waits for this one instead of loading it again.
    const std::lock_guard lock(mutex);
    const bool hit = view && last.definitions && last.catalog == catalog.generation() && last.view == *view;
    if (core::gc_load::trace.active()) core::gc_load::trace.mark(std::string("prep.ai_runtime.definitions.shared=") + (hit ? "hit" : "own"));
    if (hit) return Result::success(last.definitions);
    auto loaded = load_galactic_ai_definitions(files);
    if (!loaded) return Result::failure(loaded.error());
    auto definitions = std::make_shared<const GalacticAiDefinitions>(std::move(loaded).value());
    if (view) last = {catalog.generation(), *view, definitions};
    return Result::success(std::move(definitions));
}

core::Result<std::shared_ptr<const GalacticAiRuntimeSetup>> prepare_stock_galactic_ai_runtime(
    const vfs::Vfs& files, const data::Catalog& catalog, const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& types, const CampaignSetupPlan& plan, std::vector<ga::PlayerSelection> selected,
    std::shared_ptr<const sim::PartitionExecutor> executor, bool uses_fog, std::size_t instances, std::size_t requests,
    std::string_view authored_difficulty, ga::ServicePeriods service_periods, ga::AsyncSchedule schedule,
    std::shared_ptr<const SharedUnitTables> shared_tables, bool story_only) {
    using Result = core::Result<std::shared_ptr<const GalacticAiRuntimeSetup>>;
    const auto require = []<class T>(core::Result<T> value) -> T {
        if (!value) { throw std::runtime_error(value.error().message); }
        return std::move(value).value();
    };
    try {
        auto out = std::make_shared<GalacticAiRuntimeSetup>();
        out->story_only = story_only;
        if (std::any_of(service_periods.begin(), service_periods.end(), [](auto frames) { return frames == 0; }))
            return absent<std::shared_ptr<const GalacticAiRuntimeSetup>>("positive AI service periods");
        out->lifecycle.service_periods = service_periods;
        out->lifecycle.schedule = schedule; // production: ga::standard_async_schedule (K = 15, D = 30)
        out->executor = std::move(executor); out->immediate_instances = instances; out->immediate_requests = requests;
        // Detail timers (presentation only): where the AI runtime preparation of a GC Start goes.
        std::optional<core::gc_load::DetailScope> phase(std::in_place, "prep.ai_runtime.selection_content");
        out->content = require(prepare_ai_selection_content(files, catalog, data, types, plan, shared_tables));
        // CGS-22: a type that cannot be loaded at all was skipped as a null reference; say so once per name, at load.
        for (const auto& name : out->content->null_references)
            out->load_diagnostics.push_back("selection type skipped as a null reference: " + name);
        phase.emplace("prep.ai_runtime.object_scripts");
        std::vector<std::pair<sim::galactic::TypeId, std::string>> object_script_types, object_script_names;
        for (const auto& [id, type] : out->content->types)
            if (!type.lua_script.empty()) { object_script_types.emplace_back(id, type.lua_script); object_script_names.emplace_back(id, type.name); }
        out->object_scripts = require(GalacticObjectScripts::load(files, object_script_types, object_script_names));
        for (const auto& note : out->object_scripts->notes()) out->load_diagnostics.push_back("object script: " + note);
        out->lifecycle.players = std::move(selected);
        phase.emplace("prep.ai_runtime.definitions");
        const auto definitions = require(shared_galactic_ai_definitions(files, catalog));
        out->lifecycle.xml_paths = definitions->xml_paths;
        out->lifecycle.xml = definitions->xml;
        for (const auto& line : definitions->skipped_files) out->load_diagnostics.push_back("galactic AI file skipped: " + line);
        const auto& loaded = definitions->data;
        for (const auto& warning : loaded.equations.warnings()) out->load_diagnostics.push_back("galactic AI: " + warning); // PE-38
        if (!authored_difficulty.empty()) {
            if (!out->lifecycle.players.empty()) return absent<std::shared_ptr<const GalacticAiRuntimeSetup>>("one player selection source");
            out->lifecycle.players = require(select_live_galactic_ai_players(data, plan, loaded, authored_difficulty));
        }
        for (auto& line : ga::unresolved_goal_equations(loaded, out->lifecycle.players))
            out->load_diagnostics.push_back(std::move(line)); // #4937: the engine skips their function sets instead of refusing startup
        phase.emplace("prep.ai_runtime.modules_and_story_players");
        out->modules = definitions->modules;
        out->multiplayer = plan.mode() == CampaignSetupMode::multiplayer;
        // WST-91/92: all loaded factions, all registered players, and only the recorded canonical observer.
        for (const auto& faction : data.factions) out->story_players.factions.push_back(faction.name);
        for (const auto& binding : plan.player_bindings()) {
            const auto story_selection = std::find_if(out->lifecycle.players.begin(), out->lifecycle.players.end(),
                [&](const auto& row) { return row.player == binding.player.player_id; });
            out->story_players.players.push_back({binding.player.player_id, binding.faction,
                story_selection == out->lifecycle.players.end() ? "Normal" : story_selection->difficulty,
                story_player_human(plan, binding.player.player_id), false, binding.display_name});
            // WGS-136: the last complete pair for the faction wins; a name that is no authored type leaves it without one.
            if (const auto* campaign = data.campaign(plan.campaign_name()); campaign && binding.active)
                for (const auto& control : campaign->ai_player_control)
                    if (ai::upper_case(control.faction) == ai::upper_case(binding.faction))
                        out->story_players.players.back().ai_player = loaded.players.contains(ai::upper_case(control.name));
        }
        for (const auto& [id, type] : out->content->types) {
            out->story_players.types.emplace_back(type.name, id);
            const auto base_level = type.original && type.original->base_level ? *type.original->base_level : 0;
            if (base_level > 0) out->story_players.type_base_levels.emplace(id, static_cast<std::uint32_t>(base_level));
            // A type that authors no cost costs 0 (WGP-178); a scoring script asks every built and lost type.
            if (const auto* galactic_type = types.find(type.name))
                out->story_players.type_build_costs.emplace(id, galactic_type->build_cost_credits.value_or(sim::math::Fixed{}));
            if (type.starbase && type.original)
                out->story_players.starbases.emplace(id, GalacticStoryPlayers::Starbase{
                    type.next_base, type.original->base_level.value_or(0)});
        }
        for (const auto& binding : plan.player_bindings()) {
            const auto first = out->content->initial_starbase_types.find(binding.player.player_id);
            if (first != out->content->initial_starbase_types.end())
                out->story_players.first_starbases.emplace(ai::upper_case(binding.faction), first->second);
        }
        {
            // The scripts follow the plots: a campaign whose plots cannot be listed here simply runs none. Loaded before the object
            // query vocabulary below, which a story script that names Find_All_Objects_Of_Type needs too (GOL-11).
            auto plots = load_story_plots(files, data, plan);
            if (!plots) out->load_diagnostics.push_back("story script: plots not listed: " + plots.error().message);
            const std::vector<sim::galactic::story::SubPlotDef> none;
            out->story_scripts = require(GalacticStoryScripts::load(files, plots ? std::span<const sim::galactic::story::SubPlotDef>(plots.value().subplots) : std::span<const sim::galactic::story::SubPlotDef>(none)));
            for (const auto& line : out->story_scripts->notes()) out->load_diagnostics.push_back("story script: " + line);
        }
        if (out->story_scripts->runs_scripts()) {
            // Read the same authored UI inputs during preparation on every peer.
            // Guarded VFS records these reads in the prepared-provider closure.
            std::vector<std::string> linked;
            auto ui = data::ui::load_command_bar(files);
            if (!ui) {
                out->load_diagnostics.push_back("story GUI registry: " + ui.error().message);
            } else {
                const auto& catalog = ui.value().catalog;
                for (const auto& shell : catalog.components()) {
                    if (shell.type != data::ui::ComponentType::shell || shell.text(data::ui::Field::model_name).empty()) continue;
                    auto model = data::ui::load_shell_anchors(files, shell.text(data::ui::Field::model_name));
                    if (!model) {
                        out->load_diagnostics.push_back("story GUI shell " + shell.name + ": " + model.error().message);
                        continue;
                    }
                    linked.push_back(shell.name);
                    for (const auto& component : catalog.components()) {
                        if (component.type != data::ui::ComponentType::shell && model.value().shell.find_bone(component.name))
                            linked.push_back(component.name);
                    }
                }
            }
            auto registry = std::make_shared<const StoryGuiRegistry>(std::move(linked));
            out->load_diagnostics.push_back("story GUI registry: " + std::to_string(registry->size()) + " linked components");
            out->story_players.gui_lookup = std::move(registry);
        }
        const bool story_object_query = out->story_scripts && out->story_scripts->uses_object_query();
        // EawrTray.Hide_Types names types nothing has built yet, so such a campaign needs every defined type's name too.
        const bool story_tray = out->story_scripts && out->story_scripts->uses_tray();
        // One floor for every id source: the plan's type bindings, room for one identity per planet location, and the selection
        // content's own types (already in story_players.types, which the two calls below also count).
        const auto type_floor = require(object_type_identity_floor(plan.type_bindings(), static_cast<std::size_t>(
            std::count_if(plan.locations().begin(), plan.locations().end(), [](const auto& location) { return location.planet.has_value(); }))));
        const auto report_left_out = [&](const std::size_t count, const std::string_view what) {
            if (count) out->load_diagnostics.push_back("type identities ran out: " + std::to_string(count) + " " + std::string(what) + " cannot be looked up by a script");
        };
        if (!out->object_scripts->types().empty() || story_object_query || story_tray) {
            // A story script that names Find_All_Objects_Of_Type also resolves a defined type nothing has placed by name (Halo's morale
            // header names a stand-in type per number): the same unplaced list serves Find_Object_Type, Is_Valid and the query.
            // A plan binding without a selection row (a type skipped as a null reference) keeps the identity the plan gave it.
            report_left_out(assign_unplaced_object_types(catalog, type_floor, out->story_players, plan.type_bindings()), "unplaced type(s)");
        }
        for (const auto* list : {&out->story_players.types, &out->story_players.unplaced_types})
            for (const auto& [name, id] : *list)
                if (const auto* type = types.find(name)) {
                    if (type->tech_level) out->story_players.type_tech_levels.emplace(id, *type->tech_level);
                    if (type->score_cost_credits) out->story_players.type_score_costs.emplace(id, *type->score_cost_credits);
                }
        phase.emplace("prep.ai_runtime.story_scripts");
        out->story_players.campaign_name = std::string(plan.campaign_name());
        out->story_players.local_player = plan.solo_reference_human();
        out->story_players.shared_local_player = shared_story_local_player(plan);
        out->story_players.multiplayer = out->multiplayer;
        for (const auto& location : plan.locations()) {
            if (location.planet) out->story_players.planets.emplace_back(location.original_type, location.planet->id);
        }
        // Planet.Get_Type: the same identity floor as the unplaced types above.
        report_left_out(assign_planet_object_types(type_floor, out->story_players), "planet type(s)");
        if (!out->object_scripts->types().empty() || story_object_query) {
            phase.emplace("prep.ai_runtime.object_query_unit_tables");
            units::LoadInput input; input.catalog = &catalog; input.filesystem = &files;
            input.script_named_types = false; // SSU-09 applies to tactical sessions; this load only names galactic types
            for (const auto& [name, id] : out->story_players.types) { (void)id; input.types.push_back(name); }
            auto query_types = out->story_players.types;
            for (const auto& [planet, row] : out->story_players.planet_types) {
                static_cast<void>(planet);
                if (std::none_of(query_types.begin(), query_types.end(), [&](const auto& type) { return type.second == row.second; }))
                    query_types.emplace_back(row.first, row.second);
            }
            for (const auto& [name, id] : query_types) { (void)id; if (std::find(input.types.begin(), input.types.end(), name) == input.types.end()) input.types.push_back(name); }
            if (core::gc_load::trace.active()) core::gc_load::trace.mark("prep.ai_runtime.object_query_unit_tables.types=" + std::to_string(input.types.size()));
            // The shared load is used only when it was made from these files and catalog and requested with exactly this list; otherwise load for this step.
            std::optional<units::UnitTables> own_vocabulary;
            const bool shared_hit = shared_tables && shared_tables->built_for(files, catalog) && shared_tables->requested_exactly(input.types);
            if (!shared_hit) own_vocabulary.emplace(require(units::load_unit_tables(input)));
            const units::UnitTables& vocabulary = shared_hit ? shared_tables->tables() : *own_vocabulary;
            if (core::gc_load::trace.active()) core::gc_load::trace.mark(std::string("prep.ai_runtime.object_query_unit_tables.shared=") + (shared_hit ? "hit" : "own"));
            phase.emplace("prep.ai_runtime.object_query_catalog");
            auto query_unplaced = out->story_players.unplaced_types;
            std::erase_if(query_unplaced, [&](const auto& row) { return std::any_of(query_types.begin(), query_types.end(), [&](const auto& type) { return type.second == row.second; }); });
            out->object_query_catalog = std::make_shared<const GalacticObjectQueryCatalog>(require(make_galactic_object_query_catalog(vocabulary, query_types, query_unplaced, &types)));
            if (story_object_query) out->story_players.object_query_catalog = out->object_query_catalog;
        }
        out->plans = definitions->plans;
        for (const auto& line : out->plans.pause_differences) out->load_diagnostics.push_back("galactic AI plan: " + line);
        for (const auto& line : out->plans.item_diagnostics) out->load_diagnostics.push_back("galactic AI plan: " + line);
        for (const auto& line : out->plans.skipped_plans) out->load_diagnostics.push_back("galactic AI plan skipped: " + line);
        phase.emplace("prep.ai_runtime.perception");
        auto& perception = out->perception;
        if (out->lifecycle.players.empty() && !story_only) return absent<std::shared_ptr<const GalacticAiRuntimeSetup>>("selected stock players");
        if (story_only && !out->lifecycle.players.empty()) return absent<std::shared_ptr<const GalacticAiRuntimeSetup>>("story-only runtime with no selected players");
        const auto perception_difficulty = out->lifecycle.players.empty() ? authored_difficulty : std::string_view(out->lifecycle.players.front().difficulty);
        perception = *require(prepare_ai_perception_content(files, data, plan, *out->content, perception_difficulty));
        out->story_players.logical_fps = perception.logical_fps;
        for (const auto* token : {"FRIENDLYINTERNALCONNECTIVITY", "FRIENDLYEXTERNALCONNECTIVITY", "ENEMYINTERNALCONNECTIVITY", "ENEMYEXTERNALCONNECTIVITY"})
            perception.path_coefficients_requested |= loaded.equations.uses_lookup({"VARIABLE_TARGET", token});
        if (perception.path_coefficients_requested && !perception.trade_movement_factor)
            out->load_diagnostics.push_back("galactic path coefficients unavailable: TradeRouteMovementFactor has no numeric owner");
        for (const auto& line : perception.spawn_diagnostics) out->load_diagnostics.push_back("galactic AI spawn: " + line);
        if (plan.galaxy().seed != perception.seed) return absent<std::shared_ptr<const GalacticAiRuntimeSetup>>("qualified 32-bit AI seed");
        perception.uses_fog = uses_fog;
        for (auto& player : perception.players) {
            const auto chosen = std::find_if(out->lifecycle.players.begin(), out->lifecycle.players.end(),
                [&](const auto& row) { return row.player == player.player; });
            player.ai = chosen != out->lifecycle.players.end();
            if (player.ai) player.difficulty = chosen->difficulty;
            // WGA-431: one choice. The campaign's own selection made the same one; an explicit selection may name another.
            if (player.ai && chosen->enemy) player.enemy = chosen->enemy;
            // WGA-80: a human seat keeps the perception of the type the campaign assigns it; the computer still plays only `ai` seats.
            const auto* campaign = data.campaign(plan.campaign_name());
            const auto binding = std::find_if(plan.player_bindings().begin(), plan.player_bindings().end(),
                [&](const auto& row) { return row.player.player_id == player.player; });
            if (campaign && binding != plan.player_bindings().end() && binding->active) {
                const auto assigned = campaign_assigned_ai_type(*campaign, binding->faction);
                player.profile = !assigned.empty() && loaded.players.contains(ai::upper_case(assigned));
            }
        }
        out->human_perception = story_only && galactic_ai_assigns_any_human(data, plan, loaded);
        // GA-10/12/13: the campaign facts the story scripts' world reads use (the same values the AI's perception reads).
        for (auto& story_player : out->story_players.players)
            for (const auto& facts : perception.players)
                if (facts.player == story_player.id) { story_player.neutral = facts.neutral; story_player.ai = facts.ai; }
        for (const auto& force : perception.force_types) {
            out->story_players.type_combat_ratings.emplace(force.type, force.power);
            out->story_players.type_reach.emplace(force.type, GalacticStoryPlayers::TypeReach{force.max_attack_distance, force.min_attack_distance});
        }
        for (const auto& planet : perception.planets)
            if (planet.base_income) out->story_players.planet_base_income.emplace(planet.planet, *planet.base_income);
        out->story_players.seed = plan.galaxy().seed;
        if (out->story_scripts && out->story_scripts->uses_perception())
            out->story_players.perception = out->object_scripts && out->object_scripts->perception() ? out->object_scripts->perception()
                : require(GalacticObjectPerception::load(files));
        if (out->story_players.perception || (out->object_scripts && out->object_scripts->perception())) {
            auto script_world = std::make_shared<const GalacticScriptWorld>(perception); // GOL-17
            script_world->use_evaluators(out->content->ai, out->modules, out->multiplayer);             // GOL-22
            out->story_players.script_world = std::move(script_world);
        }
        phase.emplace("prep.ai_runtime.route_z_adjust");
        for (const auto& location : plan.locations()) if (location.planet) {
            // CGS-22: a planet type with no loadable base is skipped (noted once by space-entry preparation) and keeps the
            // constructor default adjustment; any other resolve failure still refuses.
            const auto resolved_original = catalog.resolve(location.original_type, data::Category::game_object);
            if (!resolved_original && stock_name_skippable(resolved_original.error())) { out->route_z_adjust.emplace(location.planet->id, ai::Real{}); continue; }
            const auto original = require(resolved_original);
            if (const auto* value = original.value("Layer_Z_Adjust")) {
                const auto z = ai::parse_real(value->value.raw_text);
                if (!z) return absent<std::shared_ptr<const GalacticAiRuntimeSetup>>("source planet Layer_Z_Adjust number");
                out->route_z_adjust.emplace(location.planet->id, *z);
            } else out->route_z_adjust.emplace(location.planet->id, ai::Real{}); // WGA-257: shared original-type constructor default
        }
        out->story_players.route_z_adjust = out->route_z_adjust;
        out->story_players.maximum_fleet_distance = perception.maximum_fleet_distance;
        out->story_players.threat_tolerances = {loaded.constants.low_threat_tolerance, loaded.constants.medium_threat_tolerance,
            loaded.constants.high_threat_tolerance};
        phase.emplace("prep.ai_runtime.fingerprint");
        std::string fingerprint = "eawr-galactic-runtime-content-v5";
        // The same bytes, also cut into named groups so a mismatch can be compared group by group.
        std::vector<std::pair<std::string, std::string>> groups;
        const auto group = [&](std::string_view name) { groups.emplace_back(std::string(name), std::string()); };
        const auto field = [&](std::string_view value) {
            const auto text = std::to_string(value.size()) + ":" + std::string(value);
            fingerprint += text;
            if (!groups.empty()) groups.back().second += text;
        };
        const auto node = [&](auto&& self, const data::XmlNode& value) -> void {
            field(value.name); field(value.raw_text); field(std::to_string(value.attributes.size()));
            for (const auto& attribute : value.attributes) { field(attribute.name); field(attribute.value); }
            field(std::to_string(value.children.size()));
            for (const auto& child : value.children) self(self, child);
        };
        group("types");
        for (const auto& binding : plan.type_bindings()) if (const auto* type = plan.original_type(binding.id)) {
            auto resolved = catalog.resolve(type->name, data::Category::game_object);
            if (!resolved && stock_name_skippable(resolved.error())) continue;
            const auto object = require(std::move(resolved));
            field(std::to_string(binding.id)); field(binding.original_type);
            for (const auto& value : object.values) node(node, value.value);
        }
        group("lifecycle-xml");
        for (const auto& [path, bytes] : out->lifecycle.xml) { field(path); field(bytes); }
        group("ai-modules");
        for (const auto& [path, script] : out->modules) {
            const auto program = script::program_digest(script);
            field(path);
            field(std::string_view(reinterpret_cast<const char*>(program.data()), program.size()));
        }
        group("story-scripts");
        field(out->story_scripts->fingerprint());
        if (!out->object_scripts->types().empty()) {
            group("object-scripts");
            field(out->object_scripts->fingerprint());
        }
        if (!out->object_scripts->types().empty() || !out->story_players.unplaced_types.empty()) {
            group("unplaced-types");
            // The unplaced type identities come from the whole catalog's name set, which this digest otherwise sees only for placed types;
            // object scripts and story scripts both read them (the story scripts' Find_Object_Type, Is_Valid and object query).
            field(std::to_string(out->story_players.unplaced_types.size()));
            for (const auto& [name, id] : out->story_players.unplaced_types) { field(name); field(std::to_string(id)); }
        }
        group("story-players");
        if (out->story_scripts->runs_scripts()) {
            group("story-gui-registry");
            field(static_cast<const StoryGuiRegistry&>(*out->story_players.gui_lookup).digest());
            group("story-players");
            field("story-player-lookup-v3");
            field(std::to_string(out->story_players.factions.size()));
            for (const auto& faction : out->story_players.factions) field(faction);
            field(std::to_string(out->story_players.players.size()));
            for (const auto& player : out->story_players.players) { field(std::to_string(player.id)); field(player.faction); field(player.difficulty); }
            field(std::to_string(out->story_players.types.size()));
            for (const auto& [name, id] : out->story_players.types) { field(name); field(std::to_string(id)); }
            field(out->story_players.local_player ? std::to_string(*out->story_players.local_player) : "no-local-player");
            if (out->story_players.shared_local_player) field("shared-local-" + std::to_string(*out->story_players.shared_local_player));
            field(std::to_string(out->story_players.planets.size()));
            for (const auto& [name, id] : out->story_players.planets) { field(name); field(std::to_string(id)); }
            field(std::to_string(out->story_players.planet_types.size()));
            for (const auto& [planet, row] : out->story_players.planet_types) { field(std::to_string(planet)); field(row.first); field(std::to_string(row.second)); }
        }
        group("multiplayer");
        if (out->multiplayer) field("multiplayer-story-random");
        group("registry-files");
        for (const auto& registry : catalog.registry_files()) if (registry.loaded && registry.input_sha256) { field(registry.included_path); field(*registry.input_sha256); }
        group("start-settings");
        field(plan.campaign_name()); field(uses_fog ? "fog" : "visible");
        field(perception.is_story_campaign ? (*perception.is_story_campaign ? "story" : "ordinary") : "story-unavailable");
        field(std::to_string(perception.markup_hints.size()));
        for (const auto& [player, hints] : perception.markup_hints) {
            field(std::to_string(player)); field(hints.set);
            field(std::to_string(hints.defaults.size()));
            for (const auto& [name, value] : hints.defaults) { field(name); field(std::to_string(value.repr)); }
            field(std::to_string(hints.planets.size()));
            for (const auto& [planet, values] : hints.planets) {
                field(planet); field(std::to_string(values.size()));
                for (const auto& [name, value] : values) { field(name); field(std::to_string(value.repr)); }
            }
        }
        field(std::to_string(perception.seed));
        group("ai-players");
        for (const auto& player : out->lifecycle.players) {
            field(std::to_string(player.player)); field(ai::upper_case(player.player_type)); field(ai::upper_case(player.difficulty));
            field(player.enemy ? std::to_string(*player.enemy) : "absent"); field(player.human ? std::to_string(*player.human) : "absent");
        }
        group("type-table");
        const auto digest = units::galactic_content_identity(types);
        field(core::sha256_hex(digest));
        field(std::to_string(out->content->registered_types.size()));
        for (auto id : out->content->registered_types) field(std::to_string(id));
        out->content_identity = core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(fingerprint.data()), fingerprint.size()));
        for (const auto& [name, bytes] : groups) {
            if (!out->content_identity_detail.empty()) out->content_identity_detail += ' ';
            out->content_identity_detail += name + "=" + core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size())).substr(0, 8);
        }
        // Once per load, also on a load that goes through: the build that writes a save then leaves its groups readable
        // for comparison with a build that refuses it.
        out->load_diagnostics.push_back("galactic AI content identity " + out->content_identity.substr(0, 8) + ": " + out->content_identity_detail);
        static_cast<void>(loaded);
        return Result::success(std::move(out));
    } catch (const std::exception& error) { return absent<std::shared_ptr<const GalacticAiRuntimeSetup>>(error.what()); }
}


namespace {
// L-55 (#8532): the campaign registry as its battles see it: the story-owned store on the async schedule, else the AI engine's.
class RuntimeCampaignStore final : public CampaignGlobalStore {
public:
    explicit RuntimeCampaignStore(std::weak_ptr<Runtime> owner) : owner_(std::move(owner)) {}
    [[nodiscard]] const Registry* values() const override {
        const auto owner = owner_.lock();
        if (!owner) return nullptr;
        return owner->story_globals.active() ? &owner->story_globals.values() : &owner->engine->globals();
    }
    void commit(auth::ServiceReport& report) override {
        const auto owner = owner_.lock();
        if (!owner) return;
        if (owner->story_globals.active()) owner->story_globals.commit(report);
        else owner->engine->commit_global_values(report);
    }
    void notes(std::vector<core::LoadNote>& notes) override {
        if (const auto owner = owner_.lock()) owner->live().add_runtime_load_notes(notes);
    }
private:
    std::weak_ptr<Runtime> owner_;
};
} // namespace

core::Result<checkpoint::GameLoadOptions::PreparedGalacticScripts> prepare_galactic_ai_runtime(
    std::shared_ptr<const GalacticAiRuntimeSetup> setup, GalacticAiRuntimeProviders providers, GalacticAiRuntimeBirth birth,
    std::vector<std::string>* plan_diagnostics) {
    using Prepared = checkpoint::GameLoadOptions::PreparedGalacticScripts;
    using Result = core::Result<Prepared>;
    if (!setup || !setup->executor || !setup->content) return absent<Prepared>("campaign content/executor");
    if (!providers.execution_input || (!providers.prepare_connectivity && !providers.prepare_connectivity_publication)) return absent<Prepared>("B live connectivity and execution route inputs");
    if (!providers.bind_actions) return absent<Prepared>("R2 native action/journal owner");
    if (!providers.prepare_battle || !providers.prepare_child_scripts) return absent<Prepared>("R4 retained listeners and child parent context");
    if (providers.freestore_types.empty()) return absent<Prepared>("original freestore type inventory");
    if (!providers.placement || !providers.shadow_placement || !setup->immediate_instances || !setup->immediate_requests)
        return absent<Prepared>("stock native placement and explicit immediate work budget");
    if (setup->content_identity.size() != 64 || setup->modules.empty() || (setup->lifecycle.players.empty() && !setup->story_only)
        || (setup->story_only && !setup->lifecycle.players.empty())) return absent<Prepared>("selected stock closure identity/modules/players");
    try {
        auto runtime = std::make_shared<Runtime>(); runtime->setup = std::move(setup); runtime->providers = std::move(providers);
        // Async step 4: the late schedule's window body goes to its own thread when the platform registered a pool for it.
        if (!runtime->setup->story_only && runtime->setup->lifecycle.schedule.late_inline && lane_thread_requested() && galactic_ai_lane_executor_factory() && !runtime->providers.observe) {
            auto pool = galactic_ai_lane_executor_factory()();
            // EAWR_GCAI_LANE=inline (diagnostic): the lane thread on, but its partitions run on the lane thread itself (no worker pool).
            if (foc::galactic_ai_lane_setting() == "inline") pool = std::make_shared<sim::InlineExecutor>();
            if (pool) runtime->lane_executor = std::make_shared<LaneExecutor>(std::move(pool));
            runtime->lane_enabled = static_cast<bool>(runtime->lane_executor);
            runtime->lane_mode = foc::galactic_ai_lane_setting();
            {
                const std::string diag = foc::galactic_ai_diag_setting();
                runtime->diag_skip_apply = diag.find("noapply") != std::string::npos;
                if (const auto at = diag.find("delay:"); at != std::string::npos)
                    runtime->diag_delay_ms = static_cast<std::uint32_t>(std::strtoul(diag.c_str() + at + 6, nullptr, 10));
            }
            if (const auto colon = runtime->lane_mode.find(':'); colon != std::string::npos) {
                runtime->lane_mode_n = static_cast<std::uint64_t>(std::strtoull(runtime->lane_mode.c_str() + colon + 1, nullptr, 10));
                runtime->lane_mode.resize(colon);
            }
        }
        const auto& input = *runtime->setup;
        runtime->live_players = input.lifecycle.players;
        runtime->player_runtime.try_emplace(0);
        for (const auto& player : input.lifecycle.players) runtime->player_runtime.try_emplace(player.player);
        for (auto& [actor, slice] : runtime->player_runtime) {
            static_cast<void>(actor); slice.economy.try_emplace(0);
            for (const auto& player : input.perception.players) slice.economy.try_emplace(player.player);
        }
        auto loaded = ga::load_data(input.lifecycle); if (!loaded) return Result::failure(loaded.error());
        runtime->data = std::move(loaded).value();
        auto& host = *runtime->host; host.setup.seed = input.perception.seed; host.setup.content = input.content->ai;
        host.setup.multiplayer = input.multiplayer; // Is_Multiplayer_Mode (#11879): the campaign's transport mode
        // FindPlanet in the plan, freestore and evaluator scripts: the newest planet of each authored name (RGC-113).
        host.galactic_planets_by_name = foc::detail::newest_planets_by_name(runtime->setup->story_players.planets);
        for (const auto& type : host.setup.content.types) { host.types.emplace(type.type_id, &type); host.types_by_name.emplace(ai::upper_case(type.name), &type); }
        for (const auto& faction : input.story_players.factions) host.setup.faction_names.insert(ai::upper_case(faction));
        ga::index_freestore_types(*runtime->pool, *input.content);
        // WGA-439: Can_Land_On_Planet reads the authored planet restriction lists and original category masks.
        for (const auto& [id, planet] : input.content->planets)
            runtime->pool->planet_restrictions.emplace(id, ga::FreestorePlanetRestriction{planet.restricted_categories, planet.restricted_types});
        for (const auto& type : input.content->ai.types) runtime->pool->type_categories.emplace(type.type_id, type.category_bits);
        for (const auto& player : input.perception.players) {
            const auto selected = std::find_if(input.lifecycle.players.begin(), input.lifecycle.players.end(), [&](const auto& p) { return p.player == player.player; });
            host.setup.players.push_back({player.player, player.faction, player.neutral, selected != input.lifecycle.players.end(),
                selected != input.lifecycle.players.end() ? selected->player_type : "", player.human});
        }
        for (const auto& player : host.setup.players) host.players.emplace(player.player, &player);
        auto materialized = ai::galactic_goals::materialize_plan_catalog(host, input.plans);
        if (!materialized) return Result::failure(materialized.error());
        if (plan_diagnostics) {
            plan_diagnostics->clear();
            for (const auto& line : materialized.value().diagnostics) plan_diagnostics->push_back("galactic AI plan: " + line);
        }
        runtime->plans = std::make_shared<const ai::galactic_goals::MaterializedPlanCatalog>(std::move(materialized).value());
        runtime->world = std::make_shared<ai::GalacticWorld>(input.perception); host.ai_world = runtime->world;
        runtime->world->enable_live_deltas(input.lifecycle.service_periods[static_cast<std::size_t>(ga::Service::perception)], input.executor);
        runtime->world->set_producer_executor_supplier([weak = std::weak_ptr<Runtime>(runtime)]() -> const sim::PartitionExecutor* {
            const auto owner = weak.lock(); return owner ? owner->current_executor() : nullptr;
        });
        const auto engine_started = std::chrono::steady_clock::now(); // diagnostics: the AI engine's set-up time (ai-engine line)
        const bool measure_memory = gc_profile::enabled.load(std::memory_order_relaxed); // the process memory is read only with the profile on
        const auto memory_before = measure_memory ? core::host::process_memory_bytes() : core::host::ProcessMemory{}; // what the engine's creation adds
        runtime->engine = std::make_shared<ai::Engine>(runtime->host, runtime->data, runtime->plans->plans,
            input.plans.registered_names);
        host.engine = runtime->engine.get();
        runtime->engine->set_galactic_stage_catalog(runtime->plans);
        runtime->engine->bind_write_probe(runtime->write_probe);
        const auto weak_timeline = std::weak_ptr<Runtime>(runtime);
        auto child = runtime->providers.prepare_child_scripts(runtime->engine, runtime->world, [weak_timeline](ModeId mode) {
            const auto owner = weak_timeline.lock();
            if (!owner) return std::shared_ptr<GameSession::ChildTimelineValueReader>{};
            auto reader = std::make_shared<GameSession::ChildTimelineValueReader>();
            if (owner->child_timeline_factory) *reader = owner->child_timeline_factory(mode);
            else owner->pending_child_timelines.emplace_back(mode, reader);
            return reader;
        });
        if (!child) return Result::failure(child.error());
        runtime->child_scripts = std::move(child).value();
        if (!runtime->child_scripts.parent_queries) return absent<Prepared>("child parent queries");
        host.find_target_queries = std::make_shared<ai::GalacticFindTargetQueries>(*runtime->engine, *runtime->world, nullptr, nullptr, ga::Mode::galactic);
        // GGL-03: one mounted evaluator host per decision chain, plus an idle serial-reader host.
        for (auto& [player, slice] : runtime->player_runtime) {
            static_cast<void>(player);
            auto evaluators = foc::tactical_ai_detail::ScriptEvaluators::create(runtime->host, input.modules);
            if (!evaluators) return Result::failure(evaluators.error());
            slice.evaluators = std::move(evaluators).value();
        }
        runtime->engine->set_script_evaluator_reader([weak = std::weak_ptr<Runtime>(runtime)] {
            const auto owner = weak.lock();
            if (!owner || owner->host->script_service_active.load(std::memory_order_relaxed) || owner->host->in_object_turn)
                return static_cast<foc::tactical_ai_detail::ScriptEvaluators*>(nullptr);
            const auto player = Runtime::decision_owner_ == owner.get() ? Runtime::decision_player_ : 0;
            const auto selected = owner->player_runtime.find(player);
            return selected == owner->player_runtime.end() ? nullptr : selected->second.evaluators.get();
        });
        // Owner rule 2026-12-08: a contrast library that cannot load (a syntax error, a precompiled chunk, a failing root, a
        // quota) is reported and left unloaded, as retail does (rig 12-08: the game goes on without the library). The campaign
        // starts and the save loads with the contrast the loader set before the fault; only a refusal of the host itself fails.
        // The fault depends on the mounted file bytes only, so every peer takes the same decision.
        std::vector<std::string> contrast_faults;
        if (auto contrast = foc::tactical_ai_detail::load_contrast(host, input.modules, &contrast_faults); !contrast) return Result::failure(contrast.error());
        if (plan_diagnostics)
            for (const auto& fault : contrast_faults) plan_diagnostics->push_back("galactic AI contrast library: " + fault);
        auth::ModuleManifest manifest;
        std::uint64_t module_bytes{};
        for (const auto& [path, bytes] : input.modules) { module_bytes += bytes.size(); if (auto added = manifest.add(path, bytes); !added) return Result::failure(added.error()); }
        // DiscreteDistribution for the plan and freestore scripts: the one definition the story and battle hosts use.
        if (auto added = manifest.add(foc::distribution::distribution_module, std::string(foc::distribution::distribution_source)); !added)
            return Result::failure(added.error());
        auth::SessionConfig config; config.seed = input.perception.seed; config.galactic_clock = true;
        config.tick_duration = {1, ga::gc::galactic_frames_per_second}; config.script_directories = {"Data/Scripts/Library/", "Data/Scripts/FreeStore/"};
        // An uncaught Lua error ends only the failing call or thread; engine calls the same resume already made stay applied
        // (the original applies them at call time, retail check #9552) and only the failing call's own output is discarded.
        // The player's AI and its other scripts keep running. A plan left without a live thread ends at its next pump (PL-42), so a plan whose script fails
        // ends as in the original, and a free-store callback that fails costs that one call. Budget and quota faults still
        // retire the instance. Host policy, identical on every peer, not saved.
        config.retire_on_lua_error = false;
        config.preserve_output_on_lua_error = true;
        const auto scheduler_started = std::chrono::steady_clock::now();
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest)); if (!scripts) return Result::failure(scripts.error());
        const auto scheduler_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - scheduler_started).count();
        std::vector<core::Diagnostic> diagnostics;
        foc::tactical_ai_detail::register_globals(scripts.value(), runtime->host, diagnostics, true, false);
        foc::tactical_ai_detail::register_methods(scripts.value(), runtime->host, diagnostics);
        if (auto registered = foc::distribution::register_discrete_distribution(scripts.value()); !registered) return Result::failure(registered.error());
        if (!diagnostics.empty()) return Result::failure(diagnostics.front());
        if (auto registered = ga::register_freestore_bindings(scripts.value(), runtime->pool); !registered) return Result::failure(registered.error());
        if (auto registered = ai::register_galactic_markup_bindings(scripts.value(), runtime->world, runtime->engine,
            [weak = std::weak_ptr<Runtime>(runtime)](auto player, auto source, auto target) -> core::Result<std::vector<sim::galactic::PlanetId>> {
                auto owner = weak.lock();
                if (!owner || !owner->routes.contains(player)) return absent<std::vector<sim::galactic::PlanetId>>("retained markup execution path");
                auto path = ga::cached_execution_path(owner->routes.at(player), player, source, target);
                if (!path) return core::Result<std::vector<sim::galactic::PlanetId>>::failure(path.error());
                return core::Result<std::vector<sim::galactic::PlanetId>>::success(std::move(path).value().planets);
            }); !registered) return Result::failure(registered.error());
        if (runtime->providers.publish_freestore) {
            const auto weak = std::weak_ptr<Runtime>(runtime);
            if (auto registered = ga::register_qualified_freestore_bindings(scripts.value(), [weak] {
                auto owner = weak.lock(); return owner && owner->actions ? owner->actions->freestore_owner().lock() : nullptr;
            }); !registered) return Result::failure(registered.error());
        }
        const auto memory_after = measure_memory ? core::host::process_memory_bytes() : core::host::ProcessMemory{};
        const auto grown = [](std::uint64_t before, std::uint64_t after) { return after > before ? after - before : std::uint64_t{}; };
        gc_profile::AiStats::instance().engine_created(static_cast<std::uint64_t>(scheduler_ns), static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - engine_started).count()),
            input.modules.size(), module_bytes, grown(memory_before.resident_bytes, memory_after.resident_bytes),
            grown(memory_before.private_bytes, memory_after.private_bytes));
        // WST-53: sub-plot scripts live in the story scheduler; a campaign whose plots name none keeps it empty. (`setup` was moved into the runtime above.)
        runtime->story_link = std::make_shared<GalacticStoryLink>();
        auto scoring_seed = std::make_shared<std::map<std::string, auth::Value>>();
        auto story = runtime->setup->story_scripts ? create_galactic_story_scheduler(*runtime->setup->story_scripts, config,
            runtime->setup->multiplayer, runtime->setup->story_players,
            [weak = std::weak_ptr<Runtime>(runtime), ai = runtime->world_immediate_rules().ai_players]() -> std::shared_ptr<const ga::gc::GalacticSnapshot> {
                const auto owner = weak.lock();
                return owner && owner->galaxy_ ? galactic_world_as_found(owner->live(), ai) : nullptr; // #13295
            }, [weak = std::weak_ptr<Runtime>(runtime)](const std::string& key) -> std::optional<auth::Value> {
                const auto owner = weak.lock();
                if (!owner) return std::nullopt;
                // W1 S5: on the async schedule the story reads its own store; the AI's registry is the AI's.
                if (owner->story_globals.active()) {
                    const auto found = owner->story_globals.values().find(key);
                    if (found == owner->story_globals.values().end()) return std::nullopt;
                    return ai::Engine::global_value_of(found->second);
                }
                return owner->engine->global_value(key);
            }, runtime->story_link, scoring_seed) : auth::ScriptScheduler::create(config, {});
        if (!story) return Result::failure(story.error());
        std::optional<auth::ScriptScheduler> objects;
        if (runtime->setup->object_scripts && !runtime->setup->object_scripts->types().empty()) {
            auto created = runtime->setup->object_scripts->create_scheduler(config);
            if (!created) return Result::failure(created.error());
            if (auto registered = register_galactic_object_bindings(created.value(), runtime->setup->story_players, runtime->story_link,
                [weak = std::weak_ptr<Runtime>(runtime)](const std::string& key) -> std::optional<auth::Value> {
                    const auto owner = weak.lock();
                    if (!owner) return std::nullopt;
                    if (owner->story_globals.active()) {
                        const auto found = owner->story_globals.values().find(key);
                        if (found == owner->story_globals.values().end()) return std::nullopt;
                        return ai::Engine::global_value_of(found->second);
                    }
                    return owner->engine->global_value(key);
                }); !registered)
                return Result::failure(registered.error());
            objects.emplace(std::move(created).value());
        }
        auto install = [runtime, birth, scoring_seed, config](GameSession& game) -> core::Result<void> {
            if (!game.galactic_scripts()) return absent<void>("reconstructed galactic schedulers");
            if (auto bound = game.galactic_scripts()->bind_ground_abilities(); !bound) return bound;
            // W1 S5: on the async schedule the story's GlobalValue writes go to the story-owned store (sim-owned, hashed live), seeded
            // from the registry as it stands; a restore then replaces it with the saved store.
            if (runtime->outbox.schedule().apply_delay != 0 && !runtime->story_globals.active())
                runtime->story_globals.activate(runtime->engine->globals());
            // L-55 (#8532): the battles of this campaign continue its GlobalValue registry.
            auto battle_globals = std::make_shared<CampaignBattleGlobals>(
                std::make_shared<RuntimeCampaignStore>(std::weak_ptr<Runtime>(runtime)));
            game.set_child_globals({battle_globals, [battle_globals] { return battle_globals->write_back(); }});
            game.galactic_scripts()->set_global_value_committer([weak = std::weak_ptr<Runtime>(runtime)](auth::ServiceReport& report) {
                const auto owner = weak.lock();
                if (!owner) return;
                if (owner->story_globals.active()) owner->story_globals.commit(report);
                else owner->engine->commit_global_values(report);
            });
            runtime->world->bind_timeline_reader(game.active_timeline_reader());
            runtime->child_timeline_factory = game.child_timeline_reader_factory();
            for (const auto& [mode, reader] : runtime->pending_child_timelines)
                *reader = runtime->child_timeline_factory(mode);
            runtime->pending_child_timelines.clear();
            runtime->active_scripts.get() = &game.galactic_scripts()->ai_scheduler();
            runtime->retained_scripts = runtime->active_scripts.get();
            runtime->object_scripts = game.galactic_scripts()->object_scheduler();
            // Story chunks may query live objects before their main thread starts.
            runtime->galaxy_ = &game.galactic_scripts()->parent_world();
            runtime->prepared_shell = std::async(std::launch::async, [setup = runtime->galaxy_->setup()]() {
                return ga::gc::GalacticSession::create(setup);
            });
            if (birth == GalacticAiRuntimeBirth::fresh_campaign && runtime->setup->story_scripts) {
                runtime->setup->story_scripts->evaluate_scoring_definitions(config, runtime->setup->multiplayer,
                    runtime->setup->story_players, [weak = std::weak_ptr<Runtime>(runtime)] {
                        const auto owner = weak.lock();
                        return owner && owner->galaxy_ ? owner->live().snapshot() : nullptr;
                    });
                *scoring_seed = runtime->setup->story_scripts->initial_globals();
            }
            if (game.galactic_scripts()->object_scheduler()) {
                auto engine = make_galactic_object_engine(runtime->setup->object_scripts,
                    [weak = std::weak_ptr<Runtime>(runtime), catalog = runtime->setup->object_query_catalog,
                     perception = runtime->setup->object_scripts->perception()](
                        ga::gc::GalacticSession& world, const sim::PartitionExecutor& executor)
                        -> core::Result<std::shared_ptr<auth::ImmediateEffectHost>> {
                        const auto owner = weak.lock();
                        if (!owner) return absent<std::shared_ptr<auth::ImmediateEffectHost>>("object script world owner");
                        auto rules = owner->world_immediate_rules();
                        add_galactic_object_world_rules(rules, catalog, executor, perception, owner->setup->perception.logical_fps,
                            owner->setup->story_players.planets, owner->setup->story_players.script_world);
                        return core::Result<std::shared_ptr<auth::ImmediateEffectHost>>::success(
                            make_galactic_world_immediate_host(world, std::move(rules), owner->setup->immediate_requests));
                    }, runtime->setup->immediate_instances);
                if (!engine) return absent<void>("galactic object-script content");
                if (auto bound = game.galactic_scripts()->set_object_engine(std::move(engine)); !bound) return bound;
            }
            // WST-56: plan scripts (the retail interventions) reach the campaign's plots through Get_Story_Plot.
            if (const auto* plots = game.story_engine()) {
                // W1 S6: on the async schedule the plan scripts' plot edits are buffered with the window and applied by the world when
                // its publication becomes visible; the reference applies them at once.
                if (runtime->outbox.schedule().apply_delay != 0) {
                    runtime->apply_plot = game.story_plot_applier(); // bound to the session's heap state, not to the movable handle
                    runtime->host->story_plots = foc::StoryPlotLink::from(plots->definitions(),
                        [weak = std::weak_ptr<Runtime>(runtime)](const sim::galactic::story::PlotCommand& plot) -> core::Result<void> {
                            const auto owner = weak.lock();
                            if (!owner) return absent<void>("plot buffer owner");
                            owner->plot_buffer.get().push_back(plot);
                            return core::Result<void>::success();
                        });
                } else runtime->host->story_plots = foc::StoryPlotLink::from(plots->definitions(),
                    game.story_plot_applier()); // bound to the session's heap state, not to the movable handle
            }
            // WST-37/55/56: world scripts commit plot edits, events and flags in command order.
            // A campaign without a story plot links too: the script commands that write the world need no plot engine.
            if (game.galactic_scripts()->object_scheduler()
                    || (runtime->setup->story_scripts && runtime->setup->story_scripts->runs_scripts()))
                if (auto linked = game.connect_story_link(runtime->story_link); !linked) return linked;
            // GA-24: the script lookups read this campaign's budgets (Variable_Self.BudgetAllocation).
            if (const auto& script_world = runtime->setup->story_players.script_world) {
                std::vector<sim::galactic::PlayerId> players;
                for (const auto& player : runtime->setup->perception.players) players.push_back(player.player);
                struct Reader final : GalacticScriptWorld::BudgetReader {
                    std::weak_ptr<Runtime> runtime;
                    std::vector<sim::galactic::PlayerId> players;
                    [[nodiscard]] std::optional<GalacticScriptWorld::Budgets> read() const override {
                        const auto owner = runtime.lock();
                        if (!owner) return std::nullopt;
                        return script_budgets(owner->billing_view, *owner->funding, players);
                    }
                };
                auto reader = std::make_shared<Reader>();
                reader->runtime = runtime; reader->players = players;
                script_world->use_budgets(std::move(reader), std::move(players));
                // GOL-22: evaluator scripts read the GlobalValue registry the world scripts read.
                struct Globals final : GalacticScriptWorld::GlobalReader {
                    std::weak_ptr<Runtime> runtime;
                    [[nodiscard]] std::optional<auth::Value> read(const std::string& key) const override {
                        const auto owner = runtime.lock();
                        if (!owner) return std::nullopt;
                        if (owner->story_globals.active()) {
                            const auto found = owner->story_globals.values().find(key);
                            if (found == owner->story_globals.values().end()) return std::nullopt;
                            return ai::Engine::global_value_of(found->second);
                        }
                        return owner->engine->global_value(key);
                    }
                };
                auto globals = std::make_shared<Globals>();
                globals->runtime = runtime;
                script_world->use_globals(std::move(globals));
            }
            if (runtime->setup->story_scripts && runtime->setup->story_scripts->runs_scripts()) {
                game.bind_story_scripts(runtime->setup->story_scripts);
                // #9324: the scoring script stays resident in the story scheduler for the campaign (fresh or restored).
                if (const auto scoring = runtime->setup->story_scripts->scoring_instance(); scoring != 0)
                    game.galactic_scripts()->set_story_resident_instances({scoring});
                if (birth == GalacticAiRuntimeBirth::fresh_campaign) {
                    std::vector<std::string> started;
                    if (auto begun = start_galactic_story_scripts(game.galactic_scripts()->story_scheduler(), *runtime->setup->story_scripts, started,
                            runtime->setup->story_players.campaign_name); !begun)
                        return begun;
                    for (auto& line : started) runtime->setup->load_diagnostics.push_back("story script: " + std::move(line));
                }
            }
            const auto weak = std::weak_ptr<Runtime>(runtime);
            auto digest_work = std::make_shared<GalacticAiDigestWork>();
            GalacticAiStateAdapter measure;
            if (runtime->providers.observe) measure = [digest_work](auto state) -> core::Result<std::shared_ptr<ga::StateContributor>> {
                return core::Result<std::shared_ptr<ga::StateContributor>>::success(std::make_shared<MeasuredState>(std::move(state), digest_work));
            };
            auto installed = install_composed_galactic_ai(game, [runtime, weak, &game, birth](auto& galaxy) -> core::Result<GalacticAiContributors> {
                runtime->galaxy_ = &galaxy;
                if (!runtime->providers.publish_freestore) {
                    auto pool = ga::copy_freestore(*galaxy.snapshot(), runtime->providers.freestore_types, *runtime->setup->executor);
                    if (!pool) return core::Result<GalacticAiContributors>::failure(pool.error());
                    runtime->pool->pool = std::make_shared<const ga::FreestorePool>(std::move(pool).value());
                } else {
                    // No query/service runs during installation. The actual native
                    // owner publishes after construction and again after restore.
                    runtime->pool->pool = std::make_shared<const ga::FreestorePool>();
                }
                if (auto bound = runtime->world->bind(galaxy.snapshot(), {}, *runtime->setup->executor, galaxy.completed_tick(), galaxy.next_entity_id()); !bound)
                    return core::Result<GalacticAiContributors>::failure(bound.error());
                runtime->world->bind_economy_supplier([weak] {
                    auto owner = weak.lock(); return owner ? owner->copy_economy() : absent<std::shared_ptr<const ai::GalacticEconomyRuntime>>("retained economy publisher");
                });
                if (auto published = runtime->publish_economy(); !published) return core::Result<GalacticAiContributors>::failure(published.error());
                runtime->execution = std::make_shared<ga::LiveExecutionStateContributor>(runtime->retained, runtime->routes, runtime->pool,
                    [weak](auto player, const ai::DerivedExecutionRestore* reconstruction) -> core::Result<ga::ExecutionRouteInput> {
                        auto owner = weak.lock(); if (!owner || !owner->galaxy_) return absent<ga::ExecutionRouteInput>("retained parent");
                        return owner->providers.execution_input(player, *owner->live().snapshot(), *owner->world, *owner->engine, reconstruction);
                    }, [weak](const auto& state) -> core::Result<void> {
                        auto owner = weak.lock(); if (!owner) return absent<void>("execution native owner");
                        for (const auto& [player, row] : state) {
                            if (!owner->host->players.contains(player)) return absent<void>("restored execution player");
                            for (const auto& [object, plan] : row.reservations) if (!owner->engine->galactic_reservation_valid(player, object, plan)) return absent<void>("restored execution reservation identity");
                        }
                        return core::Result<void>::success();
                    }, *runtime->setup->executor);
                runtime->execution->bind_write_probe(runtime->write_probe);
                if (runtime->providers.execution_writers_tracked) runtime->execution->enable_revision_tracking();
                std::map<ga::gc::PlayerId, sim::math::Fixed> multipliers;
                for (const auto& selection : runtime->setup->lifecycle.players) {
                    const auto& player_type = runtime->data.players.at(ai::upper_case(selection.player_type));
                    // A type that authors no adjustment for the chosen level plays on the dummy adjustment (CGS-26).
                    const auto difficulty = ai::resolve_difficulty(runtime->data, &player_type, selection.difficulty);
                    auto multiplier = script::numeric::to_fixed(difficulty.credit_multiplier);
                    if (!multiplier) return core::Result<GalacticAiContributors>::failure(multiplier.error());
                    multipliers.emplace(selection.player, multiplier.value());
                }
                runtime->credit_multipliers = multipliers;
                for (const auto& player : runtime->setup->story_players.players)
                    runtime->credit_multipliers.try_emplace(player.id, sim::math::Fixed::from_raw(sim::math::Fixed::scale));
                *runtime->live_multipliers = runtime->credit_multipliers;
                runtime->actions = std::make_shared<ga::NativeActions>(galaxy, runtime->funding, runtime->providers.placement, std::move(multipliers),
                    [weak](auto player, auto plan) -> std::optional<std::uint64_t> { auto owner = weak.lock(); return owner ? owner->engine->galactic_goal_for_plan(player, plan) : std::nullopt; },
                    runtime->setup->executor.get(), [content = runtime->setup->content](auto type) -> core::Result<sim::math::Fixed> {
                        const auto found = content->types.find(type); if (found == content->types.end()) return absent<sim::math::Fixed>("original build cost");
                        return script::numeric::to_fixed(ai::real(ai::truncate(found->second.value.cost)));
                    });
                runtime->actions->bind_reconciliation_placement(runtime->providers.reconciliation_placement);
                runtime->actions->bind_write_probe(runtime->write_probe);
                runtime->outbox = ga::IntentOutbox(runtime->setup->lifecycle.schedule);
                // Async lane: the story's GlobalValue writes go to the story-owned store on every async schedule. The install step checks the
                // outbox's schedule BEFORE this line has set it, so the store stayed inactive and the story service (game thread, every
                // tick) called the AI engine's commit_global_values and, through its record scope, refresh_native_records while the lane
                // thread worked inside the same engine (the race found by the symbolized crash stacks of 11-24).
                if (runtime->outbox.schedule().apply_delay != 0 && !runtime->story_globals.active())
                    runtime->story_globals.activate(runtime->engine->globals());
                runtime->lane_batch.sim_side() = ga::OutboxBatch(runtime->setup->lifecycle.schedule);
                runtime->lane_batch.lane_side() = ga::OutboxBatch(runtime->setup->lifecycle.schedule);
                runtime->actions->bind_async_lane_enabled([weak] { const auto owner = weak.lock(); return owner && owner->lane_enabled; });
                runtime->actions->bind_lane_floor([weak]() -> sim::EntityId {
                    const auto owner = weak.lock(); return owner ? owner->lane_floor() : sim::EntityId{};
                });
                runtime->actions->bind_invasion_pending([weak](std::uint64_t request) {
                    const auto owner = weak.lock(); return owner && owner->lane_holds_invasion(request);
                });
                runtime->actions->bind_pending_finish([weak](sim::EntityId build) {
                    const auto owner = weak.lock(); return owner && owner->lane_holds_finish(build);
                });
                runtime->actions->bind_pending_freestore_replay([weak](ga::QualifiedFreestore& staged) -> core::Result<void> {
                    const auto owner = weak.lock();
                    // A late body reads the inbox as its cut left it (empty: the cut drained it), not what the world queued since.
                    if (!owner || owner->body_isolated.get()) return core::Result<void>::success();
                    const sim::InlineExecutor inline_executor;
                    const auto* executor = owner->setup->executor ? owner->setup->executor.get() : &inline_executor;
                    for (const auto& entry : owner->inbox.entries()) {
                        const auto* delivery = std::get_if<ga::NativeActions::Delivery>(&entry);
                        const auto* batch = delivery ? std::get_if<ga::NativeActions::ActorChangesDelivery>(delivery) : nullptr;
                        if (!batch) continue;
                        const auto prepared = [batch](sim::EntityId actor) -> core::Result<ga::FreestoreFacts> {
                            const auto at = std::lower_bound(batch->facts.begin(), batch->facts.end(), actor,
                                [](const auto& row, auto id) { return row.first < id; });
                            if (at == batch->facts.end() || at->first != actor) return absent<ga::FreestoreFacts>("delivered actor facts");
                            return core::Result<ga::FreestoreFacts>::success(at->second);
                        };
                        const auto changes = owner->stage_losses.get().reconciled(batch->changes, owner->stage_loss_pending(),
                            [&staged](sim::EntityId actor) { return staged.facts(actor) != nullptr; });
                        if (auto replayed = apply_galactic_ai_actor_changes(staged, changes, prepared, *executor, owner->lane_enabled); !replayed) {
                            auto error = replayed.error(); error.message += " [path lane inbox replay]"; return core::Result<void>::failure(std::move(error));
                        }
                    }
                    return core::Result<void>::success();
                });
                runtime->actions->bind_pending_bill_remaining([weak](sim::EntityId build) -> std::optional<sim::math::Fixed> {
                    const auto owner = weak.lock();
                    if (!owner || owner->body_isolated.get()) return std::nullopt;
                    std::optional<sim::math::Fixed> latest;
                    for (const auto& entry : owner->inbox.entries())
                        if (const auto* recorded = std::get_if<GalacticAiRecordedBill>(&entry);
                            recorded && recorded->build == build && recorded->effect.kind == ga::BillEffect::Kind::spend)
                            latest = recorded->effect.remaining;
                    return latest;
                });
                // W1 S6 (review #6425): a load note the AI raises inside its window (a failed battle delivery) waits for the window's
                // publication; elsewhere it goes to the world at once.
                runtime->actions->bind_load_note_sink([weak](core::LoadNote& note) {
                    const auto owner = weak.lock();
                    if (!owner || owner->outbox.schedule().apply_delay == 0 || !owner->window_open.get()) return false;
                    owner->window_load_notes.get().push_back(std::move(note));
                    return true;
                });
                // W1 S3: outside the window the world bills against the billing view and logs credits; the AI gets both through
                // the inbox and applies the recorded outcome at its next window start.
                runtime->actions->bind_funding_sinks(
                    [weak](const ga::gc::GalacticSession::NativeProductionNotice& notice)
                        -> std::optional<core::Result<ga::gc::GalacticSession::NativeProductionPayment>> {
                        using Payment = ga::gc::GalacticSession::NativeProductionPayment;
                        using Kind = ga::gc::GalacticSession::NativeProductionNotice::Kind;
                        const auto owner = weak.lock();
                        // Inside the window (the AI's own work) and on the reference schedule the AI decides at once.
                        if (!owner || !owner->defers_deliveries()) return std::nullopt;
                        // A mark comes only from the AI's own production admission (admit() holds the pending goal it marks), which
                        // runs inside the window; one noticed here would be the world writing the AI budget. Counted, must stay 0.
                        if (notice.kind == Kind::marked) { ++owner->apply_tally->marks_outside_window; return std::nullopt; }
                        const auto begin = std::chrono::steady_clock::now();
                        const auto snapshot = owner->live().snapshot();
                        const auto& production = snapshot->production();
                        auto decided = owner->billing_view.active() && production
                            ? owner->billing_view.bill(notice, production->players) : std::nullopt;
                        if (decided) ++owner->apply_tally->bills_viewed;
                        else {
                            // The view cannot answer (no publication holds this purchase row): decide against the AI's state
                            // without writing it. The recorded outcome reaches the AI at its next window start like every other
                            // bill. Counted, must stay 0 (the publication of the window that bought the build is visible from the
                            // apply tick that queues it, before the world can bill it).
                            ++owner->apply_tally->billing_direct;
                            decided.emplace(owner->actions->decide_live_bill(notice));
                        }
                        owner->note_billing_time(begin);
                        if (!*decided) return core::Result<Payment>::failure(decided->error());
                        if (!decided->value().refusal.empty()) owner->note_diagnostic("EAWR-SCRIPT-0211 [warning]: " + decided->value().refusal + " tick=" + std::to_string(snapshot->completed_tick()));
                        if (decided->value().effect.kind != ga::BillEffect::Kind::none)
                            owner->queue(GalacticAiRecordedBill{notice.build, decided->value().effect});
                        return core::Result<Payment>::success(decided->value().payment);
                    },
                    [weak](const ga::gc::GalacticSession::CreditNotification& credit) -> std::optional<core::Result<void>> {
                        const auto owner = weak.lock();
                        if (!owner || !owner->defers_deliveries()) return std::nullopt;
                        // Before the lane's first serviced tick the view has no publication yet: the credit waits in the inbox and
                        // the first publication logs it (service phase). Never applied to the AI outside its window.
                        if (owner->billing_view.active()) {
                            const auto begin = std::chrono::steady_clock::now();
                            auto applied = owner->billing_view.credit(credit);
                            owner->note_billing_time(begin);
                            if (!applied) return applied;
                        }
                        owner->queue(credit);
                        return core::Result<void>::success();
                    });
                // #6917: the control-switch story reward reaches the AI only through its inbox (queued, applied at the next window start).
                // A child sees the sim-side switches, including accepted rewards still waiting for the next window.
                game.set_battle_ai_types([weak] {
                    if (const auto owner = weak.lock()) return owner->inbox.battle_types();
                    return GameSession::BattleAiTypes{};
                });
                *game.ai_control_switch_slot() = [weak](ga::gc::PlayerId player, std::string_view type) -> core::Result<std::string> {
                    const auto owner = weak.lock();
                    if (!owner) return core::Result<std::string>::success("the native AI is gone");
                    const auto lifecycle = owner->manager.lock();
                    if (!lifecycle) return core::Result<std::string>::success("the faction has no native AI instance");
                    const bool human = ai::upper_case(std::string(type)) == "HUMAN";
                    if (!human && !lifecycle->knows_player_type(type)) return core::Result<std::string>::success("the AI player type " + std::string(type) + " is not defined");
                    // A faction without a galactic service still acquires a profile for subsequent battles (TL-27).
                    if (!owner->live_player(player)) {
                        const auto& seats = owner->setup->perception.players;
                        if (std::none_of(seats.begin(), seats.end(), [&](const auto& seat) { return seat.player == player; }))
                            return core::Result<std::string>::success("the faction has no native AI instance");
                        owner->inbox.note_type(player, ai::upper_case(std::string(type)));
                        return core::Result<std::string>::success(std::string());
                    }
                    if (human) owner->takeovers.note(player, owner->ai_ticks);
                    GalacticAiTypeSwitch entry{player, std::string(type)};
                    if (owner->defers_deliveries()) { owner->queue(std::move(entry)); return core::Result<std::string>::success(std::string()); }
                    if (auto applied = owner->apply_type_switch_at_once(entry); !applied) return core::Result<std::string>::failure(applied.error());
                    return core::Result<std::string>::success(std::string());
                };
                // WGS-P10: the seat command itself tells the AI's owner, so a human who leaves before the next service is not missed. The next
                // AI tick is the first that knows of the takeover: what was cut before it is void for this player.
                galaxy.set_faction_taken_handler([weak](ga::gc::PlayerId player) {
                    if (const auto owner = weak.lock(); owner && owner->live_player(player)) owner->takeovers.note(player, owner->ai_ticks);
                });
                runtime->fault_reporter = std::make_shared<Runtime::FaultReporter>(weak);
                runtime->funding->bind_fault_observer(runtime->fault_reporter);
                runtime->billing_view.bind_fault_observer(runtime->fault_reporter);
                // An ignored actor is warned about once per session, so these lines may not reach the saved and hashed publication.
                runtime->actions->bind_runtime_warning_sink([weak](const std::string& line) {
                    if (const auto owner = weak.lock()) owner->note_session_line(line);
                });
                runtime->actions->bind_bill_refusal_sink([weak](const std::string& line) {
                    if (const auto owner = weak.lock()) owner->note_diagnostic("EAWR-SCRIPT-0211 [warning]: " + line);
                });
                runtime->actions->bind_delivery_sink([weak](ga::NativeActions::Delivery& delivery) {
                    const auto owner = weak.lock();
                    if (!owner) return false;
                    if (!owner->defers_deliveries()) {
                        ++owner->apply_tally->delivered_at_once;
                        // #6337: what the async stage loses reaches the AI now, the world only when the slice applies.
                        if (owner->outbox.schedule().apply_delay != 0 && owner->lane_batch.get().open() && owner->lane_batch.get().virtual_tick() != 0)
                            if (const auto* batch = std::get_if<ga::NativeActions::ActorChangesDelivery>(&delivery))
                                for (const auto& change : batch->changes)
                                    if (change.kind == ga::gc::GalacticSession::NativeActorChange::Kind::lost)
                                        owner->stage_losses.get().record(change.actor, {owner->lane_batch.get().snapshot_tick(), owner->lane_batch.get().virtual_tick()});
                        return false;
                    }
                    owner->queue(std::move(delivery));
                    return true;
                });
                runtime->actions->bind_identity_ceiling([weak]() -> sim::EntityId {
                    const auto owner = weak.lock(); return owner ? owner->lane_frontier().id : sim::EntityId{};
                });
                const ga::IntentHookFactory lane_hooks = [weak](ga::gc::PlayerId, const ga::IntentRecord& record) {
                    using Shadow = ga::gc::GalacticSession::NativeActionShadow;
                    ga::IntentHooks hooks;
                    const auto owner = weak.lock();
                    if (!owner) return hooks;
                    if (const auto* force = std::get_if<Shadow::ForceRequest>(&record.request); force && force->force)
                        hooks.force_builder = [placement = owner->providers.reconciliation_placement, request = force->force->request]
                            (const auto& view, auto first) {
                            ga::ActionRequest action; action.kind = ga::ActionKind::magic;
                            action.player = request.player; action.target = request.planet; action.type = request.type;
                            return placement(action, view, first);
                        };
                    auto standard = ga::refusal::standard_hooks(*owner->actions, record, std::move(hooks),
                        [weak](const ga::refusal::Consequence& consequence) {
                            const auto locked = weak.lock();
                            if (!locked || !locked->defers_deliveries()) return false;
                            locked->queue_refusal(consequence); ++locked->apply_tally->refusals_queued;
                            return true;
                        });
                    // Async step 4: the world applies a slice on the sim thread while the next window's body may run: its hooks wait for the
                    // body tick (see Runtime::deferred_hooks) instead of touching the AI's rows meanwhile.
                    if (standard.on_refused) standard.on_refused = [weak, inner = std::move(standard.on_refused)](const ga::IntentOutcome& outcome) -> core::Result<bool> {
                        const auto locked = weak.lock();
                        if (!locked || foc::galactic_ai_lane_thread || !locked->defer_hooks) return inner(outcome);
                        locked->deferred_hooks.push_back([inner, outcome]() -> core::Result<void> {
                            auto done = inner(outcome);
                            return done ? core::Result<void>::success() : core::Result<void>::failure(done.error());
                        });
                        return core::Result<bool>::success(true);
                    };
                    if (standard.on_admitted) standard.on_admitted = [weak, inner = std::move(standard.on_admitted)](const ga::IntentOutcome& outcome) -> core::Result<void> {
                        const auto locked = weak.lock();
                        if (!locked || foc::galactic_ai_lane_thread || !locked->defer_hooks) return inner(outcome);
                        locked->deferred_hooks.push_back([inner, outcome]() { return inner(outcome); });
                        return core::Result<void>::success();
                    };
                    return standard;
                };
                runtime->outbox.bind_hooks(lane_hooks); runtime->lane_batch.sim_side().bind_hooks(lane_hooks); runtime->lane_batch.lane_side().bind_hooks(lane_hooks);
                if (auto bound = runtime->providers.bind_actions(game, galaxy, *runtime->actions, runtime->engine, runtime->world, [weak] {
                    const auto owner = weak.lock();
                    return owner ? (owner->current_executor() ? owner->current_executor() : owner->setup->executor.get()) : nullptr;
                }); !bound) return core::Result<GalacticAiContributors>::failure(bound.error());
                // WGA-385..389: use the retained full execution matrix, never
                // ordinary-world reach, TaskForce pathing or a rebuilt route.
                runtime->actions->bind_freestore_path([weak](auto player, const auto& snapshot, auto source, auto destination)
                    -> core::Result<ga::NativeActions::FreestorePathInput> {
                    const auto owner = weak.lock();
                    if (!owner) return absent<ga::NativeActions::FreestorePathInput>("retained free-move execution matrix owner");
                    const auto route = owner->routes.find(player);
                    if (route == owner->routes.end()) return absent<ga::NativeActions::FreestorePathInput>("published player free-move execution matrix");
                    return copy_galactic_ai_freestore_path(route->second, player, snapshot, source, destination);
                }, game.native_conflict_readers().global);
                if (birth == GalacticAiRuntimeBirth::fresh_campaign && runtime->providers.prepare_fresh_freestore)
                    if (auto prepared = runtime->providers.prepare_fresh_freestore(*runtime->actions, *galaxy.snapshot(), *runtime->setup->executor); !prepared)
                        return core::Result<GalacticAiContributors>::failure(prepared.error());
                if (runtime->providers.publish_freestore)
                    if (auto published = runtime->providers.publish_freestore(*runtime->actions, *runtime->pool, *galaxy.snapshot(), *runtime->setup->executor); !published)
                        return core::Result<GalacticAiContributors>::failure(published.error());
                auto battle = runtime->providers.prepare_battle(runtime->actions, runtime->engine, [weak] {
                    const auto owner = weak.lock(); return owner ? owner->retained_scripts : nullptr;
                });
                if (!battle) return absent<GalacticAiContributors>("retained battle listener");
                runtime->battle = [weak, battle = std::move(battle)](const GalacticAiBattleFacts& facts) -> core::Result<void> {
                    const auto owner = weak.lock(); if (!owner) return absent<void>("space-conflict perception owner");
                    if (auto handled = battle(facts); !handled) return handled;
                    record_galactic_ai_conflict(*owner->world, facts);
                    return core::Result<void>::success();
                };
                runtime->actions->bind_owner_change_sink([weak](auto planet, std::uint64_t frame) {
                    if (const auto owner = weak.lock()) owner->world->planet_converted(planet, frame); // WGA-513
                });
                runtime->actions->bind_handlers(); runtime->host->galactic_execution = runtime->actions;
                runtime->build_tasks_ready = birth == GalacticAiRuntimeBirth::fresh_campaign;
                runtime->engine->set_galactic_funding(runtime->funding);
                runtime->engine->set_galactic_build_observer([weak](auto player, auto build) -> core::Result<ai::GalacticBuildStatus> {
                    auto owner = weak.lock(); return owner ? owner->actions->build_status(player, build) : absent<ai::GalacticBuildStatus>("producer owner");
                });
                if (runtime->providers.prepare_freestore_selection) {
                    auto selector = runtime->providers.prepare_freestore_selection(runtime->pool, runtime->world, runtime->engine,
                        [weak] { auto owner = weak.lock(); return owner && owner->galaxy_ ? owner->win().snapshot() : nullptr; });
                    if (!selector) return core::Result<GalacticAiContributors>::failure(selector.error());
                    if (!selector.value()) return absent<GalacticAiContributors>("qualified freestore selector");
                    runtime->freestore_selection = [weak, select = std::move(selector).value()](auto player, auto planet, const auto& plan)
                        -> core::Result<std::vector<ai::GalacticSelectionObject>> {
                        auto rows = select(player, planet, plan);
                        const auto owner = weak.lock();
                        if (!rows || rows.value().empty() || !owner || !owner->galaxy_) return rows;
                        auto held = owner->win().hero_scripts();
                        if (!held) held = owner->read_hero_scripts(*owner->win().snapshot());
                        for (auto& row : rows.value()) row.hero_script = std::binary_search(held->begin(), held->end(), row.object);
                        return rows;
                    };
                }
                runtime->engine->set_galactic_selection([weak](auto player, auto planet, const auto& goal, const auto& plan) -> core::Result<std::shared_ptr<const ai::GalacticSelectionInput>> {
                    auto owner = weak.lock(); if (!owner) return absent<std::shared_ptr<const ai::GalacticSelectionInput>>("selector owner");
                    auto provider = ai::stock_selection_provider(owner->setup->content, owner->plans, owner->world, owner->engine,
                        [weak] { auto active = weak.lock(); return active && active->galaxy_ ? active->win().snapshot() : nullptr; }, owner->providers.heroes, owner->freestore_selection, owner->selection_cache);
                    return provider(player, planet, goal, plan);
                });
                runtime->engine->set_galactic_build_sites([weak](auto player, auto target, auto staging, bool synchronized, auto type, auto planets) -> core::Result<ai::GalacticBuildSites> {
                    auto owner = weak.lock(); if (!owner) return absent<ai::GalacticBuildSites>("build site owner");
                    return ai::stock_build_site_reader(owner->setup->content, owner->world,
                        [weak] { auto active = weak.lock(); return active && active->galaxy_ ? active->win().snapshot() : nullptr; })(player, target, staging, synchronized, type, planets);
                });
                // The execution service reads only the free store of that input: ask for just that (the same rule as the input's own).
                runtime->engine->set_galactic_freestore([weak](auto player, auto planet, const auto& plan) -> core::Result<std::vector<ai::GalacticSelectionObject>> {
                    auto owner = weak.lock(); if (!owner) return absent<std::vector<ai::GalacticSelectionObject>>("selector owner");
                    return ai::stock_freestore_reader(owner->plans, owner->world, owner->engine, owner->freestore_selection)(player, planet, plan);
                });
                auto lifecycle = runtime->setup->lifecycle; lifecycle.plans.clear();
                for (const auto& plan : runtime->plans->plans) lifecycle.plans.push_back({plan.name, plan.goals});
                ga::Capabilities capabilities; capabilities.queries = std::make_shared<ai::GalacticQueries>(*runtime->engine, *runtime->world);
                capabilities.actions = runtime->actions; capabilities.funding = runtime->funding;
                capabilities.services = std::make_shared<Services>(runtime);
                for (const auto& seat : runtime->setup->perception.players)
                    if (seat.human && seat.profile && !seat.ai) capabilities.human_profiles.insert(seat.player);
                capabilities.immediate_effects = ai::markup_immediate_host(
                    runtime->actions->immediate_host(runtime->providers.shadow_placement, runtime->setup->immediate_requests),
                    runtime->world->markup(), runtime->world, runtime->engine);
                capabilities.immediate_instance_limit = runtime->setup->immediate_instances;
                // With no AI engine the idle AI scheduler still crosses the galactic service barrier. Its registered managed
                // handles require the same atomic host normally installed by the manager's first service; no AI instances are
                // created or decisions run in this mode.
                if (runtime->setup->story_only)
                    if (auto bound = game.galactic_scripts()->ai_scheduler().set_immediate_effect_host(
                            capabilities.immediate_effects, capabilities.immediate_instance_limit); !bound)
                        return core::Result<GalacticAiContributors>::failure(bound.error());
                // RGC-176..178: the scripted story's Spawn_Unit and Prevent_AI_Usage write through an ordered native shadow of the
                // world (#6378: the world-side host; no AI-owned state, the AI takes the births and AI-usage writes from its actor
                // notifications). Only a campaign whose story scripts name one of them gives its story scheduler the host (its
                // instances then run in ID order); every other campaign keeps the partitioned story service, so its hashes do not
                // move. The bound includes the resident scorer as well as the plot instances, not the AI's.
                if (runtime->setup->story_scripts && runtime->setup->story_scripts->uses_immediate_effects() && game.galactic_scripts()) {
                    if (auto bound = game.galactic_scripts()->story_scheduler().set_immediate_effect_host(
                            make_galactic_world_immediate_host(game.galactic_scripts()->parent_world(), [&] {
                                    auto rules = runtime->world_immediate_rules();
                                    add_galactic_despawn_rule(rules); // #7132: the story scripts' game-object Despawn
                                    add_galactic_assemble_rule(rules);
                                    add_galactic_activate_ability_rule(rules); // WGCH-223
                                    add_galactic_owner_rule(rules);
                                    if (const auto& catalog = runtime->setup->story_players.object_query_catalog)
                                        add_galactic_story_find_all_rule(rules, catalog); // SSU-06: this step's spawns are listed
                                    add_galactic_fleet_move_rules(rules, game.native_conflict_readers().global);
                                    return rules;
                                }(), runtime->setup->immediate_requests),
                            runtime->setup->story_scripts->immediate_instance_limit()); !bound)
                        return core::Result<GalacticAiContributors>::failure(bound.error());
                    const auto& players = runtime->setup->story_players; // WST-57: the player `Find_Player("local")` names orders Invade
                    runtime->story_link->set_invasion([&world = game.galactic_scripts()->parent_world(),
                        local = players.shared_local_player ? players.shared_local_player : players.local_player](const auto planet, const auto transports) {
                        world.note_native_output_published();
                        return land_scripted_invasion(world, local, planet, transports);
                    });
                }
                auto manager = ga::Manager::create(std::move(lifecycle), std::move(capabilities));
                if (!manager) return core::Result<GalacticAiContributors>::failure(manager.error());
                runtime->manager = manager.value();
                manager.value()->bind_write_probe(runtime->write_probe);
                runtime->goals = std::make_shared<ai::GoalStateContributor>(runtime->engine, runtime->setup->content_identity, runtime->setup->content_identity_detail);
                runtime->engine->set_galactic_retirement_reader([weak](auto player) {
                    const auto owner = weak.lock(); const auto lifecycle_owner = owner ? owner->manager.lock() : nullptr;
                    return lifecycle_owner && !lifecycle_owner->player_served(player);
                });
                // WGA-496: the window answers only to the player's own free-store instance, which initialize() creates with the
                // player's identity as its instance id (free-store instances occupy the player identity domain).
                runtime->engine->set_startup_perception_reader([weak](auto player, std::uint64_t instance) {
                    if (instance != static_cast<std::uint64_t>(player)) return false;
                    const auto owner = weak.lock(); const auto lifecycle_owner = owner ? owner->manager.lock() : nullptr;
                    return lifecycle_owner && lifecycle_owner->startup_window_open(player);
                });
                runtime->engine->set_pending_ai_reader({
                    [weak](auto player) {
                        const auto owner = weak.lock(); const auto lifecycle_owner = owner ? owner->manager.lock() : nullptr;
                        return lifecycle_owner && lifecycle_owner->ai_pending(player);
                    },
                    [weak]() -> std::size_t {
                        const auto owner = weak.lock(); const auto lifecycle_owner = owner ? owner->manager.lock() : nullptr;
                        return lifecycle_owner ? lifecycle_owner->ai_pending_count() : 0;
                    }});
                const auto goals = runtime->goals;
                auto external = runtime->providers.external;
                external.emplace(std::string(AsyncLaneState::component), std::make_shared<AsyncLaneState>(weak));
                return core::Result<GalacticAiContributors>::success({manager.value(), runtime->world, goals, runtime->funding, runtime->execution, runtime->actions,
                    [weak](const auto& ledgers) -> core::Result<void> {
                        auto owner = weak.lock(); if (!owner) return absent<void>("funding identity owner");
                        for (const auto& [player, ledger] : ledgers) {
                            if (!owner->host->players.contains(player)) return absent<void>("restored funding player");
                            for (const auto& [id, goal] : ledger.goals) { static_cast<void>(goal); if (!owner->engine->galactic_goal(player, id)) return absent<void>("restored live funding goal"); }
                        }
                        return core::Result<void>::success();
                    }, std::move(external), [weak] {
                        auto owner = weak.lock(); if (!owner) return absent<void>("retained economy publisher");
                        // The production owner is later in this forward restore.
                        // Publish Funding now; live build rows wait for all owners.
                        owner->build_tasks_ready = false;
                        return owner->publish_economy();
                    }, [weak] {
                        auto owner = weak.lock(); if (!owner) return absent<void>("retained freestore publisher");
                        if (const auto manager = owner->manager.lock())
                            owner->world->set_perception_period(manager->service_periods()[static_cast<std::size_t>(ga::Service::perception)]);
                        owner->build_tasks_ready = true;
                        if (const auto manager = owner->manager.lock()) owner->live().add_runtime_load_notes(manager->retirement_notes());
                        if (auto published = owner->publish_economy(); !published) return published;
                        if (owner->providers.publish_freestore)
                            if (auto published = owner->providers.publish_freestore(*owner->actions, *owner->pool, *owner->live().snapshot(), *owner->setup->executor); !published)
                                return published;
                        // B-U05: a load rebuilds the retained derived connectivity once, at this barrier,
                        // from archived rows. The next admitted service then runs its own producer cadence
                        // instead of spending it on the rebuild.
                        if (owner->providers.prepare_connectivity || owner->providers.prepare_connectivity_publication) {
                            auto rebuilt = owner->prepare_connectivity(owner->win(), *owner->setup->executor);
                            if (!rebuilt) return core::Result<void>::failure(rebuilt.error());
                            owner->connectivity = std::move(rebuilt).value();
                        }
                        // #7457: the restored cache rows belong to the saved publication (its base revision is restored);
                        // the world adopts that revision so the next bind does not drop them as a change.
                        owner->world->adopt_restored_connectivity_revision(owner->route_publication()->revision);
                        return core::Result<void>::success();
                    }});
            }, [runtime](const auto& notice) {
                // The AI listener reads the owned facts (now, or at the next async window start); an observer reads the full notice now.
                if (auto delivered = runtime->deliver_battle(galactic_ai_battle_facts(notice)); !delivered) return delivered;
                if (runtime->providers.observe_battle) runtime->providers.observe_battle(notice);
                // A battle asks about the galaxy it was entered from. A save in the battle binds it anew on every machine (bind_battle_galaxy).
                if (runtime->setup->human_perception && notice.kind == GalacticAiBattleKind::entered)
                    return runtime->publish_human_perception(*runtime->setup->executor, *runtime->retained_scripts);
                return core::Result<void>::success();
            }, std::move(measure), !runtime->setup->story_only, [weak]() -> core::Result<void> {
                const auto owner = weak.lock();
                if (!owner) return absent<void>("battle galaxy owner");
                if (owner->setup->story_only && !owner->setup->human_perception) return core::Result<void>::success(); // nobody is answered
                return owner->bind_battle_galaxy(*owner->setup->executor);
            });
            if (!installed) return core::Result<void>::failure(installed.error());
            runtime->native_state = installed.value();
            // W1 S4: on the async schedule the native per-tick digest composes the newest visible publication's AI-owned digests with
            // the sim-owned lane digested live; before the first publication (and on the reference schedule) everything is live.
            installed.value()->bind_published_sync([weak]() -> std::optional<ga::NativeDigests> {
                const auto owner = weak.lock();
                if (!owner || owner->outbox.schedule().apply_delay == 0) return std::nullopt;
                const auto* visible = owner->billing_view.visible();
                if (!visible) return std::nullopt;
                return ga::NativeDigests(visible->ai_digests.begin(), visible->ai_digests.end());
            }, std::string(async_lane_component));
            if (!game.has_conflict_parent_queries(BattleLayer::space)) {
                auto child = game.add_conflict_parent_queries(BattleLayer::space, runtime->child_scripts.parent_queries);
                if (!child) return child;
            }
            const auto manager = runtime->manager.lock();
            if (!manager) return absent<void>("retained manager");
            if (!runtime->setup->story_only) {
                if (auto bound = game.galactic_scripts()->set_ai_engine(std::make_shared<ScriptEngine>(runtime, manager)); !bound) return bound;
            } else if (runtime->setup->human_perception)
                if (auto bound = game.galactic_scripts()->set_ai_engine(std::make_shared<HumanPerceptionEngine>(runtime)); !bound) return bound;
            if (runtime->providers.observe || runtime->providers.watch) {
                GalacticAiRuntimeView view{runtime->engine, runtime->world, runtime->actions, installed.value(), std::move(digest_work), manager,
                    runtime->child_scripts.parent_queries, runtime->funding,
                    [weak](auto player, auto frame, const auto& executor) -> core::Result<void> {
                        const auto owner = weak.lock();
                        return owner ? owner->prepare_path_table(player, frame, executor) : absent<void>("path-table prepass owner");
                    }, runtime->apply_tally, runtime->retirement_log, runtime->write_probe};
                if (runtime->providers.watch) runtime->providers.watch(view);
                if (runtime->providers.observe) runtime->providers.observe(std::move(view));
            }
            return core::Result<void>::success();
        };
        return Result::success({{std::move(scripts).value(), std::move(story).value()}, std::move(install),
            {}, {}, runtime->child_scripts.parent_queries, std::move(objects)});
    } catch (const std::exception& error) { return absent<Prepared>(error.what()); }
}
core::Result<void> configure_galactic_ai_runtime(platform::CampaignServiceConfiguration& configuration,
    std::shared_ptr<const GalacticAiRuntimeSetup> setup, GalacticAiRuntimeProviderFactory make_providers) {
    // Preparation checks capability presence now, before replacing configuration.
    if (!make_providers) return absent<void>("fresh runtime provider factory");
    auto providers = make_providers(); if (!providers) return core::Result<void>::failure(providers.error());
    std::vector<std::string> plan_diagnostics;
    auto checked = prepare_galactic_ai_runtime(setup, std::move(providers).value(), GalacticAiRuntimeBirth::fresh_campaign, &plan_diagnostics);
    if (!checked) return core::Result<void>::failure(checked.error());
    // What the plan materialization skipped is reported once, from this check; later fresh prepares do not repeat it.
    for (const auto& line : plan_diagnostics) setup->load_diagnostics.push_back(line);
    // The check prepared a complete fresh campaign from the same setup and a fresh provider set, so the first fresh install takes
    // it instead of preparing the same thing again. It is taken once: every later fresh install prepares its own runtime.
    struct Checked final {
        std::mutex mutex;
        std::optional<checkpoint::GameLoadOptions::PreparedGalacticScripts> scripts;
    };
    const auto first = std::make_shared<Checked>();
    first->scripts.emplace(std::move(checked).value());
    const auto prepare = [setup = std::move(setup), make_providers](GalacticAiRuntimeBirth birth) {
        auto fresh = make_providers();
        if (!fresh) return core::Result<checkpoint::GameLoadOptions::PreparedGalacticScripts>::failure(fresh.error());
        return prepare_galactic_ai_runtime(setup, std::move(fresh).value(), birth);
    };
    const auto previous = configuration.restore.configure_session;
    // Replay installs typed economic owners with AI frozen. The fresh retained
    // NativeActions replaces these handlers after reconstruction, before restore.
    configuration.restore.configure_session = [previous, make_providers](GameSession& game) {
        if (previous) if (auto configured = previous(game); !configured) return configured;
        auto fresh = make_providers(); if (!fresh) return core::Result<void>::failure(fresh.error());
        const auto replay_placement = fresh.value().placement;
        return game.configure_native_replay_owners([replay_placement](auto& world) {
            ga::NativeActions::bind_economic_replay_owners(world, replay_placement);
            return core::Result<void>::success();
        });
    };
    configuration.restore.prepare_galactic = [prepare] { return prepare(GalacticAiRuntimeBirth::checkpoint_reconstruction); };
    configuration.configure_native_ai = [prepare, first](GameSession& game) {
        using Prepared = core::Result<checkpoint::GameLoadOptions::PreparedGalacticScripts>;
        auto taken = [&] {
            const std::lock_guard lock(first->mutex);
            return std::exchange(first->scripts, std::nullopt);
        }();
        auto prepared = taken ? Prepared::success(std::move(*taken)) : prepare(GalacticAiRuntimeBirth::fresh_campaign);
        if (!prepared) return core::Result<void>::failure(prepared.error());
        auto& schedulers = prepared.value().schedulers;
        if (auto scripts = game.install_galactic_scripts(std::move(schedulers.first), std::move(schedulers.second), {},
                std::move(prepared.value().object_scheduler)); !scripts) return scripts;
        return prepared.value().configure_native_ai(game);
    };
    return core::Result<void>::success();
}
} // namespace eawr::campaign
