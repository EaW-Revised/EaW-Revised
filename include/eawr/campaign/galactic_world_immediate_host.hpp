#pragma once

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/foc/galactic_ai.hpp"
#include "eawr/sim/galactic/session.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/sim/world.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::campaign {
// WST-126: the action by which a script's Set_Tech_Level, Lock_Tech or Unlock_Tech keeps the journal entry of its write (the call's
// reward type, its player, and what the reward provider gets: the faction and the level's decimal text, or the type's name and an empty
// text; no answer; see GalacticWorldBatch::keep_order_entry).
inline constexpr std::string_view verb_keep_journal_entry = "galactic.keep_journal_entry";
// What a script's call asks of the ordered commit, so that a replay finds the entry the live call wrote (#13070).
struct GalacticScriptOrder {
    std::string call; // SET_TECH_LEVEL, LOCK_TECH, UNLOCK_TECH or INVADE
    sim::galactic::PlayerId player{}; // of a technology call
    std::string name{}, level{};      // the faction and the level of SET_TECH_LEVEL, else the type's name
    sim::galactic::PlanetId planet{}; // of INVADE, with the transports it lands
    std::vector<sim::EntityId> transports{};
};

// #6378: the world-side immediate-effect host of the galactic world scripts (the story scripts, and the GameObject scripts of
// #6345). A script call stages its writes on a private batch of the world (a native action shadow); the batch publishes to the
// world in one step, and nothing of it writes AI-owned state:
// - Spawn_Unit (`galactic.spawn_unit`) creates through the world's journaled native creation; the AI hands an AI owner's new
//   object to its free store from the ordinary actor-change notification (on the async schedule: through its lane inbox);
// - Prevent_AI_Usage (`galactic.story_prevent_ai_usage`) and Set_Prefer_Ground_Over_Space (`galactic.prefer_ground`) are world
//   facts on a `changed` actor notification, applied by the AI to its own store when the notification reaches it; the script's
//   answer is decided from world data (the actor exists; its owner is one of the campaign's AI players);
// - Give_Money (`galactic.give_money`) credits the world account and notifies the windfall like any other credit write (on the
//   async schedule the billing view logs it and the AI applies it at its next window start).
// `galactic.credits` and `galactic.tech_level` answer a player's balance and level with what the batch has paid and set itself (#13530).
// Binding seam (#6385): a caller adds verbs and queries of its own (for example `galactic.object_despawn`) in `verbs` and
// `queries`; they run on the same batch and may schedule world writes for the batch's publication. The host needs no change.
// #6819: how `player` stands toward `other` in a published world. Neither flag: neutral. A player is its own ally.
struct PlayerStanceRead {
    bool allied{}, enemy{};
};
// Nothing when either is not a player of the galaxy.
[[nodiscard]] std::optional<PlayerStanceRead> read_player_stance(const sim::galactic::GalacticSnapshot&,
    sim::galactic::PlayerId player, sim::galactic::PlayerId other);
// The find-all index of the batch's published world (IB1); the story and object rules define and fill it.
struct GalacticActorIndex;
// A little-endian field of a journal entry's payload, 0 past its end.
[[nodiscard]] inline std::uint64_t journal_field(const sim::galactic::NativeEffect& effect, const std::size_t at, const unsigned width) {
    if (at + width > effect.payload.size()) return 0;
    std::uint64_t value{};
    for (unsigned i = 0; i < width; ++i) value |= std::uint64_t{effect.payload[at + i]} << (i * 8);
    return value;
}
class GalacticWorldBatch {
public:
    virtual ~GalacticWorldBatch() = default;
    [[nodiscard]] virtual sim::galactic::GalacticSession::NativeActionShadow& shadow() noexcept = 0;
    [[nodiscard]] virtual const sim::galactic::GalacticSession::NativeActionShadow& shadow() const noexcept = 0;
    [[nodiscard]] virtual const sim::galactic::GalacticSession& world() const noexcept = 0;
    // A world write applied when the batch publishes, after its native actions, in the order the script asked for it.
    // `journal_entries` is the most native-journal entries the write adds: the batch's journal bound counts them before
    // the write is accepted. `wrote` names the entry that the write adds: a step that repeats a recording holds it already, so
    // the write is left out and the entry is passed.
    using JournaledWrite = std::function<bool(const sim::galactic::NativeEffect&)>;
    virtual void on_publish(std::function<core::Result<void>(sim::galactic::GalacticSession&)>, std::size_t journal_entries = 0,
        const JournaledWrite& wrote = {}) = 0;
    // WST-57/126: an order that the ordered commit after this batch journals: a landing, or a technology or type-lock write. Its
    // entry counts against the bound like a write's and is kept until that commit. In a step that repeats a recording the entry is
    // in the journal already: it only counts, and it is refused when the live game had no room for it (#13070).
    [[nodiscard]] virtual core::Result<void> keep_order_entry(const GalacticScriptOrder&) = 0;
    // The rows of the shadow as its calls find them. #12995: a step that repeats a recording applied the recorded entries before the
    // scripts run; there these answer how the object, the fleet or the planet's owner stood before the entries that this batch has
    // not reached yet. `into`: the fleet that the running call assembles, 0 for a new one; a lift or merge into it is not
    // taken for the AI's. The fleet's row is good until the same fleet is asked for again.
    using Assembled = std::optional<sim::galactic::FleetId>;
    [[nodiscard]] virtual const sim::galactic::CensusObject* object(sim::EntityId, Assembled into = {}) const = 0;
    [[nodiscard]] virtual const sim::galactic::Fleet* fleet(sim::galactic::FleetId, Assembled into = {}) const = 0;
    [[nodiscard]] virtual sim::galactic::PlayerId planet_owner(sim::galactic::PlanetId) const = 0;
    // stage_script_launch and stage_script_fleet of the shadow. A step that repeats a recording stages nothing: it passes the entry
    // that the live call wrote and answers its receipt, and without one the live game refused the order.
    using FleetReceipt = sim::galactic::GalacticSession::NativeFleetReceipt;
    [[nodiscard]] virtual core::Result<FleetReceipt> lift(sim::galactic::PlayerId, sim::EntityId, sim::galactic::FleetId target) = 0;
    [[nodiscard]] virtual core::Result<FleetReceipt> order_fleet(sim::galactic::PlayerId, const sim::galactic::CommandPayload&) = 0;
    // Includes finished orders of this batch whose orbit tests have not published yet.
    [[nodiscard]] virtual bool movement_conflict_pending() const = 0;
    virtual void hold_movement() = 0;
    // What the recording next has a script's movement block do with this fleet: the planet of a hop straight to it, or 0 for a run
    // through held planets and for the orbit test of a block that ends. Nothing in a live step.
    [[nodiscard]] virtual std::optional<sim::galactic::PlanetId> repeated_hop(sim::galactic::FleetId) const = 0;
    // The completed world as this batch's service found it, which the scripts' searches and reads start from. In a live step that is the
    // published one; see galactic_world_as_found.
    [[nodiscard]] virtual std::shared_ptr<const sim::galactic::GalacticSnapshot> found_world() const = 0;
    // In a step that repeats a recording: the objects that this batch's creations made, ascending. Nothing in a live step, whose shadow
    // holds them.
    [[nodiscard]] virtual std::optional<std::vector<sim::EntityId>> repeated_births() const = 0;
    // An object that the recording takes away after the point this batch has reached: for the scripts it still lives.
    [[nodiscard]] virtual const sim::galactic::GalacticSession::RepeatedRow* departing(sim::EntityId) const = 0;
    // A query that scans world state reports the budget units of what it visited (records visited times
    // `script::authoritative::host_record_visit_units`); the script instance that asked pays them from its budget (a scan is
    // host work the script's own steps do not show).
    virtual void note_query_work(std::uint64_t units) const noexcept = 0;
    // Built by the batch's first find-all query and kept for its service; the published world does not change under a batch.
    [[nodiscard]] virtual std::shared_ptr<const GalacticActorIndex>& actor_index() const noexcept = 0;
};
struct GalacticWorldImmediateRules {
    using Placement = std::function<core::Result<sim::galactic::GalacticSession::NativeForcePlacement>(
        const script::foc::galactic_ai::ActionRequest&, const sim::galactic::GalacticSession::NativeForceView&, sim::EntityId)>;
    using Verb = std::function<core::Result<script::authoritative::ValueList>(GalacticWorldBatch&,
        const script::authoritative::ValueList&)>;
    using Query = std::function<core::Result<script::authoritative::ValueList>(const GalacticWorldBatch&,
        const script::authoritative::ValueList&)>;
    Placement placement;                             // the campaign's creation placement (the AI uses the same provider)
    std::set<sim::galactic::PlayerId> ai_players;    // RGC-178 / L-57: the owners with an AI pool
    std::map<sim::galactic::PlayerId, sim::math::Fixed> credit_multipliers; // Give_Money: each AI player's difficulty multiplier
    // #6917: when set, Give_Money reads this live table instead (the AI runtime updates it when a control switch changes a player's type).
    std::shared_ptr<const std::map<sim::galactic::PlayerId, sim::math::Fixed>> live_credit_multipliers;
    std::function<const sim::PartitionExecutor*()> executor; // the creation's executor; none: inline
    // A dry run, on private copies, of what the AI will do with the births a Spawn_Unit just staged (its actor-change
    // handler reads the new actors' facts and admits them to its free store). A failure refuses the spawn as a script error
    // before anything is published, instead of failing the handler after the world began to change. None: no AI reads births.
    using BirthProbe = std::function<core::Result<void>(const sim::galactic::GalacticSnapshot&,
        const sim::galactic::GalacticSession::NativeActionShadow&,
        std::span<const sim::galactic::GalacticSession::NativeActorChange>, const sim::PartitionExecutor&)>;
    BirthProbe birth_probe;
    std::map<std::string, Verb, std::less<>> verbs;
    std::map<std::string, Query, std::less<>> queries;
};
// #13295: the completed world as a script service finds it, for a reader outside a batch. A replay has applied the step's recorded entries
// before its scripts run; this is the world without those that the service had not seen in the live game: what its own calls, later
// services and the story wrote. In any other step it is the published snapshot. `ai`: the players whose AI writes entries of its own.
[[nodiscard]] std::shared_ptr<const sim::galactic::GalacticSnapshot> galactic_world_as_found(const sim::galactic::GalacticSession&,
    const std::set<sim::galactic::PlayerId>& ai = {});
// #13340: the story of a replay reached this MOVE_FLEET reward again (WST-43): the fleet entries it wrote, the merges at its source planet
// and the route to its destination, are passed, so that a resident script after it sees the fleets as the reward left them. A declined
// reward wrote none. `planets`: the names of the galaxy's planets.
void pass_repeated_fleet_reward(sim::galactic::GalacticSession&, const sim::galactic::story::Triggered& reward,
    const std::map<sim::galactic::PlanetId, std::string>& planets);
[[nodiscard]] std::shared_ptr<script::authoritative::ImmediateEffectHost> make_galactic_world_immediate_host(
    sim::galactic::GalacticSession& world, GalacticWorldImmediateRules rules, std::size_t max_requests);
} // namespace eawr::campaign
