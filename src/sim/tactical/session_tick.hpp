#pragma once

#include "session_impl.hpp"
#include "eawr/sim/tactical/formation.hpp"

#include <array>
#include <set>
#include <span>

namespace eawr::sim::tactical {

// Cross-phase scratch is grouped by its producer. Values are constructed at
// their original declaration sites; journal lifetime extends through tick exit.
namespace session_detail {

class CombatPhases;

class Tick final {
    friend class CombatPhases;
    using Impl = TacticalSession::Impl;
public:
    Tick(TacticalSession& session, Impl* impl, const PartitionExecutor& executor, const DebugUse& prior);
    ~Tick();
    Tick(const Tick&) = delete;
    Tick& operator=(const Tick&) = delete;
    core::Result<TacticalTick> run();
    // MV-41: accepted replacement orders share arrival-turn cancellation, including abilities.
    static void replace_order(LiveUnit& live, const CommandPayload& payload, std::uint64_t tick);
    core::Result<void> land_combat(std::vector<LiveUnit>& live,
        const std::vector<std::pair<EntityId, math::Vec3>>& starts,
        const std::vector<LandObjectCommand>& object_commands, std::vector<EntityId>& unloaded,
        std::vector<Event>& events, std::vector<CombatEvent>& combat_events, std::span<const EntityId> flares);
    // LC-91: one V-19 flash per weapon_fired event, from the combat view of this tick (session_land_combat.cpp).
    core::Result<void> land_fire_flashes(const SensorField& sensing, const std::vector<CombatEvent>& combat_events,
        std::vector<FogFlash>& flashes) const;
    core::Result<void> land_victory_census(const std::vector<LiveUnit>& live);
    void land_track_owner_changes(); // after the census: the ability transfers of this tick, for the old owners' tests
    // G-04/G-09: the late pad commit has narrower authority than combat.
    struct LandPadRemovals {
        std::vector<EntityId> roots; // ascending static ids
        std::set<EntityId> sold_children;
    };
    // `aloft`: the entrants, ascending, whose hovering host was off the ground when this tick's deaths were decided.
    core::Result<void> land_garrison_deaths(std::vector<LiveUnit>& live, std::vector<EntityId>& unloaded,
        std::span<const EntityId> aloft, const LandPadRemovals* removals = nullptr);
    void land_stage_quit(PlayerQuit quit, const Player& enemy);
    void land_commit_victory(std::vector<Event>& events);
    void judge_lost_structures(const std::vector<LiveUnit>& live); // PU-06
    // LC-54..57: the shared economy and pad services on the land step (session_land_economy.cpp).
    core::Result<void> land_economy(std::vector<LiveUnit>& live, const std::vector<PlayerCommand>& economy_commands,
        std::vector<EntityId>& unloaded, std::vector<Event>& events, std::vector<core::Diagnostic>& diagnostics);
    core::Result<void> land_upgrade_bonuses();
    // LC-52/53: the shared capture service over the land objects with a capture profile (session_land_reinforce.cpp).
    core::Result<void> land_capture(std::vector<LiveUnit>& survivors, std::vector<Event>& events);
    // LC-104..LC-107 (G-11..G-13): the free garrison's depletion check and refill timer in land (session_land_free_garrison.cpp).
    core::Result<void> land_free_garrisons(const std::vector<LiveUnit>& live);
    // LC-51: finalize the companies whose landing has run its course.
    core::Result<void> land_reinforcements(std::vector<LiveUnit>& live, std::vector<Event>& events,
        std::vector<core::Diagnostic>& diagnostics);
    // WGT-104..107 (legacy #3231): the indigenous spawner visits; `place` is the reinforcement handler's company placement.
    template <class Place> core::Result<void> indigenous_spawners(std::vector<LiveUnit>& live, const Place& place);
    // WCC-54: the land step returns the deliveries its damage phases recorded.
    [[nodiscard]] std::vector<DamageChange> take_damage_changes() noexcept { return std::move(damage_changes_); }
    [[nodiscard]] std::vector<LandNotice> take_land_notices() noexcept { return std::move(land_notices_); }


private:
    std::optional<BattleControllerPolicy> controller_rollback_;
    struct DifficultyRollback {
        std::vector<DifficultyScale> scales;
        std::vector<Impl::OwnerProfiles> profiles;
        std::vector<EconomyPlayer> accounts;
        std::map<PlayerId, ScriptStoryPayload> switches;
    };
    std::optional<DifficultyRollback> difficulty_rollback_;
    bool controller_committed_{};
    void record_damage_change(const LiveUnit& target, math::Fixed before,
        EntityId source = invalid_entity_id, const UnitStage* staged = nullptr);
    // WTA-31/DT-01: a delivery that was not cancelled, from a source still in the battle.
    void report_sourced_damage(const LiveUnit& victim, math::Fixed hull_before, math::Fixed shields_before,
        const LiveUnit* source);
    // DT-01: the hull plus shield the victim lost to one hit (at least zero), and whether the source's type is a
    // valid target collidable by living projectiles.
    [[nodiscard]] std::pair<math::Fixed, bool> threat_of_hit(const LiveUnit& victim, math::Fixed hull_before,
        math::Fixed shields_before, const LiveUnit* source) const;
    void remember_damage(LiveUnit& unit, math::Fixed hull_before, math::Fixed shields_before, EntityId source) const;
    // POF-03: a delivered hit ends the victim's opportunity-fire mark when it was aimed at the victim, and the shooter's.
    void end_opportunity_marks(LiveUnit& victim, bool aimed, EntityId shooter, UnitStage& staged);
    std::vector<DamageChange> damage_changes_; // ordered commits only, not partition jobs
    std::vector<LandNotice> land_notices_;     // ordered commits only (BA-L-04)
    // BA-L-04: called when a hold starts and after each of its services.
    void note_domination_mark();
    // WIS-01..03: units whose event-styled income stream an event this tick may start, in event order; the flag
    // says the event carries a target object (a damage-source object), which the stream's handler refuses.
    struct IncomeTrigger {
        EntityId id{};
        IncomeEventStyle style{IncomeEventStyle::none};
        bool has_target_object{};
    };
    std::vector<IncomeTrigger> income_triggers_;
    void start_event_streams(std::vector<std::pair<EntityId, PlayerId>>& earners);
    // FL-18: accepted activations feed the existing partitioned hangar/birth commit this tick.
    std::map<EntityId, std::uint64_t> deploy_squad_requests_;
    core::Result<RejectReason> deploy_squad(LiveUnit&, const AbilityPayload&, std::uint64_t tick);
    core::Result<void> gather();
    core::Result<void> prepare_craft();
    core::Result<void> prepare_chase_pairs(std::vector<CraftView>& craft_views, std::map<EntityId, EntityId>& craft_squadron,
        std::map<EntityId, SquadronFrame>& squadron_frames, detail::MapStage<SquadronState>& minds,
        auto& team_of, auto& hostile_units);
    core::Result<void> prepare_dogfight_cells(std::map<EntityId, SquadronFrame>& squadron_frames,
        detail::MapStage<SquadronState>& minds, std::vector<LiveUnit>& moving,
        const SquadronTable& squadron_table, auto& hostile_units, auto& squadron_of,
        auto& resolve_attack_point, auto& target_soft_radius, auto& search_cell);
    core::Result<void> prepare_attack_attachments(std::map<EntityId, SquadronFrame>& squadron_frames, std::vector<LiveUnit>& moving,
        auto& resolve_attack_point);
    core::Result<void> prepare_formation_lanes(std::vector<LiveUnit>& moving, std::map<EntityId, SquadronFrame>& squadron_frames,
        const SquadronTable& squadron_table);
    core::Result<void> prepare_squadron_frames(detail::MapStage<SquadronState>& minds,
        std::map<EntityId, SquadronFrame>& squadron_frames, std::map<EntityId, EntityId>& craft_squadron,
        const SquadronTable& squadron_table, std::vector<LiveUnit>& moving, const math::Fixed& idle_reach);
    core::Result<void> movement();
    core::Result<void> open_staging();
    core::Result<void> commit_moves();
    core::Result<void> nebulas();
    core::Result<void> prepare_targets();
    core::Result<void> hull_service();
    core::Result<void> targets();
    // Scalar weapon-target overrides saved at each craft's commit turn (FS-42/FD-69)
    // without copying CombatState::weapons.
    using WeaponTargetInput = SessionStoreRegistry::TargetsScratch::WeaponTargetInput;
    core::Result<void> commit_weapon_targets(std::vector<LiveUnit>& moving,
        std::vector<std::optional<detail::CombatStep>>& combat_steps,
        const std::vector<WeaponTargetInput>& weapon_inputs);
    using SquadronSlot = SessionStoreRegistry::TargetsScratch::SquadronSlot;
    core::Result<void> prepare_weapon_targets(std::vector<LiveUnit>& moving,
        const std::map<EntityId, ArrivalState>& arrivals, const std::map<EntityId, EntityId>& craft_squadron,
        std::span<const SquadronSlot> squadron_slots, std::span<const std::uint32_t> unit_squadron_slot,
        const std::vector<WeaponTargetInput>& weapon_inputs, const std::vector<bool>& weapon_idle,
        std::map<EntityId, std::pair<std::size_t, EntityId>>& acquired, detail::MapStage<SquadronState>& minds,
        const detail::CombatWorld& view, std::vector<std::optional<detail::CombatStep>>& combat_steps,
        std::vector<std::optional<core::Diagnostic>>& combat_errors);
    // What a squadron's craft search with: the team's part, read once when the searches fall due.
    using TeamSearch = SessionStoreRegistry::TargetsScratch::TeamSearch;
    using MemberSearch = SessionStoreRegistry::TargetsScratch::MemberSearch;
    [[nodiscard]] TeamSearch team_search(EntityId id, const SquadronFrame& frame, const SquadronState& state,
        const std::vector<LiveUnit>& moving, const detail::CombatWorld& view,
        std::span<const DurabilityState* const> records) const;
    static void search_member_target(const detail::CombatWorld& view, const detail::CombatUnit& craft,
        const CombatState& own, MemberSearch& search);
    core::Result<void> refresh_target_inputs(std::vector<LiveUnit>& moving,
        const std::map<EntityId, EntityId>& craft_squadron);
    core::Result<void> retry_buzz_targets(std::vector<LiveUnit>& moving, detail::MapStage<SquadronState>& minds,
        std::map<EntityId, SquadronFrame>& squadron_frames, const std::map<EntityId, ArrivalState>& arrivals);
    core::Result<void> lucky_shots();
    core::Result<void> ion_team();
    core::Result<void> orders();
    core::Result<void> projectile_inputs();
    core::Result<void> launch_shots();
    core::Result<void> abilities_tracking();
    core::Result<void> object_turn_seam();
    core::Result<RejectReason> apply_object_turn_use(const ObjectTurnUse& use, std::vector<EntityId>& replans);
    void commit_object_turn();
    core::Result<void> object_turn_debits();
    core::Result<void> impacts();
    core::Result<void> commit_projectile_flight(std::size_t& flight_index,
        std::vector<std::optional<detail::ProjectileStep>>& flights, UnitStage& staged,
        std::vector<Projectile>& projectiles, std::vector<CombatEvent>& combat_events, auto& deliver_blast,
        const std::map<EntityId, ArrivalState>& arrivals, const std::map<EntityId, math::Fixed>& craft_defense,
        const DamageRules* const& damage_rules, std::vector<Projectile>& launched, auto& deliver_redirected,
        auto& queue_damage, std::vector<Event>& events, std::vector<UnitState>& killed);
    // True means this flight was deflected; the caller skips its remaining impact work.
    core::Result<bool> redirect_projectile_impact(const UnitStage::iterator& source, UnitStage& staged,
        const UnitStage::iterator& target, const Projectile& projectile,
        std::optional<detail::ProjectileStep>& flight, std::vector<Projectile>& launched,
        std::vector<CombatEvent>& combat_events, std::uint32_t& hardpoint, auto& deliver_blast,
        std::size_t& flight_index, const Hit& hit);
    core::Result<void> apply_direct_impact(const UnitStage::iterator& target,
        const DamageRules* const& damage_rules, const DurabilityProfile& profile, const Projectile& projectile,
        Hit& hit, std::uint32_t& hardpoint, std::optional<detail::ProjectileStep>& flight,
        std::vector<CombatEvent>& combat_events, std::vector<Event>& events, std::vector<UnitState>& killed,
        UnitStage& staged, auto& deliver_blast, std::size_t& flight_index);
    core::Result<void> deliver_blast_impact(const std::size_t& index,
        const std::vector<std::optional<detail::BlastStep>>& blasts,
        std::vector<std::optional<detail::BlastStep>>& blasts_without_source, UnitStage& staged,
        std::vector<std::optional<detail::ProjectileStep>>& flights, auto& deliver_area, auto& queue_damage);
    // WAD-27: the hardpoint route of one delivery of a random-hardpoint projectile (one draw from the projectile's stream).
    [[nodiscard]] std::uint32_t random_delivery_route(const Projectile& source, const LiveUnit& target, std::uint32_t current);
    void queue_delayed_impact(const Projectile& source, const detail::BlastRecipient& recipient,
        UnitStage& staged, std::vector<Impl::PendingBlastDamage>& pending_blast_damage);
    core::Result<void> deliver_area_impact(const Projectile& projectile, const detail::BlastRecipient& recipient,
        UnitStage& staged, const std::map<EntityId, ArrivalState>& arrivals,
        const std::map<EntityId, math::Fixed>& craft_defense, const DamageRules* const& damage_rules,
        auto& deliver_redirected, std::vector<Event>& events, std::vector<UnitState>& killed);
    core::Result<void> deliver_redirected_impact(const EntityId& id, Hit& hit, const PlayerId& killer,
        const EntityId& attacker, UnitStage& staged, const std::map<EntityId, ArrivalState>& arrivals,
        const std::map<EntityId, math::Fixed>& craft_defense, const DamageRules* const& damage_rules,
        std::vector<Event>& events, std::vector<UnitState>& killed);
    core::Result<void> late_impacts();
    // WSH-09, WLAB-73: the negative automatic Heal_Amount pass, shared by the space late impacts and land combat.
    core::Result<void> passive_damage();
    core::Result<void> retaliation();
    void notify_retaliation(const LiveUnit& unit, EntityId attacker, math::Fixed amount);
    std::vector<std::pair<EntityId, EntityId>> retaliation_notifications_; // tick scratch, delivery order
    core::Result<void> service_buzz_droids(UnitStage& staged, std::vector<Event>& events,
        std::vector<UnitState>& killed, const DamageRules* damage_rules);
    core::Result<void> service_self_destruct(UnitStage& staged, std::vector<Event>& events,
        std::vector<UnitState>& killed, std::vector<Projectile>& projectiles, std::uint64_t& next_projectile);
    struct CommandOrders;
    struct CommandHandlers;
    struct PlanLanes;
    FleetPassBudget passing_budget;
    core::Result<void> land_object_commands(const std::vector<LandObjectCommand>& object_commands);
    void land_converted_attrition();
    // WLEN-57: these grants live only until the reinforcement phase of this tick.
    struct LandReward {
        PlayerId owner;
        TypeId company;
        math::Vec3 position;
    };
    std::vector<LandReward> land_rewards_;
    core::Result<void> commands();
    core::Result<void> request_survivor_defaults(std::span<const EntityId> created);
    core::Result<void> service_retreat_flight(UnitStage&, std::vector<Event>&, std::vector<UnitState>&);
    core::Result<void> retreat_service();
    core::Result<void> special_weapons();
    core::Result<void> tsw_service();
    core::Result<TswAction> tsw_step_sequence(EntityId id, PlayerId owner, TswState& state, const TswProfile& numbers);
    core::Result<void> tsw_release_hold();
    // TSW-09: the two victory tests the hold can defer; the destruction hook runs them at once, or records them
    // while a hold is above zero and tsw_release_hold re-runs them in order.
    void tsw_defer_victory(const TswDeferredVictory& test);
    // WST-45, WGS-18/32/130: the story battle's waits hold the victory tests like the TSW hold; a story wait takes them first.
    // True when the test was held, by either.
    bool hold_victory_test(const TswDeferredVictory& test);
    void run_victory_test(const TswDeferredVictory& test);
    void story_command(const ScriptStoryPayload& story);
    void stance_command(const ScriptStancePayload& stance);
    void apply_story_teams(std::vector<SnapshotPlayer>& players) const;
    // TL-24: a player's team now, a story battle's stance change over its battle-start team; the victory tests read these.
    [[nodiscard]] TeamId current_team(PlayerId player) const;
    // The battle's players with their current teams: the battle-start list itself while the story changed none.
    [[nodiscard]] std::span<const Player> current_players(std::vector<Player>& scratch) const;
    void victory_unit_test(PlayerId owner, EntityId unit);
    void victory_leader_test(PlayerId owner, EntityId unit, TswDeferredKind kind);
    void victory_obliteration_test(PlayerId winner);
    core::Result<void> tsw_command(const PlayerCommand& command, const TacticalSuperweaponPayload& payload, PlayerId issuer);
    core::Result<void> systems();
    void service_asteroid_contact(LiveUnit& unit, std::size_t& index, const std::size_t& partition,
        const std::map<EntityId, ArrivalState>& arrivals, const DamageRules* const& damage_rules,
        std::vector<std::uint64_t>& asteroid_queries, AsteroidScratch& asteroid_scratch,
        SpaceIndex& field_index, math::Fixed& field_reach, std::vector<AsteroidFieldInput>& fields,
        std::vector<std::uint64_t>& asteroid_candidates, std::vector<std::optional<core::Diagnostic>>& errors);
    void service_systems_partition(const std::size_t& partition, std::vector<LiveUnit>& inputs,
        std::vector<std::uint8_t>& proxy_live, std::vector<ServiceOutcome>& serviced,
        std::vector<CaptureJob>& capture_jobs, std::vector<CombatBonuses>& transfer_categories,
        std::map<EntityId, TypeId>& transfer_containers,
        const std::map<EntityId, ConstructionState>& construction, const DamageRules* const& damage_rules,
        std::vector<std::optional<core::Diagnostic>>& errors, const std::map<EntityId, ArrivalState>& arrivals,
        std::vector<std::uint64_t>& asteroid_queries, AsteroidScratch& asteroid_scratch,
        SpaceIndex& field_index, math::Fixed& field_reach, std::vector<AsteroidFieldInput>& fields,
        std::vector<std::uint64_t>& asteroid_candidates,
        std::array<std::vector<std::size_t>, tick_partition_count>& repair_units,
        std::vector<TacticalInstance>& instances, const detail::MapStage<CraftState>& craft_states,
        const detail::MapStage<SquadronState>& squadron_states);
    core::Result<void> service_hardpoint_repairs(std::vector<LiveUnit>& inputs, std::vector<ServiceOutcome>& serviced,
        std::array<std::vector<std::size_t>, tick_partition_count>& repair_units,
        std::vector<TacticalInstance>& instances, std::vector<std::optional<core::Diagnostic>>& errors);
    core::Result<void> commit_environmental_hits(std::vector<LiveUnit>& inputs, std::vector<ServiceOutcome>& serviced,
        const DamageRules* const& damage_rules, std::vector<std::vector<AsteroidImpact>>& asteroid_impacts,
        AsteroidScratch& asteroid_scratch, std::vector<TacticalInstance>& instances);
    core::Result<void> prepare_capture_jobs(std::vector<CaptureJob>& capture_jobs, std::vector<CaptureCandidate>& capture_inputs,
        std::map<EntityId, PadState>& pads, std::vector<LiveUnit>& inputs,
        const std::map<EntityId, ArrivalState>& arrivals, const core::Result<detail::CombatWorld>& world);
    core::Result<void> prepare_asteroid_fields(std::vector<LiveUnit>& inputs, const DamageRules* const& damage_rules,
        const std::map<EntityId, ArrivalState>& arrivals,
        std::vector<std::optional<AsteroidFieldInput>>& field_slots, AsteroidScratch& asteroid_scratch,
        std::vector<AsteroidFieldInput>& fields, math::Fixed& field_reach, SpaceIndex& field_index,
        std::vector<std::vector<AsteroidImpact>>& asteroid_impacts);
    core::Result<void> commit_survivors();
    core::Result<void> pad_lifecycle();
    core::Result<void> fighters();
    core::Result<void> retire_fighter_state(detail::MapStage<SquadronState>& minds, detail::MapStage<CraftState>& crafts,
        const SquadronTable& squadron_table, const std::uint64_t& frame, std::vector<Squadron>& squadrons);
    core::Result<void> prepare_squadron_outcomes(detail::MapStage<SquadronState>& minds, std::vector<LiveUnit>& survivors,
        const std::vector<Squadron>& arrived_squadrons, detail::MapStage<CraftState>& crafts,
        const SquadronTable& squadron_table,
        const std::vector<std::pair<EntityId, math::Vec3>>& movement_starts,
        const std::vector<std::optional<CraftStep>>& movement_steps, const detail::CombatWorld& combat_world,
        const std::uint64_t& frame, std::vector<TacticalInstance>& instances);
    core::Result<void> commit_squadron_outcomes(std::vector<const Squadron*>& squadron_inputs, std::vector<SquadronOutcome>& outcomes,
        detail::MapStage<SquadronState>& minds, auto& find,
        std::vector<std::pair<std::size_t, PlayerId>>& final_killers,
        std::vector<std::uint8_t>& completed_bases, std::vector<LiveUnit>& survivors,
        std::vector<TacticalInstance>& instances, std::vector<Squadron>& squadrons);
    // WNO-29: one projectile per death of a type that names some, for the dead body's owner.
    core::Result<void> launch_death_projectiles(const std::vector<UnitState>& killed);
    core::Result<void> service_death_projectiles_and_spins(const std::vector<UnitState>& killed, const SquadronTable& squadron_table,
        const std::uint64_t& frame, detail::MapStage<CraftState>& crafts, std::vector<Event>& events);
    void prepare_squadron_outcomes_partition(const std::size_t& partition,
        std::vector<const Squadron*>& squadron_inputs, std::vector<SquadronOutcome>& outcomes, auto& find,
        detail::MapStage<SquadronState>& minds, std::vector<std::pair<std::size_t, PlayerId>>& final_killers,
        const SquadronTable& squadron_table, std::vector<std::uint8_t>& completed_bases,
        const std::vector<std::pair<EntityId, math::Vec3>>& movement_starts,
        const std::vector<std::optional<CraftStep>>& movement_steps, const detail::CombatWorld& combat_world,
        std::vector<const LiveUnit*>& attack_leaders, detail::MapStage<CraftState>& crafts,
        const std::uint64_t& frame);
    // WMV-17: what the once-a-second chase test reads of a diverted squadron.
    core::Result<void> observe_diversion(const SquadronState& state, const LiveUnit& target,
        const detail::CombatUnit* target_view, const detail::CombatUnit* leader_view, const LiveUnit& leader,
        const SquadronOutcome& outcome, const auto& find,
        const detail::MapStage<SquadronState>& minds, const detail::CombatWorld& combat_world,
        SquadronAttackRefresh& observation) const;
    // FT-09: the formations of two or more squadrons, set on their outcomes.
    [[nodiscard]] core::Result<std::vector<SquadronFlightView>> view_squadron_flights(
        const std::vector<const Squadron*>& squadron_inputs, const detail::MapStage<SquadronState>& minds,
        const auto& find, std::vector<SquadronOutcome>& outcomes) const;
    // FT-09: serial, after the squadrons' commit.
    core::Result<void> join_squadron_flights(detail::MapStage<SquadronState>& minds,
        const std::vector<Squadron>& squadrons, const auto& find) const;
    bool squadron_refresh_skips(const LiveUnit*& target, const CraftProfile*& craft, const SquadronState& state,
        detail::MapStage<SquadronState>& minds, SquadronOutcome& outcome, const EntityId& target_id,
        const std::uint64_t& frame, const LiveUnit*& leader, const detail::CombatWorld& combat_world,
        std::vector<const LiveUnit*>& attack_leaders, std::size_t& index, const LiveUnit*& container,
        detail::MapStage<CraftState>& crafts, auto& find, auto& finish_base);
    core::Result<void> station_upgrades();
    core::Result<void> economy();
    core::Result<void> hangars();
    core::Result<void> bonuses();
    core::Result<void> finalize();
    core::Result<void> finalize_departures();
    core::Result<void> finalize_defences();
    core::Result<void> finalize_fog(const std::vector<UnitState>& positions, const SensorField& sensing,
        const std::vector<Impl::HeldReveal>& held_reveals, const std::vector<CombatEvent>& combat_events,
        const detail::CombatWorld& view);
    // WGT-30: the invader or the defender when it gets overwhelming odds on this frame, which happens once for each.
    [[nodiscard]] std::optional<PlayerId> overwhelming_odds() const;
    core::Result<void> finalize_visibility(const std::vector<UnitState>& positions, const SensorField& sensing,
        const std::vector<EntityId>& disabled_revealers);
    core::Result<void> finalize_outcomes();
    core::Result<void> commit();
    core::Result<TacticalTick> finish();
    void mark(std::string_view section, bool begin) const;
    void register_jammer(EntityId source, bool active);
    // #10843: original_target is the ally a TARGETED_INVULNERABILITY object carries; it waits as a recipient with no expiry.
    void spawn_instant_ability(LiveUnit& source, AbilityKind kind, const SpawnedAbilityProfile& spawn,
        const math::Vec3& position, EntityId original_target = invalid_entity_id);
    const LiveUnit* survivor(const EntityId id);
    static math::Vec3 roster_offset(const SquadronFrame& frame, const EntityId craft);
    static LiveUnit* live_unit(std::vector<LiveUnit>& units, const EntityId id);
    static const LiveUnit* live_unit(const std::vector<LiveUnit>& units, const EntityId id);
    // WMV-17: the escorted unit's part of the chase rule.
    void escort_context(detail::FormationAttackContext& formation, const LiveUnit* escorted) const;
    const CraftView* craft_view(const EntityId id);
    void claim_idle(const EntityId container, SquadronState& state, const math::Vec3& desired);
    void hand_target(const EntityId container, const EntityId previous, const EntityId target,
        const std::uint32_t hardpoint = no_hardpoint, const bool direct = false, const bool divert = true);
    void divert_target(EntityId container, EntityId target, bool direct = false);
    void end_combat(const EntityId container, SquadronState& state, const CraftView* leader, bool diverted);
    // FT-08: the wait between a lost diversion and the way back, and one frame of it.
    void start_return_wait(SquadronState& state, const CraftView& leader);
    [[nodiscard]] core::Result<void> hold_before_return(EntityId container, SquadronState& state,
        SquadronFrame& frame, const CraftView& leader);
    // FD-09: where the leader will be next frame, at its layer height.
    [[nodiscard]] static math::Vec3 circling_point(const CraftView& leader);
    void let_go(EntityId container, SquadronState& state);
    [[nodiscard]] bool still_waits(const SquadronState& state) const;
    // FT-09: the formations with a squadron that waits on: they turn back only once all their squadrons are ready.
    [[nodiscard]] std::vector<SquadronFlight> waiting_flights(const detail::MapStage<SquadronState>& minds) const;
    // FT-01: the squadron and its craft let go of the target and end its approach.
    void release_squadron_target(EntityId container, SquadronState& state, EntityId target);
    // OR-08, FO-03 (WMV-13): a squadron's attack order while its owner does not see the target.
    void service_squadron_sight(LiveUnit& unit, SquadronState& state, const detail::CombatUnit& target, bool seen);
    [[nodiscard]] Event destruction_event(const std::uint64_t tick, const EventKind kind, const UnitState& unit,
        const std::uint32_t hardpoint = 0, const PlayerId killer = 0, const bool killed = true); // PU-06: false for a deleted pad
    void sync_radar_creations(const UnitStage& staged, EntityId first, EntityId next);
    void track_victory_change(const UnitState* before, const UnitState* after, bool evaluate);
    // PU-06: remembers a killed ground structure of a land battle until the next judgement.
    void note_lost_structure(const UnitState& lost);
    // PU-06: marks the owners of the structures lost since the last call, with their allies, when none of them has one standing.
    // `standing` holds the owners of the structures that stand now.
    [[nodiscard]] bool stands_as_ground_structure(const LiveUnit& unit) const;
    void mark_beaten(const std::vector<PlayerId>& standing);
    void pay_bounty(TypeId victim, PlayerId owner, PlayerId killer);
    // MAT-15: a destroyed object's type goes back to its owner's pool in an attract session. Called
    // once per destruction, in destruction order; `garrison` and `team_member` are the object's
    // marks (a garrison unit and a team member return nothing).
    void note_pool_return(const UnitState& unit, bool garrison, bool team_member);
    void set_special_hardpoint_gate(PlayerId owner, bool enabled);
    void publish_special_hardpoints(const LiveUnit& unit);
    // #13537: the console's `heal`. False for a unit that has no health to restore or is dead.
    [[nodiscard]] bool heal_fully(LiveUnit& unit);
    // A decided battle takes no damage, and neither does one the console switched ObjectsDamaged off for.
    [[nodiscard]] bool damage_blocked() const { return pending_outcome_.has_value() || objects_off_; }
    [[nodiscard]] static Order order_for(const CommandPayload& payload, const std::uint64_t tick);
    [[nodiscard]] static std::optional<math::Vec3> point_move(const CommandPayload& payload);
    [[nodiscard]] static EntityId approach_target_of(const CommandPayload& payload);
    [[nodiscard]] static std::int64_t midpoint(const std::int64_t low, const std::int64_t high) noexcept;
    [[nodiscard]] std::vector<EntityId> redirect_recipients(EntityId target) const;
    [[nodiscard]] const LiveUnit* redirect_unit(EntityId target) const;
    template <typename Apply>
    core::Result<bool> redirect_damage(const EntityId target, const Hit& incoming, Apply&& apply) {
        const auto members = redirect_recipients(target);
        if (members.empty()) return core::Result<bool>::success(false);
        Hit share = incoming;
        share.amount = math::Fixed::from_raw(incoming.amount.raw() / static_cast<std::int64_t>(members.size() - 1));
        share.hardpoint = hull_target;
        share.bypass_take_damage_mode = false;
        // WHE-64: ordered raw shares enter ordinary recipient damage with a recursion guard.
        // The guard is structural: another redirecting member is skipped, never re-entered.
        for (const auto id : members) {
            if (id == target) continue;
            const auto* recipient = redirect_unit(id);
            if (!recipient) continue;
            const auto* profile = impl_->combat.find(recipient->state.type_id);
            if (profile && profile->redirect_damage_to_teammates) continue;
            if (auto result = apply(id, share); !result) return core::Result<bool>::failure(result.error());
        }
        return core::Result<bool>::success(true);
    }

    TacticalSession& session_;
    Impl* impl_;
    const PartitionExecutor& executor;
    const std::uint64_t tick;
    // Transactional victory state, updated by sparse ordered lifecycle hooks (VT-02).
    std::vector<StarbaseEntry> pending_starbases_;
    std::optional<LandDominationHold> pending_domination_;
    std::optional<BattleOutcome> pending_outcome_;
    bool objects_off_{}; // console ObjectsDamaged off (read off the executed debug commands at the tick's start)
    bool cease_fire_{};  // console CeaseFire on
    // The players whose instant recharge / instant build switch was on at the tick's start (#13443, #13444), ascending.
    std::vector<PlayerId> instant_recharge_;
    std::vector<PlayerId> instant_build_;
    RetreatState pending_retreat_;
    std::optional<PlayerId> pending_midbattle_solve_;
    std::uint64_t pending_rng_{};
    std::optional<Event> pending_victory_event_;
    std::optional<core::Diagnostic> victory_error_;
    std::optional<core::Diagnostic> bounty_error_;
    std::vector<BattleLoss> pending_losses_;
    std::vector<PlayerId> lost_structure_owners_; // PU-06: owners of the ground structures killed this tick, not judged yet
    struct PoolReturn final {
        PlayerId owner{};
        TypeId type{};
    };
    std::vector<PoolReturn> pool_returns_; // MAT-15: ordered, applied by economy() before production
    std::vector<BattleProduction> pending_productions_;
    std::uint64_t polled_creation_{}; // TL-20: the waiting creation a script's poll is trying
    std::vector<BattleEconomyCue> pending_economy_cues_;
    std::map<EntityId, std::pair<std::size_t, PlayerId>> loss_killers_;
    std::set<EntityId> loss_ids_;
    std::set<EntityId> victory_removed_;
    std::set<EntityId> despawned_; // #7886: units a script removed this frame; a pad child among them is detached, never a child death
    std::map<EntityId, bool> departed_; // TL-22: those of despawned_ that hyperspaced away; whether they kept their galactic link
    std::array<std::uint64_t, max_players> victory_counts_{};
    std::vector<PlayerQuit> pending_quits_; // notification order; processed after this frame
    std::vector<BeaconState> beacons_; // transactional, bounded by max_players.
    std::vector<FogRevealChange> pending_reveals_; // V-20: reveals and restores, in command order, applied to the transactional fog copy
    std::map<PlayerId, ManualPlayerClock> manual_clocks_; // transactional tick copy
    std::map<EntityId, SpecialWeaponState> special_weapons_;
    std::set<PlayerId> special_disabled_by_hardpoint_;
    std::map<EntityId, TswState> tsw_; // transactional tick copy of the TSW records (TSW-02)
    TswWorld tsw_world_; // transactional tick copy of the victory hold, destroyed targets and planet fact (TSW-09/10)
    std::optional<CombatTable::ScriptStances> pending_stances_; // TL-24: copy only on a directional edit
    StoryWorld story_world_; // transactional tick copy of the story battle's victory waits and retreat blocks (WST-45)
    NamedAbilityLocks named_ability_locks_;
    std::optional<Impl::RadarRoster> radar_roster_; // copied only on a radar lifecycle change
    bool radar_dirty_{};
    void set_named_hardpoint_gate(const UnitState&, std::string_view name, bool enabled);
    std::set<EntityId> special_initial_; // initial launches accepted this tick, in source order
    struct SpecialShot {
        detail::CombatUnit source, target;
        std::optional<DurabilityState> target_health;
        std::optional<DurabilityProfile> target_health_profile;
        std::uint32_t pulse{};
    };
    std::vector<SpecialShot> special_shots_;
    std::vector<JammingEffect> jammer_views_;
    std::vector<EntityId> jammer_activations_; // WJM-02, including holders that also have a static shield
    std::vector<EntityId> projectile_defence_order_; // ordered activation notifications, committed only on success
    std::vector<LiveUnit> object_turn_births_; // sparse turn creations join after indexed tracking rows
    // DS-T1: born during an ordered death hook, relevant to victory immediately,
    // joined only after periodic services. These are sparse tick-local rows.
    struct DestructionBirths {
        DestructionBirths() : crafts(flight_values), minds(mind_values) {}
        UnitStage units;
        std::map<EntityId, CraftState> flight_values;
        std::map<EntityId, SquadronState> mind_values;
        detail::MapStage<CraftState> crafts;
        detail::MapStage<SquadronState> minds;
        std::map<EntityId, ArrivalState> arrivals;
        std::map<EntityId, PopulationShare> shares;
        std::vector<Squadron> squadrons;
        std::vector<EntityId> spawners;
        std::vector<std::pair<EntityId, PlayerId>> earners;
    };
    std::optional<DestructionBirths> destruction_births_;
    std::optional<core::Diagnostic> destruction_birth_error_;
    std::vector<EntityId> born_entity_ids_; // sparse placement overlay for same-tick births
    core::Result<void> create_destruction_survivors(const UnitState& source);
    // WSD-14: one object of `type` for the source's owner and controller at its position and facing.
    core::Result<void> create_ability_object(const UnitState& source, TypeId type);
    core::Result<void> join_destruction_survivors();
    void count_destruction_birth_ownership();
    core::Result<math::Vec3> survivor_flyout(const UnitState& source,
        const DestructionSurvivorProfile& profile, const LiveUnit& first);
    std::vector<ObjectTurnRecord> object_turn_log_; // #3644: uses applied this tick, moved to the record on success
    std::vector<ObjectTurnOutcome> object_turn_outcomes_; // #3644: reported on TacticalTick
    std::vector<std::pair<PlayerId, math::Fixed>> object_turn_debits_; // SOS-T1: charged after this tick's commands
    std::vector<EntityId> created_static_defences_; // creation notifications within this frame
    std::vector<Event> manual_feedback_;
    // WAB-34, AB-65: the ion shot of a team container ended.
    [[nodiscard]] static Event ion_finished_event(const UnitState& container, const std::uint64_t tick) {
        return Event{tick, EventKind::ability_finished, container.owner,
            static_cast<std::uint64_t>(AbilityKind::ion_cannon_shot), container.entity_id};
    }
    struct Metrics {
        std::optional<std::uint64_t> initial_emplacements;
    };
    std::optional<Metrics> metrics_;
    struct Gather {
        std::array<std::vector<EntityId>, tick_partition_count> prevention_ids;
        std::optional<TacticalSession::TickWork> tick_work;
        std::optional<TacticalSession::PlacementWork> reinforcement_work;
        std::optional<std::array<std::uint64_t, tick_partition_count>> movement_builds;
        std::optional<std::vector<LiveUnit>> moving;
        std::optional<std::vector<std::pair<EntityId, math::Vec3>>> starts;
        std::optional<std::vector<std::optional<CraftView>>> gathered_crafts;
        std::optional<std::array<std::array<std::uint64_t, max_players>, tick_partition_count>> victory_parts;
    };
    std::optional<Gather> gather_;
    struct CraftPrep {
        std::optional<detail::MapStage<SquadronState>> minds;
        std::optional<std::vector<CraftView>> craft_views;
        std::optional<std::map<EntityId, SquadronFrame>> squadron_frames;
        std::optional<std::map<EntityId, EntityId>> craft_squadron;
        std::vector<const SquadronFrame*> craft_frames;
        std::vector<EntityId> craft_containers;
        std::vector<const SquadronFrame*> unit_frames;
        std::vector<EntityId> unit_containers;
        std::optional<std::uint64_t> dogfight_cone_tests;
    };
    std::optional<CraftPrep> craft_prep_;
    struct Movement {
        std::optional<std::vector<std::optional<CraftStep>>> craft_steps;
    };
    std::optional<Movement> movement_;
    struct Staging {
        std::optional<detail::MapStage<CraftState>> crafts;
        std::optional<std::map<EntityId, ArrivalState>> arrivals;
        std::map<EntityId, DepartureState> departures;
        std::map<EntityId, std::uint64_t> sensor_jams;
        std::optional<std::vector<EntityId>> unloaded;
        std::optional<std::vector<PlayerEconomy>> ledgers;
        std::optional<detail::MapStage<RespawnBatch>> respawns;
        std::optional<std::vector<PlayerCommand>> pad_requests;
        std::optional<std::map<EntityId, PopulationShare>> shares;
        std::optional<std::vector<Squadron>> arrived_squadrons;
        std::vector<EntityId> born_spawners;
        std::optional<std::vector<std::pair<EntityId, PlayerId>>> earners;
        std::optional<EntityId> next_id;
        std::optional<std::vector<PendingCreation>> pending_creations;
    };
    std::optional<Staging> staging_;
    struct Moved {
        std::optional<std::map<EntityId, math::Fixed>> craft_defense;
        std::optional<std::set<EntityId>> closing_squadrons;
    };
    std::optional<Moved> moved_;
    struct Targets {
        std::optional<core::Result<detail::CombatWorld>> world;
        std::optional<detail::CollectionTrees> collection;
        std::optional<detail::CollectionTrees> projectile_collection;
        std::optional<std::vector<CombatEvent>> combat_events;
        std::optional<std::vector<math::Vec3>> aim_offsets;
        std::optional<std::vector<std::pair<EntityId, math::Vec3>>> combat_turns;
    };
    std::optional<Targets> targets_;
    struct Orders {
        std::optional<std::vector<std::pair<EntityId, Impl::ApproachPlan>>> approaches;
        std::vector<EntityId> waypoint_ready;
    };
    std::optional<Orders> orders_;
    struct Flights {
        std::vector<std::vector<EntityId>> weaken_recipients;
        std::vector<std::vector<EntityId>> heal_recipients; // #10843: aligned with flights
        std::vector<std::vector<EntityId>> invulnerability_recipients; // #10843: radius recipients, original target apart
        std::vector<std::vector<EntityId>> combat_mod_recipients; // aligned with flights; detonating shots only
        std::optional<const DamageRules*> damage_rules;
        std::optional<std::vector<std::optional<detail::ProjectileStep>>> flights;
        // No initializer: Clang 18 then cannot emplace() the nested struct; emplace() value-initializes it to false.
        bool path_diagnostics; // a flight carries a message (RFL-09)
        std::optional<std::uint64_t> projectile_candidates;
        std::optional<std::uint64_t> projectile_exact_tests;
        std::optional<std::vector<std::optional<detail::BlastStep>>> blasts;
        std::optional<std::vector<std::optional<detail::BlastStep>>> blasts_without_source;
        std::optional<std::uint64_t> blast_detonations;
        std::optional<std::uint64_t> blast_recipients_examined;
        std::optional<std::vector<Projectile>> launched;
        std::optional<std::uint64_t> next_projectile;
    };
    std::optional<Flights> flights_;
    struct Tracked {
        std::optional<std::vector<EntityId>> replans;
        std::optional<std::vector<EntityId>> self_destructs; // WSD-04: ascending, countdown run out
        std::optional<std::vector<EntityId>> lure_ends; // WLU-07: ascending, LURE expired this tick
        std::optional<std::uint64_t> frame;
        std::optional<std::array<bool, 4>> rebuilt;
        std::optional<std::optional<Tracking>> tracking;
        std::optional<std::vector<std::pair<std::size_t, EntityId>>> members_before;
        std::optional<std::uint64_t> production_census_visits;
        std::optional<UnitStage> staged;
    };
    std::optional<Tracked> tracked_;
    struct Impacts {
        std::optional<std::vector<Event>> events;
        std::optional<std::vector<UnitState>> killed;
        std::optional<std::vector<Impl::PendingBlastDamage>> pending_blast_damage;
        std::optional<std::vector<Projectile>> projectiles;
        // WAD-27: one stream per random-hardpoint projectile and frame, drawn in commit order.
        std::map<EntityId, CombatRandom> random_hardpoint_streams;
    };
    std::optional<Impacts> impacts_;
    struct Commands {
        struct Search {
            CommandKey key;
            TacticalSession::ReinforcementSearch request;
            TacticalSession::ReinforcementSearchResult result;
            TacticalSession::PlacementWork work;
            std::optional<core::Diagnostic> error;
        };
        std::vector<Search> searches;
        std::optional<std::uint32_t> searched_layers; // SAE-10: the layers the searches prepared, when the tick tracks ships
        std::optional<std::vector<core::Diagnostic>> diagnostics;
        std::optional<std::map<CommandKey, PlayerCommand>::iterator> due_end;
    };
    std::optional<Commands> commands_;
    struct Systems {
        std::vector<SnapshotPredictedPath> predicted_paths; // allocated only for PL-01 opt-in content
        std::optional<std::vector<LiveUnit>> inputs;
        std::optional<std::uint64_t> capture_index_bodies;
        std::optional<std::uint64_t> capture_prepare_bodies;
        std::optional<std::vector<TacticalInstance>> instances;
        std::optional<std::vector<ServiceOutcome>> serviced;
    };
    std::optional<Systems> systems_;
    struct Surviving {
        std::optional<std::vector<LiveUnit>> survivors;
        std::optional<std::uint64_t> capture_candidates;
    };
    std::optional<Surviving> surviving_;
    struct Fighters {
        std::optional<std::vector<DeathSpin>> spins;
        std::optional<std::vector<Squadron>> squadrons;
        std::optional<detail::MapStage<SpawnerState>> spawners;
        std::optional<std::vector<Impl::FreeGarrisonState>> free_garrisons;
        std::vector<std::pair<EntityId, EntityId>> launched; // #10110: object and its carrier, for Impl::launch_carriers
    };
    std::optional<Fighters> fighters_;
    struct Bonuses {
        std::optional<bool> sources_changed;
        std::optional<std::uint64_t> bonus_profile_evaluations;
        std::optional<Impl::CommandLedger> command_ledger;
    };
    std::optional<Bonuses> bonuses_;
    struct Finalized {
        std::optional<std::array<math::Fixed, max_players>> fog_multipliers;
        std::optional<std::vector<SnapshotPlayer>> players;
        std::optional<std::optional<FogCells>> fog;
        std::optional<std::vector<SpinningCraft>> spinning;
        std::optional<std::array<std::uint64_t, 4>> anchors;
        std::optional<std::vector<StarbaseEntry>> starbases;
        std::optional<std::optional<BattleOutcome>> outcome;
        std::optional<std::vector<PlayerQuit>> quits;
        std::optional<std::vector<PlayerId>> basic_ai;
        std::optional<std::vector<DepartureControl>> departure_controls;
        std::optional<std::vector<BattleLoss>> losses;
        std::optional<std::vector<BattleProduction>> productions;
        std::optional<std::vector<BattleEconomyCue>> economy_cues;
    };
    std::optional<Finalized> finalized_;
    struct Committed {
        std::optional<std::uint64_t> registry_component_writes;
        std::optional<std::size_t> staged_map_copies;
        std::optional<std::uint64_t> registry_emplacements;
    };
    std::optional<Committed> committed_;

};

} // namespace session_detail
} // namespace eawr::sim::tactical
