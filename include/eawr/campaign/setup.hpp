#pragma once

#include "eawr/campaign/setup_plan.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/core/load_note.hpp"
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <set>
#include <vector>

namespace eawr::diagnostics { class GcMemory; }

namespace eawr::campaign {
struct StartingForceInputs;
void bind_story_identities(GameSession&, const CampaignSetupPlan&);

// Authored metadata overlays explicit live producer inputs. Missing XML stays
// with the producer; these adapters do not invent base owners, alliances or stealth actions.
[[nodiscard]] sim::galactic::ObserverPlayer prepare_observer_player(
    const data::galactic::Faction&, sim::galactic::ObserverPlayer live);
[[nodiscard]] sim::galactic::ObserverPlanet prepare_observer_planet(
    const data::galactic::Planet&, sim::galactic::ObserverPlanet live);
struct EconomicTypeBinding { std::string name; sim::galactic::TypeId type{}; };
// WGEP-73: category selection and explicit append are distinct routes.
[[nodiscard]] core::Result<sim::galactic::EconomicType> prepare_economic_type(
    const units::GalacticEconomicType&, sim::galactic::TypeId, std::string_view source_faction,
    const units::GalacticTypeTable&, std::span<const EconomicTypeBinding>,
    std::optional<sim::galactic::PlayerId> source_owner = {});
// The lookups prepare_economic_type repeats for every player of one income type: the binding of a target type by
// name, and the faction-independent part of each reduction ability's target selection. Built once per setup service and
// shared by all the calls; the economic type passed to those calls must not change while the context lives (the
// per-ability lists are kept for the last type seen). Results are exactly those of the plain overload.
class EconomicTargetContext {
public:
    EconomicTargetContext(const units::GalacticTypeTable&, std::span<const EconomicTypeBinding>);
    // The same over rows that live elsewhere (a campaign plan's original types), so the caller copies none of them.
    EconomicTargetContext(std::vector<const units::GalacticType*>, std::span<const EconomicTypeBinding>);
    ~EconomicTargetContext();
    EconomicTargetContext(const EconomicTargetContext&) = delete;
    EconomicTargetContext& operator=(const EconomicTargetContext&) = delete;
    // The first target type of this name (ASCII case-insensitive), or null.
    [[nodiscard]] const units::GalacticType* target(std::string_view name) const;
private:
    friend core::Result<sim::galactic::EconomicType> prepare_economic_type(const units::GalacticEconomicType&,
        sim::galactic::TypeId, std::string_view, EconomicTargetContext&, std::optional<sim::galactic::PlayerId>);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
[[nodiscard]] core::Result<sim::galactic::EconomicType> prepare_economic_type(
    const units::GalacticEconomicType&, sim::galactic::TypeId, std::string_view source_faction,
    EconomicTargetContext&, std::optional<sim::galactic::PlayerId> source_owner = {});
[[nodiscard]] core::Result<sim::galactic::EconomicPlanet> prepare_economic_planet(
    const units::GalacticEconomicType&, sim::galactic::PlanetId, bool destroyed, bool intimidation);

// WGEP-29/32..34: owning modifier/faction/base/factory providers must supply
// every multiplier. Absent data stays a diagnostic, never an assumed factor.
struct ProductionPreparation {
    std::optional<sim::math::Fixed> price_multiplier, corruption_price_multiplier, tech_purchase_multiplier;
    std::optional<sim::math::Fixed> time_multiplier, base_tech_multiplier, ai_time_multiplier, corruption_time_multiplier;
    std::optional<std::int64_t> factory_count;
    bool tutorial{};
};
// The build time of one offer; nothing when the factory count cannot divide it.
[[nodiscard]] std::optional<sim::math::Fixed> production_seconds(const units::GalacticType&, const ProductionPreparation&);
[[nodiscard]] core::Result<sim::galactic::ProductionOffer> prepare_production_offer(
    const units::GalacticType&, sim::galactic::ProductionOffer admission, const ProductionPreparation&, core::LoadNoteBuffer* notes = nullptr);
// WGEP-69: effective inherited original-type values precede the shared zero defaults.
[[nodiscard]] core::Result<sim::galactic::CensusType> prepare_census_type(
    const units::GalacticType&, sim::galactic::TypeId, std::span<const FleetTypeBinding> bindings = {}, core::LoadNoteBuffer* notes = nullptr);
// The same type against the bindings' identity index, built once by census_identities: a caller that prepares every bound
// type does not index the bindings again for each.
using CensusIdentities = std::map<std::string, sim::galactic::TypeId>;
[[nodiscard]] core::Result<CensusIdentities> census_identities(std::span<const FleetTypeBinding>);
[[nodiscard]] core::Result<sim::galactic::CensusType> prepare_bound_census_type(
    const units::GalacticType&, sim::galactic::TypeId, const CensusIdentities&, core::LoadNoteBuffer* notes = nullptr);
// WGP-191: Planet data is separate from the ordinary starting-force type table.
// The resolved object reader supplies power; an absent reader stays unknown.
[[nodiscard]] core::Result<sim::galactic::CensusType> prepare_census_planet(
    const data::galactic::Planet&, sim::galactic::TypeId,
    std::optional<sim::math::Fixed> combat_power = {}, core::LoadNoteBuffer* notes = nullptr);
[[nodiscard]] sim::galactic::CensusPlayer prepare_census_player(
    const data::galactic::Faction&, sim::galactic::PlayerId, std::vector<sim::galactic::PlanetId> unusable_planets);

// A save stores these abilities as a number, not a name: a control ability by its position among the type's admitted ones
// (WGM-197), an income block by its authored position (WGEP-168), a spy by its authored position plus one (WGUI-19).
enum class NumberedAbilityKind : std::uint8_t { control = 1, income = 2, spy = 3 };
struct NumberedAbility {
    std::string type;
    NumberedAbilityKind kind{NumberedAbilityKind::control};
    std::uint64_t number{};
    std::string name; // empty when the data gives the ability no name
    friend bool operator==(const NumberedAbility&, const NumberedAbility&) = default;
};

struct StartingForcePlacement {
    // A provider can expand a company/squadron into several live objects. Every returned ID
    // must come from the supplied frontier, and every type from the plan's original bindings.
    std::vector<sim::galactic::Fleet> fleets;
    std::vector<sim::galactic::DetachedUnit> detached_units;
    sim::EntityId next_id{};
    bool created{}; // false for a verified placement with no returned live object
    std::vector<sim::galactic::MovementContents> contents;
    std::vector<sim::galactic::SurfaceForce> landed;
    std::vector<sim::galactic::ProductionObject> structures;
    std::vector<sim::galactic::CensusObject> originals;
    std::optional<sim::galactic::ControlBase> starbase;
    sim::galactic::TypeId starbase_type{};
    std::optional<sim::galactic::ControlBase> ground_base;
    std::vector<sim::math::Fixed> special_control;
    // A level-one starbase clears the planet's space special structures (CGS-10); `special_control` then holds the
    // political control of the structures that remain.
    bool clear_space_structures{};
    // Space structures an earlier part of the same additional-creation chain placed and a later level-one base cleared:
    // they keep their allocation (and original-metadata row) but never reach the production list or the census.
    std::vector<sim::EntityId> cleared_structures;
    sim::EntityId primary{}; // WGM-135: additional results never replace the primary placement.
    std::vector<sim::galactic::GalacticSession::NativeConstructedType> constructed; // RGC-91, in creation order
};
// Existing persistent subsystem models, prepared before the force pass. Production
// and census are installed after player economy; no purchase occurs at startup.
struct CampaignPlacementContext {
    sim::galactic::MovementSetup movement;
    sim::galactic::PoliticalControlSetup control;
    sim::galactic::ProductionSetup production;
    sim::galactic::PopulationCensus census;
    // Planet original identities are separate from the nested placement journal.
    // Root startup supplies their final owner after the complete control pass.
    std::vector<sim::galactic::CensusObject> location_originals;
    std::set<sim::galactic::TypeId> omitted_templates;
};
struct StartingAllegiance {
    sim::galactic::PlayerId player{};
    sim::math::Fixed target;
};
struct CampaignCreditCap {
    sim::galactic::PlayerId player{};
    sim::math::Fixed value;
};

// Startup-only subsystem boundary. Providers stage private work: they must not publish a
// scene, mutate an existing session or change global Lua state before creation succeeds.
// An absent provider is an explicit refusal, never a guessed WGS-U08 placement/control rule.
// Placement/control/cap providers run before accounts exist: capture validated
// source/plan constants (for example plan.fiscal()->credit_cap_per_planet),
// rather than reading the live plan's convenience ledger from staged economy.
// Tech side effects, scene production and hero creation use their owning services. Influence,
// plots/AI and object linking remain follow-up work (#1149).
struct CampaignSetupServices {
    // Every ability a save stores as a number, by type name, kind and number. Load data only: never part of setup identity.
    std::vector<NumberedAbility> numbered_abilities;
    // A load owner may choose a smaller resource budget; it cannot enlarge the
    // representation's hard bound. Whole placement requests are admitted in order.
    std::size_t object_budget{sim::galactic::galactic_max_objects};
    // Per-load observations stay outside simulation identity and save/checkpoint bytes.
    std::function<std::vector<core::LoadNote>()> load_notes;
    std::function<void(std::span<core::LoadNote>)> annotate_load_notes;
    // Optional read-only inventory of retained provider inputs, at a stopped tick.
    std::function<void(diagnostics::GcMemory&)> memory_inventory;
    // What preparation found wrong in the data and went on without (CGS-05..07); never part of setup identity.
    std::vector<core::Diagnostic> load_diagnostics;
    std::function<core::Result<sim::galactic::GalacticAbilitySetup>(const CampaignSetupPlan&,
        const sim::galactic::GalacticSetup&)> ability_host;
    std::function<core::Result<sim::galactic::EconomyCorruptionState>(const CampaignSetupPlan&,
        const sim::galactic::GalacticSetup&)> economy_corruption;
    // Complete sourced live facts after placement/control/production. Records must
    // be empty: startup owns fresh records and the WGS-06 local-home reveal.
    // Missing provider remains the named campaign_observer_facts seam.
    std::function<core::Result<sim::galactic::ObserverSetup>(const CampaignSetupPlan&,
        const sim::galactic::GalacticSetup&)> observer;
    std::function<core::Result<sim::galactic::IncomeSetup>(const CampaignSetupPlan&,
        const sim::galactic::GalacticSetup&)> income;
    // Opt-in, after ownership/economy assignment: explicit profiles, census and
    // initial structures. Returned IDs must preserve the placement frontier.
    std::function<core::Result<sim::galactic::ProductionSetup>(const CampaignSetupPlan&,
        const sim::galactic::GalacticSetup&)> production;
    // Original owned-list metadata, faction capacity and AI usability accompany
    // the existing production provider; simulation derives usage/reservations.
    std::function<core::Result<sim::galactic::PopulationCensus>(const CampaignSetupPlan&,
        const sim::galactic::GalacticSetup&)> census;
    std::function<core::Result<void>(const CampaignLocation&)> location;
    std::function<core::Result<void>(const InitialPlacement&)> mark_initial_placement;
    std::function<core::Result<CampaignPlacementContext>(const CampaignSetupPlan&)> placement_context;
    std::shared_ptr<const StartingForceInputs> stock_starting_forces;
    // Complete stock offers after bases, structures, ownership and tech exist.
    // The returned table retains the placement identities and fresh queues.
    std::function<core::Result<sim::galactic::ProductionSetup>(const CampaignSetupPlan&,
        const sim::galactic::GalacticSetup&)> stock_production;
    std::function<core::Result<std::vector<sim::galactic::MovementAccess>>(const CampaignSetupPlan&,
        const sim::galactic::GalacticSetup&)> stock_access;
    std::function<core::Result<StartingForcePlacement>(const StartingForceRequest&,
        sim::EntityId first_free, const sim::galactic::GalacticSetup&)> place;
    std::function<core::Result<std::vector<sim::galactic::Fleet>>(sim::galactic::PlanetId,
        sim::galactic::PlayerId, const sim::galactic::GalacticSetup&)> unify_human_guard_fleets;
    std::function<core::Result<sim::galactic::PlayerId>(const sim::galactic::Planet&,
        std::span<const StartingAllegiance>, const sim::galactic::GalacticSetup&)> political_control;
    // CGS-02 / WGM-C04: complete typed presence is calculated by the stock
    // control provider and retained before credit-cap/home assignment.
    std::function<core::Result<sim::galactic::PoliticalControlSetup>(const CampaignSetupPlan&,
        const sim::galactic::GalacticSetup&)> initial_political_control;
    std::function<core::Result<sim::math::Fixed>(const sim::galactic::GalacticPlayer&,
        const sim::galactic::GalacticSetup&)> credit_cap;
    std::function<core::Result<void>(const CampaignHome&)> home;
    // WGS-13: set current (unlock=true, notify=false), then maximum. The service owns the
    // prior-max clamp and story/production effects and returns the committed current value.
    std::function<core::Result<std::int64_t>(const CampaignTech&,
        const sim::galactic::GalacticSetup&)> assign_tech;
    std::function<core::Result<bool>(sim::galactic::PlanetId)> home_has_production;
    // A complete owned-object query by ORIGINAL identity, including nested/scene objects.
    std::function<core::Result<std::vector<sim::galactic::TypeId>>(sim::galactic::PlayerId,
        const sim::galactic::GalacticSetup&)> owned_original_types;
    std::function<core::Result<StartingForcePlacement>(const CampaignHero&, sim::EntityId,
        const sim::galactic::GalacticSetup&)> place_hero;
};

// Retains the setup context through GameSession's ordinary child entry/return. A new root
// alone plans/reseeds/recreates players. stop_root destroys the owned game and setup context;
// it is not the child-return path (WGS-03/68). UI/audio cleanup remains the mode interface.
class CampaignRoot final {
public:
    [[nodiscard]] static core::Result<CampaignRoot> create(CampaignSetupPlan plan, const CampaignSetupServices& services);
    // Adopt only after checkpoint identity and exact-recapture validation.
    [[nodiscard]] static CampaignRoot from_restored(CampaignSetupPlan plan, GameSession game);
    [[nodiscard]] GameSession* game() noexcept { return game_ ? &*game_ : nullptr; }
    [[nodiscard]] const GameSession* game() const noexcept { return game_ ? &*game_ : nullptr; }
    [[nodiscard]] const CampaignSetupPlan* plan() const noexcept { return plan_ ? &*plan_ : nullptr; }
    [[nodiscard]] std::span<const CampaignCreditCap> credit_caps() const noexcept { return caps_; }
    [[nodiscard]] std::span<const core::LoadNote> load_notes() const;
    void stop_root() noexcept;
private:
    CampaignRoot(CampaignSetupPlan plan, GameSession game, std::vector<CampaignCreditCap> caps);
    std::optional<CampaignSetupPlan> plan_;
    std::optional<GameSession> game_;
    std::vector<CampaignCreditCap> caps_;
    std::vector<core::LoadNote> load_notes_;
    mutable std::vector<core::LoadNote> combined_load_notes_;
};

} // namespace eawr::campaign
