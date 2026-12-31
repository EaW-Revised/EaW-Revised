#pragma once

#include "eawr/diagnostics/memory_capacity.hpp"

// Script commands as replay input (#247, docs/lua-sandbox.md "Command routing"):
// one authoritative tick of a tactical session that runs scripts. The world
// owns an optional in-tick object turn; other scripts are serviced after it,
// seeing its result. Object ability uses commit at that seam; other commands
// are translated into tactical player commands keyed for
// the next tick and submitted through TacticalSession::submit like any
// player's input, so the session's replay records them and a headless replay
// of that record reproduces the world without running a script. No script
// call touches world storage, and nothing outside step() services a script.

#include "eawr/core/diagnostic.hpp"
#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::script::authoritative {

// A script command in tactical terms: the commanding player, the units and the
// order. The key is assigned by the router, never by the translator.
struct TacticalOrder {
    sim::tactical::PlayerId issuer{};
    std::vector<sim::EntityId> units;
    sim::tactical::CommandPayload payload;
    std::optional<sim::tactical::TacticalSession::ReinforcementSearch> reinforcement_search{};
};

// Turns one script command into a tactical order. Registered per verb by the
// binding API that issues the verb (#79 registers FoC's). It must be a pure
// function of the command. A failure, or an exception it throws, drops the
// command with EAWR-SCRIPT-0214 before anything reaches the world.
using CommandTranslator = std::function<core::Result<TacticalOrder>(const ScriptCommand&)>;

// A script command as tick input: the key it was submitted with, or why it
// was dropped.
struct RoutedCommand {
    ScriptCommand command;
    bool submitted{};
    sim::CommandKey key;       // submitted
    core::Diagnostic dropped;  // otherwise
};

// #957: where a scripted tick's wall-clock time went, in the nanoseconds of the clock given to
// set_step_clock (all zero without one). Measurement only: it never enters a hash, a snapshot or
// the replay.
struct StepTiming {
    std::uint64_t world_ns{};   // the world step
    std::uint64_t engine_ns{};  // the script engine's barrier step before the service (the AI)
    std::uint64_t service_ns{}; // the script service (the Lua instances)
};

struct ScriptedTick {
    StepTiming timing;
    sim::tactical::TacticalTick world;
    // Player input the world refused, in submission order; it is not recorded.
    std::vector<core::Diagnostic> refused_input;
    // The previous service's commands, submitted as this tick's input in
    // commit order.
    std::vector<RoutedCommand> script_input;
    // This tick's service; its commands are the next tick's script input.
    ServiceReport scripts;
    // This tick's commands of the verbs registered with register_presentation_verb, in commit order. They never become
    // world input, are not recorded and are not saved: a headless replay makes none and a restored session starts without
    // them. The viewer turns them into local presentation (legacy #6634: Letter_Box_In / Letter_Box_Out).
    std::vector<ScriptCommand> presentation;
    // authoritative_state_sha256 of the completed tick: world and script state. Empty with a
    // state hasher (set_state_hasher); then `state_hash` has it. Both stay empty when the
    // session does not compute it (set_authoritative_hash); `world` has the world's hash always.
    std::string state_sha256;
    // The same hash either way (#637): ready, or pending on the state hasher.
    sim::StateHash state_hash;
    // The script digest already computed for the authoritative tick, reused by game nesting.
    std::string script_sha256;
};

// The engine side of the scripts (#79): what the original engine does to its
// script instances each frame besides pumping them, such as calling their
// service functions, setting globals and delivering world events. It runs
// serially after the world step and before the script service, reads the
// stepped world, submits this tick's engine events to the scheduler and says
// which instances it paces (ServiceOptions). It must be a pure function of the
// world and the script state, so a replay of the tick reproduces it.
class ScriptEngine {
public:
    virtual ~ScriptEngine() = default;
    [[nodiscard]] virtual bool supports_battle_ai(sim::tactical::PlayerId) const noexcept { return false; }
    // WGS-136: switch to a named controller or Human. Before native restore, rebuild only the side configuration.
    // A repeated type is accepted without a new difficulty command.
    [[nodiscard]] virtual bool admit_battle_ai(sim::tactical::PlayerId, std::string_view, ServiceReport* = nullptr,
        std::optional<sim::tactical::StoryDifficulty>* = nullptr) { return false; }
    // Installed at the same boundary as the engine, including checkpoint rebuilds.
    // A failed step poisons the scripted session: callers discard both owners.
    [[nodiscard]] virtual core::Result<std::shared_ptr<sim::tactical::ObjectTurnService>> object_turn_service(
        const sim::tactical::TacticalSession&, ScriptScheduler&) {
        return core::Result<std::shared_ptr<sim::tactical::ObjectTurnService>>::success({});
    }
    // FD-71: scoring visits precede mode/object work, unlike the later Lua pass.
    [[nodiscard]] virtual core::Result<void> before_world(
        const sim::PartitionExecutor&, const sim::tactical::TacticalSession&) {
        return core::Result<void>::success();
    }
    // SOS-40: fresh attachments precede the first world step; restore retains their registry.
    [[nodiscard]] virtual core::Result<void> initialize_fresh(
        const sim::tactical::TacticalSession&, ScriptScheduler&);
    // WGS-66: native continuation is separate from the Lua scheduler. Stateless
    // engines use absence; a stateful owner must validate before publishing.
    [[nodiscard]] virtual core::Result<std::optional<std::vector<std::uint8_t>>> save_native(
        const sim::tactical::TacticalSession&, ScriptScheduler&);
    [[nodiscard]] virtual core::Result<void> restore_native(std::span<const std::uint8_t>,
        const sim::tactical::TacticalSession&, ScriptScheduler&);
    [[nodiscard]] virtual core::Result<ServiceOptions> before_service(
        const sim::tactical::TacticalSession& world, const sim::tactical::TacticalTick& tick, ScriptScheduler& scripts) = 0;
    // Independent preparation may use the tick executor before the ordered engine commit.
    // Existing engines retain their serial preparation through the forwarding default.
    [[nodiscard]] virtual core::Result<ServiceOptions> before_service(const sim::PartitionExecutor& executor,
        const sim::tactical::TacticalSession& world, const sim::tactical::TacticalTick& tick, ScriptScheduler& scripts) {
        static_cast<void>(executor);
        return before_service(world, tick, scripts);
    }
    // Serially after the script service: the engine takes out of `report.commands` the
    // commands addressed to itself (requests to engine objects, such as a TaskForce's
    // production, #449); the rest become the next tick's world input. Like before_service it
    // must be a pure function of the world, the script state and the report.
    // An engine that wraps another one and reads the report first calls the inner engine's gather_report before it does.
    [[nodiscard]] virtual core::Result<void> after_service(ServiceReport& report) {
        static_cast<void>(report);
        return core::Result<void>::success();
    }
    // Adds to the report what the engine's scripts issued this tick outside the script service (the object turn, the scoring
    // visit). after_service does it too; whichever comes second adds nothing.
    virtual void gather_report(ServiceReport& report) { static_cast<void>(report); }
};

// Host state beside the world's full checkpoint: the scheduler and orders which have
// not reached the world yet, plus the routing cursors consumed by the next service.
struct TacticalScriptSave {
    std::uint64_t completed_tick{};
    std::string scheduler;
    std::vector<ScriptCommand> pending;
    std::map<sim::tactical::PlayerId, std::pair<std::uint64_t, std::uint64_t>> last_keys;
    std::optional<std::vector<std::uint8_t>> native;
};

class ScriptedTacticalSession {
public:
    // The scheduler and the world must be at the same completed tick (both
    // fresh, or both restored at one barrier).
    [[nodiscard]] static core::Result<ScriptedTacticalSession> create(
        sim::tactical::TacticalSession world, ScriptScheduler scripts);
    [[nodiscard]] static core::Result<ScriptedTacticalSession> restore(
        sim::tactical::TacticalSession world, ScriptScheduler scripts, const TacticalScriptSave& saved);
    [[nodiscard]] core::Result<TacticalScriptSave> save_scripts();
    ScriptedTacticalSession(ScriptedTacticalSession&&) noexcept;
    ScriptedTacticalSession& operator=(ScriptedTacticalSession&&) noexcept;
    ~ScriptedTacticalSession();

    // Before the first step. A verb without a translator is dropped with
    // EAWR-SCRIPT-0214 when a script issues it.
    [[nodiscard]] core::Result<void> register_verb(std::string_view verb, CommandTranslator translator);
    // Before the first step. Commands of this verb leave the script report for ScriptedTick::presentation instead of
    // becoming the next tick's world input; the simulation never sees them.
    [[nodiscard]] core::Result<void> register_presentation_verb(std::string_view verb);
    // Before the first step; without one every instance is pumped every tick.
    [[nodiscard]] core::Result<void> set_engine(std::shared_ptr<ScriptEngine> engine);
    // #637: hashes the world (TacticalSession::set_state_hasher) and derives the tick's combined
    // hash on `hasher`, off the stepping thread. Null (the default) hashes on it.
    void set_state_hasher(std::shared_ptr<sim::StateHasher> hasher) noexcept;
    // #895: whether step() computes the tick's authoritative (world and script) hash. On by
    // default: replay checks, the soak, tools and tests read it. Off, step() skips the save and
    // hash of every script instance on the stepping thread, the tick's state_sha256 and
    // state_hash stay empty, and script_state_hash() still gives the script hash on request at
    // a tick barrier. The live session turns it off: it reads only the world's hash. The world,
    // the scripts and every hash that is computed are the same either way.
    void set_authoritative_hash(bool every_tick) noexcept;
    // The world's TacticalSession::set_state_hash_policy, applied at the start of each step. It
    // only takes effect with the authoritative hash off (that hash derives from the world's, so
    // it keeps the world hashing every tick); state_hash_policy() is the policy in force.
    void set_state_hash_policy(sim::StateHashPolicy policy) noexcept;
    [[nodiscard]] sim::StateHashPolicy state_hash_policy() const noexcept;
    void set_state_bytes_kept(bool kept) noexcept; // the world's TacticalSession::set_state_bytes_kept
    // Optional mode publication boundary after object commits, before outer AI.
    void set_shared_mode_service(std::function<core::Result<void>()>);
    // Optional campaign controller gate over translated commands. Empty preserves standalone
    // tactical routing; the owning session reconstructs it from its hashed controller state.
    void set_order_admission(std::function<bool(const TacticalOrder&)> admission);
    [[nodiscard]] bool supports_battle_ai(sim::tactical::PlayerId player) const noexcept;
    // #957: a monotonic clock in nanoseconds; with one, step() fills ScriptedTick::timing. The sim
    // never reads a clock itself: presentation and tools supply it.
    void set_step_clock(std::function<std::uint64_t()> clock);

    // One tick. Submits `player_input` with the keys it carries (UI-07
    // CommandScheduler::take; a refused command is reported and dropped),
    // then the previous service's script commands in commit order, each
    // translated and given its issuer's next sequence at this tick (one past
    // the last key accepted from either path, and across the issuers around a
    // placed story command; untranslatable or refused ones
    // are dropped with EAWR-SCRIPT-0214); steps the world; then services the
    // scripts on the same executor. A failed world step or script service
    // is terminal: the session refuses further steps.
    [[nodiscard]] core::Result<ScriptedTick> step(
        const sim::PartitionExecutor& executor, std::span<const sim::tactical::PlayerCommand> player_input = {});
    // #10201: the world's TacticalSession::execute_in_paused_frame between two steps; an accepted command counts as the issuer's
    // latest key, as an input of step() does. Success(false): nothing ran, submit it with the next step.
    [[nodiscard]] core::Result<bool> execute_in_paused_frame(const sim::tactical::PlayerCommand& command);
    // The same for a campaign battle, which services only call-ins there (TacticalSession::reinforce_in_paused_frame).
    [[nodiscard]] core::Result<bool> reinforce_in_paused_frame(const sim::tactical::PlayerCommand& command);

    // Diagnostic const query at a completed tick; caller excludes concurrent stepping.
    [[nodiscard]] diagnostics::MemoryCapacity memory_capacity() const;
    [[nodiscard]] const sim::tactical::TacticalSession& world() const noexcept;
    [[nodiscard]] core::Result<void> set_initial_controller_policy(sim::tactical::BattleControllerPolicy policy);
    // Frozen content admission before the first step of a fresh or restored bridge.
    [[nodiscard]] core::Result<void> omit_object_script_decisions(std::span<const sim::tactical::TypeId> types);
    [[nodiscard]] std::uint64_t completed_tick() const noexcept;
    // Script state hash at the tick barrier (ScriptScheduler::state_hash).
    [[nodiscard]] core::Result<std::string> script_state_hash();
    [[nodiscard]] core::Result<std::string> script_state_hash(const sim::PartitionExecutor& executor);
    // Script commands routed to the next tick and not yet submitted.
    [[nodiscard]] std::size_t pending_script_commands() const noexcept;
    // The world's replay: setup, every executed player and script command.
    [[nodiscard]] sim::tactical::TacticalReplay record() const;
    void scramble_storage_for_testing();

private:
    struct Impl;
    explicit ScriptedTacticalSession(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

} // namespace eawr::script::authoritative
