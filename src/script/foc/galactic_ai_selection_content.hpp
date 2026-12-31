#pragma once

#include "galactic_ai_plans.hpp"
#include "galactic_ai_world.hpp"
#include "eawr/units/galactic_types.hpp"

#include <set>

namespace eawr::script::foc::ai {
// Immutable original-content values. Campaign owns XML/units conversion; the
// simulation-side selector holds no scene or unit-table dependency.
struct GalacticSelectionContentType {
    GalacticSelectionType value;
    std::shared_ptr<const units::GalacticType> original;
    std::string name, movement_class, lua_script, survival_type;
    // WGA-489: the first company member, else the first squadron craft, else the type itself is a named or generic hero whose
    // type has a script (Lua_Script with Execute_Script_On_Type). An object's own script is a live fact, see hero_script_holders.
    bool type_script{};
    Real hyperspace_speed{};
    std::uint64_t garrison_categories{};
    bool named_hero{}, special_weapon{}, company{}, team{}, transport{}, craft{}, ground_base{}, starbase{};
    bool hyperspace_capable{}, initially_locked{};
    bool space_model{}; // WGA-60: authors Space_Model_Name; free creation leaves out a named hero that has one
    bool cinematic_only{}; // WGA-253/510: Cinematic_Object_Only; the original drops it when it reads a plan, named, by category or as a carrier
    std::vector<std::string> required_planets;
    std::vector<sim::galactic::TypeId> required_orbiting;
    std::vector<std::string> space_escorts; // WGA-443: Space_Escort_Unit_Types, authored order
    sim::galactic::TypeId next_base{}; // WGA-481: resolved authored link, prepared once
};
struct GalacticSelectionContentPlanet {
    std::string terrain;
    std::uint64_t restricted_categories{};
    std::vector<sim::galactic::TypeId> restricted_types;
    std::vector<GalacticIndigenousPotential> indigenous_potential;
};
struct GalacticSelectionContent {
    AiContent ai;
    // Includes hero members that have no separate campaign object identity.
    std::set<std::string> hero_names;
    std::map<sim::galactic::TypeId, GalacticSelectionContentType> types;
    std::vector<sim::galactic::TypeId> registered_types; // WGEP-149: catalog winner order
    std::map<sim::galactic::PlanetId, GalacticSelectionContentPlanet> planets;
    std::map<tactical::PlayerId, Real> faction_speed;
    std::map<std::string, std::map<std::string, Real, std::less<>>, std::less<>> terrain;
    std::optional<Real> technology_weight;
    std::optional<bool> population_check;
    std::map<tactical::PlayerId, sim::galactic::TypeId> initial_starbase_types; // WGA-481 sourced first-base lookup
    // WGA-510: per type, per tech level 0..5, the types whose Starting_Spawned_Units_Tech_N list names it (not for a squadron
    // member craft), each once, in registered load order. Prepared once with the content.
    using CarrierLists = std::map<sim::galactic::TypeId, std::array<std::vector<sim::galactic::TypeId>, 6>>;
    CarrierLists carriers;
    std::vector<std::string> unresolved_names; // CGS-07: names that resolve to no bound type or category, left out
    // CGS-22: the type names (sorted, once each) that stock content names and that cannot be loaded at all (their variant base
    // resolves to nothing): null references, skipped. A name that loads but is not in the galactic type table is not one.
    std::vector<std::string> null_references;
    std::vector<std::string> member_flag_gaps; // #9998: loaded types with no member flags (read as the retail initial false), "NAME (file)"
};
struct GalacticHeroSelection {
    Real target_weight{}, escort_weight{}, minimum_cost{}, maximum_cost{};
    bool containment_allowed{};
};
using GalacticHeroSelectionProvider = std::function<core::Result<GalacticHeroSelection>(
    tactical::PlayerId, sim::galactic::PlanetId, sim::galactic::TypeId, const PlanDef&)>;
using GalacticFreestoreSelectionProvider = std::function<core::Result<std::vector<GalacticSelectionObject>>(
    tactical::PlayerId, sim::galactic::PlanetId, const PlanDef&)>;
[[nodiscard]] core::Result<std::vector<sim::galactic::PlanetId>> galactic_force_stages(
    const PlanDef&, std::span<const galactic_goals::GalacticForceConstraints>, sim::galactic::PlanetId,
    std::string_view reachability, std::span<const sim::galactic::PlanetId> production_sites);
// True when the player has an allowed producer at the planet. Reads only that player's rows at
// that planet: the world input keeps producers in canonical (player, planet, domain, type) order.
[[nodiscard]] bool allowed_production_site(const galactic_ai::WorldInput&, tactical::PlayerId, sim::galactic::PlanetId);
// The allowed-producer flag of every planet of one completed input for one player, by position in input.targets.
// The input is immutable, so the flags are kept by its identity and each planet is read once, in the order the
// callers walk it; a read that fails is not kept and fails again at the same planet.
class AllowedProductionSites {
public:
    AllowedProductionSites(std::shared_ptr<const galactic_ai::WorldInput>, tactical::PlayerId);
    [[nodiscard]] core::Result<bool> at(std::size_t target) const;
private:
    struct State;
    std::shared_ptr<const galactic_ai::WorldInput> input_;
    tactical::PlayerId player_{};
    std::shared_ptr<State> state_;
};
// WGA-485: the synchronized-staging travel-speed reader of the stock content: the original type (company transport when authored),
// the player's faction factor, the logical tick rate and the active movement mode. Absent content or movement refuses.
using GalacticStageSpeedReader = std::function<core::Result<Real>(tactical::PlayerId, const sim::galactic::GalacticSnapshot&, tactical::TypeId)>;
[[nodiscard]] GalacticStageSpeedReader galactic_stage_speed_reader(std::shared_ptr<const GalacticSelectionContent> content);
// WGA-442: main ground/space totals precede the ordered classified rows.
// Only classified force is scaled; zero/nonpositive domain totals clear its
// classified rows. Missing cached or actual defensive facts refuse.
[[nodiscard]] core::Result<std::vector<GalacticSelectionContrast>> galactic_target_contrast(
    const GalacticWorld&, const Context&, std::span<const std::uint64_t> categories, Real classified_scale);
// WGA-443: repeat starting spawns in retained type/count order, then append
// each space escort once. This describes power, never creates actors.
[[nodiscard]] core::Result<std::vector<GalacticSelectionGarrison>> galactic_proposal_garrisons(
    const GalacticSelectionContent&, sim::galactic::TypeId, std::uint32_t tech, sim::galactic::PlanetId target);
// WGA-60/253: what the type itself allows free creation (a magic plan) to make, whatever the player's state.
[[nodiscard]] bool galactic_magic_type(const GalacticSelectionContentType&) noexcept;
// WGA-60/253, WGEP-19, WST-40: whether the player's own build lists let free creation make the type: not on the locked and not on
// the disabled list, and an initially locked type is on the unlocked list. These are the lists the purchase admission reads.
[[nodiscard]] bool galactic_magic_unlocked(const sim::galactic::ProductionPlayer&, const sim::galactic::TechnologyType&) noexcept;
// WGA-510: the carrier lists of the content's registered types, from their original types' starting spawns. `identities` maps
// upper-case type names to ids; a spawn of a name it does not hold is left out.
[[nodiscard]] GalacticSelectionContent::CarrierLists galactic_carrier_lists(
    const GalacticSelectionContent&, const std::map<std::string, sim::galactic::TypeId, std::less<>>& identities);
// WGA-510: the carrier types of one type at a tech level: the list of the highest tech level at or below min(tech, 5)
// that is not empty (an empty result when no level has one), without bases, structures and cinematic-only objects.
[[nodiscard]] std::vector<sim::galactic::TypeId> galactic_carrier_types(
    const GalacticSelectionContent&, sim::galactic::TypeId, std::uint32_t tech);
// WGA-481: a null next-base lookup preserves the authored proposal.
[[nodiscard]] core::Result<sim::galactic::TypeId> galactic_starbase_proposal(
    const GalacticSelectionContent&, const sim::galactic::PlanetProduction*, sim::galactic::TypeId);
// The callback receives the completed retained parent snapshot. Reachability
// and routes remain B/E's distinct copied relations; missing relations refuse.
// WGA-489: proposal weighting is separate from the authored hero identity used by perception.
[[nodiscard]] bool galactic_hero_stage_applies(const GalacticSelectionContentType&) noexcept;
// WGA-489: the free-store objects (ascending IDs) whose hero still runs its own object script: the first child of a hero company
// or squadron, else the object itself. `running` answers for one hero object. A pure function of its arguments.
[[nodiscard]] std::vector<sim::EntityId> hero_script_holders(const GalacticSelectionContent&,
    std::span<const sim::galactic::CensusObject> actors, std::span<const sim::galactic::MovementContents> contents,
    const std::function<bool(sim::EntityId)>& running);
// #7056: the selector input of a (player, target, goal type, plan) is a pure function of the completed snapshot, the completed
// world input and the content, except for the free-store copy and the hero weights, which read live owners. The cache keeps
// the pure part for as long as both completed inputs are the same objects (any write that matters publishes new ones), the
// free-store copy is taken afresh on every call, and an input that needed a hero weight is never kept.
class SelectionInputCache;
[[nodiscard]] std::shared_ptr<SelectionInputCache> make_selection_input_cache();
// WGA-521..523: reads the completed snapshot and world input only; one type at the asked planets.
[[nodiscard]] GalacticBuildSiteReader stock_build_site_reader(std::shared_ptr<const GalacticSelectionContent>,
    std::shared_ptr<const GalacticWorld>, std::function<std::shared_ptr<const sim::galactic::GalacticSnapshot>()>);
[[nodiscard]] GalacticSelectionProvider stock_selection_provider(
    std::shared_ptr<const GalacticSelectionContent>, std::shared_ptr<const galactic_goals::MaterializedPlanCatalog>,
    std::shared_ptr<const GalacticWorld>, std::shared_ptr<const Engine>,
    std::function<std::shared_ptr<const sim::galactic::GalacticSnapshot>()>, GalacticHeroSelectionProvider = {},
    GalacticFreestoreSelectionProvider = {}, std::shared_ptr<SelectionInputCache> = {});
// #7056: what the execution service reads of that input: the free-store rows. The full input also reads the target contrast
// (cached enemy-force reads that publish the world's perception cache and visibility rows), so this reader makes the same
// contrast reads when the input would reach them, discards them, and builds nothing else. The rows and every write the input
// makes to the world are the same as those of the full input.
[[nodiscard]] GalacticFreestoreSelectionProvider stock_freestore_reader(
    std::shared_ptr<const galactic_goals::MaterializedPlanCatalog>, std::shared_ptr<const GalacticWorld>,
    std::shared_ptr<const Engine>, GalacticFreestoreSelectionProvider);
} // namespace eawr::script::foc::ai
