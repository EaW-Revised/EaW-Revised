#pragma once
#include "encoding.hpp"
#include "offer_book.hpp"
#include "paused_admission.hpp"
#include "snapshot_slot.hpp"
#include "native_income_projection.hpp"
#include "native_population_projection.hpp"

#include "eawr/sim/galactic/session.hpp"
#include "eawr/sim/galactic/income.hpp"

#include "../../../third_party/entt/single_include/entt/entt.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace eawr::sim::galactic {

// #13514: the price of a prepared row whose price cannot be worked out (too large for our numbers). The row stays listed, and
// nobody can buy it, not even a player with exactly these credits.
inline constexpr math::Fixed unworkable_price = math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
[[nodiscard]] constexpr bool affords(const math::Fixed credits, const math::Fixed price) noexcept {
    return price != unworkable_price && credits >= price;
}

namespace session_detail {

// Private ECS components: plain values, no handles or references to other objects.
struct StableId {
    EntityId value{};
};
struct PlanetData {
    math::Vec3 position{};
    PlayerId owner{};
};
struct RouteData {
    PlanetId from{};
    PlanetId to{};
    math::Fixed hs_speed_factor{math::Fixed::from_raw(math::Fixed::scale)};
};
struct FleetData {
    PlayerId owner{};
    PlanetId orbit{};
    std::vector<FleetMember> members;
    std::uint8_t orbit_slot{};
    FleetMotion motion{};
    std::optional<PlanetId> raid_destination{};
    std::uint32_t retreats{};
};

enum class ObjectKind : std::uint8_t { planet, route, fleet };

// One object's copied state, gathered in ascending stable-ID order by the galactic-gather phase:
// the immutable input of every per-object phase of the tick.
struct GatheredObject {
    EntityId id{};
    ObjectKind kind{ObjectKind::planet};
    PlanetData planet{};
    RouteData route{};
    FleetData fleet{};
};

} // namespace session_detail

class GalacticSession::Impl {
public:
    GalacticSetup setup;
    core::LoadNoteCollector load_note_collector; // diagnostics only, never checkpointed or hashed
    std::size_t load_note_count{};
    bool discovery_shape_noted{}; // diagnostics only: the discovery guard notes its cause once
    void merge_load_notes(core::LoadNoteBuffer& buffer) {
        load_note_collector.merge(buffer);
        load_note_count = load_note_collector.snapshot().size();
    }
    std::shared_ptr<const session_detail::NativePopulationSchema> native_population_schema;
    std::shared_ptr<const IncomeSetup> native_income_schema;
    std::shared_ptr<const FiscalSetup> native_fiscal_schema;
    std::optional<VictoryState> victory;
    bool victory_tail_deferred{}; // runtime owning mode dependency, never serialized
    void service_victory_tail(std::uint64_t tick, std::vector<GalacticEvent>& events);
    [[nodiscard]] VictoryContext victory_context() const;
    void update_victory_actor(const CensusObject&);
    void remove_victory_actor(EntityId);
    [[nodiscard]] core::Result<void> test_conditions(const PartitionExecutor&, std::span<const VictoryKind>, std::uint64_t, std::vector<GalacticEvent>&);
    [[nodiscard]] core::Result<void> test_credit_condition(PlayerId, std::uint64_t, std::vector<GalacticEvent>&);
    std::optional<PlayerEconomySetup> economy; // live ledger; setup remains tick zero
    std::optional<ProductionSetup> production;
    TechnologyNoticeHandler technology_notice_handler;
    FeedbackNoticeHandler feedback_notice_handler;
    [[nodiscard]] core::Result<std::int64_t> assign_technology(const TechnologyWrite&);
    std::optional<IncomeState> income;
    std::optional<EconomyCorruptionState> economy_corruption;
    // WGS-33: save and session policy follow transport, independently of campaign balance.
    [[nodiscard]] bool multiplayer_flag() const noexcept {
        return setup.uses_network_transport();
    }
    std::optional<GalacticAbilityState> ability_host;
    // GHUD-S61: raw scoring counters; only ordered commits write them.
    CampaignScoreLedger score_ledger;
    HistoryArchive history_archive;
    bool history_service_deferred{}; // rebound service owner, never saved
    void touch_score_ledger() { dirty[static_cast<std::size_t>(StateSection::campaign_scoring)] = true; }
    void record_build(PlayerId owner, PlanetId planet, TypeId type);
    void record_death(PlayerId owner, PlayerId killer, TypeId type);
    // WGP-104: a unit inside a company and a fighter inside a squadron are not deaths of their own: the company or the squadron is,
    // once. An outer fleet is no death either. A hero aboard an ordinary ship is one beside the ship.
    [[nodiscard]] bool scored_as_itself(const CensusObject& actor) const;
    // The record of an object a loss commit removes: the live one, or the one this battle return's control commit already took.
    [[nodiscard]] const CensusObject* loss_record(EntityId id) const;
    void score_death(EntityId object, PlayerId owner, TypeId type, PlayerId killer);
    // WGM-56: what a battle return's losses empty, ascending; see emptied_by_losses. `still_aboard` names actors that count as
    // contents although this return's control commit already took them.
    [[nodiscard]] std::vector<EntityId> emptied_transports(std::span<const EntityId> destroyed, std::span<const EntityId> still_aboard) const;
    void record_planet_change(PlanetId planet, PlayerId old_owner, PlayerId new_owner);
    // WGEP-132: what the live scoring script hears. Not in the ledger, which only counts what scores (WGP-99).
    void tell_scoring_production(ScoringNotice::Kind kind, PlanetId planet, TypeId type, EntityId object = {}, PlayerId object_owner = {}) const;
    void tell_scoring_starbase(PlanetId planet, TypeId old_type, TypeId new_type) const;
    void tell_scoring_death(EntityId object, PlayerId owner, TypeId type, PlayerId killer) const;
    void tell_scoring_planet(PlanetId planet, PlayerId old_owner, PlayerId new_owner) const;
    // The planet's star base is gone while its production row still names it: tells the scoring script and clears the name.
    void retire_starbase_type(std::size_t planet_index);
    PlayerId known_player(PlayerId player) const; // WGP-104: no player is the neutral player
    PlayerId planet_owner(PlanetId planet) const;
    PlayerId starbase_killer{}; // scratch of one battle return: who gets the star base's final blow
    std::uint64_t ability_input_generation{1};
    mutable AbilityWork ability_work;
    void touch_abilities() { dirty[static_cast<std::size_t>(StateSection::ability_host)] = true; ++ability_input_generation; }
    AbilityConsumptionHandler ability_consumption_handler;
    GroundAbilityStoryHandler ground_ability_story_handler;
    EntityId consuming_spy{}; // synchronous consumption guard; never survives a command barrier
    CorruptionMissionHandler corruption_mission_handler;
    CorruptionMissionProbe corruption_mission_probe;
    bool corruption_choice_tactical(const CorruptionChoice&, PlayerId owner) const;
    // WGCH-199: true when the choice plays its mission battle; false takes the direct route. Pure: the menu and the
    // execution ask the same question.
    bool corruption_mission_route(const CorruptionChoice&, PlayerId owner, PlanetId target,
        std::optional<std::uint64_t> request) const;
    CorruptionCompletionHandler corruption_completion_handler;
    CorruptionResultHandler corruption_result_handler;
    std::map<std::uint64_t, std::vector<PlanetId>> corruption_due;
    std::span<const TypeId> corruption_local_unlocks(PlanetId, PlayerId) const;
    std::size_t corruption_unit_count(std::span<const TypeId>, PlayerId) const;
    std::optional<EntityId> corruption_counted_unit(EntityId, const CensusObject&) const;
    struct CorruptionDisplayRequirements {
        std::map<TypeId, std::vector<EntityId>> units;
        std::map<std::vector<TypeId>, std::size_t> unit_counts;
        std::set<TypeId> planet_types, owned_planet_types, present_types;
    };
    CorruptionDisplayRequirements corruption_display_requirements(PlayerId) const;
    CorruptionMenu corruption_display_menu(PlayerId, PlanetId, const AbilityPreparation*, CorruptionDisplayRequirements&) const;
    std::shared_ptr<const std::vector<CorruptionMenu>> publish_corruption_information(PlayerId, std::span<const ObservedPlanet>) const;
    std::shared_ptr<const CorruptionMenu> publish_corruption_menu(PlayerId, std::span<const ObservedPlanet>) const;
    // WST-141: a begun transition tells the story (`story`); a change of the planet's owner starts its own without telling.
    core::Result<bool> begin_corruption(PlanetId, corruption_fixture::Type, math::Fixed, bool story = true);
    // WST-146: a tutorial player's galactic items all take this long.
    [[nodiscard]] bool tutorial_player(PlayerId player) const {
        return control && std::any_of(control->players.begin(), control->players.end(),
            [&](const auto& row) { return row.player == player && row.tutorial; });
    }
    static constexpr math::Fixed tutorial_build_seconds = math::Fixed::from_raw(5 * math::Fixed::scale);
    core::Result<void> finish_corruption_mission(std::uint64_t, CorruptionMissionState);
    core::Result<void> service_corruption(const PartitionExecutor&, std::uint64_t tick, std::vector<GalacticEvent>& events);
    // `revolt_events` is set only by a due completion (service_corruption): removing a corrupt-militia type then
    // runs the revolt (WGCH-17) and appends its fleet departures there. Ruins cleanup and startup leave it null.
    core::Result<void> apply_corruption_completion(PlanetId, corruption_fixture::Type, corruption_fixture::Type,
        std::optional<PlayerId> = {}, std::optional<std::size_t> preceding_events = {},
        std::vector<GalacticEvent>* revolt_events = nullptr, std::uint64_t revolt_tick = 0);
    // WGCH-17: structure cleanup, distinct-owner surface then orbital retreat, political modifiers, neutral allegiance.
    core::Result<void> corruption_revolt(PlanetId, std::uint64_t tick, std::vector<GalacticEvent>& events);
    // Structures, starbase and ground base level cleared (revolt and story planet reward).
    void clear_planet_site(std::size_t planet_index);
    // One owner's landed, or orbiting, forces at the planet leave by the shared departure (WGM-61..63).
    core::Result<void> retreat_landed_forces(PlanetId, std::size_t planet_index, PlayerId owner, std::vector<GalacticEvent>& events);
    core::Result<void> retreat_orbiting_forces(PlanetId, PlayerId owner, std::vector<GalacticEvent>& events);
    // WGCH-17, the retreat half of the revolt: for every distinct owner the surface, then the orbit.
    core::Result<void> revolt_planet_forces(PlanetId, std::size_t planet_index, std::vector<GalacticEvent>& events);
    // WST-42, a change of faction by a story: the previous owner's orbit, then its surface.
    core::Result<void> faction_change_forces(PlanetId, std::size_t planet_index, PlayerId previous, std::vector<GalacticEvent>& events);
    // WST-42 in a script step: the previous owner's departure at its own place in the step. A previous owner with landed forces
    // uses up one identity whether or not a transport fleet forms, so the step's later creations keep the identities they were given.
    core::Result<void> depart_planet_forces(PlanetId, std::size_t planet_index, PlayerId previous, std::vector<GalacticEvent>& events, PlayerId incoming = {});
    // WST-42: what a forced faction change does with the forces at the planet. A human previous owner's forces are sent away;
    // otherwise every orbiting fleet and landed transport not of `new_owner` is destroyed, third parties included, and their
    // named heroes are scheduled to return.
    core::Result<void> remove_planet_forces(PlanetId, std::size_t planet_index, PlayerId previous, PlayerId new_owner,
        std::vector<GalacticEvent>& events);
    // WST-42 PLANET_FACTION: structures and starbase cleared, the previous owner's forces sent away, political
    // modifiers cleared, then the planet goes to the named faction's player through the shared owner commit.
    core::Result<void> story_planet_faction(PlanetId, PlayerId new_owner, std::uint64_t tick, std::vector<GalacticEvent>& events,
        bool departures = true);
    // The shared retreat departure (WGM-61..63/99), published by the caller.
    core::Result<void> retreat_departure(PlayerId player, PlanetId source, PlanetId destination, bool surface,
        std::span<const FleetId> orbital_fleets, std::span<const EntityId> confirmed_destroyed,
        std::vector<GalacticEvent>& events);
    void count_retreats(std::span<const FleetId> ids);
    core::Result<void> initialize_corruption();
    // WGCH-67/140..142: the shared live ruins owner; native effect 17 journals the public request.
    PlanetRuinsStoryHandler planet_ruins_story_handler;
    struct RuinsPlan {
        PlanetId planet{};
        bool destroy{true};
        std::vector<HeroDefeat> losses; // WGCH-141 canonical loss requests in execution order
        std::vector<EntityId> landed;    // landed transports removed from the surface list
    };
    // Pure prevalidation over copied inputs; nullopt means no mutation may start (named seam or unavailable).
    [[nodiscard]] std::optional<RuinsPlan> plan_planet_ruins(PlanetId, bool destroy, std::span<const EntityId> excluded = {});
    [[nodiscard]] core::Result<void> execute_planet_ruins(const RuinsPlan&);
    // Reverse container + named-hero traversal shared by ruins (landed transports) and hacking (orbit fleets).
    [[nodiscard]] bool plan_container_loss(EntityId container, TypeId type, PlayerId owner, std::vector<HeroDefeat>& losses,
        std::span<const EntityId> excluded = {});
    // WGCH-57/66/109..112: live hacking over the same host; excluded identities are already leaving.
    struct HackWeapon { EntityId id{}; TypeId type{}; PlayerId owner{}; };
    [[nodiscard]] std::optional<HackWeapon> find_hack_weapon(PlanetId) const;
    [[nodiscard]] bool plan_orbit_loss(PlanetId, std::span<const EntityId> excluded, std::vector<HeroDefeat>& losses,
        std::optional<PlayerId> spared = {});
    [[nodiscard]] core::Result<void> force_planet_owner(PlanetId, PlayerId, std::uint64_t tick, std::vector<GalacticEvent>&,
        math::Fixed control = {});
    void prepare_hack(const GameCommand&, const CensusObject&, const GalacticAbilityProfile&, std::uint64_t, std::vector<GalacticEvent>&);
    void execute_hack(const GameCommand&, const CensusObject&, const PreparedAbility&, std::uint64_t, std::vector<GalacticEvent>&);
    // WGCH-58/113..115/155..158: strategic destruction; the supplied object is the original container.
    [[nodiscard]] std::optional<CensusObject> resolve_destruction_bearer(const CensusObject&) const;
    [[nodiscard]] bool destruction_admitted(const CensusObject& bearer, PlanetId) const;
    void prepare_destruction(const GameCommand&, const CensusObject&, std::uint64_t, std::vector<GalacticEvent>&);
    void execute_destruction(const GameCommand&, const CensusObject&, const PreparedAbility&, std::uint64_t, std::vector<GalacticEvent>&);
    [[nodiscard]] core::Result<bool> planet_destruction_victory(PlayerId actor_owner, PlayerId current_controller,
        std::span<const TypeId> landed, bool tactical = false);
    // WGCH-114 / WGS-79: the exact current types inside the landed transports of the planet at `index` of control.
    [[nodiscard]] std::vector<TypeId> landed_current_types(std::size_t index) const;
    void detach_observer_sources(std::span<const EntityId> sources);
    [[nodiscard]] math::Fixed planet_base_credits(std::size_t fiscal_index) const;
    // Async lane shell (refresh_lane): the live session's per-planet base credits at the refresh, so the shell never reads control/ability state.
    std::vector<math::Fixed> lane_base_credits;
    core::Result<void> capture_corruption(PlanetId, PlayerId, PlayerId);
    void prepare_corruption(const GameCommand&, const CensusObject&, std::uint64_t, std::vector<GalacticEvent>&);
    void execute_corruption(const GameCommand&, const CensusObject&, const PreparedAbility&, std::uint64_t, std::vector<GalacticEvent>&);
    void refresh_ability_actor(const CensusObject&);
    void lose_ability_actor(EntityId);
    void sync_auto_spies(EntityId, TypeId, const CensusObject*,
        std::optional<std::pair<EntityId, math::Fixed>> group_range = {}); // WGUI-101 automatic unit/structure spies
    void resync_auto_spy_group(EntityId transport); // WGUI-180/181: a transport linked to or left a surface: it and its cargo again
    const CensusObject* movement_actor(EntityId id) const {
        const auto at = actor_records.find(id); return at == actor_records.end() ? nullptr : &at->second;
    }
    // WGEP-139: whether a story's RESTRICT_BLACK_MARKET closed the planet's black market.
    [[nodiscard]] bool market_restricted(PlanetId) const;
    // `explicit_use` is a seat's own drop (a DeployGroundAbility or a remote drop that arrived): its refusals answer the seat. A
    // transport landing is not (#6120): neutralization found nothing to offer there is silent, as the theft prefilters are.
    void dispatch_ground_ability(EntityId supplied, PlanetId, SeatId, std::uint64_t sequence, std::uint64_t tick, std::vector<GalacticEvent>&,
        bool explicit_use, bool script = false);
    void execute_ability(const GameCommand&, std::uint64_t, std::vector<GalacticEvent>&, bool script = false);
    [[nodiscard]] std::optional<HeroDefeat> prepare_ability_defeat(const CensusObject&, math::Fixed, bool bypass);
    // The type authors the generic hero mark. A type can carry both hero marks, or neither (WGCH-22/52).
    [[nodiscard]] bool generic_hero(TypeId) const;
    // WGCH-25/31/39: the planet captures this acting hero instead of letting it act.
    [[nodiscard]] bool planet_captures(const CensusObject& actor, PlanetId) const;
    // WGCH-27..30/96..99: live structure sabotage and WGCH-20..26/91..95 hero neutralization on the shared host.
    void release_structure_object(PlanetProduction&, const ProductionObject&);
    [[nodiscard]] bool sabotage_admitted(const CensusObject& actor, PlanetId) const;
    // WGCH-70/77/210: the absence an ability answers from its authored pair (minimum not above maximum). A wider pair with a maximum
    // above zero takes one economy draw. Zero or less names no time.
    [[nodiscard]] core::Result<math::Fixed> draw_ability_absence(math::Fixed minimum, math::Fixed maximum);
    void capture_saboteur(const CensusObject&, PlanetId, std::uint64_t preparation, GalacticEvent, std::vector<GalacticEvent>&);
    void prepare_sabotage(const GameCommand&, const CensusObject&, std::uint64_t, std::vector<GalacticEvent>&);
    // WGCH-29/30: removal, story notice and history of a sabotaged structure; false when the notice failed. Without `told` the
    // story hears nothing: a computer player's direct route reports no structure (WST-113).
    [[nodiscard]] core::Result<void> remove_sabotaged_structure(std::size_t planet_index, ProductionObject, PlayerId saboteur, bool told);
    void execute_sabotage(const GameCommand&, const CensusObject&, const PreparedAbility&, std::uint64_t, std::vector<GalacticEvent>&);
    // WGP-204: the acting owner's faction cue for an ability result, delivered to a local human owner only.
    void voice_ability_result(GalacticFeedbackNotice::Kind, PlayerId owner, PlanetId planet, std::size_t preceding_events);
    // WGP-50, WGCH-135: the planet effect of a carried-out sabotage or hack, for every human observer; `revealed_only` keeps it
    // to those who have discovered the planet (WGCH-77: an AI's direct sabotage).
    void show_ability_effect(AbilityKind, PlanetId planet, std::size_t preceding_events, bool revealed_only,
        const CensusObject* bearer = nullptr);
    // WGUI-187-S8 (legacy #9823): queue one advisor line for each human observer that `recipient` selects (a player id, or 0 for
    // every human observer). Presentation only: the notice is never saved, hashed or replayed.
    void advise(const GalacticFeedbackNotice& notice, PlayerId recipient, std::size_t preceding_events);
    // A generic hero auto-captured by the planet: the acting owner is told it failed, the planet's target-allegiance player that it was
    // prevented, each in that player's colour. The begun action of a hero (siphon, corruption, removal) tells the acting owner,
    // in the colour of the planet's current owner.
    // `prevented_for` names the player told it was prevented (a neutralization: the victim's owner); 0 is the planet's target-allegiance player.
    void advise_vigilance(AbilityKind kind, PlayerId actor_owner, PlanetId planet, std::size_t preceding_events, PlayerId prevented_for = 0);
    void advise_planet_action(GalacticFeedbackNotice::Advisor advisor, AbilityKind kind, PlayerId actor_owner, PlanetId planet,
        std::size_t preceding_events);
    void prepare_neutralization(const GameCommand&, const CensusObject&, std::uint64_t, std::vector<GalacticEvent>&);
    void execute_neutralization(const GameCommand&, const CensusObject&, const PreparedAbility&, std::uint64_t, std::vector<GalacticEvent>&);
    void prepare_theft(const GameCommand&, const CensusObject&, const GalacticAbilityProfile&, std::uint64_t, std::vector<GalacticEvent>&);
    void execute_spy(const GameCommand&, const CensusObject&, const GalacticAbilityProfile&, PlanetId, std::uint64_t, std::vector<GalacticEvent>&);
    void execute_removal(const GameCommand&, const CensusObject&, const GalacticAbilityProfile&, PlanetId, std::uint64_t, std::vector<GalacticEvent>&);
    void execute_siphon(const GameCommand&, const CensusObject&, const GalacticAbilityProfile&, PlanetId, std::uint64_t, std::vector<GalacticEvent>&);
    void apply_observer(const GameCommand&, std::uint64_t, std::vector<GalacticEvent>&);
    void execute_theft(const GameCommand&, const CensusObject&, const PreparedAbility&, std::uint64_t, std::vector<GalacticEvent>&);
    // Sparse expiry calendar; reconstructed from the saved ledger at creation.
    std::set<std::tuple<std::uint64_t, PlayerId, EntityId>> technology_price_expiry;
    void rebuild_technology_price_expiry();
    void expire_technology_prices();
    [[nodiscard]] core::Result<void> refresh_planet_technology_price(PlanetId, bool ownership = false, bool remove = false);
    [[nodiscard]] core::Result<void> replay_technology_price(GalacticSession&, const NativeEffect&);
    void execute_black_market(const GameCommand&, std::uint64_t, std::vector<GalacticEvent>&);
    // WGEP-163..165: the saved ledger lives in `income->blockers`; this is its derived
    // first expiry. Idle frames compare one integer and neither scan nor allocate.
    std::uint64_t income_blocker_next_expiry{std::numeric_limits<std::uint64_t>::max()};
    [[nodiscard]] bool income_blocked(PlanetId planet) const;
    void apply_income_blocker(PlanetId planet, EntityId source, const std::optional<IncomeBlocker>& row);
    void expire_income_blockers();
    // WGEP-10: call before a planet's owner field changes.
    void rebind_income_sources(PlanetId planet, PlayerId old_owner, PlayerId new_owner);
    [[nodiscard]] core::Result<void> replay_income_blocker(GalacticSession&, const NativeEffect&);
    // Derived source gather, rebuilt only by relevant ordered commits. Never serialized.
    std::uint64_t income_input_generation{1};
    mutable std::uint64_t income_gather_generation{}, income_sources_gathered{};
    std::uint64_t income_order_generation{}; // derived; last roster reconciled by an owning commit
    // The gather generation whose inputs `income->inputs` holds (0: unknown); service_income is its only writer.
    std::uint64_t income_inputs_stored{};
    mutable std::optional<IncomeSetup> gathered_income_inputs;
    std::uint64_t income_control_generation{1}; // derived; separate from physical source gather
    using IncomeSourceCandidate = session_detail::NativeIncomeSourceCandidate;
    mutable std::vector<IncomeSourceCandidate> income_source_candidates;
    void invalidate_income_inputs() noexcept { ++income_input_generation; }
    [[nodiscard]] const IncomeSetup& live_income_inputs() const;
    void set_income_modifier_order(PlanetId, PlanetIncomeForecast::Line::Kind, EntityId, bool);
    // WGEP-177: one actual calculation of one planet registers, keeps or removes these four entries, in this order.
    void refresh_income_modifiers(PlanetId, const PlanetIncomeContribution&);
    // WGEP-179: the planets whose income a human player is shown are calculated all the time, not only at the payment.
    void refresh_shown_income_modifiers(const PartitionExecutor&);
    struct ShownIncome {
        std::uint64_t forecast{}; // income_forecast_rebuilds of the contributions last applied
        std::vector<std::uint8_t> planets; // per planet in id order: shown to a human player
    };
    std::optional<ShownIncome> shown_income; // derived; what the last refresh applied
    void reconcile_income_source_order();
    [[nodiscard]] core::Result<void> service_income(const PartitionExecutor&, std::uint64_t,
        std::vector<GalacticEvent>&, bool sample = true);
    [[nodiscard]] core::Result<std::vector<math::Fixed>> income_bonuses(const PartitionExecutor&) const;
    [[nodiscard]] core::Result<std::vector<PlanetIncomeContribution>> income_contributions(const PartitionExecutor&) const;
    struct IncomeForecastCache {
        std::vector<Planet> planets;
        std::vector<ControlRelation> relations;
        std::uint64_t input_generation{};
        std::uint64_t control_generation{};
        std::vector<GamblingIncomeState> gambling;
        std::vector<PlanetIncomeContribution> values;
    };
    mutable std::optional<IncomeForecastCache> income_forecast_cache;
    mutable std::vector<std::vector<std::pair<std::size_t, std::size_t>>> income_edges;
    mutable std::uint64_t income_forecast_rebuilds{}; // derived diagnostic only, never encoded
    mutable std::uint64_t income_modifier_generation{}, income_modifier_rebuilds{};
    mutable std::vector<std::optional<std::vector<PlanetIncomeForecast::Modifier>>> income_modifiers;
    void publish_income_modifiers(EconomyForecast&, const std::vector<Planet>&) const;
    // #6680: per-planet income rows, rebuilt only when the forecast contributions were rebuilt.
    mutable std::uint64_t income_breakdown_key{std::numeric_limits<std::uint64_t>::max()};
    mutable std::vector<std::optional<std::vector<PlanetIncomeForecast::Line>>> income_breakdowns;
    void publish_income_breakdown(EconomyForecast&, std::span<const PlanetIncomeContribution>,
        const std::vector<Planet>&, const PartitionExecutor&) const;
    [[nodiscard]] core::Result<std::span<const PlanetIncomeContribution>> forecast_contributions(
        const PartitionExecutor&, const std::vector<Planet>&) const;
    std::vector<CensusObject> production_originals; // live nested originals; tick-zero setup stays immutable
    std::map<EntityId, CensusObject> actor_records; // written only at native commit boundaries
    mutable std::shared_ptr<const std::vector<CensusType>> published_sale_types;
    mutable std::shared_ptr<const std::vector<CensusObject>> published_actor_records;
    std::vector<NativeActorChange> pending_actor_changes;
    void record_actor(CensusObject, NativeActorChange::Kind);
    void relocate_actor(EntityId, PlayerId, PlanetId, EntityId);
    // Fleet-shell actor record for a newly created fleet; a no-op without an actor owner (no census, no nested creation).
    void record_fleet_shell(EntityId, PlayerId, PlanetId);
    void lose_actor(EntityId);
    [[nodiscard]] core::Result<void> deliver_actor_changes();
    // Derived canonical gather for WGM-110; excludes recursive member build-limit quotas.
    std::map<PlayerId, std::map<TypeId, std::uint64_t>> original_owned_counts;
    mutable std::shared_ptr<const std::vector<CensusObject>> published_production_originals;
    // Offers are immutable for the owner's lifetime, including after a checkpoint load.
    // The independent hash path recomputes these digests to verify the cache.
    mutable std::optional<detail::ProductionOfferDigests> production_offer_hashes;
    // Canonical bytes of each planet's offer table for the lockstep exchange encode (#5519): built on first use under the
    // same immutability contract as production_offer_hashes, reset beside it, never read by the save/serial path.
    // Written from the exchange encode's tasks: safe because canonical_state() runs on the pump thread with no tick phase
    // in flight (one writer per slot, see exchange_scratch).
    mutable std::optional<detail::ProductionOfferRows> production_offer_rows;
    // Derived observer-local offer rows (never hashed), keyed by their admission inputs.
    mutable std::uint64_t production_offer_rebuilds{};
    bool production_lock_batch{}, production_lock_publication_pending{};
    // Published production state: copied again only after the production section changed (its dirty flag is
    // counted before the hash consumes it, like the economy input generation).
    mutable std::shared_ptr<const std::optional<ProductionSetup>> published_production;
    // Section copies shared by consecutive snapshots, rebuilt only when their section was counted dirty (see
    // refresh_economy_input_generation). keys: fleets, planets, players, routes, fleet control, economy, control,
    // observer, income, victory, economy corruption, event frames.
    mutable std::array<std::uint64_t, state_section_count> section_generation{};
    struct PublishedSections {
        SharedSnapshotSections rows;
        std::array<std::uint64_t, 12> keys{};
    };
    mutable PublishedSections published_sections;
    mutable std::uint64_t production_generation{1}, published_production_generation{};
    [[nodiscard]] std::span<const CensusObject> actor_inputs() const;
    [[nodiscard]] bool raid_qualified(FleetId, PlanetId) const;
    void refresh_fleet_combat_skip(FleetId);
    void declare_fresh_fleet_blocker(FleetId);
    void notify_fleet_approach(FleetId, PlanetId, bool notify, std::size_t preceding_events);
    // WGM-150: departure accounting only; adds to the left planet's accrued piracy income.
    void accrue_departure_piracy(FleetId, PlayerId owner, PlanetId source, const std::vector<FleetMember>& departing);
    // WGM-84/85: (planet owner, orbital occupant) of a path planet, and the atomic debit/credit of a paid path.
    [[nodiscard]] std::pair<PlayerId, PlayerId> bribe_planet_state(PlanetId) const;
    [[nodiscard]] GalacticRejectReason settle_movement_bribe(PlayerId payer, const std::vector<std::pair<PlayerId, math::Fixed>>& recipients, math::Fixed total);
    void refresh_containing_fleet_combat_skip(EntityId);
    std::vector<PopulationTotal> population;
    bool population_stale{true};
    // #9970, #11377: conflicts an orbit recheck raised outside the step (a console spawn, a story reward's relink), at most one
    // per planet: the next step without a pending battle starts with them. Saved, not hashed.
    std::vector<CarriedConflict> carried_conflicts;
    // GOL-17: what story and object scripts read as the time since a battle or a change of owner, for every player. It is the
    // galaxy's own, so it does not depend on an AI. Saved, not hashed: it only repeats agreed events.
    CampaignEventFrames event_frames;
    std::uint64_t event_frames_generation{1};
    PlanetEventFrames& planet_event_frames(PlanetId);
    // Every committed change of a planet's owner ends here, after its event is in the list.
    void announce_owner_change(const GalacticEvent&);
    // What becomes of the conflict that a recheck outside the conflict tail raises: `unheard` leaves it in the published events, which
    // the next step does not read (recordings made before #11580 have such entries); the other two carry it to the next conflict tail.
    // `carried_rows_kept` has decided from the access rows as they stood, `carried` brought them up to date first.
    enum class OrbitRecheck { unheard, carried, carried_rows_kept };
    core::Result<void> recheck_live_orbit(GalacticSession& world, PlayerId player, FleetId id, OrbitRecheck mode);
    // Their movement_conflict events: each names its invader's first fleet in the planet's orbit list, since the event's fleet
    // decides the invader. A conflict whose invader has no fleet there has no event: a battle needs forces of both sides (WGM-41).
    [[nodiscard]] std::vector<GalacticEvent> carried_conflict_events(std::span<const CarriedConflict>, std::uint64_t tick) const;
    // Exact dynamic inputs of the last population projection and its result: an equal key is an equal result (the
    // projection is a pure function of these inputs and the immutable schema), so a tick that only moved fleets reuses it.
    std::vector<std::uint64_t> population_projection_key;
    std::optional<session_detail::NativePopulationProjection> population_projection_cache;
    bool population_pending_queue_projection{};
    [[nodiscard]] std::vector<std::uint64_t> population_key(std::span<const Planet>, std::span<const Fleet>, std::span<const DetachedUnit>) const;
    [[nodiscard]] std::vector<std::uint64_t> population_key() const;
    bool population_memo_enabled{true}; // test runtime option, never authoritative state
    bool population_memo_ignore_pending_key{}; // test-only negative control: reuse a stale pending projection
    bool population_memo_drop_orbit{}; // test-only negative control: omit the fleet orbit from the key
    std::uint64_t population_objects{}, population_producers{};
    [[nodiscard]] core::Result<void> refresh_population(const PartitionExecutor&);
    std::optional<ObserverSetup> observer;
    std::shared_ptr<const PlanetAccessState> planet_access;
    // Derived presentation facts: not encoded/hashed. Every relevant ordered
    // observer, orbit/membership or live-content commit advances this generation.
    std::uint64_t observer_input_generation{1};
    mutable std::uint64_t observer_projection_records{};
    void invalidate_observer_projection(bool income_changed = true) noexcept {
        ++observer_input_generation;
        if (income_changed) invalidate_income_inputs(); // live orbit/membership changes
    }
    std::vector<std::vector<std::size_t>> observer_neighbours; // derived once, no quadratic tick walk
    std::uint64_t discovery_records{}, discovery_targets{};
    void initialize_observer();
    void transfer_planet_spies(PlanetId, PlayerId, PlayerId);
    void publish_surface_arrivals(PlanetId, std::span<const SurfaceForce>);
    // The observer's planet facts mirror the live control state (WGUI-100): ownership, controller,
    // integer political control and base levels follow every commit instead of staying at the start values.
    void sync_observer_control(std::size_t control_index);
    void unpublish_surface_departures(PlanetId, std::span<const EntityId>);
    // A faction that began under the AI buys, pays and meets the black market as a human's while a human controls it, and as the AI's
    // again when the last one has left (WGS-P10). A faction that began under a human keeps its rules, as before.
    [[nodiscard]] bool human_controls(PlayerId player) const;
    void follow_faction_control(PlayerId player, bool human_before, std::uint64_t tick, std::vector<GalacticEvent>& events);
    // WGS-P10: a human controls the faction now, so the invasions its AI's plans left waiting in the queue end.
    [[nodiscard]] core::Result<void> drop_planned_invasions(PlayerId player, std::uint64_t tick, std::vector<GalacticEvent>& events);
    // Takes one request of the AI out of the queue: a failed result for a plan that still reads it, else the row goes.
    [[nodiscard]] core::Result<void> end_ai_invasion(std::uint64_t number, std::uint64_t tick, std::vector<GalacticEvent>& events);
    // The fleet of a raid that arrived and will not land after all: it stands in orbit as a fleet whose raid landing is refused at arrival,
    // its marker cleared. A conflict with what is in that orbit is carried to the next step without a pending battle.
    [[nodiscard]] core::Result<void> end_waiting_raid(FleetId, PlanetId, std::uint64_t tick, std::vector<GalacticEvent>& events);
    void carry_conflict(PlanetId, PlayerId invader);
    [[nodiscard]] core::Result<void> refresh_movement_access(const PartitionExecutor& executor);
    FactionTakenHandler faction_taken_handler;
    // The AI's ledger knows the bills of its own orders only, so none of a human's may reach it: as the last human leaves, an order still
    // being paid for is paid in full, or, when the account cannot cover the rest, cancelled with what was paid for it (WGEP-46).
    void settle_human_orders(PlayerId player, std::uint64_t tick, std::vector<GalacticEvent>& events);
    // A human controls a faction that began without one.
    [[nodiscard]] bool human_took_over(PlayerId player) const;
    // WGEP-16/46: what a positive addition to the player's account is multiplied by: the difficulty's factor of a computer player, one
    // while a human plays the faction it had. The setup keeps the authored factor.
    [[nodiscard]] math::Fixed credit_multiplier(PlayerId player) const;
    // A human seated on a faction that had none (WGS-P10): the faction gets the view and the discovery service every human has.
    void admit_observer(PlayerId player);
    void refresh_observers_for_load(std::uint64_t frame, std::uint32_t logical_fps);
    [[nodiscard]] std::optional<PlayerId> intelligence_source_owner(EntityId) const;
    void execute_observer(const GameCommand&, std::uint64_t, std::vector<GalacticEvent>&);
    [[nodiscard]] core::Result<void> service_discovery(const PartitionExecutor&, std::uint64_t, std::vector<GalacticEvent>&);
    std::set<std::size_t> active_producers;
    std::vector<PlayerId> instant_build_players; // #13445: ascending; empty in every clean game
    // RCC-101: makes the current front of both queues on each of the player's planets due. `standing` leaves a front that is due
    // already (it waits for room) as it is.
    void complete_production_fronts(PlayerId player, bool standing);
    std::uint64_t production_producers{}, production_entries{};
    void execute_production(const GameCommand&, std::uint64_t, std::vector<GalacticEvent>&);
    void execute_object_sale(const GameCommand&, std::uint64_t, std::vector<GalacticEvent>&);
    // Exact local admission inputs (offer_book.hpp): queue membership, local account/population/limits,
    // visible producers, fleet prerequisites, reductions and local corruption unlocks.
    // Queue countdowns and AI account payments do not affect these rows.
    using ProductionOfferInputs = ProductionOfferKey;
    // The reduction sources of the live income gather over the current planets: a pure function of the gather and of
    // the planets section, so it is kept until either generation moves (it was gathered and sorted on every tick).
    mutable std::optional<std::pair<std::uint64_t, std::uint64_t>> reduction_sources_key;
    mutable std::vector<ProductionReductionSource> reduction_sources_cache;
    [[nodiscard]] ProductionOfferInputs production_offer_inputs(
        std::span<const ObservedPlanet> observations, std::span<const Fleet> fleet_inputs,
        std::span<const Planet> planets, PlayerId) const;
    // The whole column from the live state: the independent recomputation hash verification compares every publication's
    // lazily evaluated rows with. Never a publication path.
    [[nodiscard]] std::vector<ObservedProductionOffer> observed_production_offers(const ProductionOfferInputs& inputs,
        std::span<const Fleet> fleet_inputs, const PartitionExecutor& executor, PlayerId) const;
    // The immutable offer-basis table of the income owner, copied once from the live gather (never changes in a session).
    mutable std::shared_ptr<const std::vector<IncomeSetup::OfferBasis>> shared_offer_basis;
    [[nodiscard]] core::Result<void> service_production(const PartitionExecutor&, std::uint64_t,
        std::vector<GalacticEvent>&, bool pending_conflict);
    std::map<PlayerId, std::size_t> owned_planet_counts;
    void refresh_credit_caps();
    // `only` restricts removal to one domain; `removed` receives the removed identities in stored order.
    void clear_control_structures(std::size_t planet_index, std::optional<ProductionDomain> only = {}, std::vector<EntityId>* removed = nullptr,
        const std::set<EntityId>* keep = nullptr);
    // WGS-93 / WGM-188: the ground base level follows the live ground special count (capped at 5) whenever a special joins or leaves.
    void refresh_ground_base_level(std::size_t planet_index);
    std::shared_ptr<const MovementSetup> movement_inputs; // shared by immutable snapshots
    std::optional<PlanetGraph> graph;
    std::size_t applied_outcomes{};
    std::optional<PoliticalControlSetup> control;
    void refresh_control_actor(const CensusObject&);
    void lose_control_actor(EntityId);
    std::uint64_t control_stealth_generation{}; // derived, never archived or hashed
    std::map<FleetId, core::Result<bool>> control_stealth_inputs;
    std::vector<PoliticalControlEffect> control_effects;
    ControlCallbacks control_handler;
    void record_capture(const ControlPlanet&, PoliticalControlEffect&);
    CreditNotificationHandler credit_notification_handler;
    NeutralizationHandler neutralization_handler;
    ScoringNoticeHandler scoring_notice_handler;
    [[nodiscard]] core::Result<void> apply_native_force(const NativeProductionRequest&, const NativeForcePlacement&, MovementSetup&);
    // WST-31 / RGC-91: the orbit links of an applied creation and, when it announces them, its constructions.
    [[nodiscard]] core::Result<void> announce_native_force(const NativeProductionRequest&, const NativeForcePlacement&, const MovementSetup&);
    NativeProductionHandler native_production_handler;
    NativeProductionOutcomeHandler native_production_outcome_handler;
    NativeActorChangesHandler native_actor_changes_handler;
    bool correcting_refused_intent{}; // the readmission scope's losses-only filter lets the correction through
    // During prepared replay, live-only ground abilities still publish their actor changes.
    const NativeActorChangesHandler* native_live_ability_actor_changes{};
    bool conflict_requests_enabled{};
    bool native_invasions_enabled{}; // runtime capability of the explicit-list campaign owner
    std::uint64_t next_native_invasion{1};
    EntityId native_rewound_next{}; // async AI: the counter value to restore while a lane-range readmission runs; never saved
    std::uint64_t native_rewound_invasion{}; // same temporary guard for a reserved invasion handle
    std::map<std::uint64_t, NativeInvasion> native_invasions;
    std::vector<std::uint64_t> native_invasion_queue;
    std::size_t native_invasion_transport_count{}; // derived bounded queue inventory
    [[nodiscard]] GalacticRejectReason validate_landing(PlayerId, FleetId, PlanetId, bool) const;
    // WST-42 ENABLE_INVASION: the story disabled invasion of this planet and the order is a human's own, on a planet of neither
    // that player nor an ally.
    [[nodiscard]] bool human_invasion_refused(const Seat* issuer, PlanetId) const;
    struct SelectedLandingMember { FleetId fleet; FleetMember member; };
    [[nodiscard]] GalacticRejectReason admit_selected_landing(PlayerId, PlanetId, std::span<const EntityId>, bool,
        std::vector<SelectedLandingMember>&) const;
    void execute_land_units(const GameCommand&, std::uint64_t, std::vector<GalacticEvent>&, bool);
    void execute_ground_layout(const GameCommand&, std::uint64_t, std::vector<GalacticEvent>&, bool);
    [[nodiscard]] core::Result<void> complete_undefended_invasion(NativeInvasion&, std::vector<GalacticEvent>&);
    [[nodiscard]] core::Result<void> replay_native_invasion(GalacticSession&, const NativeEffect&);
    NativeMovementListener native_movement_listener;
    NativeMovementListener native_owner_listener;
    FleetStoryHandler fleet_story_handler; // WST-31: announces orbit links and bounces, in a fixed order
    // WST-31: links waiting for the story, in commit order, and those a story reward keeps for itself by its sequence. The
    // constructions of a reward's units stand between them (WST-33).
    std::vector<StoryCreationNotice> orbit_links;
    std::map<std::uint64_t, std::vector<StoryCreationNotice>> reward_orbit_links;
    bool orbit_links_held{};
    std::uint64_t noted_story_notices{};
    [[nodiscard]] core::Result<void> deliver_orbit_links();
    using ContainerIndex = std::map<EntityId, std::vector<EntityId>>; // container -> immediate children
    [[nodiscard]] ContainerIndex container_index() const;
    // `contents`: an index of this commit to reuse, or null to build one.
    [[nodiscard]] FleetStoryNotice orbit_link(FleetStoryNotice::Kind, FleetId, PlanetId, bool stealth, const ContainerIndex* contents) const;
    // `movement`: the movement state of a commit that has not published it yet, or null for the session's.
    [[nodiscard]] bool orbit_link_stealth(FleetId, const MovementSetup* movement = nullptr) const;
    void note_orbit_link(FleetId, PlanetId, const MovementSetup* movement = nullptr); // a link with the fleet's members in it
    void note_empty_orbit_link(FleetId, PlanetId); // a new fleet: its members join it after the link
    // A creator's link: a ship's or squadron's fleet is empty then, a company's transport is already in (WGM-133/134).
    [[nodiscard]] bool links_before_its_members(const session_detail::FleetData&) const;
    void note_creation_link(FleetId, const MovementSetup* movement = nullptr);
    void note_created_fleets(std::span<const GalacticEvent> events); // the new fleets of one fleet or movement order
    LandingStoryHandler landing_story_handler; // WST-118: asked by every landing order before anything lands
    // WST-118: the landing notice for `members` of `fleet` (the transports among them, containers flattened) and the
    // handler's answer: true when the story took the landing over. Without a handler nothing is asked.
    // `ordered` names the transports the order lands (empty: every transport of `members`); the fleet is described whole.
    [[nodiscard]] core::Result<bool> story_landing(PlayerId owner, FleetId fleet, PlanetId planet, std::span<const FleetMember> members,
        std::span<const EntityId> ordered = {});
    ConstructStoryHandler construct_story_handler; // WST-33: completed builds, in a fixed order
    GalacticSession::CreditChanges credit_changes; // WST-33: take_credit_changes; at most one entry per player
    LossStoryHandler loss_story_handler;           // WST-34: battle losses, in ascending object id
    GalacticSession::ScriptKillHandler script_kill_handler; // WST-40: a hero's death by a script
    bool script_kill{};
    // WST-34 / WGP-104: who the last control battle return removed. It runs before the loss commit of the same return (WGM-57),
    // which no longer finds their records and still has to tell the story and the scoring (landed forces, companies, carried heroes).
    std::map<EntityId, CensusObject> return_losses;
    bool noting_return_losses{};
    AbilityStoryHandler ability_story_handler;     // WST-113: black-market and sabotage moments, in command order
    std::vector<NativeEffect> native_effects;
    std::vector<NativeEffect> native_replay;
    std::size_t native_replay_cursor{};
    // #13296: the runs of one author among native_effects, and among the staged replay, by the entries' sequences; see NativeAuthorRun.
    std::vector<NativeAuthorRun> native_authors, native_replay_authors;
    NativeAuthor native_author;                 // of what is appended now
    NativeAuthor script_service;                // the last one that published at the frontier below
    std::uint64_t script_service_frontier{};
    void note_native_author(std::uint64_t sequence, NativeAuthor by); // of the entry just appended
    void drop_native_authors(std::uint64_t from) noexcept;            // of the entries from this sequence on, which are taken back
    std::uint64_t native_sequence{1}, native_replay_end{};
    bool native_replaying{}, native_applying{};
    bool repeated_step{}; // the running step repeats a recording, its scripts and story included; false between steps
    std::uint64_t repeated_frontier{}, repeated_order{}; // WST-57: of a replay's scripts, see GalacticSession::repeated_order
    // #12995: of one frontier, see GalacticSession::repeated_rows and pass_repeated_entry.
    std::map<EntityId, std::vector<GalacticSession::RepeatedRow>> repeated_rows;
    std::set<std::uint64_t> repeated_passed;
    std::uint64_t repeated_rows_frontier{};
    using RepeatedRows = std::vector<std::pair<EntityId, GalacticSession::RepeatedRow>>;
    [[nodiscard]] const NativeEffect* repeated_effect() const noexcept; // the entry that a replay applies now
    void add_repeated_row(RepeatedRows&, EntityId, bool late) const;    // the object and the fleet of that identity as they stand
    [[nodiscard]] RepeatedRows repeated_rows_before(const NativeEffect&) const; // what the entry is about to change
    void keep_repeated_rows(std::uint64_t sequence, RepeatedRows);      // after the entry
    void open_repeated_frontier();
    // #13295: what one entry of that frontier changed in the published world, as it stood before; see GalacticSession::repeated_snapshot.
    // Rows by position; `whole` instead when the table grew or shrank.
    template<class Row> struct RowsBefore { std::vector<std::pair<std::size_t, Row>> rows; std::optional<std::vector<Row>> whole; };
    struct RepeatedChange {
        std::uint64_t sequence{};
        bool carried_before{};
        EntityId next_id{};         // the world's counters before the entry (#13298)
        std::size_t live_objects{};
        std::vector<std::pair<EntityId, std::optional<CensusObject>>> actors; // none: the entry created it
        std::vector<std::pair<FleetId, std::optional<Fleet>>> fleets;
        std::vector<std::pair<EntityId, std::optional<MovementContents>>> contents; // by container
        RowsBefore<Planet> planets;
        RowsBefore<GalacticPlayerEconomy> accounts;
        RowsBefore<PlanetProduction> production_planets;
        RowsBefore<ProductionPlayer> production_players;
        RowsBefore<NestedCreationRelation> creation_relations;
        RowsBefore<ControlPlanet> control_planets;
        RowsBefore<PlanetControl> control_state;
        RowsBefore<ControlRelation> control_relations;
        RowsBefore<ObserverRecord> observer_records;
        // #13531: where fleets and the AI may go.
        std::shared_ptr<const PlanetAccessState> planet_access; // the whole table, which each write replaces; none: the entry left it
        RowsBefore<MovementAccess> movement_access;
    };
    std::vector<RepeatedChange> repeated_changes; // ascending sequence
    void keep_repeated_change(RepeatedChange change, const GalacticSnapshot& before, const GalacticSnapshot& after);
    [[nodiscard]] std::shared_ptr<const GalacticSnapshot> snapshot_after(std::shared_ptr<const GalacticSnapshot> now, std::uint64_t last) const;
    std::uint64_t repeated_revision{}; // moves whenever repeated_snapshot can answer differently
    struct RepeatedView {
        std::mutex guard;
        std::uint64_t revision{};
        std::shared_ptr<const GalacticSnapshot> of, view; // the completed snapshot, and it as the service found it
    };
    mutable RepeatedView repeated_view;
    // Set while the ordered script commit replays a story lift or merge: the commit delivers the batch's actor changes once, at its end.
    bool hold_script_delivery{};
    std::map<NativeEffectKind, NativeEffectReplayer> native_replayers;
    ScriptTechnologyRule script_technology_rule; // #13477
    [[nodiscard]] core::Result<void> journal_native_receipt(GalacticSession&, NativeEffectKind,
        PlayerId, EntityId, EntityId, bool, const CommandPayload*, const NativeFleetReceipt&);

    ConflictTailHandler conflict_tail;
    bool conflict_tail_outer_timer{true};
    [[nodiscard]] std::vector<std::size_t> section_ids() const {
        const std::size_t base = production ? 9 : setup.movement ? 8 : (setup.fleet_control ? 7 : (graph ? 6 : 5));
        std::vector<std::size_t> ids;
        for (std::size_t id = 0; id < base; ++id) ids.push_back(id);
        if (control) ids.push_back(9);
        if (setup.census) ids.push_back(11);
        if (applied_outcomes) ids.push_back(12);
        if (observer) ids.push_back(static_cast<std::size_t>(StateSection::observer));
        if (income) ids.push_back(15);
        if (victory) ids.push_back(16);
        if (economy_corruption) ids.push_back(17);
        if (next_native_invasion != 1) ids.push_back(18);
        if (planet_access) ids.push_back(19);
        if (ability_host) ids.push_back(20);
        if (!score_ledger.empty()) ids.push_back(static_cast<std::size_t>(StateSection::campaign_scoring));
        ids.push_back(static_cast<std::size_t>(StateSection::history));
        return ids;
    }
    [[nodiscard]] std::size_t section_count() const { return section_ids().size(); }
    entt::registry registry;
    // Ascending stable ID -> private handle, per object kind.
    std::map<EntityId, entt::entity> planets;
    std::map<EntityId, entt::entity> routes;
    // Derived, never encoded: routes by incident planet in route-ID order. Routes are only inserted while the
    // session is built or restored, and the restore path drops this.
    mutable std::shared_ptr<const std::map<PlanetId, std::vector<Route>>> incident_route_cache;
    [[nodiscard]] const std::map<PlanetId, std::vector<Route>>& incident_route_rows() const;
    std::map<EntityId, entt::entity> fleets;
    std::map<EntityId, DetachedUnit> detached_units;
    std::size_t live_object_count{};

    std::uint64_t completed_tick{};
    EntityId next_id{1};
    // The clock; clock.session_tick mirrors completed_tick in every published copy.
    GalacticClock clock;
    GalacticSession::TimelineService timeline_service;
    GalacticSession::PreModeService pre_mode_service;
    // Terminal liveness only: partition joins publish the staged data. Keep
    // every existing boolean use relaxed without making caller error paths
    // perform shared non-atomic writes during independent player decisions.
    struct FailureFlag {
        std::atomic<bool> value{};
        operator bool() const noexcept { return value.load(std::memory_order_relaxed); }
        FailureFlag& operator=(bool value_to_store) noexcept { value.store(value_to_store, std::memory_order_relaxed); return *this; }
    } failed;
    // The first reported cause of `failed`, for the step's message only: never state, hashed or saved.
    std::mutex failure_mutex;
    std::optional<core::Diagnostic> failure_cause;
    void stop(const core::Diagnostic& cause) {
        {
            const std::lock_guard lock(failure_mutex);
            if (!failure_cause) failure_cause = cause;
        }
        failed = true;
    }
    void stop(const char* cause) { stop(detail::diagnostic(diagnostic_codes::resource_limit, cause)); }
    bool prebattle_autosave_window{}; // WGS-99/142: owner-derived per step, never saved
    bool launch_leg{}; // a native surface launch is running its fleet-admission leg: policy kind surface_deploy
    bool system_hold{}; // WGM-07: derived from campaign conflict/summary ownership; native journals retain the effective gate

    // The seat table as state: whether each seat is active (ascending seat ID).
    std::vector<Seat> seats;
    std::optional<SeatControlState> seat_control;

    std::map<CommandOrderKey, GameCommand> pending;
    std::map<SeatId, std::pair<std::uint64_t, std::uint64_t>> last_submitted;
    std::vector<GameCommand> executed;
    // #4058: history before the last save/load boundary is dropped from memory; the counts keep the
    // command-limit arithmetic and the absolute native sequence (native_sequence == native_dropped + journal + 1) unchanged.
    std::uint64_t executed_dropped{}, native_dropped{};
    // The command-journal entries this session takes: galactic_max_commands unless a host lowered it.
    std::size_t live_object_bound{galactic_max_objects};
    std::uint64_t journal_bound{galactic_max_commands};
    std::uint64_t journal_reserved{}; // entries kept for the story's ordered commit; zero between steps

    std::shared_ptr<StateHasher> hasher;
    // Each section's digest as of its last change, and whether a commit changed it since.
    std::array<StateHash, state_section_count> digests;
    std::array<bool, state_section_count> dirty{};
    // #8432: sections whose change a skipped tick (StateHashPolicy::on_demand) took out of dirty (dirty also drives the
    // publication generations and the population refresh, so the hash keeps its own pending set). A hash encodes
    // dirty or pending sections and clears both.
    std::array<bool, state_section_count> hash_pending{};
    StateHashPolicy hash_policy{StateHashPolicy::always};
    StateHash cached_hash;
    bool cached_hash_present{};
    bool verify_cached_hash{}; // test runtime option, never authoritative state
    [[nodiscard]] StateHash refresh_hash(GalacticTick::Work* work = nullptr);
    // A tick that skips its hash: counts the dirty flags for publication as refresh_hash does, then parks them in hash_pending.
    void defer_hash();
    void verify_hash() const;
    // The published snapshot; inside a batch a republication only marks it stale and the next read rebuilds it (#6933).
    SnapshotSlot snapshot;
    unsigned snapshot_batch_depth{}; // nested batches: the slot settles when the outermost one ends
    std::vector<GalacticEvent> snapshot_pending_events;
    // Diagnostic ownership flag, never a simulation input or archive field.
    std::atomic<bool> native_barrier_active{};
    std::atomic<bool>* native_output_published{}; // borrowed from the phase token, never archived
    std::uint64_t native_post_publication_faults{}; // diagnostic only
    // Only the ordered replay of a fully prepared AI barrier may substitute
    // logical publications. Callbacks already consumed their staged views.
    std::shared_ptr<const GalacticSnapshot> native_commit_publication;
    mutable std::uint64_t native_commit_publications{};
    mutable std::shared_ptr<const EconomyInputGeneration> economy_input_generation =
        std::make_shared<const EconomyInputGeneration>();
    mutable std::shared_ptr<const EconomyInputGeneration> published_economy_input_generation;
    struct ViewPublicationCache {
        std::shared_ptr<const HistorySnapshot> history;
        std::array<std::uint64_t, 2> history_key{std::numeric_limits<std::uint64_t>::max(), 0};
        std::uint64_t observer_projection_generation{};
        // The offer rows of this view: the book of the newest publication whose inputs changed, the key it was built for,
        // and the per-producer rows every publication of the view shares.
        std::shared_ptr<const ProductionOfferBook> published_offer_book;
        std::shared_ptr<const ProductionOfferKey> published_offer_key;
        std::shared_ptr<OfferRowCache> offer_row_cache = std::make_shared<OfferRowCache>();
        std::shared_ptr<const std::vector<ObservedPlanet>> observer_projection;
        std::shared_ptr<const std::vector<ObservedBlackMarketMenu>> published_black_market_menus;
        std::shared_ptr<const std::vector<AbilityResult>> published_ability_results;
        std::shared_ptr<const std::vector<AbilityActorState>> published_ability_services;
        std::shared_ptr<const std::vector<LiveCorruptionTransition>> published_corruption_transitions;
        std::array<std::uint64_t, 3> corruption_publication_key{};
        std::shared_ptr<const CorruptionMenu> published_corruption_menu;
        std::shared_ptr<const std::vector<CorruptionMenu>> published_corruption_information;
        std::shared_ptr<const HeroActionMenus> published_hero_action_menus;
        std::array<std::uint64_t, 5> black_market_publication_key{};
    };
    // Session-owner-only, like published_sections above. Live publication builds
    // seat frames serially after workers return; UI frame(seat) only copies them.
    mutable std::map<PlayerId, ViewPublicationCache> view_publications;
    void refresh_economy_input_generation() const;

    void insert(const Planet& planet);
    void insert(const Route& route);
    enum class FleetSource { created, stored };
    void insert(const Fleet& fleet, FleetSource source = FleetSource::created);
    // Rebuilds the registry from the current state, in reverse ID order when `reverse`.
    void rebuild(bool reverse);

    [[nodiscard]] std::vector<Planet> sorted_planets() const;
    [[nodiscard]] std::vector<Route> sorted_routes() const;
    [[nodiscard]] std::vector<Fleet> sorted_fleets() const;
    [[nodiscard]] FleetControlSetup fleet_control_state() const;
    [[nodiscard]] core::Result<void> service_tick_control(GalacticSession& session, const PartitionExecutor& executor,
        const std::uint64_t executing, std::vector<GalacticEvent>& events, GalacticTick& tick);
    [[nodiscard]] core::Result<void> service_tick_objects(GalacticSession& session, const PartitionExecutor& executor,
        const std::uint64_t executing, std::vector<GalacticEvent>& events, GalacticTick& tick,
        const bool pending_local_conflict);
    [[nodiscard]] core::Result<void> service_tick_fiscal(const PartitionExecutor& executor, const std::uint64_t executing,
        std::vector<GalacticEvent>& events, GalacticTick& tick, const std::uint32_t duration);
    [[nodiscard]] core::Result<void> service_tick_clock(const PartitionExecutor& executor, const std::uint64_t executing,
        std::vector<GalacticEvent>& events, GalacticTick& tick, const bool frame_admitted,
        const bool step_timer);
    [[nodiscard]] core::Result<void> commit_tick_commands(const PartitionExecutor& executor, const std::uint64_t executing,
        std::vector<GalacticEvent>& events, const bool pending_local_conflict);

    void execute_fleet(const GameCommand& command, std::uint64_t tick, std::vector<GalacticEvent>& events,
        bool pending_local_conflict, bool production_placement = false,
        session_detail::PausedKind kind = session_detail::PausedKind::fleet_management);
    [[nodiscard]] core::Result<void> service_control(const PartitionExecutor& executor,
        std::uint64_t tick, std::vector<GalacticEvent>& events, GalacticTick::Work& work);
    [[nodiscard]] core::Result<void> initialize_control();
    void update_production_control(std::size_t index, std::uint64_t tick,
        std::vector<GalacticEvent>& events, bool stop);
    void execute_landing(const GameCommand& command, std::uint64_t tick, std::vector<GalacticEvent>& events,
        bool pending_local_conflict);
    void execute_movement(const GameCommand& command, std::uint64_t tick, std::vector<GalacticEvent>& events,
        bool pending_local_conflict, std::optional<PlayerId> returning_player = {}, bool single_hop_raid = false);
    // WGM-13/WGA-227 (#2880): the one surface-to-orbit launch owner. The native launch and the seat
    // command both gate their units here, hold the temporary detached link while `admit` runs the
    // ordinary fleet admission, and only then remove the surface link. `admission_ran` tells the
    // caller whether `admit` was reached (a gate refusal publishes and journals nothing).
    // `blockade_gate` is the AI's blockaded-source refusal (WGA-227/313); the seat command has none (WGM-216).
    using LaunchAdmission = std::function<core::Result<NativeFleetReceipt>(const CommandPayload&)>;
    [[nodiscard]] core::Result<NativeFleetReceipt> launch_surface_units(PlayerId player,
        std::span<const EntityId> units, FleetId target, std::uint8_t slot, bool blockade_gate, const LaunchAdmission& admit,
        bool& admission_ran);
    // `orbit_test`: a new fleet runs the arrival orbit test (WGM-216); the combined launch runs its own (WGM-199).
    void execute_launch(const GameCommand& command, std::uint64_t tick, std::vector<GalacticEvent>& events,
        bool pending_local_conflict, bool orbit_test);
    void execute_launch_fleet(const GameCommand& command, std::uint64_t tick, std::vector<GalacticEvent>& events,
        bool pending_local_conflict, bool land_on_arrival = false);
    MovementAccessProvider movement_access_provider;
    std::uint64_t movement_access_generation{std::numeric_limits<std::uint64_t>::max()};
    [[nodiscard]] core::Result<void> service_movement(std::span<const session_detail::GatheredObject> gathered,
        const PartitionExecutor& executor, std::uint64_t tick, std::vector<GalacticEvent>& events);
    void link_movement_orbit(FleetId, PlanetId, std::uint64_t, std::vector<GalacticEvent>&);
    void gather_movement_orbit(FleetId, PlanetId, std::uint64_t, std::vector<GalacticEvent>&);
    // `announce` is off where the recheck stands for a link that has already been told (a surface launch's new fleet).
    [[nodiscard]] core::Result<void> recheck_movement_orbit(EntityId, std::uint64_t, std::vector<GalacticEvent>&, bool announce = true);
    [[nodiscard]] std::vector<std::pair<EntityId, session_detail::ObjectKind>> sorted_objects() const;
    [[nodiscard]] session_detail::GatheredObject gather(EntityId id, session_detail::ObjectKind kind) const;

    [[nodiscard]] const Seat* seat(SeatId id) const noexcept;
    // #7869: why a SeatAdmit for the new seat `id` cannot be applied, or nothing. Pure over the seat table, the
    // seat-control state and the setup's players, so every peer reaches the same verdict.
    [[nodiscard]] std::optional<std::string> seat_admission_problem(SeatId id, const SeatAdmit& admit) const;
    // Executes one command in the serial commit, appending its events.
    void execute(const GameCommand& command, std::uint64_t tick, std::vector<GalacticEvent>& events,
        bool pending_local_conflict = false);

    // `shared_fleets` (optional) is the caller's sorted_fleets(), so the three sections that read the fleet rows share one copy.
    // Appends to an empty caller buffer (the exchange encode reuses its buffers across exchanges).
    void encode_section_into(StateSection section, std::vector<std::uint8_t>& bytes,
        const std::vector<Fleet>* shared_fleets = nullptr, bool offer_cache = false) const;
    // One reusable output buffer per section id for the exchange encode: capacity survives between exchanges, so the
    // multi-megabyte sections are not re-allocated and page-faulted every 30 ticks. Slot i is written only by the task
    // that encodes section i, and read by the serial concatenation after the phase.
    mutable std::vector<std::vector<std::uint8_t>> exchange_scratch;
    // `offer_cache` (exchange encode only) takes the production offer tables from production_offer_rows.
    [[nodiscard]] std::vector<std::uint8_t> encode_section(StateSection section, const std::vector<Fleet>* shared_fleets = nullptr,
        bool offer_cache = false) const;
    [[nodiscard]] std::vector<std::uint8_t> encode_hash_section(StateSection section, bool reuse = true) const;
    // Owner-thread publication only: const authoritative reads may rebuild the
    // mutable derived projection cache. Never call from partition workers.
    [[nodiscard]] std::shared_ptr<const GalacticSnapshot> publish_native_snapshot(std::vector<GalacticEvent> events) const;
    [[nodiscard]] std::shared_ptr<const GalacticSnapshot> make_snapshot(std::vector<GalacticEvent> events,
        const PartitionExecutor* executor = nullptr, ObserverViewContext view = {}, bool presentation = true) const;
    // `presentation` false (#8524): an intermediate publication of the step, whose successor is built before anything
    // presents it, keeps the previous production offers and builds no income forecast; every sim-facing section is built.
    // Republish the snapshot: immediately, or inside a batch (no partition executor, no player view) only mark the slot
    // stale so a run of writes costs one rebuild. `refresh_snapshot` republishes with the events the snapshot carries now.
    void publish_snapshot(std::vector<GalacticEvent> events, const PartitionExecutor* executor = nullptr, ObserverViewContext view = {});
    void refresh_snapshot();
    [[nodiscard]] std::vector<GalacticEvent> current_snapshot_events() const;
    void rebuild_pending_snapshot();
    void begin_snapshot_batch() noexcept { ++snapshot_batch_depth; }
    void end_snapshot_batch();
    unsigned tick_scope_depth{}; // nested tick scopes: publications inside leave out the presented columns
    mutable bool published_lean{}; // the last session publication left them out
    void begin_tick_scope() noexcept { ++tick_scope_depth; }
    void end_tick_scope(const PartitionExecutor* executor);
};

} // namespace eawr::sim::galactic
