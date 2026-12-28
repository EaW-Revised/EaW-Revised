#pragma once

// Galactic sibling of the tactical script bridge (ADR-012, ADR-013).
// Script callbacks read the stepped galaxy and stage typed commands for the
// next session tick. AI and story have separate scheduler sets; all instance
// identities are globally unique across the two hosts.

#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/galactic/session.hpp"

#include <functional>
#include <cstddef>
#include <memory>
#include <map>
#include <set>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::script::authoritative {

// Story lookups read the current completed publication, never the starting force table.
using GalacticSnapshotReader = std::function<std::shared_ptr<const sim::galactic::GalacticSnapshot>()>;
[[nodiscard]] core::Result<void> register_galactic_first_object(
    ScriptScheduler&, const std::vector<std::pair<std::string, sim::galactic::TypeId>>& types,
    const std::vector<std::pair<std::string, sim::galactic::PlanetId>>& planets,
    GalacticSnapshotReader);

// Coordinator-reserved: next after the engine adapter producer (16).
inline constexpr std::uint32_t galactic_story_producer = first_simulation_producer + 1;
// The plot engine's Story_Event_Trigger calls into sub-plot scripts (WST-20 (3), WST-55): after the pump events of the
// same tick, so the state a call requests is entered by the next pump.
inline constexpr std::uint32_t galactic_story_call_producer = first_simulation_producer + 2;

struct GalacticOrder {
    sim::galactic::SeatId seat{};
    sim::galactic::CommandPayload payload;
};
using GalacticCommandTranslator = std::function<core::Result<GalacticOrder>(const ScriptCommand&)>;

struct RoutedGalacticCommand {
    ScriptCommand command;
    std::optional<sim::galactic::CommandOrderKey> key;
    std::optional<core::Diagnostic> dropped;
    std::optional<sim::galactic::GameCommand> accepted;
};

struct ScriptedGalacticTick {
    sim::galactic::GalacticTick world;
    std::vector<core::Diagnostic> refused_input;
    std::vector<RoutedGalacticCommand> script_input;
    std::optional<ServiceReport> ai; // absent while paused
    ServiceReport story;            // one service per recorded session barrier
    std::optional<ServiceReport> objects;
    sim::StateHash state_hash;
};

// The script section's barrier data for checkpoint composition. The parent
// owns the galaxy checkpoint and adapter state; shared scheduler blobs own the
// Lua graphs. Pending orders and routing cursors must travel with those graphs.
// Async AI: the AI scheduler serves a whole batch of virtual ticks at once, so between batches its tick leads the
// galaxy's frame by less than this (an upper bound on the batch length, not the batch length).
inline constexpr std::uint64_t galactic_ai_batch_window = 64;

struct GalacticScriptSave {
    std::uint64_t completed_tick{};
    std::uint64_t galactic_frame{};
    std::string ai;
    std::string story;
    std::vector<ScriptCommand> pending;
    std::map<sim::galactic::SeatId, std::uint64_t> next_sequence;
    std::set<sim::galactic::SeatId> exhausted_seats;
    std::string world_sha256;
    std::string scripts_sha256;
    std::optional<std::string> objects{};
};

// Session-owned adapter for the galactic GameObject scheduler. Its service
// reads the owning world at a barrier and publishes through native effects.
class GalacticObjectScriptEngine {
public:
    virtual ~GalacticObjectScriptEngine() = default;
    [[nodiscard]] virtual core::Result<ServiceReport> service(const sim::PartitionExecutor&,
        sim::galactic::GalacticSession&, ScriptScheduler&) = 0;
};

// Mode-aware engine seam: bounded ordered preparation, snapshot queries and
// events before the shared script-instances phase. The full AI and story graph
// reducers remain separate adapters. Engines use their own event producers and
// derive decisions from the supplied world and scheduler state; hidden mutable
// adapter state needs its own save/hash contribution in the whole-game host.
// Story engines leave pump/LastService events to this bridge.
// Suspended plot activity gates graph event
// reduction, never attached Lua service (WST-16).
class GalacticScriptEngine {
public:
    virtual ~GalacticScriptEngine() = default;
    [[nodiscard]] virtual bool uses_sync_hash() const noexcept { return false; }
    [[nodiscard]] virtual bool verifies_sync_hash() const noexcept { return false; }
    // Async AI (W1 S4): the AI scheduler's sync hash as the engine published it at its last visible window commit; nullopt: hash
    // the scheduler live.
    [[nodiscard]] virtual std::optional<std::string> published_ai_sync_hash() const { return std::nullopt; }
    // Async AI: frames to add to the world's galactic frame while the current virtual tick of a batch is serviced.
    [[nodiscard]] virtual std::uint64_t frame_offset() const noexcept { return 0; }
    // The frame the AI's service runs on, given the world's frame at the call. An engine whose window body runs later than its cut
    // answers from its cut, never from the world's frame at the call.
    [[nodiscard]] virtual std::uint64_t service_frame(std::uint64_t world_frame) const noexcept { return world_frame + frame_offset(); }
    // Async AI (late inline test schedule): finish the window body that is cut but not run yet, so the AI state a save or a
    // battle entry reads is the one an early run would hold. `run` is one service of the AI scheduler on the given executor. The
    // body's report is kept and reaches the session at the tick it would have run. Nothing to do when no body waits.
    [[nodiscard]] virtual core::Result<void> settle(sim::galactic::GalacticSession&, ScriptScheduler&,
        const std::function<core::Result<ServiceReport>(const sim::PartitionExecutor&)>&) { return core::Result<void>::success(); }
    // Async AI (step 4, the lane thread): one service of the AI scheduler that reads nothing of the live session (the engine answers from its
    // cut), which the engine may run on its own thread; and whether a window body is running there now (the session then leaves the AI
    // scheduler alone: its instance list is read from the last copy).
    virtual void bind_lane_runner(std::function<core::Result<ServiceReport>(const sim::PartitionExecutor&)>) {}
    [[nodiscard]] virtual bool body_in_flight() const noexcept { return false; }
    // Called at the start of every session step (diagnostic join points of the lane thread; nothing by default).
    [[nodiscard]] virtual core::Result<void> before_step(ScriptScheduler&) { return core::Result<void>::success(); }
    // Generic hosts follow world service. A retained galactic manager may admit
    // due planning alone under processing suppression during auto-resolve.
    [[nodiscard]] virtual bool admits_service(const sim::galactic::GalacticTick& tick) const noexcept {
        return tick.work.serviced;
    }
    // The phase includes ordered native preparation, Lua service, and the
    // native tail. A transactional adapter may rerun this complete operation
    // after discarding an unpublished attempt; world.step remains outside it.
    [[nodiscard]] virtual core::Result<ServiceReport> service_phase(
        const sim::PartitionExecutor&, sim::galactic::GalacticSession&,
        const sim::galactic::GalacticTick&, ScriptScheduler&,
        const std::function<core::Result<ServiceReport>()>& run) { return run(); }
    [[nodiscard]] virtual core::Result<ServiceOptions> before_service(
        const sim::PartitionExecutor& executor, const sim::galactic::GalacticSession& world,
        const sim::galactic::GalacticTick& tick, ScriptScheduler& scripts) = 0;
    [[nodiscard]] virtual core::Result<void> after_service(ServiceReport&) {
        return core::Result<void>::success();
    }
};

// #8946: one script host of a restored session whose save was written with another binding list ("ai", "story" or "object").
struct GalacticBindingUpgrade {
    std::string host;
    ScriptBindingUpgrade upgrade;
};

class ScriptedGalacticSession final {
public:
    // Fresh world and fresh GC-profile schedulers, with a 1/30 second frame.
    // Restoring the full container belongs to checkpoint section wiring.
    [[nodiscard]] static core::Result<ScriptedGalacticSession> create(
        sim::galactic::GalacticSession world, ScriptScheduler ai, ScriptScheduler story,
        std::optional<ScriptScheduler> objects = {});
    // The parent supplies the galaxy restored to the same barrier and fresh
    // schedulers with matching config, modules and bindings. Register the same
    // pure translators/engines before continuing, as for create().
    [[nodiscard]] static core::Result<ScriptedGalacticSession> restore(
        sim::galactic::GalacticSession world, ScriptScheduler ai, ScriptScheduler story, const GalacticScriptSave& saved,
        std::optional<ScriptScheduler> objects = {});
    // Parent ownership transfer is transactional: failed validation retains its world. `timer_held` says the
    // campaign owner holds this galaxy's frame timer (a pending-conflict pause, a selected or staged tactical child, or
    // the battle-summary hold); only then may the AI host lead the frame timer.
    [[nodiscard]] static core::Result<ScriptedGalacticSession> restore_preserving(
        sim::galactic::GalacticSession& world, ScriptScheduler ai, ScriptScheduler story, const GalacticScriptSave& saved,
        bool timer_held = false, std::optional<ScriptScheduler> objects = {});
    ScriptedGalacticSession(ScriptedGalacticSession&&) noexcept;
    ScriptedGalacticSession& operator=(ScriptedGalacticSession&&) noexcept;
    ~ScriptedGalacticSession();

    [[nodiscard]] core::Result<void> register_verb(std::string_view verb, GalacticCommandTranslator translator);
    // WGM-154: staged orbit test through an explicitly selected script seat.
    [[nodiscard]] core::Result<void> bind_orbit_recheck(sim::galactic::SeatId seat);
    // WGCH-130/167: deferred taskforce ground activation, routed to its AI seat.
    [[nodiscard]] core::Result<void> bind_ground_abilities();
    [[nodiscard]] core::Result<void> set_ai_engine(std::shared_ptr<GalacticScriptEngine> engine);
    [[nodiscard]] core::Result<void> set_story_engine(std::shared_ptr<GalacticScriptEngine> engine);
    // The world setup may install this independently after the AI/story hosts,
    // before the first step. Checkpoint restore supplies it during restore.
    [[nodiscard]] core::Result<void> set_object_scheduler(ScriptScheduler);
    [[nodiscard]] core::Result<void> set_object_engine(std::shared_ptr<GalacticObjectScriptEngine> engine);
    void set_state_hasher(std::shared_ptr<sim::StateHasher> hasher) noexcept;
    // Ordered story tail; the same owner commits AI/object writes in after_service.
    void set_global_value_committer(std::function<void(ServiceReport&)>);
    // The story service's ordered commit of the commands that edit the plot engine (Set_Reward_Parameter, Story_Event,
    // Check_Story_Flag's clear): run after the service, in command order, and it removes what it consumed from the report
    // so those commands are never routed as seat orders. A failure ends the step like any other story fault.
    void set_story_command_committer(std::function<core::Result<void>(ServiceReport&)>);
    // #9324: story instances that stay resident without a live thread (the scoring script: the engine calls its handlers by name for
    // the whole campaign). The story service neither pumps nor removes them. A host policy, rebound after a restore; not saved.
    void set_story_resident_instances(std::vector<std::uint64_t> instances);
    // Whether the next step runs a resident's service before its galactic mode (GFS-02).
    [[nodiscard]] bool has_story_residents() const noexcept;
    [[nodiscard]] core::Result<ScriptedGalacticTick> step(const sim::PartitionExecutor& executor,
        std::span<const sim::galactic::GameCommand> input = {}, bool local_conflict_pending = false);

    // Parent-only mutation at layer/control barriers; scripts still read immutable snapshots.
    [[nodiscard]] sim::galactic::GalacticSession& parent_world() noexcept;
    [[nodiscard]] const sim::galactic::GalacticSession& world() const noexcept;
    // Borrowed parent scheduler; the enclosing session owns its lifetime.
    [[nodiscard]] ScriptScheduler& ai_scheduler() noexcept;
    // Async AI step 2c-3 (R3): how often the per-tick disjointness checks re-read the AI scheduler's id list (it is copied sim-side and
    // read again only when the scheduler's instance revision moved), and a test/debug owner check that the copy still equals the live list
    // whenever the revision has not moved (false: an instance change that skipped the revision).
    [[nodiscard]] std::uint64_t ai_instance_list_reads() const noexcept;
    [[nodiscard]] bool ai_instance_copy_matches() const;
    // Borrowed story scheduler, for the campaign's story-script host (instances, plot-engine calls).
    [[nodiscard]] ScriptScheduler& story_scheduler() noexcept;
    [[nodiscard]] ScriptScheduler* object_scheduler() noexcept;
    [[nodiscard]] std::uint64_t completed_tick() const noexcept;
    [[nodiscard]] std::size_t pending_script_commands() const noexcept;
    // Conservative generation for pending script commands and seat routing cursors; not saved or hashed.
    [[nodiscard]] std::uint64_t script_routing_revision() const noexcept;
    [[nodiscard]] sim::galactic::GalacticReplay record() const;
    [[nodiscard]] core::Result<std::string> script_state_hash();
    // #8946: the hosts whose save was made with another binding list and was mapped by name on restore (empty for a same-bindings
    // restore). Each was proved equal to its saved bytes except the binding numbers; the saved script digest could not be compared.
    [[nodiscard]] const std::vector<GalacticBindingUpgrade>& binding_upgrades() const noexcept;
    // While on, every script hash this session reports (script_state_hash, and so the game's state hash) is the one the older build
    // computed for the restored save (saved binding list and numbers). Used once after a restore by name to compare the saved game
    // hash; off again before the session runs. No effect without an upgrade.
    void set_pre_upgrade_view(bool on) noexcept;
    [[nodiscard]] core::Result<std::string> script_sync_hash();
    // Only the campaign's final tick barrier may reuse the just-serviced scheduler digests.
    [[nodiscard]] core::Result<std::string> script_hash_for_final_barrier(bool sync_ai);
    // Verification-only diagnostics; neither value enters saved or hashed state.
    [[nodiscard]] std::uint64_t verified_script_hash_reuse_count() const noexcept;
    [[nodiscard]] bool script_hash_reuse_verification_enabled() const noexcept;
    [[nodiscard]] bool uses_sync_hash() const noexcept;
    // Async AI late inline test schedule: finish the AI window body that was cut but not run, before anything reads the AI state
    // (the saves, the child entry). A no-op on every other schedule and when no body waits.
    [[nodiscard]] core::Result<void> settle_ai();
    // Separate shared-scheduler persistence blobs, at the completed barrier.
    [[nodiscard]] core::Result<std::string> save_story();
    [[nodiscard]] core::Result<GalacticScriptSave> save_scripts();

private:
    struct Impl;
    explicit ScriptedGalacticSession(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

// WGM-154 staged adapter. Register before instances; the parent must bind its
// script seat with bind_orbit_recheck. Synchronous result/wait remains a named seam.
[[nodiscard]] core::Result<void> register_galactic_orbit_recheck_method(
    ScriptScheduler& scripts, std::uint32_t object_handle_kind);

// Install named EAWR-SCRIPT-0215 faults for the inventory's missing global
// engine functions. A host instead registers its implemented adapter under
// those names before creating instances. Methods need the adapter's reserved
// handle kind and use register_missing_galactic_method.
[[nodiscard]] core::Result<void> register_missing_galactic_api(
    ScriptScheduler& scripts, std::span<const std::string_view> implemented = {});
// The inventory names register_missing_galactic_api binds when `implemented` omits them ("Table.member" for a member of
// a global table). A host that must keep some of them out of the global namespace builds its own `implemented` from this.
[[nodiscard]] std::span<const std::string_view> missing_galactic_api_names() noexcept;
[[nodiscard]] core::Result<void> register_missing_galactic_method(
    ScriptScheduler& scripts, std::uint32_t handle_kind, std::string_view method);

} // namespace eawr::script::authoritative
