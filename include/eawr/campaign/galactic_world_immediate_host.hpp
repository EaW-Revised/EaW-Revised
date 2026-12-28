#pragma once

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/foc/galactic_ai.hpp"
#include "eawr/sim/galactic/session.hpp"
#include "eawr/sim/world.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace eawr::campaign {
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
class GalacticWorldBatch {
public:
    virtual ~GalacticWorldBatch() = default;
    [[nodiscard]] virtual sim::galactic::GalacticSession::NativeActionShadow& shadow() noexcept = 0;
    [[nodiscard]] virtual const sim::galactic::GalacticSession::NativeActionShadow& shadow() const noexcept = 0;
    [[nodiscard]] virtual const sim::galactic::GalacticSession& world() const noexcept = 0;
    // A world write applied when the batch publishes, after its native actions, in the order the script asked for it.
    // `journal_entries` is the most native-journal entries the write adds: the batch's journal bound counts them before
    // the write is accepted.
    virtual void on_publish(std::function<core::Result<void>(sim::galactic::GalacticSession&)>, std::size_t journal_entries = 0) = 0;
    // WST-57: a landing order the ordered commit after this batch journals. Its entry counts against the bound like a write's and is
    // kept until that commit. In a step that repeats a recording the entry is in the journal already: it only counts.
    virtual void keep_order_entry() = 0;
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
[[nodiscard]] std::shared_ptr<script::authoritative::ImmediateEffectHost> make_galactic_world_immediate_host(
    sim::galactic::GalacticSession& world, GalacticWorldImmediateRules rules, std::size_t max_requests);
} // namespace eawr::campaign
