#pragma once

// The original FoC tactical space AI hosted in a tactical session (#79,
// docs/behaviour/foc-tactical-ai.md "#79 host"). Each AI player runs its
// retail space freestore script (BusyTacticalFreeStore) in the authoritative
// Lua runtime, driven as the FoC engine drives it: Base_Definitions, a `main`
// thread pumped every ServiceRate seconds, On_Unit_Service for each freestore
// unit every UnitServiceRate seconds. Its engine calls read an immutable view
// of the completed tick; its orders become the next tick's replay commands
// (ScriptedTacticalSession), so scripts never touch the world.
//
// With the map bounds and the AI XML (#449) the goal system runs the retail space plans
// beside the freestore (docs/behaviour/foc-tactical-ai.md "Goal system"); what the plans call
// that is not hosted is listed by unsupported_plan_calls().

#include "eawr/core/result.hpp"
#include "eawr/script/foc/ai_diagnostics.hpp"
#include "eawr/script/foc/galactic_context.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/authoritative/letter_box.hpp"
#include "eawr/script/authoritative/tactical_bridge.hpp"
#include "eawr/script/authoritative/tactical_scoring.hpp"
#include "eawr/script/numeric/lua_number.hpp"
#include "eawr/sim/tactical/ai_level.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <array>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <variant>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace eawr::script::foc {

struct StoryPlotLink;
// FC-76: synchronized scoring seconds use single-precision integer conversion
// and division, then widen exactly for Lua. Distinct from the mode clock.
[[nodiscard]] numeric::LuaNumber scoring_seconds(std::uint64_t frame) noexcept;

// Host handle kinds (Handle::kind) of the FoC wrappers.
inline constexpr std::uint32_t handle_game_object = 1; // id: entity ID
inline constexpr std::uint32_t handle_player = 2;      // id: player ID
inline constexpr std::uint32_t handle_type = 3;        // id: type ID (object type CRC)
inline constexpr std::uint32_t handle_type_list = 4;   // id: WeightedTypeList, setup only
inline constexpr std::uint32_t handle_reinforce_block = 21; // id: the reinforcement's base script reference (Reinforce_Unit, #8632)
inline constexpr std::uint32_t handle_order_block = 22; // id: ai::block_id of the object order it waits on (TL-28)
inline constexpr std::uint32_t handle_galactic_planet = 10; // id: galactic planet ID (FindPlanet.Get_All_Planets in a campaign battle)
inline constexpr std::uint32_t handle_position = 9;    // id: binary32 bits of planar x (high word) and y (low word)
inline constexpr std::uint64_t first_object_instance = std::uint64_t{1} << 36;

// Script commands the bindings issue (ScriptCommand::verb), translated to tactical orders.
inline constexpr std::string_view verb_move = "foc.move";     // issuer, unit, x, y, z
inline constexpr std::string_view verb_suspend_locomotor = "foc.suspend_locomotor"; // issuer, unit, bool
inline constexpr std::string_view verb_face = "foc.face";     // issuer, unit, x, y, z
inline constexpr std::string_view verb_attack = "foc.attack"; // issuer, unit, target
// #452 orders (space-orders OR-12, OR-14): issuer, unit, then a target object or x, y, z.
inline constexpr std::string_view verb_attack_move = "foc.attack_move";
inline constexpr std::string_view verb_guard = "foc.guard";
inline constexpr std::string_view verb_buy = "foc.buy";
inline constexpr std::string_view verb_create_object = "foc.create_object"; // SSU-03: issuer, type, position, owner, identity
inline constexpr std::string_view verb_pad_build = "foc.pad_build";
inline constexpr std::string_view verb_pad_sell = "foc.pad_sell"; // issuer, unit (WBP-30: Lua Sell)
inline constexpr std::string_view verb_credit_grant = "foc.credit_grant";
inline constexpr std::string_view verb_reservation_debit = "foc.reservation_debit";
inline constexpr std::string_view verb_script_debit = "foc.script_debit"; // WGA-100 (#10169): a script debit, not the AI's own
inline constexpr std::string_view verb_campaign_credit_release = "foc.campaign_credit_release"; // issuer, credits; negative: all (WGA-54)
inline constexpr std::string_view verb_reinforce = "foc.reinforce";
inline constexpr std::string_view verb_ability = "foc.ability"; // issuer, unit, AbilityKind, AbilityAction (#76)
inline constexpr std::string_view verb_reveal_all = "foc.reveal_all"; // issuer, player (V-20)
inline constexpr std::string_view verb_fog_reveal = "foc.fog_reveal"; // issuer, player, x, y, inner, outer, reveal handle (V-25)
inline constexpr std::string_view verb_fog_undo_reveal = "foc.fog_undo_reveal"; // issuer, reveal handle (V-25)
inline constexpr std::string_view verb_special_fire = "foc.special_fire"; // issuer, source, target, admission (WSW-40/41)
inline constexpr std::string_view verb_tactical_superweapon = "foc.tsw_request"; // issuer, unit, stage (TswStage as a number; TSW-07, legacy #1713)
inline constexpr std::string_view verb_make_invulnerable = "foc.make_invulnerable"; // issuer, unit, enabled (TL-03)
inline constexpr std::string_view verb_set_cannot_be_killed = "foc.set_cannot_be_killed"; // issuer, unit, enabled (SCK-01)
inline constexpr std::string_view verb_override_max_speed = "foc.override_max_speed"; // issuer, unit, number | false (SMS-01)
inline constexpr std::string_view verb_disable_capture = "foc.disable_capture"; // issuer, unit, disable (SCP-01)
inline constexpr std::string_view verb_enable_behavior = "foc.enable_behavior"; // issuer, unit, behaviour number, enabled (TL-29)
inline constexpr std::string_view verb_prevent_opportunity_fire = "foc.prevent_opportunity_fire"; // issuer, unit, prevent (POF-01)
inline constexpr std::string_view verb_set_targeting_set = "foc.set_targeting_set"; // issuer, unit, set index (WTA-21, EX-59)
inline constexpr std::string_view verb_despawn = "foc.despawn"; // issuer, unit (#7886)
inline constexpr std::string_view verb_stop = "foc.stop"; // issuer, unit (TL-21: Lua Stop, the player's stop order)
inline constexpr std::string_view verb_force_recharge = "foc.force_recharge"; // issuer, unit, AbilityKind, frames or -1 (TL-23)
inline constexpr std::string_view verb_stance = "foc.stance"; // issuer, player, other, ally (TL-24: Make_Ally / Make_Enemy)
inline constexpr std::string_view verb_teleport_and_face = "foc.teleport_and_face"; // issuer, unit, target unit
inline constexpr std::string_view verb_teleport_position = "foc.teleport_position"; // issuer, unit, x, y, z (Lua Teleport)
inline constexpr std::string_view verb_face_immediate = "foc.face_immediate"; // issuer, unit, x, y, z
// OR-29/WTA-28: the attack positioning detour of a unit attacking a unit; issuer, unit, x, y, z.
inline constexpr std::string_view verb_attack_detour = "foc.attack_detour";
inline constexpr std::string_view verb_reset_ability_counter = "foc.reset_ability_counter"; // issuer, unit
inline constexpr std::string_view verb_poll_creations = "foc.poll_creations"; // issuer, {creation references} (TL-20: IsFinished)
inline constexpr std::string_view verb_hide = "foc.hide"; // issuer, unit, hidden
inline constexpr std::string_view verb_hide_sub_object = "foc.hide_sub_object"; // object, hidden, mesh name; presentation only
inline constexpr std::string_view verb_hide_sound = "foc.hide_sound"; // object, hidden; presentation only
inline constexpr std::string_view verb_hyperspace_in = "foc.hyperspace_in"; // issuer, unit, frames (Lua Cinematic_Hyperspace_In)
inline constexpr std::string_view verb_cancel_hyperspace = "foc.cancel_hyperspace"; // issuer, unit, zero placeholder (Lua Cancel_Hyperspace)
inline constexpr std::string_view verb_selectable = "foc.selectable"; // issuer, unit, selectable (Lua Set_Selectable)
inline constexpr std::string_view verb_garrison_spawn = "foc.garrison_spawn"; // issuer, unit, bool (Lua Set_Garrison_Spawn)
inline constexpr std::string_view verb_garrison_enter = "foc.garrison_enter"; // issuer, squad, host (Lua Garrison)
inline constexpr std::string_view verb_garrison_leave = "foc.garrison_leave"; // issuer, host, squad or true for all (Lua Leave_Garrison, Eject_Garrison)
inline constexpr std::string_view verb_force_weather = "foc.force_weather"; // issuer (Lua Force_Weather, land only)
inline constexpr std::string_view verb_prevent_ai_usage = "foc.prevent_ai_usage"; // issuer, unit, excluded (Lua Prevent_AI_Usage)
inline constexpr std::string_view verb_prevent_all_fire = "foc.prevent_all_fire"; // issuer, unit, enabled
inline constexpr std::string_view verb_change_owner = "foc.change_owner"; // issuer, unit, new owner player
inline constexpr std::string_view verb_take_damage = "foc.take_damage"; // issuer, unit, amount[, HardPoints index] (HD-30)
// WST-55: Lua Story_Event(name[, object]) in a story battle: the name, then the object's type name or nil. The battle's story
// runtime takes it out of the service report in command order; it never reaches the world.
inline constexpr std::string_view verb_story_event = "foc.story_event";
// WST-45: a story reward on the battle world (ScriptStoryPayload): issuer player, action, player, flag.
inline constexpr std::string_view verb_story_world = "foc.story_world";
// OA-05 / GA-07 (Resume_Hyperspace_In): the story battle host releases its held opening arrival; any other battle ignores it.
inline constexpr std::string_view verb_resume_arrival = "foc.resume_arrival";
// The object FogOfWar.Reveal answers; its Undo_Reveal is the only method.
inline constexpr std::uint32_t handle_fog_reveal = 21;
// legacy #6634 (HCB-75): Letter_Box_In / Letter_Box_Out from a tactical script, a presentation verb: "in" or "out", then the seconds as
// text. It never reaches the world (ScriptedTacticalSession::register_presentation_verb); the viewer draws the battle bands.
inline constexpr std::string_view verb_letter_box = authoritative::verb_tactical_letter_box;
inline constexpr std::string_view verb_lock_controls = "foc.lock_controls";
// Lua batch B (OPC-01..OPC-15, docs/behaviour/object-presentation-calls.md): the audio, music, movie, camera, fog, GUI, radar-blip and
// particle calls of a battle script are one presentation verb. Arguments are text: the Lua call name, then the call's own words
// (numbers as decimal text, a position as three raw fixed-point integers, an object as its ID). It never reaches the world, the
// replay, a save or a hash; the viewer plays or draws it.
inline constexpr std::string_view verb_presentation_call = "foc.presentation_call";
inline constexpr std::string_view verb_campaign_retreat = "foc.campaign_retreat"; // issuer, owning campaign translates

// Event producer of the engine side (EventKey::producer).
inline constexpr std::uint32_t producer_foc_engine = authoritative::first_simulation_producer;
// WST-55: the calls a story battle's runtime makes on its story script (Base_Definitions, main, Story_Event_Trigger).
inline constexpr std::uint32_t producer_foc_story = authoritative::first_simulation_producer + 3;
// The story script of a story battle: one instance, between the plan and object instance ranges.
inline constexpr std::uint64_t story_battle_instance = std::uint64_t{1} << 35;

// A weapon hardpoint of a type as the AI threat grid reads it (#449, PG-02).
struct AiWeapon {
    std::uint32_t hardpoint{};           // HardPoints index
    numeric::LuaNumber combat_power{};   // its share of the type's AI_Combat_Power
    numeric::LuaNumber range{};          // Fire_Range_Distance
    bool targetable{};
    bool destroyable{};
    std::optional<sim::math::Vec3> offset{}; // PG-02: a destroyable hardpoint's point in the unit frame, where its zone centres
};

// PE-38: the value `HardPointType[name]` stands for in a perception equation (upper-case name): Engine 0,
// Shield_Generator 1, Gravity_Well 2, Fighter_Bay 3, Tractor_Beam 4, Weapon_Laser 5, Weapon_Missile 6,
// Weapon_Torpedo 7, Weapon_Ion_Cannon 8, Weapon_Mass_Driver 9, Weapon_Special 10 and Dummy_Art 12. An
// ENABLE_SPECIAL_ABILITY hardpoint has the value 11, which no name gives. Nullopt for any other name.
[[nodiscard]] inline std::optional<std::int32_t> hard_point_type_value(std::string_view name) noexcept {
    constexpr std::array<std::pair<std::string_view, std::int32_t>, 12> names{{
        {"ENGINE", 0}, {"SHIELD_GENERATOR", 1}, {"GRAVITY_WELL", 2}, {"FIGHTER_BAY", 3}, {"TRACTOR_BEAM", 4},
        {"WEAPON_LASER", 5}, {"WEAPON_MISSILE", 6}, {"WEAPON_TORPEDO", 7}, {"WEAPON_ION_CANNON", 8},
        {"WEAPON_MASS_DRIVER", 9}, {"WEAPON_SPECIAL", 10}, {"DUMMY_ART", 12}}};
    for (const auto& [text, value] : names)
        if (text == name) return value;
    return std::nullopt;
}

// FH-25: one entry of an object weapon's Projectile_Types with the values Should_Switch_Weapons compares.
struct AiProjectile {
    sim::math::Fixed damage{};       // Projectile_Damage
    sim::math::Fixed blast_damage{}; // Projectile_Blast_Area_Damage
    std::string damage_type;         // Damage_Type, upper case
    bool shield_damage{};            // Projectile_Does_Shield_Damage
    bool hitpoint_damage{};          // Projectile_Does_Hitpoint_Damage
};

// A game object type as the AI reads it (from the #65 unit tables).
struct AiType {
    sim::tactical::TypeId type_id{};
    std::string name;                 // XML name, upper case (Get_Name)
    bool decoration{};
    bool lookup_only{}; // SSU-09: loaded only because a script names it; no category team draws on it
    std::string lua_script; // SOS-01: resolved object attachment; independent of type metadata
    // L-32: scaled collidable model bounds, for the wrapper's box query.
    // Get_Bone_Position: the model's skeleton bones (rest pose) in the unit's frame (scaled and turned), skeleton order.
    std::vector<std::pair<std::string, sim::math::Vec3>> bones;
    std::optional<std::array<sim::math::Vec3, 2>> proximity_bounds;
    bool proximity_candidate{true}; // L-32a: Collidable_By_Projectile_Living; without it no box query collects the object
    std::uint64_t category_bits{};    // CategoryMask in GameObjectCategoryType bits
    std::uint64_t property_bits{};    // Property_Flags in GameObjectPropertiesType bits
    std::vector<std::string> abilities; // upper-case ability types
    std::uint32_t projectile_types{}; // 1 with an object weapon, else 0; part of the AI configuration's bytes
    // FH-25: the object weapon's projectile types in authored order, for a type that has at least two of them, and the
    // type's Armor_Type and Shield_Armor_Type, upper case. Read from the unit tables, whose own identity covers them.
    std::vector<AiProjectile> switch_projectiles;
    std::string armor_type, shield_armor_type;
    // WTA-34: the projectile types the unit fires, for Get_All_Projectile_Types: each hardpoint's
    // Fire_Projectile_Type in HardPoints order (0: none), then the object weapon's.
    std::vector<sim::tactical::TypeId> hardpoint_projectiles;
    // Take_Damage(amount, hardpoint name): each HardPoints entry's XML name, collision mesh (both upper case) and
    // whether damage can destroy it, in HardPoints order.
    std::vector<std::string> hardpoint_ids;
    std::vector<std::string> hardpoint_meshes;
    std::vector<bool> hardpoint_destroyable;
    // PE-38: each HardPoints entry's HardPointType value (hard_point_type_value) when it is targetable and destroyable,
    // otherwise -1; HardPointHealth averages the entries of the asked type.
    std::vector<std::int8_t> hardpoint_health_types;
    sim::tactical::TypeId object_projectile{};
    // AI-32/WLD-10: the type's Lua_Script is ObjectScript_PointDefense, which the engine stands in for.
    bool point_defence_script{};
    bool corrupt_systems_script{};    // WHE-67: ObjectScript_IG2000 proximity/area activation
    bool locomotor{};                 // BEHAVIOR_LOCO: it has a motion profile or is a squadron
    bool moves{};                     // TL-16/22, MV-50: it has a locomotor at all (a craft too); the Lua locomotor calls ask this
    bool cancels_hyperspace{};        // TL-17: fighter or simple space locomotor
    bool star_base{};                 // DUMMY_STAR_BASE behaviour
    bool dummy{};                     // DCL-01: current runtime type's Is_Dummy
    bool selectable{};                // WSU-21: SELECTABLE behaviour in the battle domain (Is_Selectable)
    bool space_special_weapon{};     // WSW-47: existing planetary source, available for attachment
    // Goal system and perception inputs (#449).
    bool space_evaluator{};           // Has_Space_Evaluator: a space goal target (GS-10)
    std::uint32_t tech_level{};       // Tech_Level
    std::uint32_t base_level{};       // SAE-02: Base_Level
    numeric::LuaNumber combat_power{};        // AI_Combat_Power (0 when absent)
    numeric::LuaNumber max_attack_distance{}; // Targeting_Max_Attack_Distance
    numeric::LuaNumber min_attack_distance{}; // WTA-36: Targeting_Min_Attack_Distance (0 when absent)
    // WTA-36: Is_Hero. The type's first company unit, else its first squadron unit, else the type
    // itself, is a named hero or a special weapon in space.
    bool hero{};
    bool named_hero{}; // PE-39: the type's own Is_Named_Hero (ContainsHero), not the company-derived `hero`
    // The requested type itself, independent of member scripts and planetary weapon attachments.
    bool generic_hero{}, special_weapon_in_space{}, lobbing_superweapon{};
    numeric::LuaNumber max_speed{};           // Max_Speed
    numeric::LuaNumber soft_radius{};         // Custom_Soft_Footprint_Radius (0 when absent)
    numeric::LuaNumber reveal_range{};        // Space_FOW_Reveal_Range (0 when absent)
    // WTA-28: the half extents of the type's bounds in the plane (project choice: the collision
    // bounds times Scale_Factor, the placement box of PL-02; 0 without one).
    numeric::LuaNumber bounds_half_x{};
    numeric::LuaNumber bounds_half_y{};
    std::vector<AiWeapon> weapons;            // weapon hardpoints, HardPoints order
    std::map<std::uint32_t, numeric::LuaNumber> weapon_damage; // weapon slot -> projectile Damage (DT-02)
    bool squadron{};                          // a squadron company type
    bool targeting{};                         // EX-31: effective TARGETING behavior
    bool craft{};                             // a squadron member type
    std::uint32_t squadron_units{};           // its Squadron_Units count
    sim::tactical::TypeId squadron_unit{};    // its first craft type
    // RGC-113a: the Create_Team_Type container a squadron's battle object stands for; 0 for a squadron without one
    // (the generic team stands for the squadron itself) and for every other type.
    sim::tactical::TypeId represented_type{};
    bool community_property{};              // PE-34: allied ownership counts
    sim::tactical::TypeId constructed_type{}; // PE-34: unfinished representation's completed type
    bool capture_point{};                    // CAPTURE_POINT ownership behavior
    bool ground_structure{};                 // land DUMMY_GROUND_STRUCTURE behavior: a skirmish BaseLevel counts it (PE-21a)
    bool reinforcement_point{};              // GS-11a: positive Reinforcement_Enabling_Radius, a reinforcement point goal target
    bool spawns_squadrons{};                 // SPAWN_SQUADRON behavior (Set_Garrison_Spawn); skirmish and battle tables only
    bool build_pad{};                        // GS-11: type identity, independent of enabled economy
    bool initial_state_visible_under_fow{};  // WNO-13: authored object-goal fog exception
    bool last_state_visible_under_fow{};
    bool never_fogged{};                     // WNO-45: no object fog test hides it
    std::optional<sim::math::Fixed> tactical_cost; // WAS-26: generic cost, distinct from selected effective price
    bool unit_ai{}; // PG-03: authored UNIT_AI behavior admits this type to combat perception
    std::vector<std::uint32_t> previous_base_levels{}; // SAE-02: authored predecessor levels, nearest first
    bool upgrade_object{}; // SSU-03: factory capability, not a production-menu test
    std::optional<sim::math::Fixed> tactical_campaign_cost{}; // SSU-04: positive campaign override
    std::optional<std::int32_t> build_cost{}; // RGC-125: Build_Cost_Credits for Lua; the AI prices with tactical_cost
    // WST-127: the authored Affiliation factions, upper case, for Type.Is_Affiliated_With; none when the producer of the
    // row did not read them (the call then fails instead of answering false).
    std::optional<std::vector<std::string>> affiliations{};
    // HA-03: the type's unit (its first company unit, else its first squadron unit, else the type) is a named or
    // generic hero, or a special weapon in space, and its type has a script of its own (Lua_Script with
    // Execute_Script_On_Type, SOS-34): a hero candidate of a plan that admits it, built or not.
    bool hero_candidate{};
    bool special_weapon_candidate{};
    // HA-03: the same unit names an object script, whatever its type has. Such a type is a candidate only while its
    // object in the free store still runs that script (Host::ended_object_scripts).
    bool hero_object_script{};
    bool special_weapon_object_script{};
};

[[nodiscard]] inline bool never_fogged(const AiType* type) noexcept { return type != nullptr && type->never_fogged; }

// What the defensive abilities read of a projectile type (WTA-34): its category.
inline constexpr std::uint32_t ai_projectile_missile = 1U;
inline constexpr std::uint32_t ai_projectile_rocket = 2U;
inline constexpr std::uint32_t ai_projectile_mptl_rocket = 4U;
struct AiContent {
    std::vector<AiType> types; // the type table in load order: a category team enumerates it in this order (PL-20)
    std::map<sim::tactical::TypeId, std::uint32_t> projectile_categories; // projectile object type -> ai_projectile_* bits
    // FH-25: Damage_To_Armor_Mod by upper-case (damage type, armour type); a pair that is not listed multiplies by 1 (DG-12).
    std::map<std::pair<std::string, std::string>, sim::math::Fixed> armor_multipliers;
    std::map<std::string, std::uint64_t, std::less<>> categories; // upper-case name -> bit
    std::map<std::string, std::uint64_t, std::less<>> properties; // upper-case name -> bit
    // WTA-21: upper-case Priority_Set name -> its index in the combat table (the unit tables' index): the sets a plan's
    // or object's Set_Targeting_Priorities can name.
    std::map<std::string, std::uint32_t, std::less<>> priority_sets;
    // PE-22a: type -> authored Additional_Population_Capacity, the nonzero rows of the battle's land reinforcement rules (LC-48).
    std::map<sim::tactical::TypeId, std::int64_t> population_capacities;
    // RGC-112: canonical name -> existing TypeId, sorted and shared across fresh sessions.
    std::shared_ptr<const std::vector<std::pair<std::string, sim::tactical::TypeId>>> catalog_types{};
    // GA-20: TypeId -> effective Tech_Level (0 without the tag) of every registered type, sorted by id: a script also holds
    // types without an AiType row (projectiles, map props). One row per id, the selected unit's where names share one.
    std::shared_ptr<const std::vector<std::pair<sim::tactical::TypeId, std::int32_t>>> catalog_tech_levels{};
};

// WTA-45..47: the multipliers one AI player's difficulty adjustment sets. 1 (and sleep 0) is Normal.
// Plain numbers, no engine or presentation types: the AI service, the production rules and the
// unit and damage setup all read the same resolved value.
struct AiDifficultyAdjustment {
    numeric::LuaNumber health{1};            // Health_Multiplier
    numeric::LuaNumber shield{1};            // Shield_Multiplier
    numeric::LuaNumber damage{1};            // Damage_Multiplier
    numeric::LuaNumber space_build_time{1};  // Space_Build_Time_Multiplier
    numeric::LuaNumber credit{1};            // Credit_Multiplier
    numeric::LuaNumber space_contrast{1};    // Space_AI_Contrast_Multiplier
    numeric::LuaNumber space_goal_cycle_sleep{0}; // Space_AI_Goal_Cycle_Sleep_Duration, seconds
    numeric::LuaNumber land_build_time{1};   // Land_Build_Time_Multiplier (#3780)
    numeric::LuaNumber land_contrast{1};     // Land_AI_Contrast_Multiplier
    numeric::LuaNumber land_goal_cycle_sleep{0}; // Land_AI_Goal_Cycle_Sleep_Duration, seconds
};

// The AI player types' Difficulty_Adjustments (level -> entry name) and the difficulty entries of
// difficultyadjustments.xml, read from the same frozen mounted XML as AiSetup::xml. resolve() is the
// one place a tactical player's level becomes its adjustment: player type -> level -> entry. A level
// the type authors no entry for, or an unknown type, gets the engine's dummy adjustment: every
// multiplier 1 (not the Normal entry).
class AiDifficultyTable final {
public:
    [[nodiscard]] static core::Result<AiDifficultyTable> load(
        const std::map<std::string, std::string, std::less<>>& xml);
    // `player_type` is an AIPlayerType name, any case.
    [[nodiscard]] AiDifficultyAdjustment resolve(std::string_view player_type, sim::tactical::AiLevel level) const;
    // The entry names a player type maps Easy, Normal and Hard to, as authored in difficultyadjustments.xml; a level
    // the type does not author, or whose entry the file lacks, is an empty name. An unknown type gives three.
    [[nodiscard]] std::array<std::string, 3> level_entries(std::string_view player_type) const;

private:
    struct Data;
    std::shared_ptr<const Data> data_;
};

struct AiPlayer {
    sim::tactical::PlayerId player{};
    // The faction identifier: upper case in a battle, as authored in a campaign (it is part of the saved AI configuration).
    // Scripts always see it in upper case (Get_Faction_Name, GA-10) and name it in any case (Find_Player).
    std::string faction;
    bool neutral{};      // the faction's neutral flag (FH-20)
    bool ai{};           // runs the freestore
    std::string player_type; // AIPlayerType name (AI-11), e.g. BasicEmpire; empty: no goal system
    bool human{}; // active human lobby player; non-playable faction players are not humans
    sim::tactical::AiLevel difficulty{}; // WTA-47: a lobby AI's level (#735)
    std::string name{}; // RGC-126: stored player display name, independent of faction
    // SOS-48: the player holds an AI player type (a profile), so object scripts can ask its perception and make it an actor (TL-27),
    // also while a human gives its orders. It runs nothing by itself. Derived from the start's data: neither saved nor part of the closure.
    bool profile{};
};

// SSU-11: a campaign faction and its battle player ID.
struct AiCampaignPlayer {
    std::string faction; // upper case
    sim::tactical::PlayerId player{};
    bool profile{}; // TL-27: the campaign gives it an AI player type
};

// The tactical map's extent as the AI's perception grid covers it (#449, PG-01).
struct AiBounds {
    numeric::LuaNumber left{};
    numeric::LuaNumber top{};
    numeric::LuaNumber right{};
    numeric::LuaNumber bottom{};
};

// WLAI-05 (legacy #3208): one authored AI hint zone of a land map, in map order. Its centre is the map's binary32 value
// widened exactly; its cells are land cells (row << 16) + column, ascending.
struct AiZone {
    std::string name;
    numeric::LuaNumber x{}, y{};
    std::vector<std::uint32_t> cells;
};

// The land map's hint zones with the cell-to-zone lookup of the land grid (cell centres at index times the pitch,
// LR3-16). Immutable, built once per setup and never saved: a restored AI finds a zone target's zone by its index again.
struct AiLandZones {
    sim::math::Fixed spacing{};
    std::uint32_t width{}, height{};
    std::vector<AiZone> zones;
    // Per land cell (row-major), the first zone in map order that holds it, -1 when none (LR10-16).
    std::vector<std::int32_t> cell_zone;
    // The zone of the land cell under (x, y); none outside the grid or outside every zone.
    [[nodiscard]] std::optional<std::size_t> zone_at(sim::math::Fixed x, sim::math::Fixed y) const noexcept;
};
[[nodiscard]] std::shared_ptr<const AiLandZones> make_land_zones(std::vector<AiZone> zones, sim::math::Fixed spacing,
    std::uint32_t width, std::uint32_t height);

// The GC tactical perception inputs of the M2 fixture (m2-skirmish.md SK-41 to SK-45).
struct AiPerception {
    bool campaign_game{true}; // Game.IsCampaignGame (SK-41)
    bool defender{false};     // Variable_Self.IsDefender (SK-43)
    int base_level{1};        // Variable_Self.BaseLevel (SK-44)
    bool land_control_game{false}; // Game.IsLandControlGame: the capture-control-points land skirmish (PE-20a)
    std::optional<sim::tactical::PlayerId> campaign_defender;
    std::optional<sim::tactical::PlayerId> campaign_attacker; // PE-06: the conflict's attacking player
};

// What the goal system did (#449): a line per plan event (the eye check's per-plan timeline and
// the headless plan test) and the Lua cost of every tick. Written serially at the tick barrier.
struct PlanEvent {
    std::uint64_t tick{};
    sim::tactical::PlayerId player{};
    std::string plan;   // script name, e.g. flankplan
    std::string goal;   // goal type, upper case
    std::string target; // OBJECT_<id> or CELL_<x>_<y>
    std::string event;  // started, produce, produced, order, event, finished, failed
    std::string detail;
};

struct AiTickCost {
    std::uint64_t tick{};
    std::int64_t freestore_instructions{};
    std::int64_t plan_instructions{};
    std::uint32_t plan_instances{};
    // #957: the tick's scheduled AI work, counted (deterministic, unlike wall-clock time).
    std::uint32_t goals_evaluated{}; // (goal function, target) pairs the proposal pass scored
    std::uint32_t maintenances{};    // goal set maintenance passes run (all players)
    std::uint32_t plans_attached{};  // plan script instances created
    std::uint32_t plans_deferred{};  // plans waiting for a later tick's attach budget at the tick's end
    std::uint32_t plans_pumped{};    // plan instances pumped by the planning service
    std::uint32_t freestore_runs{};  // freestore script instances that ran (all players)
    std::uint32_t reinforcement_candidates{};
    std::uint64_t reinforcement_search_ns{}; // wall-clock diagnostics only; never hashed
    std::uint32_t object_instances{}; // SOS-42: active attachments, separate from AI plans
    std::uint32_t object_turn_due_ticks{}, object_turn_rows{}; // diagnostic work, never hashed
    std::uint32_t object_pumps{};     // SOS-42: strictly due object services
};

// #957 (owner decision on #896): how the AI's scheduled plan, goal and freestore work is spread
// over ticks. `faithful` is FoC's own schedule: every system of every AI player starts on frame 0,
// so the players' services coincide, and a goal pass attaches all its plans on the tick it ends.
// `staggered` (the project's rule, docs/behaviour/foc-tactical-ai.md SCH-01 to SCH-05) gives each
// AI player a phase of its position among the AI players and attaches at most `attach_per_tick`
// plan scripts a tick, in order, carrying the rest to the next ticks.
struct AiSchedule {
    enum class Mode : std::uint8_t { faithful, staggered };
    Mode mode{Mode::staggered};
    std::uint32_t attach_per_tick{1};
};

// #957 (SCH-02): which of a player's goal, planning and execution services ran at a frame, one row
// per player and frame with any of them, so a test sees the players' service phases directly.
struct AiServiceEvent {
    std::uint64_t frame{};
    sim::tactical::PlayerId player{};
    bool goals{};
    bool planning{};
    bool execution{};
};

// #1702: what the proposal pass decided about (goal, outcome, reason), folded when AiSetup::trace_proposals
// is set. One row per (player, goal, event, reason); the first tick, the last tick, a few targets and the
// first full trace (the equation lookups with their values or why one was unavailable) are kept.
inline constexpr std::string_view proposal_trace_plan = "proposal";
struct AiProposalSummary {
    sim::tactical::PlayerId player{};
    std::string goal, event, reason;
    std::uint64_t count{}, first_tick{}, last_tick{};
    std::vector<std::string> targets; // the first few distinct targets
    std::string example_detail;       // the trace of the first occurrence
};

// #1702: the Script_* evaluator host's counters (observer output; not part of any decision or save).
struct AiEvaluatorStats {
    std::uint64_t calls{}, memo_hits{}, failures{}, modules_loaded{}, instructions{};
};

struct AiJournal {
    // Serial barrier owner only. GC decisions never read these observer rows
    // during a phase. Defer intents rather than copy retained history: folding
    // proposals and bounded diagnostic eviction cannot be undone by truncation.
    class PhaseSavepoint;
    AiJournal() = default;
    AiJournal(const AiJournal& other)
        : plans(other.plans), evaluators(other.evaluators), proposals(other.proposals),
          costs(other.costs), services(other.services), plans_dropped(other.plans_dropped),
          costs_dropped(other.costs_dropped), services_dropped(other.services_dropped) {}
    AiJournal& operator=(const AiJournal& other) {
        if (this == &other) return *this;
        if (phase_) throw std::logic_error("cannot replace an active AI journal");
        plans = other.plans; evaluators = other.evaluators; proposals = other.proposals;
        costs = other.costs; services = other.services;
        plans_dropped = other.plans_dropped; costs_dropped = other.costs_dropped;
        services_dropped = other.services_dropped;
        return *this;
    }
    [[nodiscard]] std::unique_ptr<PhaseSavepoint> begin_phase();
    std::vector<PlanEvent> plans;
    AiEvaluatorStats evaluators;
    std::map<std::string, AiProposalSummary> proposals;
    std::vector<AiTickCost> costs;
    std::vector<AiServiceEvent> services;
    // Lifetime overflow counts; diagnostic clearing/restoring does not save them.
    std::uint64_t plans_dropped{};
    std::uint64_t costs_dropped{};
    std::uint64_t services_dropped{};
    void append_plan(PlanEvent row) {
        if (phase_) { phase_->emplace_back(PlanIntent{PlanKind::normal, std::move(row)}); return; }
        append_plan_now(std::move(row));
    }
    // Preserve the existing raw diagnostic path (including proposal rows).
    void append_raw_plan(PlanEvent row) {
        if (phase_) { phase_->emplace_back(PlanIntent{PlanKind::raw, std::move(row)}); return; }
        plans.push_back(std::move(row));
    }
    void set_evaluators(AiEvaluatorStats row) {
        if (defer(row)) return;
        evaluators = row;
    }
    void fold_proposal(PlanEvent row) {
        if (phase_) { phase_->emplace_back(PlanIntent{PlanKind::fold, std::move(row)}); return; }
        fold_proposal_now(std::move(row));
    }
    void append_cost(AiTickCost row) {
        if (defer(row)) return;
        append_ai_diagnostic(costs, costs_dropped, std::move(row));
    }
    void append_service(AiServiceEvent row) {
        if (defer(row)) return;
        append_ai_diagnostic(services, services_dropped, std::move(row));
    }
private:
    enum class PlanKind { normal, raw, fold };
    struct PlanIntent { PlanKind kind; PlanEvent row; };
    using Intent = std::variant<PlanIntent, AiTickCost, AiServiceEvent, AiEvaluatorStats>;
    std::vector<Intent>* phase_{};
    template<class T> bool defer(T&& row) {
        if (!phase_) return false;
        phase_->emplace_back(std::forward<T>(row));
        return true;
    }
    void append_plan_now(PlanEvent row) {
        if (row.plan == proposal_trace_plan) { fold_proposal_now(std::move(row)); return; }
        append_ai_diagnostic(plans, plans_dropped, std::move(row));
    }
    void fold_proposal_now(PlanEvent row) {
        // The reason is "<reason>" or "<reason> | <blocker>": the part before the trace detail.
        const std::string key = std::to_string(row.player) + '|' + row.goal + '|' + row.event + '|' + row.detail.substr(0, row.detail.find('\n'));
        constexpr std::size_t kept_rows = 4096;
        if (proposals.size() >= kept_rows && !proposals.contains(key)) return;
        auto [found, inserted] = proposals.try_emplace(key);
        auto& summary = found->second;
        if (inserted) {
            summary.player = row.player; summary.goal = row.goal; summary.event = row.event;
            summary.reason = row.detail.substr(0, row.detail.find('\n'));
            const auto trace = row.detail.find('\n');
            summary.example_detail = trace == std::string::npos ? std::string() : row.detail.substr(trace + 1);
            summary.first_tick = row.tick;
        }
        summary.last_tick = row.tick;
        ++summary.count;
        constexpr std::size_t kept_targets = 6;
        if (summary.targets.size() < kept_targets
            && std::find(summary.targets.begin(), summary.targets.end(), row.target) == summary.targets.end())
            summary.targets.push_back(row.target);
    }
};

// The journal outlives its token and must not be moved during the phase.
// Destruction discards unpublished intents. Commit is the final publication
// step after deterministic callbacks; allocation failures remain infrastructure
// failures and must refuse the session rather than attempt provider retirement.
class AiJournal::PhaseSavepoint final {
public:
    PhaseSavepoint(const PhaseSavepoint&) = delete;
    PhaseSavepoint& operator=(const PhaseSavepoint&) = delete;
    ~PhaseSavepoint() { rollback(); }
    [[nodiscard]] std::size_t pending_intents() const noexcept { return intents_.size(); }
    void rollback() noexcept {
        if (!owner_) return;
        owner_->phase_ = nullptr;
        owner_ = nullptr;
        intents_.clear();
    }
    void commit() {
        if (!owner_) throw std::logic_error("AI journal phase already settled");
        auto* journal = owner_;
        journal->phase_ = nullptr;
        owner_ = nullptr;
        for (auto& intent : intents_) std::visit([journal](auto& row) {
            using T = std::decay_t<decltype(row)>;
            if constexpr (std::is_same_v<T, PlanIntent>) {
                switch (row.kind) {
                case PlanKind::normal: journal->append_plan_now(std::move(row.row)); break;
                case PlanKind::raw: journal->plans.push_back(std::move(row.row)); break;
                case PlanKind::fold: journal->fold_proposal_now(std::move(row.row)); break;
                }
            } else if constexpr (std::is_same_v<T, AiTickCost>) journal->append_cost(std::move(row));
            else if constexpr (std::is_same_v<T, AiServiceEvent>) journal->append_service(std::move(row));
            else journal->set_evaluators(row);
        }, intent);
        intents_.clear();
    }
private:
    explicit PhaseSavepoint(AiJournal& owner) : owner_(&owner) { owner.phase_ = &intents_; }
    AiJournal* owner_;
    std::vector<Intent> intents_;
    friend struct AiJournal;
};
inline std::unique_ptr<AiJournal::PhaseSavepoint> AiJournal::begin_phase() {
    if (phase_) throw std::logic_error("nested AI journal phase");
    return std::unique_ptr<PhaseSavepoint>(new PhaseSavepoint(*this));
}

// The reference namespace of map hint objects: bit 62 of an object reference, below the script-creation bit and above any
// physical object ID. A hint object is a hidden, view-only row of the script world (the map's own marker), never a
// simulation entity, so saves, checkpoints and content digests do not see it.
inline constexpr sim::EntityId hint_object_namespace = sim::EntityId{1} << 62;
// BHR-07: the references of AiSetup::map_objects, a part of the hint namespace the hint list never reaches.
inline constexpr sim::EntityId map_object_namespace = hint_object_namespace | (sim::EntityId{1} << 40);
// True for a reference inside the hint-object namespace (never a script-creation reference, bit 63).
// #10843: the status particle objects of invulnerability and heal deliveries, rows of the script world only (inside the
// hint namespace: no order or AI selection takes them).
inline constexpr sim::EntityId status_object_namespace = hint_object_namespace | (sim::EntityId{1} << 41);
[[nodiscard]] constexpr bool is_hint_object(const sim::EntityId id) noexcept {
    return (id & hint_object_namespace) != 0 && (id & sim::tactical::script_creation_namespace) == 0;
}

// One battle object that carries a hint string (an object of a HINT-behavior type: map markers and props, plus
// script-spawned teams). Find_Hint and Find_All_Objects_With_Hint search this list in creation order. An entry only
// answers a lookup while its object is live in the world view; a map hint object (entity inside hint_object_namespace)
// is live for the whole battle through the view's hint rows.
struct AiHintObject {
    sim::tactical::TypeId type{};   // the object's original type
    std::string hint;               // compared without case
    sim::EntityId entity{};
    // Map hint objects only: where the placement stands. Absent for an entry whose object is a physical entity.
    std::optional<sim::math::Vec3> position;
    sim::math::Quat rotation{sim::math::identity_quat()};
    // MAT-23: the object script a map object that is no unit runs (its type's Lua_Script), blank when it runs none.
    std::string lua_script{};
};

// L-55 (#8532): a campaign battle's GlobalValue registry continues the campaign's, one store per game. The campaign owner
// implements this link; the battle's AI host reads the seed at a fresh start and publishes its registry whenever it can
// have changed (after the start, after a restore, after a service that wrote it); the owner writes the last published
// registry back into the campaign's at the child-ending barrier.
class CampaignGlobals {
public:
    using Values = std::map<std::string, authoritative::Value>;
    virtual ~CampaignGlobals() = default;
    // The campaign's registry as the battle starts fresh (a restored battle has its own saved registry).
    [[nodiscard]] virtual Values seed() const = 0;
    virtual void publish(Values battle) = 0;
};

// The field kinds Find_Nearest_Space_Field selects: the bits of retail's space obstacle kind for an asteroid field, an ion storm and
// a nebula. A type's kinds come from its footprint, the table the simulation's contact damage and avoidance read.
inline constexpr std::uint8_t ai_space_field_asteroid = 0x04;
inline constexpr std::uint8_t ai_space_field_ion_storm = 0x08;
inline constexpr std::uint8_t ai_space_field_nebula = 0x10;

struct AiSetup {
    // #3780: selects the goal mode, plan directory, templates and freestore tag; space is the default.
    sim::tactical::BattleDomain domain{sim::tactical::BattleDomain::space};
    AiContent content;
    std::shared_ptr<const std::set<std::string>> sfx_event_names;
    std::vector<AiPlayer> players; // every session player
    AiPerception perception;
    std::uint64_t seed{};
    AiSchedule schedule;
    bool allow_special_weapons{true}; // WSW-47: frozen match admission for source proposals
    // The freestore script (AIPlayerType SpaceFreeStore, SK-40).
    std::string freestore_module = "Data/Scripts/FreeStore/BusyTacticalFreeStore.lua";
    // The goal system (#449): the map extent, and the AI XML by logical path (required_xml()).
    // Without bounds or XML only the freestore runs, as in #79.
    std::optional<AiBounds> bounds;
    // GS-10a: the box the space region targets cover (the map's camera box); the map extent above when unset.
    std::optional<AiBounds> cell_bounds;
    std::map<std::string, std::string, std::less<>> xml;
    // Where the goal system writes its journal; none when null.
    std::shared_ptr<AiJournal> journal;
    // #1702: with a journal, fold every goal's proposal decisions (made, rejected and why) into
    // AiJournal::proposals. Observer output only; no decision reads it.
    bool trace_proposals{false};
    // WGT-33: the return/retreat owner supplies eligibility from this completed
    // snapshot and constructs the ordinary admitted retreat order. Both required.
    std::function<bool(const sim::tactical::TacticalSnapshot&, sim::tactical::PlayerId)> campaign_can_retreat;
    std::function<core::Result<authoritative::TacticalOrder>(sim::tactical::PlayerId)> campaign_retreat_order;
    // WGA-80/81: the campaign owner rebuilds this retained-parent query before
    // child initialization/load resume; it reads without servicing the parent.
    std::function<GalacticContextAnswer(std::string_view, sim::tactical::PlayerId)> evaluate_in_galactic_context;
    // FD-71: owned authoritative scoring, distinct from the derived results view.
    std::shared_ptr<authoritative::TacticalScoring> scoring;
    // L-55 (#8532): set for a campaign battle; never saved, never part of the closure hash or a replay input.
    std::shared_ptr<CampaignGlobals> campaign_globals;
    // Optional fixture/controller admission boundary in completed simulation ticks.
    // Omitted players run immediately; admitted control never changes the world clock.
    std::map<sim::tactical::PlayerId, std::uint64_t> player_ai_start_ticks;
    // SSU-02: the host's selected local view, independent of script ownership or AI control.
    std::optional<sim::tactical::PlayerId> local_player;
    // Is_Multiplayer_Mode (#11879): the match runs over a network. Taken from agreed state only (a battle's departure policy, a
    // campaign's transport mode), so every peer, a rejoin and a loaded save get the same value. Never part of the closure hash.
    bool multiplayer{};
    // The battle's hint objects in creation order (BHR-01); empty when the map declares none.
    std::vector<AiHintObject> hint_objects;
    // BHR-07: the map's markers and space props that carry no hint (a backdrop planet), in map record order, each with an
    // empty hint and a reference inside map_object_namespace. View rows only: Find_First_Object reaches them, the hint
    // lookups do not.
    std::vector<AiHintObject> map_objects;
    // Find_Nearest_Space_Field: the field kinds (ai_space_field_* bits) of every type whose footprint is an asteroid field, ion storm
    // or nebula, from the same unit tables the simulation reads for hazards. The objects are the live ones of the world view, so a
    // field the start admits (or a script spawns) is found whatever its path in. Never saved, hashed or a replay input.
    std::map<sim::tactical::TypeId, std::uint8_t> space_field_kinds;
    // WLAI-04/05 (legacy #3208): a land battle's goal targets. The types whose Has_Land_Evaluator is set, ascending, from
    // every table the land start binds (forces, pads, the map's static objects); and the map's hint zones, null when the
    // battle is not on land. Rebuilt from the content with the setup; never saved.
    std::vector<sim::tactical::TypeId> land_evaluator_types;
    std::shared_ptr<const AiLandZones> land_zones;
    // #10843: spawned ability projectile type -> the Spawn_Effect object type its recipients get, from the unit tables.
    std::map<sim::tactical::TypeId, sim::tactical::TypeId> status_particle_types;
    // The galactic planets of the campaign this battle belongs to, ascending (FindPlanet.Get_All_Planets reads the first game
    // mode, the galaxy, in a campaign battle). Rebuilt from the campaign plan whenever the child is prepared; never saved, never
    // part of the closure hash or a replay input. Empty in a skirmish, which has no planet objects.
    std::vector<std::uint64_t> galactic_planets;
    // SSU-11: rebuilt from recorded battle players and the campaign plan, including background owners.
    // Older battles may have lookup-only entries for factions missing from their recorded roster.
    std::vector<AiCampaignPlayer> campaign_players;
    // WST-92: every faction the content defines, upper case, whether or not it plays here. Find_Player ends the script for a
    // name outside it. Empty when the host does not know them: an unknown name then answers nil without a log line.
    // Rebuilt from the content like the rest of the setup; not part of the closure hash or a save.
    std::set<std::string> faction_names;
    // True once the host fills hint_objects from the map data. While false the lookups still answer from the list but
    // note per call that map hint objects are not hosted, so an empty answer is never silent.
    bool hint_objects_hosted{false};
    // Where Spawn_Special_Weapon stands its object: the map's first special-weapon source, where the map puts it (LZ-05).
    // Absent: the origin (our choice; original behavior without a source is not verified).
    std::optional<sim::math::Vec3> special_weapon_source;
    // WST-45/55: a story battle's plot, for Get_Story_Plot and Story_Event; null in every other battle. With it, `wrap_engine`
    // receives the host's engine when the child binds (fresh or restored) and returns the engine the session runs.
    std::shared_ptr<const StoryPlotLink> story_plots;
    // WGS-136: sides a plot's SWITCH_CONTROL may give an AI player during the battle. Their `players` rows already carry the
    // named type, so scripts and goals are prepared; the AI stays dormant until ScriptEngine::admit_battle_ai.
    std::vector<sim::tactical::PlayerId> switch_players;
    // WGS-136: a story can name any mounted type at service time.
    bool switches_control{};
    std::function<sim::tactical::StoryDifficulty(const AiPlayer&)> switch_difficulty{};
    // MP-37: human sides, ascending, that get basic AI control when their human leaves a multiplayer battle that goes on. Their
    // `players` rows carry the AI type (ai set, human clear); the AI holds still until the world lists the side in
    // TacticalSession::basic_ai_players, which the replay and the checkpoint restore, so nothing here is saved.
    std::vector<sim::tactical::PlayerId> departure_players;
    std::function<core::Result<std::shared_ptr<authoritative::ScriptEngine>>(authoritative::ScriptedTacticalSession&,
        std::shared_ptr<authoritative::ScriptEngine>)> wrap_engine;
};

// The AI XML files the goal system reads (#449), as logical paths.
[[nodiscard]] std::vector<std::string> required_xml();
[[nodiscard]] std::vector<std::string> required_xml(sim::tactical::BattleDomain domain);

// The Lua files the host loads, as logical paths: the freestore and its
// library chain, and the plan library that holds the contrast weights.
[[nodiscard]] std::vector<std::string> required_modules(const AiSetup& setup, bool include_object_roots = true);

// SOS-46: authored object roots are optional attachments, grouped by logical path
// with deterministic referencing type names. Other required roots remain strict.
[[nodiscard]] std::map<std::string, std::vector<std::string>> object_script_modules(const AiSetup& setup);
[[nodiscard]] std::vector<core::Diagnostic> object_script_load_notes(
    const AiSetup& setup, const ScriptModules& modules);

// AI-16: the selected controller's authored space freestore; the setup default
// remains available to hosts that deliberately run without goal XML.
[[nodiscard]] std::string freestore_module(const AiSetup& setup, const AiPlayer& player);

// The instance ID of an AI player's freestore script.
[[nodiscard]] constexpr std::uint64_t freestore_instance(sim::tactical::PlayerId player) noexcept {
    return 1000U + player;
}

// #11879: a LAN or online battle records who may leave it (MP-36..38); a local battle, whatever its players, does not.
[[nodiscard]] inline bool network_battle(const sim::tactical::TacticalSetup& battle) noexcept {
    return battle.departure_policy.has_value();
}

// Wraps a fresh world (tick zero) in a scripted session that runs the AI.
// `modules` holds at least required_modules(), keyed by logical path.
[[nodiscard]] core::Result<authoritative::ScriptedTacticalSession> create_session(
    sim::tactical::TacticalSession world, const AiSetup& setup, const ScriptModules& modules);

// Prepare the same AI for a campaign-owned child. The scheduler and callback share
// one host; use the callback after creating/restoring that child's script session.
struct PreparedAiSession {
    authoritative::ScriptScheduler scripts;
    std::function<core::Result<void>(authoritative::ScriptedTacticalSession&)> bind;
    std::vector<core::Diagnostic> load_notes; // SOS-46: one warning per absent object root
    // WGS-66: hex SHA-256 of the frozen Lua/XML closure the host runs (a save's script identity).
    std::string closure_sha256{};
};
[[nodiscard]] core::Result<PreparedAiSession> prepare_session(
    const AiSetup& setup, const ScriptModules& modules);

// The stock qualification cohort (AI-30 / SAE-03), and the plan library chain above the
// freestore's (pgevents, PGTaskForce), as logical paths.
[[nodiscard]] std::vector<std::string> selected_plans();
// PL-02: candidates from the frozen mounted script inventory, in logical order.
[[nodiscard]] std::vector<std::string> selected_plans(const ScriptModules& modules);
// The same discovery for a mode's plan directory (space: SpaceMode, land: LandMode).
[[nodiscard]] std::vector<std::string> selected_plans(const ScriptModules& modules,
    sim::tactical::BattleDomain domain);
[[nodiscard]] std::vector<std::string> plan_library_modules();

// One selected plan after its definition load: the goal category its Definitions() sets and
// what the load reported (#79 "plans" step).
struct PlanInspection {
    std::string path;
    std::string category;                  // empty when Definitions() set none
    std::vector<std::string> diagnostics;  // "code message"
    bool loaded{};                         // the chunk ran and the definition load finished
};

// Loads each plan in its own instance through the host's bindings and runs the engine's plan
// definition load (PlanDefinitionLoad, Base_Definitions). `modules` holds at least
// required_modules(), plan_library_modules() and the admitted plan inventory.
[[nodiscard]] core::Result<std::vector<PlanInspection>> inspect_plans(
    const AiSetup& setup, const ScriptModules& modules);
// Qualify an explicit fixture cohort while retaining its full dependency manifest.
[[nodiscard]] core::Result<std::vector<PlanInspection>> inspect_plans(
    const AiSetup& setup, const ScriptModules& modules, const std::vector<std::string>& paths);

// The engine APIs the selected plans call that the host does not simulate (stand-ins), one
// line each (#449).
[[nodiscard]] std::vector<std::string> unsupported_plan_calls();

} // namespace eawr::script::foc
