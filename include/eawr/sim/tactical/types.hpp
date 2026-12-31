#pragma once

#include "eawr/sim/commands.hpp"
#include "eawr/sim/seat.hpp"
#include "eawr/sim/tactical/retreat_action.hpp"
#include "eawr/sim/math/geometry.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eawr::sim::tactical {

// Selects the tactical provider; space remains the default for existing callers.
enum class BattleDomain : std::uint32_t { space = 0, land = 1 };

// Logical frame rate pinned by docs/behaviour/tactical-tick-rate.md: one tick is 1/30 s.
inline constexpr std::uint32_t logical_frames_per_second = 30;
inline constexpr std::uint32_t tick_numerator = 1;
inline constexpr std::uint32_t tick_denominator = logical_frames_per_second;
inline constexpr std::uint32_t tactical_rules_version = 1;
inline constexpr std::uint32_t tactical_state_encoding_version = 1;
inline constexpr std::uint32_t tactical_snapshot_encoding_version = 3;

inline constexpr std::uint32_t max_players = 64;
// Controller seats follow the GC envelope's resource bound, independently of faction count.
inline constexpr std::uint32_t max_controller_seats = 256;
inline constexpr std::uint32_t max_units_per_command = 1024;
inline constexpr std::uint32_t max_script_poll_rounds = 1024; // TL-20: the rounds one ScriptPollCreationsPayload carries
inline constexpr std::uint64_t max_units = 1'000'000;
inline constexpr std::uint64_t max_commands = 1'000'000;
inline constexpr std::uint64_t max_ticks = 1'000'000;

using PlayerId = std::uint32_t;
using TeamId = std::uint32_t;
using FactionId = std::uint64_t;
using TypeId = std::uint64_t;

// ADR-020: faction ownership and temporary battle control are separate identities.
enum class UnitControl : std::uint32_t { none = 0, mobile = 1, shared_structure = 2 };
enum class CommandOrigin : std::uint32_t { ordinary = 0, seat = 1, engine = 2 };
enum class FactionController : std::uint32_t { humans = 1, ai = 2, passive = 3 };
struct ControllerBinding {
    SeatId seat{};
    PlayerId player{};
    SeatKind kind{SeatKind::human};
    bool active{true};
    friend bool operator==(const ControllerBinding&, const ControllerBinding&) = default;
};
struct ControllerFaction {
    PlayerId player{};
    FactionController mode{FactionController::humans};
    friend bool operator==(const ControllerFaction&, const ControllerFaction&) = default;
};
struct BattleControllerPolicy {
    std::vector<ControllerBinding> seats;
    std::vector<ControllerFaction> factions;
    friend bool operator==(const BattleControllerPolicy&, const BattleControllerPolicy&) = default;
};

// A fighter squadron (#271, docs/behaviour/space-visibility.md V-03): its team container,
// a unit of its own that carries the squadron's sensor, and its craft in strictly increasing
// ID. The container sits at the centre of its live craft's bounding box and leaves the
// session with its last craft.
struct Squadron {
    EntityId container{};
    std::vector<EntityId> members;
    // FL-23: on a further team of a campaign squadron, that squadron's campaign ID; zero elsewhere.
    EntityId company{};
    // Constructors, so the two-field form of every other team stays complete under -Wmissing-field-initializers.
    Squadron() = default;
    Squadron(EntityId container_id, std::vector<EntityId> craft, EntityId company_id = {})
        : container(container_id), members(std::move(craft)), company(company_id) {}
    friend bool operator==(const Squadron&, const Squadron&) = default;
};


// MV-51: the box a space battle bounds every move destination by in x and y (the map's camera box).
struct MoveBounds {
    math::Fixed min_x{};
    math::Fixed min_y{};
    math::Fixed max_x{};
    math::Fixed max_y{};
    friend constexpr bool operator==(const MoveBounds&, const MoveBounds&) noexcept = default;
};

// WDF-05 (WU-27): both fighter grids are laid over the space map's box from its low corner. The
// session carries that corner; the default is the world origin (a session built without a map).
// MV-51: a space battle on a map also carries its move bounds; a session built without a map has none.
struct MapBox {
    math::Fixed min_x{};
    math::Fixed min_y{};
    std::optional<MoveBounds> move_bounds{};
    friend constexpr bool operator==(const MapBox&, const MapBox&) noexcept = default;
};

// MV-51: a move destination held to the box in x and y and to -5000..5000 in z; unchanged without one.
[[nodiscard]] math::Vec3 clamp_move_destination(const math::Vec3& point, const MapBox& box) noexcept;

// MV-52: the original's on-map test: x and y inside the move bounds, the low edges included and the high edges not.
// Without bounds every point is on the map.
[[nodiscard]] bool on_map(math::Fixed x, math::Fixed y, const std::optional<MoveBounds>& bounds) noexcept;

// WSS-27..30: the four applied match switches that bind replay purchase content.
struct SkirmishMatchPolicy {
    bool allow_heroes{true};
    bool allow_superweapons{true};
    bool free_starting_units{true};
    bool pre_built_base{true};
    [[nodiscard]] constexpr std::uint32_t disabled_flags() const noexcept {
        return (allow_heroes ? 0U : 1U) | (allow_superweapons ? 0U : 2U)
            | (free_starting_units ? 0U : 4U) | (pre_built_base ? 0U : 8U);
    }
    friend constexpr bool operator==(const SkirmishMatchPolicy&, const SkirmishMatchPolicy&) noexcept = default;
};

inline constexpr std::uint32_t player_flag_commandable = 1U;
// AB-45: this owner's "abilities default to autofire" preference is off, so its newly created
// units start on manual. Part of the setup, so replays, saves and multiplayer offers carry it.
// Absent (the profile default, on) keeps the setup bytes.
inline constexpr std::uint32_t player_flag_manual_abilities = 2U;

struct Player {
    PlayerId player_id{};
    TeamId team_id{};
    FactionId faction_id{};
    std::uint32_t flags{};
    [[nodiscard]] constexpr bool commandable() const noexcept {
        return (flags & player_flag_commandable) != 0U;
    }
    friend constexpr bool operator==(const Player&, const Player&) noexcept = default;
};

// SSU-11: one row per tactical player. Bits use roster positions, independent of sparse IDs.
// A defined pair with neither an ally nor an enemy bit is neutral.
struct CampaignRelations {
    std::uint64_t bit{}, defined{}, allies{}, enemies{};
    friend bool operator==(const CampaignRelations&, const CampaignRelations&) = default;
};

// An attack that names no hardpoint: it is on the unit (#531). The same value as hull_target and
// no_hardpoint, which name it where damage and shots do.
inline constexpr std::uint32_t attack_hull = 0xffffffffU;

// PU-08 / legacy #6266: the tactical activation styles that leave an income stream silent until an
// event starts it. Retail admits six non-automatic styles; the galactic three belong to the campaign.
enum class IncomeEventStyle : std::uint8_t { none = 0, special_attack = 1, take_damage = 2, user_input = 3 };

enum class OrderKind : std::uint8_t {
    none = 0,
    stop = 1,
    move = 2,
    attack = 3,
    // Scripted damage (#72): an event's command kind only; it never becomes a unit's order.
    damage = 4,
    // Turn in place to face a point, the retail Lua `Turn_To_Face` (#70).
    face = 5,
    // Move and engage what comes into range (#452, docs/behaviour/space-orders.md OR-10 to OR-13).
    attack_move = 6,
    // Follow and escort a unit, or hold a point (#452, OR-14 to OR-17).
    guard = 7,
    // A unit ability switched on or off, or its autofire set (#76): a command kind only; it
    // never becomes a unit's order.
    ability = 8,
    // Skirmish purchasing (#530, docs/behaviour/space-purchasing.md): command kinds only; they
    // never become a unit's order.
    buy = 9,        // PU-10 to PU-15: queue a type at a station
    cancel = 10,    // PU-17: cancel a queue entry
    reinforce = 11, // PU-30 to PU-34: bring a pooled unit in at a point
    pad_build = 12, // WBP-09/10: replay opcode 13, separate from order kind
    credit_grant = 13, // SAE-07: replay opcode 14
    ai_reservation_debit = 19, // coordinator-reserved, WAS-25: replay opcode 23
    pad_sell = 14, // coordinator-reserved: WBP-30, replay opcode 15
    intentional_quit = 15, // coordinator-reserved: replay opcode 16, WBF-43/48
    area_ability = 16, // WAD-38: coordinator-reserved, replay opcode 17
    manual_target = 17, // WAD-39: coordinator-reserved, replay opcode 18
    reveal_all = 18, // coordinator-reserved: V-20, replay opcode 21
    repair_hardpoint = 21, // coordinator-reserved: WSL-40, replay opcode 25
    retreat = 23, // WR-43..47, replay opcode 28; campaign only.
    special_fire = 22, // coordinator-reserved: WSW-15/40/41, command only.
    campaign_credit_release = 24, // WGA-54: replay opcode 29
    beacon = 25, // coordinator-reserved: HCB-12, replay opcode 31, no unit order.
    gift = 26, // ADR-020: controller transfer only, replay opcode 32, no unit order.
    battle_control = 27, // ADR-020: trusted departure boundary, replay opcode 33.
    script_invulnerable = 28, // TL-03: Lua Make_Invulnerable, replay opcode 34, no unit order.
    land_garrison = 29,
    land_unload = 30,
    tactical_superweapon = 31, // TSW-10: replay opcode 37, no unit order.
    script_create_object = 33, // SSU-03: coordinator-reserved opcode 39, no unit order.
    script_despawn = 32, // #7886: Lua Object.Despawn(), replay opcode 40, no unit order.
    script_teleport = 34, // Lua Teleport_And_Face: replay opcode 41, no unit order.
    script_hold_fire = 35, // Lua Prevent_All_Fire: replay opcode 42, no unit order.
    script_change_owner = 36, // Lua Change_Owner: replay opcode 43, no unit order.
    script_teleport_position = 37, // Lua Teleport(position): replay opcode 44, no unit order.
    script_hide = 38, // Lua Hide(flag): replay opcode 45, no unit order.
    script_hyperspace_in = 40, // Lua Cinematic_Hyperspace_In(frames): replay opcode 47, no unit order.
    script_selectable = 41, // Lua Set_Selectable(flag): replay opcode 48, no unit order.
    script_prevent_ai = 39, // Lua Prevent_AI_Usage(flag): replay opcode 50, no unit order.
    script_cancel_hyperspace = 42, // Lua Cancel_Hyperspace(): replay opcode 46, no unit order.
    script_suspend_locomotor = 43, // Lua Suspend_Locomotor(flag): replay opcode 49, no unit order.
    script_cannot_be_killed = 44, // Lua Set_Cannot_Be_Killed(flag): replay opcode 51, no unit order.
    script_max_speed_override = 45, // Lua Override_Max_Speed(number | false): replay opcode 52, no unit order.
    script_capture_disable = 46, // Lua Disable_Capture(flag): replay opcode 53, no unit order.
    script_targeting_set = 47, // Lua Set_Targeting_Priorities(set): replay opcode 54, no unit order.
    script_garrison_spawn = 48, // Lua Set_Garrison_Spawn(flag): replay opcode 56, no unit order.
    battle_cheat = 49, // debug console battle verbs (ObjectsDamaged, CeaseFire, Victory, endgame, removeunit): replay opcode 57.
    script_story = 50, // WST-45/WGS-130: a story battle's victory and retreat rewards, replay opcode 58, no unit order.
    script_recharge = 51, // TL-23 Lua Force_Ability_Recharge: replay opcode 59, no unit order.
    script_stance = 52, // TL-24 Lua Make_Ally / Make_Enemy: replay opcode 60, no unit order.
    script_face_immediate = 53, // Lua Face_Immediate: replay opcode 61.
    script_reset_ability_counter = 54, // Lua Reset_Ability_Counter: replay opcode 62.
    script_prevent_opportunity_fire = 55, // Lua Prevent_Opportunity_Fire(flag): replay opcode 63, no unit order.
    attack_detour = 58, // WTA-28: the AI's attack positioning detour, replay opcode 66; the unit's order stays.
    script_fog_reveal = 56, // V-25 Lua FogOfWar.Reveal and Undo_Reveal: replay opcode 67, no unit list.
    script_poll_creations = 59, // TL-20: a script's poll of its waiting Reinforce_Unit blocks, replay opcode 69, no unit order.
    script_force_weather = 61, // WLEN-13 Lua Force_Weather: replay opcode 71, no unit order.
    script_debit = 60, // WGA-100 (#10169): a script's debit of any player, replay opcode 70, no unit order.
    script_enable_behavior = 62, // TL-29 Lua Enable_Behavior(number, state): replay opcode 72, no unit order.
    land_strike = 63, // LC-60/LC-64: a land strike call at a point, replay opcode 74, no unit list.
};

// The order a unit last accepted: a move or face keeps its point in `destination`, an attack its
// target in `target`, an attack-move or guard both (#452; a zero target orders the point).
struct Order {
    OrderKind kind{OrderKind::none};
    std::uint64_t issued_tick{};
    math::Vec3 destination{};
    EntityId target{};
    // An attack on one of the target's hardpoints (#531, space-orders OR-20): its index in the
    // target type's HardPoints list, or attack_hull for an attack on the unit.
    std::uint32_t hardpoint{attack_hull};
    bool through_hazards{}; // WHZ-08a: double-click move, conditional MVHZ state
    // MV-40: a move that carries a final facing (degrees in [0, 360), 0 along +X); the unit turns to it
    // in place after its path ends, at the authored rate (space ships). Cleared by any later order. Conditional MVYW state.
    std::optional<math::Fixed> final_yaw{};
    // OR-29: an attack or attack-move on a unit that the AI's attack positioning diverted: the unit flies to this point
    // and keeps its target, then resumes its approach once its movement there ends. Any later order clears it.
    // Conditional ATDT state.
    std::optional<math::Vec3> detour{};
    friend constexpr bool operator==(const Order&, const Order&) noexcept = default;
};

// WHE-06/07: contained identities are outside independent spatial/weapon services.
struct CarriedObject {
    EntityId entity_id{};
    TypeId type_id{};
    EntityId parent{};
    bool named_hero{}, generic_hero{};
    bool limbo{true};
    bool model_visible{}, collidable{}, selected{}, movement_coordinated{};
    bool combat_preserved{};
    // EX-63: where an object contained during the battle was held, its carrier's position then. Empty for an object the
    // setup already holds: that one is held at its carrier's setup position.
    std::optional<math::Vec3> held_at{};
    std::vector<CarriedObject> members;
    friend bool operator==(const CarriedObject&, const CarriedObject&) = default;
};

struct UnitState {
    EntityId entity_id{};
    TypeId type_id{};
    PlayerId owner{};
    math::Vec3 position{};
    math::Quat rotation{math::identity_quat()};
    Order order{};
    TypeId purchase_type{}; // WHE-02/40: zero means the ordinary deployed identity
    std::vector<CarriedObject> contained{};
    std::uint64_t purchase_token{}; // SAE-11: admitted reserved purchase, zero for ordinary units
    EntityId barrage_source{}; // WAD-38: proxy owner entity; zero for ordinary units
    bool garrison_enabled{true}; // FL-13: marker-created skirmish stations disable authored garrisons
    SeatId controller_seat{};
    UnitControl control{UnitControl::none};
    bool garrison_unit{}; // WU-37 (#9433): initial escort object; setup-only, the live mark is the session's GRSN state
    friend constexpr bool operator==(const UnitState&, const UnitState&) noexcept = default;
};

// The identity of a live unit as TacticalSession::units() reports it, without gathering its state.
struct UnitIdentity {
    EntityId entity_id{};
    TypeId type_id{};
    PlayerId owner{};
    friend constexpr bool operator==(const UnitIdentity&, const UnitIdentity&) noexcept = default;
};

[[nodiscard]] constexpr TypeId purchase_identity(const UnitState& unit) noexcept {
    return unit.purchase_type != 0 ? unit.purchase_type : unit.type_id;
}

// WHE-06: reject reuse before touching the carrier; setup visits team members first.
[[nodiscard]] inline bool contain_object(UnitState& carrier, CarriedObject& rider, const bool preserve_combat) {
    if (carrier.entity_id == invalid_entity_id || rider.entity_id == invalid_entity_id
        || rider.entity_id == carrier.entity_id || rider.parent != invalid_entity_id) return false;
    const auto setup = [&](auto&& self, CarriedObject& object, const EntityId parent) -> void {
        for (auto& member : object.members) self(self, member, object.entity_id);
        object.parent = parent;
        object.limbo = true;
        object.model_visible = object.collidable = object.selected = object.movement_coordinated = false;
        object.combat_preserved = preserve_combat;
    };
    setup(setup, rider, carrier.entity_id);
    carrier.contained.push_back(rider);
    return true;
}

// EX-63: objects a carrier takes in during the battle are held where it stands; ones already held keep their place.
inline void hold_contained_here(UnitState& carrier) {
    const auto hold = [&](auto&& self, std::vector<CarriedObject>& objects) -> void {
        for (auto& object : objects) {
            if (!object.held_at) object.held_at = carrier.position;
            self(self, object.members);
        }
    };
    hold(hold, carrier.contained);
}

[[nodiscard]] inline bool holds_battle_position(const std::vector<CarriedObject>& objects) {
    return std::any_of(objects.begin(), objects.end(),
        [](const CarriedObject& object) { return object.held_at.has_value() || holds_battle_position(object.members); });
}

struct StopPayload {
    friend constexpr bool operator==(const StopPayload&, const StopPayload&) noexcept = default;
};

struct MovePayload {
    math::Vec3 destination{};
    bool through_hazards{}; // coordinator-reserved opcode 20 when true; ordinary move stays 2
    bool append{}; // HCB-57: optional replay tail; an ordinary move keeps its original bytes.
    // MV-40: optional arrival heading (degrees in [0, 360), quantised to 0.1 by the producer).
    // Present: replay opcode 38. Absent: today's move, bit for bit.
    std::optional<math::Fixed> final_yaw{};
    friend constexpr bool operator==(const MovePayload&, const MovePayload&) noexcept = default;
};

// An attack names the unit, and optionally one of its hardpoints (#531, space-orders OR-20 to
// OR-25): `hardpoint` is the index in the target type's HardPoints list, `attack_hull` for an
// attack on the unit.
struct AttackPayload {
    EntityId target{};
    std::uint32_t hardpoint{attack_hull};
    friend constexpr bool operator==(const AttackPayload&, const AttackPayload&) noexcept = default;
};

// Scripted damage, the retail Lua `Take_Damage(amount[, hardpoint])` (#72,
// docs/behaviour/space-hardpoints.md HD-30): `amount` (>= 0) hits each listed unit's hull, or
// the hardpoint with that index in its type's HardPoints list. Only the script host issues it.
struct DamagePayload {
    math::Fixed amount{};
    std::uint32_t hardpoint{0xffffffffU}; // hull_target
    friend constexpr bool operator==(const DamagePayload&, const DamagePayload&) noexcept = default;
};

// Lua `Make_Invulnerable(enabled)` (TL-03): sets the per-unit script flag on each listed unit and,
// for a squadron, on each of its members. Idempotent, no expiry; only the script host issues it.
struct ScriptInvulnerablePayload {
    bool enabled{};
    friend constexpr bool operator==(const ScriptInvulnerablePayload&, const ScriptInvulnerablePayload&) noexcept = default;
};

// Lua `Object.Despawn()` (#7886): removes each listed unit from the battle silently (no death effects, no destruction
// event, no kill credit); only the script host issues it. TL-22: `Object.Hyperspace_Away([keep_link])` issues it too, as a
// `flight`: the unit flies out and leaves the battle `departure_frames` later. With `keep_link` it leaves linked to the
// galactic object it came from, which is then lost as if the unit had been shot down; without it the link is cut and the
// galactic object stays.
struct ScriptDespawnPayload {
    bool keep_link{};
    bool flight{};
    friend constexpr bool operator==(const ScriptDespawnPayload&, const ScriptDespawnPayload&) noexcept = default;
};

// Turn in place towards `target` (#70, docs/behaviour/space-movement.md MV-20).
struct FacePayload {
    math::Vec3 target{};
    friend constexpr bool operator==(const FacePayload&, const FacePayload&) noexcept = default;
};

// Attack-move (#452, OR-10 to OR-13): towards `destination`, or when `target` is nonzero towards
// that unit, which the unit approaches like an attack order; a ship locks it once it can fire at it (OR-12).
struct AttackMovePayload {
    math::Vec3 destination{};
    EntityId target{};
    friend constexpr bool operator==(const AttackMovePayload&, const AttackMovePayload&) noexcept = default;
};

// Guard (#452, OR-14 to OR-17): follow and escort `target`, or when it is zero hold `destination`.
struct GuardPayload {
    math::Vec3 destination{};
    EntityId target{};
    friend constexpr bool operator==(const GuardPayload&, const GuardPayload&) noexcept = default;
};

// Modelled ordinary abilities, including the behaviour switch HUNT (WAB-50 to WAB-56).
enum class AbilityKind : std::uint8_t {
    none = 0,
    defend = 1,
    turbo = 2,
    power_to_weapons = 3,
    spoiler_lock = 4,
    ion_cannon_shot = 5,
    barrage = 6, // coordinator-reserved, WAD-38
    invulnerability = 7, // coordinator-reserved, WHE-22
    concentrate_fire = 8, // coordinator-reserved, WHE-24/25
    energy_weapon = 9, // coordinator-reserved, WHE-26/57/59
    tractor_beam = 10, // coordinator-reserved, WHE-27/58/60
    harmonic_bomb = 11, // coordinator-reserved, WHE-29/61
    weaken_enemy = 12, // coordinator-reserved, WHE-28/61
    replenish_wingmen = 13, // coordinator-reserved, WHE-30/63
    hunt = 14, // coordinator-reserved, WAB-50/56
    missile_shield = 15, // coordinator-reserved, WPJ-17
    sensor_jamming = 16, // coordinator-reserved, WHE-32
    buzz_droids = 17, // coordinator-reserved, WAB-70 to WAB-79
    laser_defense = 18, // coordinator-reserved, WLD-01 to WLD-12
    full_salvo = 19, // coordinator-reserved, WAB-80 to WAB-83
    stealth = 20, // coordinator-reserved, WST-01..WST-15
    self_destruct = 21, // coordinator-reserved, WSD-01 to WSD-12
    corrupt_systems = 22, // coordinator-reserved, WHE-33/34
    leech_shields = 23, // coordinator-reserved, WLS-01 to WLS-05
    lure = 24, // coordinator-reserved, WLU-01 to WLU-10
    interdict = 25, // coordinator-reserved, WIN-01/02/04
    cluster_bomb = 26, // coordinator-reserved, WCB-01..03
    fow_reveal_ping = 27, // coordinator-reserved, WFP-01/02/03
    blast = 28, // coordinator-reserved, WHE-35/36, FS-34/35
    rocket_attack = 29, // WRA-01: modal weapon selection
    super_laser = 30, // WSPL-01 to WSPL-06
    deploy_squad = 31, // FL-17: manual hangar launch
    lucky_shot = 32, // WLK-01..06: holder-wide shot bonus.
    // WLAB-01 (#3238): the rest of the 75-name vocabulary, in vocabulary order. Appended once; the value is the replay
    // byte, so a value is never reused or renumbered. Space tables never carry these (ability_kind() does not name
    // them); land_ability_kind() (land_abilities.hpp) is their only entry.
    deploy = 33,
    harass = 34,
    spread_out = 35,
    afterburner = 36,
    avoid_danger = 37,
    force_telekinesis = 38,
    force_whirlwind = 39,
    force_lightning = 40,
    flame_thrower = 41,
    jet_pack = 42,
    capture_vehicle = 43,
    targeted_invulnerability = 44,
    targeted_hack = 45,
    targeted_repair = 46,
    sticky_bomb = 47,
    area_effect_stun = 48,
    area_effect_heal = 49,
    area_effect_convert = 50,
    distract = 51,
    cable_attack = 52,
    untargeted_sticky_bomb = 53,
    deploy_troopers = 54,
    sprint = 55,
    maximum_firepower = 56,
    eject_vehicle_thief = 57,
    fire_lobbing_superweapon = 58,
    stun = 59,
    radioactive_contaminate = 60,
    berserker = 61,
    force_sight = 62,
    saber_throw = 63,
    force_cloak = 64,
    force_confuse = 65,
    tactical_bribe = 66,
    swap_weapons = 67,
    place_remote_bomb = 68,
    detonate_remote_bomb = 69,
    infection = 70,
    proximity_mines = 71,
    stim_pack = 72,
    drain_life = 73,
    shield_flare = 74,
    summon = 75,
};

// What an ability command asks (AB-10 to AB-13): switch the ability on or off, or set whether it
// is on autofire (AB-40).
enum class AbilityAction : std::uint8_t {
    activate = 1,
    deactivate = 2,
    autofire_on = 3,
    autofire_off = 4,
};

// A unit ability (#76, docs/behaviour/space-abilities.md AB-10 to AB-15, AB-40): switch `ability`
// on or off, or set its autofire, on each listed unit; a squadron container passes it to its
// craft (AB-15).
// A targeted ability (#561, AB-61) switches on at `target`, and at its hardpoint `target_hardpoint`
// when that is not no_hardpoint; every other ability command has no target.
struct AbilityPayload {
    AbilityKind ability{AbilityKind::none};
    AbilityAction action{AbilityAction::activate};
    EntityId target{};
    std::uint32_t target_hardpoint{0xffffffffU}; // no_hardpoint
    std::optional<math::Vec3> position{}; // WHE-61: WEAKEN_ENEMY; wire extension flag 2
    friend constexpr bool operator==(const AbilityPayload&, const AbilityPayload&) noexcept = default;
};

// WAD-38: activate an ability at a world point. Existing entity-target bytes stay unchanged.
struct AreaAbilityPayload {
    AbilityKind ability{AbilityKind::none};
    math::Vec3 point{};
    friend constexpr bool operator==(const AreaAbilityPayload&, const AreaAbilityPayload&) noexcept = default;
};

// WAD-39: assign an enemy object to one manual weapon hardpoint. The issuer is retained.
struct ManualTargetPayload {
    EntityId target{};
    std::uint32_t hardpoint{};
    friend constexpr bool operator==(const ManualTargetPayload&, const ManualTargetPayload&) noexcept = default;
};

// WSW-15/40/41: preserve entry-route admission in the recorded authoritative
// command. AI routes require an authoritative AI player; they are not a HUD bypass.
enum class SpecialFireAdmission : std::uint8_t { player = 0, ai_object = 1, ai_taskforce = 2 };
struct SpecialFirePayload {
    EntityId target{};
    SpecialFireAdmission admission{SpecialFireAdmission::player};
    friend constexpr bool operator==(const SpecialFirePayload&, const SpecialFirePayload&) noexcept = default;
};

// Buy (#530, PU-10 to PU-15): queue `type` at the command's one listed unit, the station.
struct BuyPayload {
    TypeId type{};
    bool prepaid{}; // WAS-26: funded AI entry uses coordinator-reserved opcode 24
    friend constexpr bool operator==(const BuyPayload&, const BuyPayload&) noexcept = default;
};

// Cancel (#530, PU-17): entry `index` of the issuer's queue `queue` (0 units, 1 upgrades). The
// command lists no unit.
struct CancelPayload {
    std::uint32_t queue{};
    std::uint32_t index{};
    std::uint64_t entry_id{}; // PU-17: nonzero identifies the clicked entry; zero retains legacy index cancellation.
    friend constexpr bool operator==(const CancelPayload&, const CancelPayload&) noexcept = default;
};

// Reinforce (#530, PU-30 to PU-34): bring the issuer's first pooled unit of `type` in at
// `position`. The command lists no unit.
struct ReinforcePayload {
    TypeId type{};
    math::Vec3 position{};
    std::uint64_t pool_token{}; // SAE-11: zero keeps ordinary type-based admission
    std::optional<math::Fixed> facing_yaw{}; // WR-X01: absent preserves the player's FoC facing
    friend constexpr bool operator==(const ReinforcePayload&, const ReinforcePayload&) noexcept = default;
};

struct PadBuildPayload {
    TypeId type{};
    bool scripted{}; // EX-60: a script's Build on a pad no AI owns starts at once and charges nothing; opcode 73, script host only
    friend constexpr bool operator==(const PadBuildPayload&, const PadBuildPayload&) noexcept = default;
};
struct CreditGrantPayload {
    math::Fixed amount{};
    friend constexpr bool operator==(const CreditGrantPayload&, const CreditGrantPayload&) = default;
};
struct CampaignCreditReleasePayload {
    math::Fixed request{}; // WGA-54: negative requests all remaining strategic credits, within cap headroom
    friend constexpr bool operator==(const CampaignCreditReleasePayload&, const CampaignCreditReleasePayload&) = default;
};
struct AiReservationDebitPayload {
    math::Fixed amount{};
    friend constexpr bool operator==(const AiReservationDebitPayload&, const AiReservationDebitPayload&) = default;
};

// WGA-100 (#10169): a script's Give_Money(negative) outside an object turn. It takes what the wallet holds up to `amount`,
// whoever controls the player, and is not the AI's own accounting debit (AiReservationDebitPayload, WAS-25).  Replay opcode 70.
struct ScriptDebitPayload {
    math::Fixed amount{};
    friend constexpr bool operator==(const ScriptDebitPayload&, const ScriptDebitPayload&) = default;
};

struct RetreatPayload {
    RetreatAction action{RetreatAction::start};
    friend bool operator==(const RetreatPayload&, const RetreatPayload&) = default;
};
struct RetreatCinematicPayload {
    bool playing{};
    std::uint32_t frame{}; // reserved wire field: must be zero; the session owns cinematic time
    friend bool operator==(const RetreatCinematicPayload&, const RetreatCinematicPayload&) = default;
};

struct QuitPayload {
    friend constexpr bool operator==(const QuitPayload&, const QuitPayload&) noexcept = default;
};

struct DepartureControl {
    PlayerId player{}, controller{};
    std::uint64_t tick{};
    bool basic_ai{};
    friend bool operator==(const DepartureControl&, const DepartureControl&) = default;
};

struct PlayerQuit {
    PlayerId player{};
    std::uint64_t tick{};
    friend constexpr bool operator==(const PlayerQuit&, const PlayerQuit&) noexcept = default;
};

struct PadSellPayload {
    friend constexpr bool operator==(const PadSellPayload&, const PadSellPayload&) noexcept = default;
};

// V-20: persistent whole-map reveal for this player alone; no unit list. `restore` undoes it: the player's fog goes back to
// what its own revealers hold (the console's `reveal off`). The record's reserved word carries it: 0 reveal, 1 restore.
struct RevealAllPayload {
    PlayerId player{};
    bool restore{};
    friend constexpr bool operator==(const RevealAllPayload&, const RevealAllPayload&) noexcept = default;
};

// V-25 (Lua `FogOfWar.Reveal` and its `Undo_Reveal`): a script's local reveal for one player, named by the handle the script
// holds; no unit list. A reveal holds the cells of a circle around (x, y) in that player's grid until its undo releases them:
// open cells within the larger of the two radii, dense cells within `outer` (both radii in world units, Q24). An undo names
// only the handle; an unknown handle changes nothing. Only the script host issues it.
struct ScriptFogRevealPayload {
    PlayerId player{};
    bool undo{};
    std::uint64_t handle{};
    math::Fixed x{}, y{};
    math::Fixed inner{}, outer{};
    friend constexpr bool operator==(const ScriptFogRevealPayload&, const ScriptFogRevealPayload&) noexcept = default;
};

// WSL-40: units names exactly one station; the command issuer is the payer.
struct RepairHardpointPayload {
    std::uint32_t hardpoint{};
    friend constexpr bool operator==(const RepairHardpointPayload&, const RepairHardpointPayload&) noexcept = default;
};

struct BeaconPayload {
    math::Vec3 position{};
    friend constexpr bool operator==(const BeaconPayload&, const BeaconPayload&) noexcept = default;
};

// ADR-020: transfer selected mobile roots to an active human on the same battle side.
struct GiftPayload {
    SeatId recipient{};
    friend constexpr bool operator==(const GiftPayload&, const GiftPayload&) noexcept = default;
};

// An agreed engine boundary, never a human-wire request. The complete effective
// roster makes standalone child playback independent of live disconnect events.
struct BattleControlPayload {
    // The human seat whose row this boundary flips: an active one departs, an inactive one has rejoined.
    SeatId departed{};
    BattleControllerPolicy policy;
    friend bool operator==(const BattleControlPayload&, const BattleControlPayload&) = default;
};

// HCB-12: bounded per-issuer state; these objects do not join unit services.
struct BeaconState {
    PlayerId player{};
    TypeId type{};
    math::Vec3 position{};
    std::uint64_t placed_tick{}, expires_tick{}, sequence{};
    friend constexpr bool operator==(const BeaconState&, const BeaconState&) noexcept = default;
};

struct LandGarrisonPayload {
    EntityId host{};
    std::uint32_t bone{};
    friend constexpr bool operator==(const LandGarrisonPayload&, const LandGarrisonPayload&) noexcept = default;
};
struct LandUnloadPayload {
    EntityId occupant{}; // zero when all is set
    bool all{};
    friend constexpr bool operator==(const LandUnloadPayload&, const LandUnloadPayload&) noexcept = default;
};

// LC-60/LC-64: a player's call of a land strike at a world point (replay opcode 74). No units: the issuer's strike of that kind
// flies or fires. A refused call changes nothing.
enum class LandStrikeKind : std::uint8_t { bombing_run = 1, bombardment = 2 };
struct LandStrikePayload {
    LandStrikeKind kind{LandStrikeKind::bombardment};
    math::Vec3 target{};
    friend constexpr bool operator==(const LandStrikePayload&, const LandStrikePayload&) noexcept = default;
};

// TSW-10: the Death Star switch (docs/behaviour/space-tactical-superweapon.md). One listed unit, the object with the
// tactical super weapon behaviour; the stage is the transition the click or the script asks for. `ai_object` marks the
// script call (an AI admission, never a human wire command).
enum class TswStage : std::uint8_t { start_approach = 1, start_power_up = 2 };
enum class TswAdmission : std::uint8_t { player = 0, ai_object = 1 };
struct TacticalSuperweaponPayload {
    TswStage stage{TswStage::start_approach};
    TswAdmission admission{TswAdmission::player};
    friend constexpr bool operator==(const TacticalSuperweaponPayload&, const TacticalSuperweaponPayload&) noexcept = default;
};

// SSU-03: direct factory creation, with no purchase or queue transaction.
// The high-bit identity is a Lua reference; the ordered commit allocates the ordinary object ID.
inline constexpr std::uint64_t script_creation_namespace = std::uint64_t{1} << 63;
// One creation may bring several objects (a squadron's craft, then its team containers): the k-th object's reference is
// the command's base reference plus k, so a base reference keeps these low bits clear.
inline constexpr unsigned script_reference_member_bits = 6;
inline constexpr std::uint64_t script_reference_member_limit = std::uint64_t{1} << script_reference_member_bits;
// DC-4: the console owns the last instances. Each sequence selects a whole creation block.
inline constexpr std::uint64_t console_spawn_instance = (std::uint64_t{1} << 37) - 1;
inline constexpr std::uint64_t console_spawn_sequence_limit = std::uint64_t{1} << 20;
// #9058: command sequences count per issuer, so where several humans play each issuer has an instance of its own, counted down
// from the last one. Issuer 0 is the battle with one console: every land battle, and every recording made before this.
inline constexpr std::uint64_t console_spawn_issuer_limit = 256;
[[nodiscard]] constexpr std::uint64_t console_spawn_reference(const std::uint64_t sequence, const std::uint64_t issuer = 0) noexcept {
    return script_creation_namespace | ((console_spawn_instance - issuer) << (20 + script_reference_member_bits))
        | (sequence << script_reference_member_bits);
}
[[nodiscard]] constexpr bool is_land_console_spawn(const std::uint64_t identity) noexcept {
    return identity >= console_spawn_reference(0);
}
// TL-20: a story battle's Reinforce_Unit, which the campaign return reads from the battle's commands: the original takes the
// owner's same-type galactic object elsewhere into the battle, cancels the type's scheduled returns, and keeps the unit in the
// galaxy after the battle only when the script said it is not temporary.
inline constexpr std::uint32_t script_creation_reinforcement = 1;
inline constexpr std::uint32_t script_creation_kept = 2; // with script_creation_reinforcement only
// SSU-06: a Spawn_Unit creation faces the map origin (alone, never with the reinforcement flags).
inline constexpr std::uint32_t script_creation_faces_origin = 4;
// TL-20: a space Reinforce_Unit obeying the reinforcement rules (its fifth argument, true unless the script passes false):
// the unit waits for room under its owner's unit cap and arrives only at a point that passes the space placement verdict
// (WR-21..28), searched on rings around the requested point. Never with script_creation_faces_origin.
inline constexpr std::uint32_t script_creation_obey_rules = 8;
// TL-20 / SSU-06: a Reinforce_Unit (obeying the rules or not) or Spawn_Unit creation takes its owner's tactical population,
// as the original's space reinforcement and script spawn do (a Spawn_Unit only for a squadron's craft, never for a single
// ship); Create_Generic_Object and Spawn_Special_Weapon do not.
inline constexpr std::uint32_t script_creation_population = 16;
// TL-20: whether a creation is a Reinforce_Unit's. It brings nothing in by itself: it waits, and each poll of its block
// (ScriptPollCreationsPayload) tries once. Every other creation is made when its command runs.
[[nodiscard]] constexpr bool script_creation_polled(const std::uint32_t flags) noexcept {
    return flags != 0 && (flags & script_creation_faces_origin) == 0;
}
[[nodiscard]] constexpr bool valid_script_creation_flags(const std::uint32_t flags) noexcept {
    const auto rest = flags & ~(script_creation_obey_rules | script_creation_population);
    if (rest == script_creation_faces_origin) return (flags & script_creation_obey_rules) == 0;
    return rest == 0 || rest == script_creation_reinforcement || rest == (script_creation_reinforcement | script_creation_kept);
}
struct ScriptCreateObjectPayload {
    TypeId type{};
    PlayerId owner{};
    math::Vec3 position{};
    std::uint64_t identity{};
    // Zero, script_creation_reinforcement with or without script_creation_kept, or script_creation_faces_origin; the first
    // three also with script_creation_obey_rules (valid_script_creation_flags).
    std::uint32_t reinforcement{};
    friend constexpr bool operator==(const ScriptCreateObjectPayload&, const ScriptCreateObjectPayload&) noexcept = default;
};

// Lua `Teleport_And_Face(target)`: each listed unit moves to the target's position and takes its facing (the retail
// wrapper reads both from the target object); the unit stops where it lands. Only the script host issues it.
struct ScriptTeleportPayload {
    EntityId target{};
    friend constexpr bool operator==(const ScriptTeleportPayload&, const ScriptTeleportPayload&) noexcept = default;
};

// Lua `Prevent_All_Fire(enabled)`: sets or clears the per-unit hold-fire flag on each listed unit; while set, none
// of the unit's weapons fire. Idempotent, no expiry; only the script host issues it.
struct ScriptHoldFirePayload {
    bool enabled{};
    friend constexpr bool operator==(const ScriptHoldFirePayload&, const ScriptHoldFirePayload&) noexcept = default;
};

struct ScriptSuspendLocomotorPayload {
    bool enabled{};
    friend constexpr bool operator==(const ScriptSuspendLocomotorPayload&, const ScriptSuspendLocomotorPayload&) noexcept = default;
};

// Lua `Change_Owner(player)`: each listed unit (and the rest of its squadron) changes to the named player, keeping its
// hull and shield percentages; only the script host issues it.
struct ScriptChangeOwnerPayload {
    PlayerId owner{};
    friend constexpr bool operator==(const ScriptChangeOwnerPayload&, const ScriptChangeOwnerPayload&) noexcept = default;
};

// Lua `Teleport(position)`: each listed unit leaves its garrison, moves to the point (z included) and stops there.
// With a facing (Lua `Teleport_And_Face` onto a map marker, which is no simulation object) the unit also takes that
// facing. Only the script host issues it.
struct ScriptTeleportPositionPayload {
    math::Vec3 position{};
    std::optional<math::Quat> facing{};
    friend constexpr bool operator==(const ScriptTeleportPositionPayload&, const ScriptTeleportPositionPayload&) noexcept = default;
};

struct ScriptFaceImmediatePayload {
    math::Vec3 position{};
    friend constexpr bool operator==(const ScriptFaceImmediatePayload&, const ScriptFaceImmediatePayload&) noexcept = default;
};

struct ScriptResetAbilityCounterPayload {
    friend constexpr bool operator==(const ScriptResetAbilityCounterPayload&, const ScriptResetAbilityCounterPayload&) noexcept = default;
};

// Lua `Prevent_Opportunity_Fire(flag)` (rule POF-01): sets or clears each listed unit's opportunity-fire mark, and each
// member's for a squadron. A marked unit picks no target of its own and no other unit picks it (POF-02); a hit ends the
// mark (POF-03). Only the script host issues it.
struct ScriptPreventOpportunityFirePayload {
    bool prevent{};
    friend constexpr bool operator==(const ScriptPreventOpportunityFirePayload&, const ScriptPreventOpportunityFirePayload&) noexcept = default;
};

// OR-29/WTA-28: the AI's attack positioning diverts a unit attacking or attack-moving on a unit to `point`, keeping its
// order and target (replay opcode 66). A unit without such an order ignores it.
struct AttackDetourPayload {
    math::Vec3 point{};
    friend constexpr bool operator==(const AttackDetourPayload&, const AttackDetourPayload&) noexcept = default;
};

// TL-20: the scripts' polls (a Reinforce_Unit block's IsFinished) of one service for one issuer. The unit list holds the
// base references of the polled creations; an empty one stands for every creation the issuer has waiting, in creation
// order. Each round gives each of them still waiting its next try, in list order (replay opcode 69).
struct ScriptPollCreationsPayload {
    std::uint32_t rounds{1}; // 1..max_script_poll_rounds
    friend constexpr bool operator==(const ScriptPollCreationsPayload&, const ScriptPollCreationsPayload&) noexcept = default;
};

// Lua `Hide(flag)`: hides or shows each listed unit's model and attached sound. A presentation flag only.
struct ScriptHidePayload {
    bool hidden{};
    friend constexpr bool operator==(const ScriptHidePayload&, const ScriptHidePayload&) noexcept = default;
};

// Lua `Cinematic_Hyperspace_In(frames)`: each listed unit that can fly starts the hyperspace arrival sequence at its
// own position, `frames` (rounded) frames from the sequence's start.
struct ScriptHyperspaceInPayload {
    std::uint32_t frames{};
    friend constexpr bool operator==(const ScriptHyperspaceInPayload&, const ScriptHyperspaceInPayload&) noexcept = default;
};

// Lua `Set_Selectable(flag)`: sets or clears the unit's refusal to be selected by players.
struct ScriptSelectablePayload {
    bool selectable{true};
    friend constexpr bool operator==(const ScriptSelectablePayload&, const ScriptSelectablePayload&) noexcept = default;
};

// Lua `Set_Garrison_Spawn(flag)` (TL-07): switches the listed object's garrison-spawn flag (FL-13) on or off.
struct ScriptGarrisonSpawnPayload {
    bool enabled{};
    friend constexpr bool operator==(const ScriptGarrisonSpawnPayload&, const ScriptGarrisonSpawnPayload&) noexcept = default;
};

// Lua `Prevent_AI_Usage(flag)` (TL-08): true takes each listed unit out of its owner's AI free store, false puts it back.
struct ScriptPreventAiPayload {
    bool excluded{};
    friend constexpr bool operator==(const ScriptPreventAiPayload&, const ScriptPreventAiPayload&) noexcept = default;
};

// Lua `Set_Cannot_Be_Killed(flag)` (rule SCK-01): sets the per-unit script flag on each listed unit and, for a squadron, on
// each of its members. A lethal direct hit on a flagged unit leaves it at its health before the hit (at least 1). Idempotent,
// no expiry; only the script host issues it.
struct ScriptCannotBeKilledPayload {
    bool enabled{};
    friend constexpr bool operator==(const ScriptCannotBeKilledPayload&, const ScriptCannotBeKilledPayload&) noexcept = default;
};

// Lua `Override_Max_Speed(speed)` / `Override_Max_Speed(false)` (rule SMS-01): sets or clears the listed unit's script speed
// override. The override replaces the type's Max_Speed before every other speed factor; only the unit itself is touched
// (no squadron fan-out). Only the script host issues it.
struct ScriptMaxSpeedOverridePayload {
    bool set{};
    math::Fixed speed{};
    friend constexpr bool operator==(const ScriptMaxSpeedOverridePayload&, const ScriptMaxSpeedOverridePayload&) noexcept = default;
};

// Lua `Enable_Behavior(number, state)` (rule TL-29): switches one behaviour service of the listed object. Off adds one to
// the behaviour's disable counter, on takes one off (never below zero); the service runs while the counter is zero. Only
// the reveal behaviour (24) has a switch here. Only the object itself is touched. Only the script host issues it.
inline constexpr std::uint32_t script_behavior_reveal = 24;
struct ScriptEnableBehaviorPayload {
    std::uint32_t behavior{script_behavior_reveal};
    bool enabled{};
    friend constexpr bool operator==(const ScriptEnableBehaviorPayload&, const ScriptEnableBehaviorPayload&) noexcept = default;
};

// Lua `Disable_Capture(flag)` (rule SCP-01): true adds one to the listed capture point's disable counter, false takes one
// off (never below zero). While the counter is above zero the point runs no capture service. Only the unit itself is
// touched. Only the script host issues it.
struct ScriptCaptureDisablePayload {
    bool disable{};
    friend constexpr bool operator==(const ScriptCaptureDisablePayload&, const ScriptCaptureDisablePayload&) noexcept = default;
};

// Lua `Set_Targeting_Priorities(set)` (rules WTA-21, EX-59): the listed unit and, for a squadron, each of its members take
// the combat table's priority set `set` (an index in CombatTable::priority_sets) as a runtime override of the type's
// Targeting_Priority_Set. It stays until a later call replaces it. Only the script host issues it.
struct ScriptTargetingSetPayload {
    std::uint32_t set{};
    friend constexpr bool operator==(const ScriptTargetingSetPayload&, const ScriptTargetingSetPayload&) noexcept = default;
};

// Lua `Cancel_Hyperspace()`: each listed unit that is still in its hyperspace arrival sequence leaves it at once, standing
// at the arrival's exit point (TL-17). Any other unit is left alone.
struct ScriptCancelHyperspacePayload {
    friend constexpr bool operator==(const ScriptCancelHyperspacePayload&, const ScriptCancelHyperspacePayload&) noexcept = default;
};

// The debug console's battle verbs that need the session itself (replay opcode 57, only inside the debug wrapper).
// Land skirmishes take the four switches, end_battle, complete, grant_credits and heal. `value` is 0 or 1 for a toggle, or 2 to flip in command order (so a
// console press never works from a stale prediction), and the winning player for `victory` and `end_battle`; `type` is
// the object type `remove_type` names. No units except for heal: the session picks its own targets in its own deterministic order.
enum class MovementPart : std::uint32_t {
    reset, routebox, parking, hullfactor, turnfactor, formation, groupdodge, formationturn, together, slowturn, minturnspeed, scatter, sides
};
enum class BattleCheatKind : std::uint32_t {
    movement = 10, // value selects MovementPart, type carries the enum, boolean or unsigned Q24 raw value.
    objects_damaged = 0, // value 1: objects take damage (the default); 0: nothing takes damage
    cease_fire = 1,      // value 1: no weapon fires (hardpoints included); 0: weapons fire as usual
    victory = 2,         // value = winner: every object hostile to it is removed, the battle is decided for it at once
    end_battle = 3,      // value = winner: the battle is decided for it at once, nothing is removed
    remove_type = 4,     // the first live object (ascending id) of purchase type `type`, whoever owns it, is removed with no death (a squadron with its craft, a carrier with its passengers)
    complete = 5,        // value = a declared player (#9996): the first entry of each of its build queues and each structure it is building on a pad is made due now; the same tick's normal services finish them
    grant_credits = 6,   // value = the commandable player whose ledger changes; `type` holds the signed Q24 amount (two's complement, never zero, at most battle_cheat_credit_cap whole credits either way). Issued under the typist's own key, so any slot can be credited
    instant_recharge = 7, // #13443: value 1: every recharge of the ISSUER's units ends on the next tick, for as long as it is on; 0: off
    instant_build = 8,    // #13444: value 1: what `complete` does once, done every tick for the ISSUER; 0: off
    heal = 9,             // #13483: the only kind with a unit list: each listed unit, whoever owns it, is back at full health, destroyed hardpoints too (restore_full_health); a squad or squadron with every living member
};
inline constexpr std::uint32_t battle_cheat_flip = 2; // a toggle's `value` that flips the state in the session
inline constexpr std::uint32_t battle_cheat_kind_count = 11;
// The most whole credits one console grant moves, either way.
inline constexpr std::int64_t battle_cheat_credit_cap = 1'000'000'000;
struct BattleCheatPayload {
    BattleCheatKind kind{BattleCheatKind::objects_damaged};
    std::uint32_t value{};
    TypeId type{};
    friend constexpr bool operator==(const BattleCheatPayload&, const BattleCheatPayload&) noexcept = default;
};

// The story battle's world rewards (WST-45, WGS-18/32/130), issued by the battle's story runtime only and only in a battle
// whose setup carries a story (TacticalSetup::story). `victory_wait` adds a victory wait (ENABLE_VICTORY 0);
// `victory_release` removes one if any, and at zero the deferred victory tests run again (ENABLE_VICTORY non-zero);
// `victory` clears every story wait without running the deferred tests and decides the battle for `player` unless it is
// already decided, after 7 s, or 1 s when `flag` is set (VICTORY); `retreat` blocks (`flag`) or allows `player`'s retreat
// (DISABLE_RETREAT). No action lists units.
// resume_arrival (OA-05, Lua Resume_Hyperspace_In) releases a held opening arrival. `ability_lock` (WST-41) locks (`flag`) or
// unlocks `player`'s named `ability` of `type` (NEW_POWER_FOR_ALL, REMOVE_POWER_FROM_ALL), live units included.
// `reinforcements` blocks (`flag`) or allows `player`'s reinforcement (DISABLE_REINFORCEMENTS); `fog` switches the battle's
// fog of war off (`flag`) or on for everyone (ENABLE_FOW; no player). `change_owner` (WST-40) gives the first `count` units of
// `type`, in ascending identity order, to `player` (CHANGE_OWNER): the units in the battle when the command runs.
// A `placed` command (WST-55) runs at its sequence's place among the tick's commands of every player: after all with a lower
// sequence, before all with a higher one. The others of the tick keep their order by player and sequence on each side of it.
enum class StoryCommand : std::uint8_t {
    victory_wait = 1, victory_release = 2, victory = 3, retreat = 4, resume_arrival = 5, ability_lock = 6, reinforcements = 7,
    fog = 8, change_owner = 9, switch_control = 10,
};
struct StoryDifficulty {
    static constexpr auto one = math::Fixed::from_raw(math::Fixed::scale);
    static constexpr auto economy_limit = (std::int64_t{1} << 32) * math::Fixed::scale;
    math::Fixed hull{one}, shields{one}, damage{one}, credits{one}, build_time{one};
    friend bool operator==(const StoryDifficulty&, const StoryDifficulty&) = default;
};
struct ScriptStoryPayload {
    StoryCommand action{StoryCommand::victory_wait};
    PlayerId player{};
    bool flag{};
    TypeId type{};         // ability_lock and change_owner only
    std::string ability{}; // ability_lock only
    std::uint32_t count{}; // change_owner only, at least one
    bool placed{};
    StoryDifficulty difficulty{}; // switch_control only, flag is true for AI
    friend bool operator==(const ScriptStoryPayload&, const ScriptStoryPayload&) noexcept = default;
};
// TL-23 (Lua Force_Ability_Recharge): on each listed unit the ability's recharge starts now, with its authored length
// (`authored`, nothing when that is zero) or lasting `frames`.
struct ScriptRechargePayload {
    AbilityKind ability{AbilityKind::none};
    bool authored{};
    std::uint32_t frames{};
    friend constexpr bool operator==(const ScriptRechargePayload&, const ScriptRechargePayload&) noexcept = default;
};
// TL-24 (Lua Make_Ally / Make_Enemy): `player`'s stance toward `other`, also changes the other's team for fog and victory.
struct ScriptStancePayload {
    PlayerId player{}, other{};
    bool ally{};
    friend constexpr bool operator==(const ScriptStancePayload&, const ScriptStancePayload&) noexcept = default;
};

// WLEN-13 (Lua Force_Weather): the land weather goes on to its next pattern at once.
struct ScriptForceWeatherPayload {
    friend constexpr bool operator==(const ScriptForceWeatherPayload&, const ScriptForceWeatherPayload&) noexcept = default;
};

using CommandPayload = std::variant<StopPayload, MovePayload, AttackPayload, DamagePayload, FacePayload,
    AttackMovePayload, GuardPayload, AbilityPayload, BuyPayload, CancelPayload, ReinforcePayload, PadBuildPayload,
    CreditGrantPayload, QuitPayload, PadSellPayload, AreaAbilityPayload, ManualTargetPayload, RevealAllPayload,
    RepairHardpointPayload, AiReservationDebitPayload, SpecialFirePayload, CampaignCreditReleasePayload, RetreatPayload, RetreatCinematicPayload, BeaconPayload, GiftPayload, BattleControlPayload, ScriptInvulnerablePayload, LandGarrisonPayload, LandUnloadPayload, TacticalSuperweaponPayload, ScriptCreateObjectPayload, ScriptTeleportPayload, ScriptHoldFirePayload, ScriptPreventAiPayload, ScriptChangeOwnerPayload, ScriptDespawnPayload, ScriptTeleportPositionPayload, ScriptHidePayload, ScriptHyperspaceInPayload, ScriptSelectablePayload, ScriptCancelHyperspacePayload, ScriptSuspendLocomotorPayload, ScriptCannotBeKilledPayload, ScriptMaxSpeedOverridePayload, ScriptCaptureDisablePayload, ScriptTargetingSetPayload, ScriptGarrisonSpawnPayload, BattleCheatPayload, ScriptStoryPayload, ScriptRechargePayload, ScriptStancePayload, ScriptFaceImmediatePayload, ScriptResetAbilityCounterPayload, ScriptPreventOpportunityFirePayload, AttackDetourPayload, ScriptFogRevealPayload, ScriptPollCreationsPayload, ScriptDebitPayload, ScriptForceWeatherPayload, ScriptEnableBehaviorPayload, LandStrikePayload>;

// Battle-wide switches take effect through the command history, without a ledger or a unit.
[[nodiscard]] constexpr bool movement_command(const CommandPayload& payload) noexcept {
    const auto* cheat = std::get_if<BattleCheatPayload>(&payload);
    return cheat && cheat->kind == BattleCheatKind::movement;
}

// The switches take effect through the command history, without a ledger or a unit: two for the whole battle, two for the issuer.
[[nodiscard]] constexpr bool battle_switch(const CommandPayload& payload) noexcept {
    const auto* cheat = std::get_if<BattleCheatPayload>(&payload);
    return cheat && (cheat->kind == BattleCheatKind::objects_damaged || cheat->kind == BattleCheatKind::cease_fire
        || cheat->kind == BattleCheatKind::instant_recharge || cheat->kind == BattleCheatKind::instant_build);
}

// The console's `heal`: like its `kill`, an order on the listed units, whoever owns them.
[[nodiscard]] constexpr bool battle_heal(const CommandPayload& payload) noexcept {
    const auto* cheat = std::get_if<BattleCheatPayload>(&payload);
    return cheat && cheat->kind == BattleCheatKind::heal;
}

// Whether a command acts on the issuer's economy (#530) rather than on units.
[[nodiscard]] constexpr bool economy_command(const CommandPayload& payload) noexcept {
    // A console credit grant to a named player acts on that player's ledger, like a creation for a named owner.
    if (const auto* cheat = std::get_if<BattleCheatPayload>(&payload)) return cheat->kind == BattleCheatKind::grant_credits;
    return std::holds_alternative<BuyPayload>(payload) || std::holds_alternative<CancelPayload>(payload)
        || std::holds_alternative<ReinforcePayload>(payload) || std::holds_alternative<PadBuildPayload>(payload)
        || std::holds_alternative<CreditGrantPayload>(payload) || std::holds_alternative<PadSellPayload>(payload)
        || std::holds_alternative<AiReservationDebitPayload>(payload) || std::holds_alternative<ScriptDebitPayload>(payload)
        || std::holds_alternative<CampaignCreditReleasePayload>(payload)
        || std::holds_alternative<ScriptCreateObjectPayload>(payload);
}

// key.player_id is the issuer. Units are nonzero and strictly increasing; a buy lists exactly its
// station, a cancel or reinforce none (#530), every other command at least one unit.
// DC-4 #8372: the payloads a debug command (replay opcode 55) may carry. Each is an engine-only payload with its own
// apply path; the debug wrapper only adds the permission gate and the cheat marker. Anything else is refused.
[[nodiscard]] constexpr bool debug_allowed_payload(const CommandPayload& payload) noexcept {
    return std::holds_alternative<CreditGrantPayload>(payload) || std::holds_alternative<RevealAllPayload>(payload)
        || std::holds_alternative<ScriptCreateObjectPayload>(payload) || std::holds_alternative<ScriptDespawnPayload>(payload)
        || std::holds_alternative<DamagePayload>(payload) || std::holds_alternative<ScriptInvulnerablePayload>(payload)
        || std::holds_alternative<ScriptChangeOwnerPayload>(payload) || std::holds_alternative<ScriptTeleportPayload>(payload)
        || std::holds_alternative<ScriptTeleportPositionPayload>(payload) || std::holds_alternative<BattleCheatPayload>(payload)
        || std::holds_alternative<ScriptFaceImmediatePayload>(payload);
}

// The replay opcode of a debug command (DC-4 #8372); the campaign layer reads it off a tactical-layer order's `opcode`.
inline constexpr std::uint8_t command_opcode_debug = 55;

// #9969: what the refusal of a console (debug) command starts with, so the issuing seat's console can pick it out of the refusals
// every peer computes from the agreed state: the campaign session and the live session write it, the viewer reads it.
inline constexpr std::string_view console_cheats_off_text = "cheats are not permitted in this game";
[[nodiscard]] inline std::string land_console_refusal_prefix(const PlayerId player) {
    return "land console command refused (player " + std::to_string(player) + "): ";
}
[[nodiscard]] inline std::string console_refusal_prefix(const std::uint32_t seat) {
    return "console command refused (seat " + std::to_string(seat) + "): ";
}

// What a battle's debug commands (DC-4 #8372) amount to: read off the commands the battle has executed, never stored as
// state, so a clean battle's bytes and hashes are untouched. `count` is 0 for a battle that used none.
struct DebugUse {
    std::uint64_t count{};
    std::uint64_t first_tick{};
    std::uint64_t last_tick{};
    std::uint8_t last_opcode{}; // the inner payload's replay opcode of the last one
    // The console's battle switches as the executed commands left them (read off in order, never stored): ObjectsDamaged off
    // and CeaseFire on.
    bool objects_off{};
    bool cease_fire{};
    // The players whose instant recharge / instant build switch is on, ascending; read off the same way (#13443, #13444).
    std::vector<PlayerId> instant_recharge;
    std::vector<PlayerId> instant_build;
    friend bool operator==(const DebugUse&, const DebugUse&) = default;
};

// DC-7 #8374: one executed debug command, read off the recorded commands in execution order (never stored as state).
// `ordinal` counts the battle's debug commands from 0; `verb` is the console word of what it did (a fixed ASCII word,
// "money", "spawn", "kill", "reveal", "damage", "ceasefire", "victory", "endbattle", "remove", "complete", "recharge", "instantbuild", "heal", or "cheat" for the rest).
struct DebugUseRecord {
    std::uint64_t ordinal{};
    std::uint64_t tick{};       // the tick the command was keyed to
    PlayerId player{};          // the issuing player
    std::uint64_t sequence{};   // the command's own sequence (matches the Event of the same command)
    std::string_view verb{};
    // The execution's own result, taken when the command's tick committed: true only for a command that the tick applied (no
    // order_rejected event for it). Never inferred later from kept snapshots, so it does not depend on presentation timing. A
    // command whose result this session never saw (a past command of a restored session) stays false: it is not announced.
    bool accepted{};
    friend constexpr bool operator==(const DebugUseRecord&, const DebugUseRecord&) noexcept = default;
};

// `debug` marks a command that travels as replay opcode 55 (DC-4 #8372): the payload is one of the debug-allowed
// engine-only payloads, applied through its own path, and only a battle that permits debug commands accepts it.
struct PlayerCommand {
    CommandKey key;
    std::vector<EntityId> units;
    CommandPayload payload;
    SeatId issuing_seat{};
    CommandOrigin origin{CommandOrigin::ordinary};
    bool debug{};
    friend bool operator==(const PlayerCommand&, const PlayerCommand&) = default;
};

// TM-10a. Only local player input is polled between ticks. Funded AI orders stay with their tick.
[[nodiscard]] constexpr bool paused_economy_payload(const CommandPayload& payload) noexcept {
    if (const auto* buy = std::get_if<BuyPayload>(&payload)) return !buy->prepaid;
    return std::holds_alternative<CancelPayload>(payload) || std::holds_alternative<ReinforcePayload>(payload);
}

[[nodiscard]] inline PlayerCommand retreat_command(const CommandKey key, const RetreatAction action) {
    return {key, {}, RetreatPayload{action}};
}
[[nodiscard]] inline PlayerCommand retreat_cinematic_command(const CommandKey key, const bool playing, const std::uint32_t frame) {
    return {key, {}, RetreatCinematicPayload{playing, frame}};
}

[[nodiscard]] constexpr OrderKind order_kind(const CommandPayload& payload) noexcept {
    if (std::holds_alternative<BattleCheatPayload>(payload)) return OrderKind::battle_cheat;
    if (std::holds_alternative<ScriptCreateObjectPayload>(payload)) return OrderKind::script_create_object;
    if (std::holds_alternative<ScriptTeleportPayload>(payload)) return OrderKind::script_teleport;
    if (std::holds_alternative<ScriptHoldFirePayload>(payload)) return OrderKind::script_hold_fire;
    if (std::holds_alternative<ScriptPreventAiPayload>(payload)) return OrderKind::script_prevent_ai;
    if (std::holds_alternative<ScriptSuspendLocomotorPayload>(payload)) return OrderKind::script_suspend_locomotor;
    if (std::holds_alternative<ScriptCannotBeKilledPayload>(payload)) return OrderKind::script_cannot_be_killed;
    if (std::holds_alternative<ScriptMaxSpeedOverridePayload>(payload)) return OrderKind::script_max_speed_override;
    if (std::holds_alternative<ScriptCaptureDisablePayload>(payload)) return OrderKind::script_capture_disable;
    if (std::holds_alternative<ScriptTargetingSetPayload>(payload)) return OrderKind::script_targeting_set;
    if (std::holds_alternative<ScriptGarrisonSpawnPayload>(payload)) return OrderKind::script_garrison_spawn;
    if (std::holds_alternative<ScriptChangeOwnerPayload>(payload)) return OrderKind::script_change_owner;
    if (std::holds_alternative<ScriptTeleportPositionPayload>(payload)) return OrderKind::script_teleport_position;
    if (std::holds_alternative<ScriptFaceImmediatePayload>(payload)) return OrderKind::script_face_immediate;
    if (std::holds_alternative<ScriptResetAbilityCounterPayload>(payload)) return OrderKind::script_reset_ability_counter;
    if (std::holds_alternative<ScriptPreventOpportunityFirePayload>(payload)) return OrderKind::script_prevent_opportunity_fire;
    if (std::holds_alternative<AttackDetourPayload>(payload)) return OrderKind::attack_detour;
    if (std::holds_alternative<ScriptFogRevealPayload>(payload)) return OrderKind::script_fog_reveal;
    if (std::holds_alternative<ScriptPollCreationsPayload>(payload)) return OrderKind::script_poll_creations;
    if (std::holds_alternative<ScriptHidePayload>(payload)) return OrderKind::script_hide;
    if (std::holds_alternative<ScriptHyperspaceInPayload>(payload)) return OrderKind::script_hyperspace_in;
    if (std::holds_alternative<ScriptSelectablePayload>(payload)) return OrderKind::script_selectable;
    if (std::holds_alternative<ScriptCancelHyperspacePayload>(payload)) return OrderKind::script_cancel_hyperspace;
    if (std::holds_alternative<ScriptStoryPayload>(payload)) return OrderKind::script_story;
    if (std::holds_alternative<ScriptRechargePayload>(payload)) return OrderKind::script_recharge;
    if (std::holds_alternative<ScriptStancePayload>(payload)) return OrderKind::script_stance;
    if (std::holds_alternative<TacticalSuperweaponPayload>(payload)) return OrderKind::tactical_superweapon;
    if (std::holds_alternative<LandGarrisonPayload>(payload)) return OrderKind::land_garrison;
    if (std::holds_alternative<LandUnloadPayload>(payload)) return OrderKind::land_unload;
    if (std::holds_alternative<LandStrikePayload>(payload)) return OrderKind::land_strike;
    if (std::holds_alternative<ScriptInvulnerablePayload>(payload)) return OrderKind::script_invulnerable;
    if (std::holds_alternative<ScriptDespawnPayload>(payload)) return OrderKind::script_despawn;
    if (std::holds_alternative<GiftPayload>(payload)) return OrderKind::gift;
    if (std::holds_alternative<BattleControlPayload>(payload)) return OrderKind::battle_control;
    if (std::holds_alternative<RetreatPayload>(payload) || std::holds_alternative<RetreatCinematicPayload>(payload)) return OrderKind::retreat;
    if (std::holds_alternative<BeaconPayload>(payload)) return OrderKind::beacon;
    if (std::holds_alternative<SpecialFirePayload>(payload)) return OrderKind::special_fire;
    if (std::holds_alternative<RepairHardpointPayload>(payload)) return OrderKind::repair_hardpoint;
    if (std::holds_alternative<AiReservationDebitPayload>(payload)) return OrderKind::ai_reservation_debit;
    if (std::holds_alternative<ScriptDebitPayload>(payload)) return OrderKind::script_debit;
    if (std::holds_alternative<ScriptForceWeatherPayload>(payload)) return OrderKind::script_force_weather;
    if (std::holds_alternative<ScriptEnableBehaviorPayload>(payload)) return OrderKind::script_enable_behavior;
    if (std::holds_alternative<CampaignCreditReleasePayload>(payload)) return OrderKind::campaign_credit_release;
    if (std::holds_alternative<RevealAllPayload>(payload)) return OrderKind::reveal_all;
    if (std::holds_alternative<QuitPayload>(payload)) return OrderKind::intentional_quit;
    if (std::holds_alternative<PadSellPayload>(payload)) return OrderKind::pad_sell;
    if (std::holds_alternative<AreaAbilityPayload>(payload)) return OrderKind::area_ability;
    if (std::holds_alternative<ManualTargetPayload>(payload)) return OrderKind::manual_target;
    return static_cast<OrderKind>(payload.index() + 1U);
}

enum class EventKind : std::uint8_t {
    order_accepted = 1,
    order_rejected = 2,
    hardpoint_destroyed = 3, // #72: `hardpoint` of `unit` reached zero health
    unit_destroyed = 4,      // #72: `unit`'s hull reached zero; it leaves the session
    victory = 5,             // #77: `player` won; `unit` is the star base whose destruction decided it
    // #447 (space-fighter-deaths SP-02, SP-08): killed craft `unit` of `player` spins away before
    // it explodes (right after its unit_destroyed event), and the spin ended: it explodes.
    spin_away_started = 6,
    spin_away_ended = 7,
    reinforcement_unloaded = 8, // WR-40: reserved by coordinator; arrival completed for `unit`
    station_replaced = 9, // WPR-52: coordinator-reserved; unit=old station, sequence=new station
    pad_captured = 10, // coordinator-reserved: includes transitions to neutral
    pad_construction_started = 11,
    pad_construction_completed = 12,
    pad_structure_sold = 13, // coordinator-reserved: WBP-32, unit=sold child, sequence=parent
    player_quit = 14, // coordinator-reserved: intentional departure, WBF-48
    manual_target_timeout = 15, // WAD-39: feedback belongs to the requesting player only
    ability_cancelled = 16, // coordinator-reserved, WHZ-23; sequence carries AbilityKind
    ability_ready = 17, // WHZ-24, WAB-13: also a finished recharge; sequence carries AbilityKind
    special_weapon_fired = 18, // WSW-22/33: every wrapper pulse; sequence carries source index.
    special_weapon_ready = 19, // WSW-33: source recharge completed while enabled; sequence carries index.
    controller_changed = 20, // ADR-020: one event per transferred live root/member, ordered by ID.
    // TSW-05/06: `unit` is the tactical super weapon object, `player` its owner. tsw_approach_started opens the
    // approach, tsw_speech_threshold carries the crossed ETA threshold in whole seconds (60, 30, 15, 5) in `sequence`,
    // tsw_in_range is the arrival at the attack distance. Presentation events: none of them feeds the state hash.
    tsw_approach_started = 21,
    tsw_speech_threshold = 22,
    tsw_in_range = 23,
    // TSW-08..TSW-11 (the fire sequence): `unit` is the super weapon object, `player` its owner; for the target events
    // `sequence` is the 1-based target index (the setup's target list), so the presentation names the prop and its
    // replacement list. tsw_power_up_started opens the sequence (voice, sound, music, cinematic), tsw_attack_started the
    // attack clip, tsw_target_destroyed the destruction (explosion, jitter, prop removal), planet_obliterated the planet
    // commit the galactic side consumes (once per battle), tsw_debris_created the replacement props, tsw_sequence_complete
    // the end of the post wait. Presentation and hand-off events: none of them feeds the state hash.
    tsw_power_up_started = 24,
    tsw_attack_started = 25,
    tsw_target_destroyed = 26,
    planet_obliterated = 27,
    tsw_debris_created = 28,
    tsw_sequence_complete = 29,
    // Lua Change_Owner: `unit` changed owner; player is the new owner and sequence the previous one (like pad_captured, but
    // without the pad capture sounds). The viewer drops the previous owner's selection and control groups on it.
    object_owner_changed = 30,
    // WAB-11, AB-65: a timed ability of `unit` ran out, or its team's ion shot ended; sequence carries AbilityKind.
    // A craft names its squadron's container, as the two events above do.
    ability_finished = 31,
    // 32 is reserved for another change.
    // WGT-30, SND-65: coordinator-reserved. `player`, the invader or the defender of a campaign's network battle, now has
    // overwhelming odds. It accompanies that player's whole-map reveal, at most once for each of the two.
    overwhelming_odds = 33,
};

// UA-07: the internal damage kind of a hit, the system Death_Clone entries are keyed by (DG-05). It is not the armor table's
// damage type. Only kinds a rule names for a delivered hit are listed. `unspecified` is every other hit, an ordinary shot
// included: which kind the original gives those is unverified (UA-P1).
enum class DamageKind : std::uint8_t {
    unspecified = 0,
    fire = 1,            // LR11-38/39, WLEN-46
    force_lightning = 2, // WLAB-42
    force_whirlwind = 3, // WLAB-45, WLAB-48
    eat = 4,             // WLAB-49
    crush = 5,           // LC-25
    infection = 6,       // LR11-26
};
// The kind's authored name ("Damage_Fire"); empty for `unspecified`.
[[nodiscard]] std::string_view damage_kind_name(DamageKind kind) noexcept;
// The kind an authored damage tag names, ASCII case-insensitive; `unspecified` for any other text.
[[nodiscard]] DamageKind damage_kind(std::string_view name) noexcept;

enum class RejectReason : std::uint8_t {
    none = 0,
    unit_not_live = 1,
    unit_not_owned = 2,
    target_not_live = 3,
    target_not_hostile = 4,
    not_damageable = 5,    // #72: the unit's type has no durability profile
    hardpoint_invalid = 6, // #72: no destroyable hardpoint with that index
    target_is_unit = 7,    // #452: a guard or attack-move naming the ordered unit itself
    ability_unavailable = 8, // #76: the unit lacks the ability, or it is not ready or already in that state
    // #530 (docs/behaviour/space-purchasing.md):
    cannot_produce = 9,        // PU-11: not in the station's list, the station not live or allied, or not available
    queue_full = 10,           // PU-14
    insufficient_credits = 11, // PU-15
    no_queue_entry = 12,       // PU-17: no such entry to cancel
    not_in_pool = 13,          // PU-33: no pooled unit of that type
    no_population_room = 14,   // PU-21, PU-33
    invalid_position = 15,     // PU-31, PU-32
    no_economy = 16,           // the session has no economy rules, or the issuer none
    arriving = 17,             // PU-39: the unit is still arriving from hyperspace
    battle_decided = 18,       // WR-19: pending victory forbids reinforcement
    target_hidden = 19,        // WST-11: a stealth-invisible enemy, for a type that cannot target stealth (coordinator-reserved)
    beacon_unavailable = 20, // coordinator-reserved: HCB-12, no agreed faction beacon rule.
    unit_not_controlled = 21, // coordinator-reserved: #4590 P2, mobile unit not controlled by the issuing seat
    gift_recipient_invalid = 22, // ADR-020: recipient must be another active human on the same side.
};

// One event per listed unit of an executed command, in command order then unit order, each
// followed by the destruction events it caused; then the destruction events of the tick's
// durability service in ascending unit ID, then the spin-away events (#447: the spins that ended,
// in ascending unit ID, then those started, in destruction order), then the tick's victory event
// (#77). tick is the frame that produced it; it is published with completed tick + 1. Destruction,
// spin-away and victory events carry sequence zero and no order; a destruction or spin-away event
// carries the unit's owner, a victory the winner.
// WNO-23: pad_captured carries the new owner in player and the previous owner in sequence.
// WBP-18: pad_construction_completed carries the finished child in unit and the
// replaced under-construction child in sequence, preserving its authored completion cue.
struct Event {
    std::uint64_t tick{};
    EventKind kind{EventKind::order_accepted};
    PlayerId player{};
    std::uint64_t sequence{};
    EntityId unit{};
    OrderKind order{OrderKind::none};
    RejectReason reason{RejectReason::none};
    std::uint32_t hardpoint{}; // hardpoint_destroyed only; encoded as one byte below 255 (see append_event)
    std::uint32_t special_pulse{}; // special_weapon_fired: 0 initial, 1..N continuation.
    SeatId previous_controller{}, controller{}; // controller_changed only; faction owner stays in player.
    // unit_destroyed only: the killing blow's kind (UA-07). Presentation only: never encoded, hashed or saved.
    DamageKind damage_kind{DamageKind::unspecified};
    friend constexpr bool operator==(const Event&, const Event&) noexcept = default;
};

[[nodiscard]] std::string_view to_string(OrderKind kind) noexcept;
[[nodiscard]] std::string_view to_string(EventKind kind) noexcept;
[[nodiscard]] std::string_view to_string(RejectReason reason) noexcept;
[[nodiscard]] std::string_view to_string(AbilityKind kind) noexcept;
[[nodiscard]] std::string_view to_string(AbilityAction action) noexcept;

namespace diagnostic_codes {
inline constexpr std::string_view malformed = "EAWR-SIM-0301";
inline constexpr std::string_view version = "EAWR-SIM-0302";
inline constexpr std::string_view resource_limit = "EAWR-SIM-0303";
inline constexpr std::string_view order = "EAWR-SIM-0304";
inline constexpr std::string_view invalid_setup = "EAWR-SIM-0305";
inline constexpr std::string_view invalid_issuer = "EAWR-SIM-0306";
inline constexpr std::string_view late_command = "EAWR-SIM-0307";
inline constexpr std::string_view invalid_command = "EAWR-SIM-0308";
inline constexpr std::string_view command_rejected = "EAWR-SIM-0309";
inline constexpr std::string_view worker_failure = "EAWR-SIM-0310";
inline constexpr std::string_view land_provider_unavailable = "EAWR-SIM-0311";
inline constexpr std::string_view invalid_land_terrain = "EAWR-SIM-0312";
inline constexpr std::string_view invalid_land_path = "EAWR-SIM-0313";
// A campaign setup record of payload version 5 or 6, written before the location flag existed (not read; see
// docs/replay-format.md). No other failure uses this code.
inline constexpr std::string_view older_campaign_setup = "EAWR-SIM-0314";
} // namespace diagnostic_codes

} // namespace eawr::sim::tactical
