#pragma once

#include "eawr/sim/tactical/land_duel.hpp"

#include "eawr/core/result.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/economy.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/sim/tactical/land_deployment.hpp"
#include "eawr/sim/tactical/land_environment.hpp"
#include "eawr/sim/tactical/land_formation.hpp"
#include "eawr/sim/tactical/land_light.hpp"
#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/sim/tactical/visibility.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <utility>

namespace eawr::sim::tactical {

// Effective content bindings, in Company_Units order. Geometry and locomotion
// are supplied by the content adapter; the session has no stock-unit defaults.
struct LandMemberBinding {
    TypeId type{};
    LandLocomotionProfile locomotion;
    std::uint32_t collision_class{};
    std::optional<math::Fixed> formation_spacing;
    math::Fixed hard_x{}, hard_y{};
    LandWalkerMotion walker{};
    // PL-02, PL-05: the half extents of the model's own box, as modelled (the box a new object is tried with) and times
    // Scale_Factor (the box a standing one blocks with). Zero without a model box. Derived from hashed unit data.
    math::Vec2 model_half{}, world_half{};
    // Where that box's centre lies from the body's own position, in the same two measures (model axes).
    math::Vec2 model_centre{}, world_centre{};
};
// LC-51: immutable inputs for a protected flight. No target registration, sight, damage or ownership grant.
// Keep armor names, since indices in a separate durability table are not session damage-rule indices.
struct LandProtectedLandingTarget {
    CombatProfile combat;
    TargetFootprint footprint;
    math::Fixed max_hull{}, max_shields{}, shield_refresh{};
    std::string armor_type, shield_armor_type;
    std::uint64_t property_bits{};
    std::vector<std::optional<math::Fixed>> priorities; // shooter priority-set order, nullopt = excluded
    SensorProfile fog;
};
struct LandCompanyBinding {
    TypeId type{};
    units::LandCompany company;
    std::vector<LandMemberBinding> members;
    math::Fixed formation_spacing{};
    std::optional<math::Fixed> effective_team_max_speed;
    std::optional<math::Fixed> effective_team_type_max_speed;
    std::shared_ptr<const LandProtectedLandingTarget> protected_landing_target{};
};

// LC-43/80: transient geometry in Company_Units order, before any world checks.
// Ignore indices without a bound creation type. Local axes are forward and side.
// A turned squad member also keeps its slot before the turn (the company's own fit test) and the squad's bearing (turns).
struct LandSpawnSlot {
    math::Vec2 position, local;
    std::optional<math::Vec2> unturned;
    math::Fixed bearing{};
    std::optional<math::Vec2> centre{}; // the squad's centre in the world (a lone body's own spot); none without geometry
};
// LC-80, LR5-12: the drop preview and admission lay a company out with one squad spacing, a landing transport's unload
// spots with another.
enum class LandSlotUse { preview, unload };
[[nodiscard]] core::Result<std::vector<LandSpawnSlot>> land_company_placement_slots(
    const LandCompanyBinding& binding, math::Vec2 origin, math::Fixed yaw_degrees, LandSlotUse use = LandSlotUse::preview);

// LR5-09/18 (#6219), code constants of the retail landing handler (docs/research/land/R5-transport-dropin.md): the landing phase
// ends once its animation progress is strictly above 0.98, the departing dust ends strictly above 0.5 and the proxy is removed
// strictly above 0.98. The two-second unload base (LR5-10) is `unload_frames` below, a content value.
inline constexpr std::int64_t landing_end_percent = 98;
inline constexpr std::int64_t departing_dust_percent = 50;
inline constexpr std::int64_t departing_end_percent = 98;
// WLAB-83: the engine's own die time, in seconds, of a converted unit whose type authors none (debug build).
inline constexpr std::int64_t land_converted_die_seconds_default = 120;
// LC-64..68: the orbital bombardment a land battle runs: the factions' Bombardment_* rows and the GameConstants. All of it is
// authored data. A player without a row cannot bombard (its faction's first Bombardment_Required_Orbital_Ships entry names no
// object).
struct LandBombardmentRules {
    struct Shot {
        ShotProfile profile;
        math::Fixed blast_range{}; // Projectile_Blast_Area_Range, the scatter's lower bound
        friend bool operator==(const Shot&, const Shot&) = default;
    };
    struct Player {
        PlayerId player{};
        std::vector<Shot> shots; // Bombardment_Projectile per salvo; the last repeats; empty fires nothing
        std::uint32_t salvos{}, shots_per_salvo{};
        std::uint32_t initial_frames{}, shot_frames{}, salvo_frames{};
        math::Fixed blob_size{};
        friend bool operator==(const Player&, const Player&) = default;
    };
    std::vector<Player> players;       // strictly increasing player
    std::uint32_t recharge_frames{};   // Min_Bombard_Interval_Seconds
    math::Vec3 offset{};               // Bombardment_Offset: the shot's start above its point
    std::vector<std::int32_t> distribution; // Bombardment_Distribution: quarter-circle sectors
    [[nodiscard]] const Player* row(PlayerId player) const noexcept {
        const auto found = std::lower_bound(players.begin(), players.end(), player,
            [](const Player& entry, const PlayerId key) { return entry.player < key; });
        return found != players.end() && found->player == player ? &*found : nullptr;
    }
    friend bool operator==(const LandBombardmentRules&, const LandBombardmentRules&) = default;
};

// LC-58..63: the bombing runs a land battle offers: each lobby player's Skirmish_Land_Bomber (a faction without one has no
// run), the recharge, the run path's box and the prevention radii. All of it is authored data.
struct LandBombingRules {
    struct Bomber {
        TypeId type{};                 // Skirmish_Land_Bomber
        math::Fixed speed{};           // Max_Speed times the land speed multiplier, units per frame
        math::Fixed lift{};            // Max_Lift times the land speed multiplier, degrees of pitch per frame
        math::Fixed turn{};            // Max_Rate_Of_Turn times the land speed multiplier; zero never turns
        math::Fixed hover{};           // Hover_Offset
        math::Fixed attack_range{};    // Targeting_Max_Attack_Distance
        std::optional<ShotProfile> shot; // the first Projectile_Types entry; none drops no bomb
        std::uint32_t pulses{1}, pulse_frames{}, recharge_frames{}; // Projectile_Fire_Pulse_Count, _Delay_Seconds, _Recharge_Seconds
        friend bool operator==(const Bomber&, const Bomber&) = default;
    };
    struct Player {
        PlayerId player{};
        Bomber bomber;
        friend bool operator==(const Player&, const Player&) = default;
    };
    struct Prevention {
        TypeId type{};
        math::Fixed radius{}; // Bombing_Run_Prevention_Radius > 0
        friend bool operator==(const Prevention&, const Prevention&) = default;
    };
    std::vector<Player> players;         // strictly increasing player
    std::uint32_t recharge_frames{};     // Max_Bombing_Run_Interval_Seconds
    math::Vec3 box_min{}, box_max{};     // LC-60: the map's camera bounds, which the run path is clipped to
    std::vector<Prevention> preventions; // strictly increasing type
    [[nodiscard]] const Player* row(PlayerId player) const noexcept {
        const auto found = std::lower_bound(players.begin(), players.end(), player,
            [](const Player& entry, const PlayerId key) { return entry.player < key; });
        return found != players.end() && found->player == player ? &*found : nullptr;
    }
    [[nodiscard]] math::Fixed prevention(TypeId type) const noexcept {
        const auto found = std::lower_bound(preventions.begin(), preventions.end(), type,
            [](const Prevention& entry, const TypeId key) { return entry.type < key; });
        return found != preventions.end() && found->type == type ? found->radius : math::Fixed{};
    }
    // LC-63: preview the command's prevention test against the last published roster.
    [[nodiscard]] bool prevents_strike(const TacticalSnapshot& snapshot, PlayerId issuer, const LandStrikePayload& strike) const;
    friend bool operator==(const LandBombingRules&, const LandBombingRules&) = default;
};

// LC-44..51 (#5894): the rules a land battle's reinforcement runs on. All of it is authored or supplied data; no type is
// named here and nothing is derived from a stock value. `enabled == false` keeps the step exactly as it was.
struct LandReinforcementRules {
    struct Point { TypeId type{}; math::Fixed enabling_radius{}; };            // Reinforcement_Enabling_Radius > 0
    struct Capacity { TypeId type{}; std::int64_t value{}; };                  // Additional_Population_Capacity
    struct Prevention { TypeId type{}; math::Fixed radius{}; bool needs_power{}; }; // Reinforcement_Prevention_Radius > 0
    struct Cap { PlayerId player{}; std::int64_t value{}; };                   // faction curve at the lobby's player count
    bool enabled{};
    bool multiplayer{true};          // multiplayer tactical (LC-46) or a single land battle (LC-47)
    bool use_points{true};           // Use_Reinforcement_Points
    PlayerId defender{};             // the defending player of a single land battle; unused when multiplayer
    std::uint32_t max_ground_forces{};      // Max_Ground_Forces_On_Planet
    math::Fixed allow_fraction{};           // Allow_Reinforcement_Percentage_Normalized
    std::int64_t base_capacity{};           // the faction base capacity added to every owner's objects (LC-48)
    std::uint32_t delay_frames{};           // Skirmish_Reinforcement_Delay_Frames: creation to the start of the descent (LR5-06)
    std::uint32_t unload_frames{};          // one unload step: 2 x (1 + deploy-time modifiers) seconds
    std::uint32_t capture_countdown_frames{}; // LC-52: Land_Capture_Allowed_Countdown_Seconds in frames; single land battles only
    // LR5-22: Elevated_Vulnerability_Factor and _Duration. The session applies them through EconomyRules::vulnerability.
    math::Fixed vulnerability{};
    std::uint32_t vulnerability_frames{};
    std::vector<Point> points;              // strictly increasing type
    std::vector<Capacity> capacities;       // strictly increasing type
    std::vector<Prevention> preventions;    // strictly increasing type
    std::vector<Cap> caps;                  // strictly increasing player
    [[nodiscard]] const Point* point(TypeId type) const noexcept {
        const auto found = std::lower_bound(points.begin(), points.end(), type,
            [](const Point& row, const TypeId key) { return row.type < key; });
        return found != points.end() && found->type == type ? &*found : nullptr;
    }
    [[nodiscard]] std::int64_t capacity(TypeId type) const noexcept {
        const auto found = std::lower_bound(capacities.begin(), capacities.end(), type,
            [](const Capacity& row, const TypeId key) { return row.type < key; });
        return found != capacities.end() && found->type == type ? found->value : 0;
    }
    [[nodiscard]] const Prevention* prevention(TypeId type) const noexcept {
        const auto found = std::lower_bound(preventions.begin(), preventions.end(), type,
            [](const Prevention& row, const TypeId key) { return row.type < key; });
        return found != preventions.end() && found->type == type ? &*found : nullptr;
    }
    [[nodiscard]] std::optional<std::int64_t> cap(PlayerId player) const noexcept {
        const auto found = std::lower_bound(caps.begin(), caps.end(), player,
            [](const Cap& row, const PlayerId key) { return row.player < key; });
        if (found == caps.end() || found->player != player) return std::nullopt;
        return found->value;
    }
};

struct LandSessionContent {
    std::vector<LandDuelRule> duels;
    // WLAB-17. Playback thresholds are elapsed logical frames, bound once from the mounted clips.
    struct Builder {
        using Clip = LandDeploymentClip;
        Clip deploy, undeploy;
        math::Fixed rate{};
        math::Vec3 attachment{};
        bool auto_deploys{true}; // WLAB-90
    };
    std::map<TypeId, Builder> builders;
    std::map<TypeId, LandFireDeployment> fire_deployments;

    // An armed builder uses its construction clock and order lock even when
    // its body or mounts also have fire permissions.
    [[nodiscard]] bool combat_deployment(TypeId type) const {
        return fire_deployments.contains(type) && !builders.contains(type);
    }

    [[nodiscard]] const LandDeploymentClip* deployment_clip(TypeId type, bool entering) const {
        if (const auto site = builders.find(type); site != builders.end())
            return entering ? &site->second.deploy : &site->second.undeploy;
        const auto fire = fire_deployments.find(type);
        if (fire == fire_deployments.end() || !fire->second.clocks) return nullptr;
        return entering ? &fire->second.clocks->deploy : &fire->second.clocks->undeploy;
    }

    // WLAB-90: an order may switch this stationary holder by itself. LDA-01 types own their clip.
    [[nodiscard]] bool auto_deploys(TypeId type) const {
        if (const auto site = builders.find(type); site != builders.end()) return site->second.auto_deploys;
        const auto fire = fire_deployments.find(type);
        return fire != fire_deployments.end() && fire->second.clocks && !fire->second.automatic && fire->second.auto_deploys;
    }

    // WBP-06/10/19. Separate from station menus and fixed pad ownership.
    // A caller must still check this particular live member and its held pose.
    struct BuilderOffer {
        FactionId faction{};
        ConstructionProfile product;
        BuildRequirements requirements;
        std::optional<PadSaleProfile> sale;
    };
    struct BuilderSeller {
        math::Fixed blocking_radius{};
        std::optional<bool> child_persists, visible_when_empty;
        std::vector<BuilderOffer> offers; // first occurrence in authored order
        [[nodiscard]] const BuilderOffer* find(FactionId faction, TypeId unfinished) const noexcept {
            for (const auto& offer : offers)
                if (offer.faction == faction && offer.product.type == unfinished) return &offer;
            return nullptr;
        }
    };
    std::map<TypeId, BuilderSeller> builder_sellers; // actual independent member type
    struct GarrisonBinding { TypeId type{}; units::LandGarrisonData data; };
    // Initial parent/child links are derived from the land start and bound by its content identity.
    std::vector<std::pair<EntityId, EntityId>> initial_pad_children;
    std::uint32_t clear_bit{};
    std::vector<LandLight> lights; // R-SEL-03: the map's lights in its order; the start draws one
    std::vector<LandCompanyBinding> companies;
    std::vector<GarrisonBinding> garrisons; // sorted by type
    std::vector<LandOccupation> occupations;
    LandContactSettings contacts;
    // LMF-02..LMF-05: the formation constants of the data (unauthored: group orders keep one destination per squad).
    LandFormationSettings formation;
    math::Fixed flight_expansion{}; // LR6-18: resolved by the land binding
    // LC-102: `Garrisoned_Max_Attack_Distance_Multiplier` of the data; unauthored: occupants keep their ordinary range.
    std::optional<math::Fixed> garrisoned_range_multiplier;
    // WLAB-13: Spread_Out_Spacing_Coefficient, the row-spacing factor of a SPREAD_OUT container; unauthored: spacing is never
    // widened (the land_ability_inputs query then reports 1).
    std::optional<math::Fixed> spread_out_spacing;
    math::Fixed fleeing_speed{math::Fixed::from_raw(math::Fixed::scale)}; // LC-112: Fleeing_Infantry_Speed_Bonus; unauthored: one
    // LC-110 and WLPA-57 use the same authored minimum with different time limits.
    math::Fixed crusher_prediction_distance{};
    LandPushPrediction push_prediction{};
    std::map<TypeId, math::Fixed> prediction_intervals;
    // WLAB-16 (#3239): the land types that use more than one locomotor (a secondary one different from the primary), ascending.
    // JET_PACK switches such a unit to its secondary locomotor; one with a single locomotor keeps it.
    struct VehicleThief {
        math::Fixed minimum{}, maximum{}, chance{};
        std::vector<TypeId> targets;
    };
    std::map<TypeId, VehicleThief> vehicle_thieves;
    struct Hack {
        TypeId member{};
        std::uint32_t frames{};
        math::Fixed minimum{}, maximum{};
        std::vector<TypeId> targets;
    };
    struct ConversionBlast { math::Fixed radius{}; std::uint64_t categories{}; };
    struct CrowdControl {
        std::vector<TypeId> targets;
        std::uint64_t categories{};
        math::Fixed minimum{}, maximum{}, chance{}, length_fraction{}, end_speed_fraction{};
        math::Fixed travel_seconds{};
        std::uint32_t duration{}, drop{}, pull{};
        bool cancel_on_move{};

        // First frame whose elapsed seconds / travel seconds reaches the
        // target's fraction of full range. Round elapsed seconds to Q24.
        [[nodiscard]] std::uint64_t arrival_delay(math::Fixed fraction) const noexcept {
            math::Fixed arrival;
            if (!math::try_multiply(travel_seconds, fraction, arrival) || arrival.raw() <= 0) return 0;
            constexpr auto rate = logical_frames_per_second;
            constexpr auto scale = math::Fixed::scale;
            const auto steps = (arrival.raw() / scale) * rate
                + ((arrival.raw() % scale) * rate + scale - 1 - rate / 2) / scale;
            // The first step runs in the frame of the cast.
            return steps > 0 ? steps - 1 : 0;
        }
    };
    std::map<TypeId, CrowdControl> confusion, cables;
    std::map<TypeId, ConversionBlast> conversion_blasts;
    std::map<TypeId, Hack> hacks;
    std::map<TypeId, std::pair<math::Fixed, math::Fixed>> bribes;
    std::map<TypeId, math::Fixed> bribe_prices;
    std::map<TypeId, TypeId> conversion_replacements;
    // WLAB-83: authored Converted_To_Enemy_Die_Time_Seconds by type; a type without a row uses
    // land_converted_die_seconds_default, and a row at or below zero never decays.
    std::map<TypeId, math::Fixed> converted_die_seconds;
    std::map<TypeId, TypeId> captured_vehicles;
    std::vector<TypeId> multi_locomotor_types;
    // WLAB-16 (#7084): the jet-pack flight of the land types that author Alternate_Max_Speed, ascending. The ratios are the
    // authored Alternate_Max_Speed and Max_Lift over the type's own Max_Speed, so the flight speed and the lift rate follow the
    // member's converted ground speed (the same conversion as the walk); `hover` is Hover_Offset in world units;
    // `takeoff_frames` is the wait between the order and the lift-off (DEV-24: measured on the original, not authored).
    struct Jump { TypeId type{}; math::Fixed cruise_ratio{}, lift_ratio{}, hover{}; std::uint32_t takeoff_frames{}; };
    std::vector<Jump> jumps;
    // WLAB-19, WLAB-71 (#3239): the land types whose object weapon names more than one projectile type, ascending. SWAP_WEAPONS
    // toggles the current projectile index of such a unit between 0 and 1; a type with no row keeps one weapon and the switch
    // does nothing. `permanent` is Weapon_Index of the type's Permanent_Weapon_Swap_Ability when it is available (enabled,
    // automatic, an index below the type count, 0 or 1): the unit's index is held at that value.
    struct WeaponSwap {
        TypeId type{};
        std::optional<std::uint8_t> permanent{};
        std::string market_ability{};
    };
    std::vector<WeaponSwap> weapon_swaps;
    std::map<TypeId, LandPayloadProfile> spawn_attacks{};
    // WLAB-08 (#3238): the Force-disabling carriers: a type with the DISABLE_FORCE_ABILITIES behaviour and its authored
    // Disable_Force_Abilities_Range. Strictly increasing type. No row means no carrier, so a session without rows never
    // Force-disables anything.
    struct ForceDisabler { TypeId type{}; math::Fixed range{}; };
    std::vector<ForceDisabler> force_disablers;
    // WLAB-08: how many logical frames a unit stays Force disabled after the last scan that reached it (stock 3).
    std::uint32_t force_disable_frames{3};
    // LBS-01..03: the land BASE_SHIELD types that can rise (Base_Shield_Always_Off types never do), strictly increasing
    // type, and the wait before a lowered shield rises again: logical FPS x Base_Shield_Delay_Time (engine default 10 s).
    // `dome`: the type's model has the "shield" mesh a raised shield stops projectiles with. `requires_power`:
    // Shield_Requires_Base_Power, so the shield stands only while its owner has base power (BP-01).
    struct BaseShield { TypeId type{}; math::Fixed radius{}; bool dome{}; bool requires_power{}; };
    std::vector<BaseShield> base_shields;
    math::Fixed base_shield_delay_frames{math::Fixed::from_raw(300 * math::Fixed::scale)};
    [[nodiscard]] const BaseShield* base_shield(const TypeId type) const noexcept {
        const auto found = std::lower_bound(base_shields.begin(), base_shields.end(), type,
            [](const BaseShield& row, const TypeId key) { return row.type < key; });
        return found != base_shields.end() && found->type == type ? &*found : nullptr;
    }
    // LBS-07/08: the AFFECTED_BY_SHIELD types, strictly increasing, and the factors a unit on the edge of a raised enemy dome
    // moves and takes damage by (Base_Shield_Speed_Modifier, Base_Shield_Vulnerability_Modifier; engine default 1).
    std::vector<TypeId> shield_affected;
    math::Fixed base_shield_speed{math::Fixed::from_raw(math::Fixed::scale)};
    math::Fixed base_shield_vulnerability{math::Fixed::from_raw(math::Fixed::scale)};
    [[nodiscard]] bool affected_by_shield(const TypeId type) const noexcept {
        return std::binary_search(shield_affected.begin(), shield_affected.end(), type);
    }
    // Type admission only; instance occupations are rasterized by the start adapter.
    std::vector<TypeId> static_objects;
    // LC-31: the types that block the ground (LAND_OBSTACLE), strictly increasing. A building raised during the battle has no
    // instance occupation, so its type tells.
    std::vector<TypeId> obstacle_types;
    // LR6-16: model upper Z and hard half extents, after type scale.
    struct FlightObstacle { math::Fixed half_x{}, half_y{}, top{}; };
    std::map<TypeId, FlightObstacle> flight_obstacles;
    // LE-OCCUPY (WLPA-66): a non-obstacle build pad's authored hard footprint as a dynamic collision body: the half extents
    // (the authored Custom_Hard_XExtent / Custom_Hard_YExtent, read like a member's) and the authored collision class. Strictly
    // increasing type; a row only matters for a static root of that type. A pad type with no positive authored extents has no row.
    struct PadBodyBinding { TypeId type{}; math::Fixed half_x{}, half_y{}; units::LandCollisionGroup group{units::LandCollisionGroup::build_pad}; };
    std::vector<PadBodyBinding> pad_bodies;
    // #10887: footprints of the structures a permitted console may place without a pad, ascending type. Empty otherwise.
    std::vector<PadBodyBinding> console_structures;
    // LC-44..53: map objects with no obstacle geometry (reinforcement points): admitted as static roots without an
    // instance occupation. Strictly increasing; a type may not also be a static object.
    std::vector<TypeId> point_objects;
    LandReinforcementRules reinforcement;
    // WLEN-57: companies released by a scripted garrison's disabled-to-enabled transition.
    struct StartingGarrison { TypeId type{}, company{}; std::uint32_t count{}; };
    std::vector<StartingGarrison> starting_garrisons;
    // WGT-103..107 (legacy #3231): the map object types with SPAWN_INDIGENOUS_UNITS, strictly increasing type. `units` is
    // Spawned_Indigenous_Units_Type in authored order, each the bound company that creates it (0: unbound, that pick spawns
    // nothing). Delays are logical frames.
    struct IndigenousSpawner {
        TypeId type{};
        std::vector<TypeId> units;
        std::int64_t quantity{};
        std::uint32_t delay_frames{};
        math::Fixed radius{}, chance{}, leash{};
        bool packs{};
    };
    std::vector<IndigenousSpawner> indigenous_spawners;
    [[nodiscard]] const IndigenousSpawner* indigenous_spawner(TypeId type) const noexcept {
        const auto found = std::lower_bound(indigenous_spawners.begin(), indigenous_spawners.end(), type,
            [](const IndigenousSpawner& row, const TypeId key) { return row.type < key; });
        return found != indigenous_spawners.end() && found->type == type ? &*found : nullptr;
    }
    // LC-21: only non-neutral factors on bound physical recipients. Rebound on restore.
    std::map<TypeId, math::Fixed> cover_damage_factors{};
    // WLAB-01..11 (#3238): the effects the land ability switch calls, by kind. Code, not data: it is not part of the content
    // identity and is not saved. Null (or a kind without a row) means that kind has no effect yet and fails closed.
    std::shared_ptr<const LandAbilityEffects> ability_effects;
    std::map<TypeId, std::vector<LandAttackProfile>> attacks;
    std::vector<TypeId> telekinesis_targets, stunnable_types, earthquake_targets, destroy_stunned_over_water;
    std::map<TypeId, LandBurnRule> burning; // LR11-38: combustible physical types
    std::map<TypeId, LandWanderRule> wanderers; // WLEN-46: physical types with INDIGENOUS_UNIT
    std::map<TypeId, LandDeathBlast> death_blasts; // WLEN-48: physical types whose death can scare indigenous units
    std::map<TypeId, std::uint32_t> lightning_bodies; // WLAB-42: frames until a struck body leaves; absent: it outlasts every cast
    std::vector<TypeId> flame_models; // LR11-25: resolved physical models, sorted by type
    [[nodiscard]] const LandAttackProfile* attack(TypeId type, AbilityKind kind, bool charged = false) const {
        const auto found = attacks.find(type);
        if (found != attacks.end())
            for (const auto& entry : found->second)
                if (entry.kind == kind && (entry.charge_frames != 0) == charged
                    && (kind != AbilityKind::none || entry.style == LandAttackStyle::earthquake))
                    return &entry;
        return nullptr;
    }
    // LC-71: an authored zero arms a hold. An unbound start cannot arm one.
    std::optional<std::int64_t> domination_services{};
    LandBombardmentRules bombardment; // LC-64..68
    LandBombingRules bombing;         // LC-58..63
    // WLEN-01/02: the map's environment records in map order. Empty: the battle has no environment and saves none.
    std::vector<LandEnvironment> environments;
    // WLEN-06/07: the weather scenarios those records name. A record naming none of them has no weather.
    std::vector<LandWeatherScenario> weather;
    LandWeatherEffects weather_effects; // WLEN-16..19
};

struct EconomyRules;
struct DurabilityTable;
struct AbilityTable;
// The command names the completed type. Only a fixed pad's actual construction
// offer can supply the link and the hard footprint used at the cursor.
// #10887: the footprint of a structure the console may place on open ground, or null.
[[nodiscard]] const LandSessionContent::PadBodyBinding* land_console_freestanding(const LandSessionContent& land,
    const EconomyRules& economy, const DurabilityTable& durability, const AbilityTable& abilities, TypeId type);
[[nodiscard]] const LandSessionContent::PadBodyBinding* land_console_structure(const LandSessionContent& land,
    const EconomyRules& economy, const DurabilityTable& durability, const AbilityTable& abilities,
    TypeId station, FactionId faction, TypeId type);
[[nodiscard]] bool land_console_company(const LandSessionContent& land, const LandCompanyBinding& binding,
    const EconomyRules& economy);

} // namespace eawr::sim::tactical
