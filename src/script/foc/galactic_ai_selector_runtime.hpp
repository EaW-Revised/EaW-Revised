#pragma once

#include "galactic_ai_selection.hpp"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <tuple>

namespace eawr::script::foc::galactic_ai {
// Every field: a new one stops this from compiling, so it cannot be left out unseen.
[[nodiscard]] inline bool operator==(const ProducerInput& left, const ProducerInput& right) {
    const auto fields = [](const ProducerInput& row) {
        const auto& [producer, planet, player, type, domain, admission, cost, build_seconds, queue_seconds, travel_seconds,
            base_level, required_level, logical_fps, reachable, distance, hyperspace_speed, faction_speed_factor, technology_weight] = row;
        return std::tie(producer, planet, player, type, domain, admission, cost, build_seconds, queue_seconds, travel_seconds,
            base_level, required_level, logical_fps, reachable, distance, hyperspace_speed, faction_speed_factor, technology_weight);
    };
    return fields(left) == fields(right);
}
} // namespace eawr::script::foc::galactic_ai

namespace eawr::script::foc::ai {
struct GoalType;
struct PlanDef;
struct GalacticSelectionGarrison {
    bool operator==(const GalacticSelectionGarrison&) const = default;
    sim::galactic::TypeId type{};
    galactic_goals::ProductionChannel channel{};
    Real power{}, terrain_effectiveness{real(1)};
    bool all_main_domains{}; // WGA-444: native proposal garrisons match both main domains
    Real population{};
    Real cost{}; // the spawned type's own price: a team it joins counts it (WGA-443)
};

// WGA-58..60/66: target-local, immutable facts supplied by the world/content
// adapter. Absence means unavailable; the selector never guesses a hero,
// terrain, population, reach or magic admission result.
struct GalacticSelectionType {
    bool operator==(const GalacticSelectionType&) const = default;
    galactic_goals::ProductionChannel channel{};
    bool structure{}, hero{}, magic_allowed{}, instance_allowed{};
    bool special_weapon{};
    std::uint32_t tech{};
    Real cost{}, build_seconds{}, population{}, survival{};
    std::optional<Real> target_cost, target_build_seconds; // qualified targeted structure/base quotes
    bool terrain_allowed{};
    Real terrain_effectiveness{}, hero_weight{}, escort_weight{}, hero_minimum_cost{}, hero_maximum_cost{};
    bool hero_containment_allowed{};
    std::uint32_t instance_remaining{}; // qualified remaining per-type structure allowance
    std::string survival_type;
    // Qualified proposal expansion; repeated entries preserve spawned count/order.
    std::vector<GalacticSelectionGarrison> garrisons;
    std::optional<galactic_goals::ProductionChannel> contrast_fallback_channel;
    bool base{}; // WGA-58/481: target-bound base work does not consume special-structure slots
};
struct GalacticSelectionObject {
    bool operator==(const GalacticSelectionObject&) const = default;
    sim::EntityId object{};
    Real path_cost{};
    bool garrison{};
    sim::galactic::TypeId type{}; // retained whole-object identity, including transit
    bool in_transit{};
    bool hero_script{}; // WGA-489: its hero still runs its own object script
};
struct GalacticSelectionContrast {
    bool operator==(const GalacticSelectionContrast&) const = default;
    galactic_goals::ProductionChannel channel{};
    std::uint64_t category{};
    Real force{};
    bool escort{};
};
// A hang guard, not a rule of the original: there such a selection never ends, and the game stops with it. It counts the picks in
// a row that change nothing any refusal reads, while the money left stays at or above what the first of them left. Where the
// money runs down, each new low starts the count again, so a selection that money will end is left alone.
struct GalacticSelectionHangGuard {
    // One endless-looking selection does end in the original: under IgnoreTarget a ship's random score is exactly 0, and so a
    // refusal, once in 32768 picks. This many picks (8 x 32768) leave exp(-8), about 0.03%, of those selections unfinished.
    static constexpr std::size_t default_limit = 262144;
    std::size_t limit{default_limit};
    std::size_t picks{};
    Real lowest{};
    // `jumped`: a producer's waiting queue entered the build time at once. Such a gain comes once, so the count starts after it.
    [[nodiscard]] bool endless(bool changed, bool jumped, Real money_left) {
        if (changed) { picks = 0; return false; }
        if (picks == 0 || jumped || money_left < lowest) { picks = 0; lowest = money_left; }
        return ++picks >= limit;
    }
};
struct GalacticSelectionInput {
    bool operator==(const GalacticSelectionInput&) const = default;
    std::vector<galactic_ai::ProducerInput> producers;
    std::vector<GalacticSelectionObject> freestore;
    std::map<sim::galactic::TypeId, GalacticSelectionType> types;
    std::vector<GalacticSelectionContrast> contrast;
    bool unscaled_domain_totals{}; // WGA-442: production totals bypass classified scaling
    std::vector<std::string> missing_facts; // named qualifications required before this plan can select
    std::uint32_t player_tech{};
    bool complete{}, reachable{}, population_check{};
    Real remaining_population{}, minimum_cost{}, maximum_cost{};
    std::uint32_t remaining_structure_slots{};
    std::array<std::uint32_t, 2> remaining_structure_slots_by_channel{};
    std::vector<sim::galactic::PlanetId> production_sites;
    std::vector<sim::galactic::PlanetId> force_stages; // WGA-226/254, authored force order
    // Authored force attachment gates, in the original taskforce order.
    std::vector<std::pair<bool, bool>> attachment_allowed; // hero, special weapon
    std::map<sim::galactic::TypeId, sim::galactic::TypeId> proposal_substitutions; // WGA-481, before dedup/team binding
    // WGA-510: the ships that carry an authored team type at the player's tech level, in load order (galactic mode only);
    // each is proposed once and counts for every team that names a type it carries.
    std::map<sim::galactic::TypeId, std::vector<sim::galactic::TypeId>> proposal_carriers;
    // WGA-510: the authored team types of a magic plan that are not the player's faction's. They are not proposed, and neither are
    // their carriers. An ordinary plan leaves this empty: its producers refuse such a type.
    std::set<sim::galactic::TypeId> foreign_types;
};
using GalacticSelectionProvider = std::function<core::Result<std::shared_ptr<const GalacticSelectionInput>>(
    sim::galactic::PlayerId, sim::galactic::PlanetId, const GoalType&, const PlanDef&)>;
// Only the free-store part of the selector input: what the execution service reads when it attaches a unit to a task. The
// whole input (producer rows, proposal facts, allowed sites) is not needed for that and cost most of the execution service (#7056).
using GalacticFreestoreReader = std::function<core::Result<std::vector<GalacticSelectionObject>>(
    sim::galactic::PlayerId, sim::galactic::PlanetId, const PlanDef&)>;

// Later completion is supplied by the producer owner using the admitted build
// identity, never inferred from a type count or entity-ID floor (GFD-A05/07).
struct GalacticBuildStatus {
    enum class State { waiting, completed, failed } state{State::waiting};
    sim::EntityId object{};
};
using GalacticBuildObserver = std::function<core::Result<GalacticBuildStatus>(sim::galactic::PlayerId, sim::EntityId)>;

// WGA-521..523: those of the asked planets (ascending) that are the player's and can build one waiting purchase.
struct GalacticBuildSite {
    sim::galactic::PlanetId planet{};
    Real build_seconds{}, travel_seconds{}, level_factor{};
    sim::math::Fixed price{}; // the planet's own price
    bool landing_full{};      // an unstaged, untargeted company at a planet that holds its most landed transports
};
struct GalacticBuildSites {
    bool forced{}; // a structure or base of a goal with a planet: it waits in that planet's queue and no other planet bids for it
    sim::galactic::ProductionDomain channel{};
    Real build_seconds{}; // WGA-527: the type's own build time, at no planet
    std::vector<GalacticBuildSite> sites;
};
using GalacticBuildSiteReader = std::function<core::Result<GalacticBuildSites>(sim::galactic::PlayerId,
    sim::galactic::PlanetId target, sim::galactic::PlanetId staging, bool synchronized_staging, sim::galactic::TypeId,
    std::span<const sim::galactic::PlanetId> planets)>;
} // namespace eawr::script::foc::ai
