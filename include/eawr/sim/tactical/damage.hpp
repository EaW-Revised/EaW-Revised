#pragma once

#include "eawr/core/result.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/tactical/ion.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Projectile flight, damage types against armor, shield absorption and regeneration (P2-11,
// #74; docs/behaviour/space-damage.md). Everything here is a pure function of Q24 values: no
// clock, thread or host input.
namespace eawr::sim::tactical {

inline constexpr std::size_t max_curve_points = 64;
inline constexpr std::uint32_t max_damage_types = 1024;
// Multipliers and curve values are bounded so every product of the pipeline stays in Q24: a
// hit amount (at most max_hit_amount_whole) times the curve value times an armor multiplier
// stays below a quarter of Q24's 2^39 whole units. FoC's own data stays far inside (armor
// multipliers up to 10, curve values up to 1).
inline constexpr std::int64_t max_damage_multiplier = 256;
// WAB-66: the largest hit amount the pipeline carries before the curve and armor products: the Q24 budget divided by
// the two multiplier bounds (just under 2^21 whole units, 2^21 - 1 by integer division). Every ability, mode and
// difficulty factor applied to an amount saturates here instead of failing the step; below it the product is exact,
// so no ordinary result moves. The cap is below the largest hulls (max_hull_health, 2^32), so a scaled hit does not
// kill those at once; the console kill therefore bypasses the target's factor.
inline constexpr std::int64_t max_hit_amount_whole =
    (std::numeric_limits<std::int64_t>::max() / math::Fixed::scale / 4) / (max_damage_multiplier * max_damage_multiplier);
[[nodiscard]] inline math::Fixed scale_hit_amount(const math::Fixed amount, const math::Fixed factor) noexcept {
    const auto cap = max_hit_amount_whole * math::Fixed::scale;
    const auto product = math::multiply(amount, factor);
    if (!product) return math::Fixed::from_raw((amount.raw() < 0) != (factor.raw() < 0) ? -cap : cap);
    return math::Fixed::from_raw(std::clamp<std::int64_t>(product.value().raw(), -cap, cap));
}
// A damage mode of exactly one leaves the amount untouched (as apply_hit does), so scripted damage keeps its full
// amount at mode 1 and only a differing mode saturates.
[[nodiscard]] inline math::Fixed scale_by_mode(const math::Fixed amount, const math::Fixed mode) noexcept {
    return mode.raw() == math::Fixed::scale ? amount : scale_hit_amount(amount, mode);
}

// Fails with EAWR-SIM-0305 unless the recharge interval is at least one frame, the depleted
// values are >= 0 and bounded, the curve has at most max_curve_points points with strictly
// increasing x in [0, 3600] and y in [0, max_damage_multiplier] whose spline evaluates in Q24
// between every pair of points, the table is damage_types x
// armor_types with both at most max_damage_types, every multiplier is in [0,
// max_damage_multiplier], and every profile's shields and armor indices fit the table.
[[nodiscard]] core::Result<void> validate_damage(const DurabilityTable& table);
void normalize_damage(DurabilityTable& table, core::LoadNoteBuffer& notes);

// Damage_To_Armor_Mod for the pair; 1 when either index is not in the table.
[[nodiscard]] math::Fixed armor_multiplier(
    const DamageRules& rules, std::uint32_t damage_type, std::uint32_t armor_type) noexcept;

// The Diminishing_Firepower factor `frames` after the target's last projectile hit (DG-05): the
// natural cubic spline through the control points, the end values outside them, capped to
// [0, max_damage_multiplier] (FoC's curve peaks near 1.18, far below the cap).
[[nodiscard]] core::Result<math::Fixed> diminishing_factor(const DamageRules& rules, std::uint64_t frames);

// What arrives at a unit: a projectile's hit (DG-01) or scripted damage (DG-20).
enum class HitKind : std::uint8_t { ordinary, asteroid, delayed, crush };
// WHZ-12: coordinator-reserved keyed service stream, sequential within a unit/frame.
inline constexpr std::uint32_t asteroid_service_slot = 0xfffe0004U;
struct Hit {
    math::Fixed amount{};
    std::uint32_t damage_type{no_type_index};
    bool projectile{};        // a projectile hit; scripted damage otherwise
    bool shield_damage{true}; // Projectile_Does_Shield_Damage
    bool hitpoint_damage{true}; // Projectile_Does_Hitpoint_Damage
    std::uint32_t hardpoint{hull_target}; // a destroyable hardpoint, or the hull
    // DG-05's two gates, both true in every M2 case: the shooter's allow-diminishing-firepower mode
    // flag when it fired (DurabilityProfile::allow_diminishing_firepower) and the projectile's
    // internal damage type being the misc type, the default (ShotProfile::internal_damage_misc).
    // Diminishing firepower applies, and the target's last-hit frame advances, only when both hold;
    // ignored for scripted damage.
    bool allow_diminishing_firepower{true};
    bool internal_damage_misc{true};
    math::Fixed defense{};    // DG-26: the target's defense modifier; a projectile does 1 - this times its damage
    bool energy_damage{};     // EN-07: Projectile_Does_Energy_Damage; ignored for scripted damage
    bool area{}; // WAD-23: secondary route, no original aimed-hardpoint override
    HitKind kind{HitKind::ordinary};
    EntityId source{invalid_entity_id}; // WHZ-14: source field retained on environmental hits
    // WHE-51: current active modes, target then source, before diminishing/defense/armor.
    math::Fixed take_damage_multiplier{math::Fixed::from_raw(math::Fixed::scale)};
    math::Fixed cause_damage_multiplier{math::Fixed::from_raw(math::Fixed::scale)};
    bool bypass_take_damage_mode{}; // explicit internal delivery bypass, not a damage category
    // AB-73, WLAB-82: the target's active ability armor type; replaces both of its profile's armor types.
    std::optional<std::uint32_t> ability_armor{};
    // TL-03: the target's per-unit Lua Make_Invulnerable flag; blocks combat and environment damage like DG-40.
    bool target_script_invulnerable{};
    // DG-40: an ability's own damage is not a projectile but is combat damage all the same; invulnerability blocks it.
    bool ability_damage{};
    // SCK-01: the target's per-unit Lua Set_Cannot_Be_Killed flag; a hit that would destroy the unit leaves its hull at what
    // it was before the hit (at least 1).
    bool target_cannot_be_killed{};
    DamageKind damage_kind{DamageKind::unspecified}; // UA-07: names the death clone when this hit kills; no other effect
    bool shield_stowed{}; // LDA-04. Bypass absorption without spending or depleting the pool.
};

struct HitOutcome {
    DamageOutcome damage;       // what the hull or hardpoint lost
    math::Fixed absorbed{};     // what the shield took
    math::Fixed drained{};      // what the energy pool lost (EN-07)
    bool shields_depleted{};    // this hit took the shield to zero
    // Presentation only, never state: the shield took all of the hit (FoC's absorbed flag, which
    // picks the shield-absorb effect), and the hull armor multiplier that scaled what went on
    // (one when nothing reached the armor stage; FoC's armor-reduced effect is <= 0.75).
    bool shield_absorbed{};
    math::Fixed armor_multiplier{math::Fixed::from_raw(math::Fixed::scale)};
    bool cancelled{}; // WAD-03: take-damage ability handoff, independent of shield absorption
    std::uint32_t routed_hardpoint{hull_target}; // final ordinary damage route for the blast seam
    bool storm_shield_branch{}; // WHZ-32: branch feedback/cancellation, independent of absorption
};

// WCC-54: immutable damage-delivery facts for presentation. No audio dependency,
// event number, canonical state, replay encoding or checkpoint storage.
struct DamageIdentity {
    EntityId unit{};
    TypeId type_id{};
    PlayerId owner{};
    friend bool operator==(const DamageIdentity&, const DamageIdentity&) noexcept = default;
};
struct DamageChange {
    DamageIdentity target{};
    std::optional<DamageIdentity> source{};
    math::Fixed hull_before{}, hull_after{}, max_hull{};
    friend bool operator==(const DamageChange&, const DamageChange&) noexcept = default;
};

// Ordered environmental feedback, outside canonical state and replay hashes.
struct AsteroidImpact {
    EntityId target{};
    Hit hit;
    HitOutcome outcome;
};

// Applies one hit at `frame` (DG-01 to DG-11, DG-20). Needs the table's damage rules; a
// projectile hit's amount is in [0, max_hit_damage] like a validated projectile's damage.
[[nodiscard]] core::Result<HitOutcome> apply_hit(const DurabilityProfile& profile, const DamageRules& rules,
    DurabilityState& state, const Hit& hit, std::uint64_t frame,
    math::Fixed land_cover = math::Fixed::from_raw(math::Fixed::scale));
class CombatRandom;
// WHZ-14: ordinary random-start circular selection over the complete hardpoint list.
[[nodiscard]] std::uint32_t random_destroyable_hardpoint(
    const DurabilityProfile& profile, const DurabilityState& state, CombatRandom& random) noexcept;
// WAD-27: the route a random-hardpoint projectile delivers to. One WHZ-14 selection (a single draw over
// the complete hardpoint list, then a forward wrapping scan for a live destroyable point, targetability
// ignored) names a hardpoint, and its collision-mesh route replaces `current`, whatever the aim was.
// With no live destroyable hardpoint, or no route for the chosen mesh, `current` is kept.
[[nodiscard]] std::uint32_t random_hardpoint_route(const DurabilityProfile& profile, const DurabilityState& state,
    std::span<const std::string> selectors, std::uint32_t current, CombatRandom& random) noexcept;
// The first authored hardpoint with this collision-mesh selector; hull when absent/empty.
[[nodiscard]] std::uint32_t damage_mesh_route(std::span<const std::string> selectors, std::uint32_t selected) noexcept;

// The shield depletion effect (DG-08) at `frame`.
[[nodiscard]] bool shield_depleted(const DamageRules& rules, const DurabilityState& state, std::uint64_t frame) noexcept;
[[nodiscard]] bool in_ion_storm(const DamageRules& rules, const DurabilityState& state, std::uint64_t frame) noexcept;

// WLS-02: direct shield-only damage, without armor, damage modes, energy drain or hull overflow.
void drain_shields(const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state,
    math::Fixed amount, std::uint64_t frame) noexcept;

// WHE-34: takes `amount` from a shield above zero with the shield setter (DG-08). It is not damage: an ion storm does not
// stop it and it adds nothing to a running depletion effect. An empty shield is left alone, so its effect never restarts.
void lower_shields(const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state,
    math::Fixed amount, std::uint64_t frame) noexcept;

// WLAB-11: a unit spends its whole shield. It starts the depletion effect as a shield emptied by damage does (DG-08);
// an effect that already runs keeps its start.
void empty_shields(const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state,
    std::uint64_t frame) noexcept;

// One shield recharge (DG-13 to DG-16, EN-04); the session calls it on the unit's recharge
// frames. A unit with an energy pool pays for what the shield gains, or gains nothing.
// `multiplier` is an active ability's shield regen multiplier (AB-22); a negative one drains.
[[nodiscard]] core::Result<void> recharge_shields(const DurabilityProfile& profile, const DamageRules& rules,
    DurabilityState& state, std::uint64_t frame, math::Fixed multiplier = math::Fixed::from_raw(math::Fixed::scale));

// --- The energy pool (#361, docs/behaviour/space-damage.md EN-01 to EN-07) -----------------------

// Whether the unit has a pool: the rules bind one and the type is POWERED (EN-01).
[[nodiscard]] bool has_energy_pool(const DurabilityProfile& profile, const DamageRules& rules) noexcept;

// One energy recharge (EN-02): Energy_Refresh_Rate times an active ability's energy regen
// multiplier (AB-23), kept in [0, Energy_Capacity].
[[nodiscard]] core::Result<void> recharge_energy(const DurabilityProfile& profile, const DamageRules& rules,
    DurabilityState& state, math::Fixed multiplier = math::Fixed::from_raw(math::Fixed::scale));

// A shot that costs `amount` (EN-05, EN-06): true and the pool drained when the unit has a pool
// holding at least `amount`; true without a cost when `amount` is zero; false otherwise.
[[nodiscard]] bool draw_energy(
    const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state, math::Fixed amount) noexcept;

// After a unit lost hardpoints: once its last shield generator is gone the shield drops to zero
// and never recharges again (DG-17).
void shield_generators_lost(
    const DurabilityProfile& profile, const DamageRules& rules, DurabilityState& state, std::uint64_t frame) noexcept;

// --- Projectiles ------------------------------------------------------------------------------

// A model-space box, scaled by the type's Scale_Factor: the union of its collidable meshes
// (DG-31). A type without one cannot be hit by projectiles.
struct CollisionBox {
    math::Vec3 min{};
    math::Vec3 max{};
    friend constexpr bool operator==(const CollisionBox&, const CollisionBox&) noexcept = default;
};

// WAD-01: immutable type-level budget; direct shot multipliers never change it.
// The CombatBonuses slots (WPR-51 order).
enum class CombatBonusStat : std::uint32_t { health, damage, energy, shield, defense, speed, fire_range };

// Projectile_Combat_Mod_*: a timed modifier a detonating projectile puts on enemy objects inside its
// blast radius. `stat` indexes CombatBonuses (health, damage, energy, shield, defense, speed, fire range);
// `key` is the projectile type's name CRC, the modifier's stacking category (one live modifier per target and key).
struct CombatModProfile {
    bool enabled{};
    std::uint32_t stat{};
    math::Fixed value{};
    std::uint32_t duration_frames{};
    std::uint64_t categories{};
    std::uint32_t key{};
    friend bool operator==(const CombatModProfile&, const CombatModProfile&) = default;
};
struct BlastProfile {
    math::Fixed damage{};
    math::Fixed radius{};
    bool dropoff{};
    std::int32_t tiers{5};
    std::int32_t max_victims{5000};
    std::optional<FactionId> immune_faction{};
    math::Fixed max_delay{math::Fixed::from_raw(math::Fixed::scale * 4 / 5)};
    [[nodiscard]] bool enabled() const noexcept { return damage.raw() > 0 && radius.raw() > 0; }
    friend bool operator==(const BlastProfile&, const BlastProfile&) = default;
};

// WAD-04 / RFL-01..08: authored flight endpoints, independent of weapon range.
// RFL-17: a land rocket's path follows the terrain; land_rocket_to_ground ends on it (Projectile_Target_Point_On_Terrain).
// WPJ-43: a land grenade falls along a ballistic arc from its launch velocity.
// WPJ-19: a land bomb keeps its launch facing and speed while it falls faster and faster.
enum class FlightKind : std::uint8_t { ordinary, rocket, default_projectile, land_rocket, land_rocket_to_ground, grenade, falling_bomb };
[[nodiscard]] constexpr bool is_land_rocket(const FlightKind kind) noexcept {
    return kind == FlightKind::land_rocket || kind == FlightKind::land_rocket_to_ground;
}
[[nodiscard]] constexpr bool is_rocket(const FlightKind kind) noexcept {
    return kind == FlightKind::rocket || is_land_rocket(kind);
}
struct FlightProfile {
    FlightKind kind{FlightKind::ordinary};
    bool target_radius{};
    std::optional<math::Fixed> lifetime{}; // seconds, only used without positive travel allowance
    math::Fixed authored_distance{};
    math::Fixed curve_distance{};
    math::Fixed curve_offset{};
    math::Fixed straight_distance{};
    // WPJ-43, WPJ-19: a grenade and a bomb have no rocket path. They keep their gravity (units per frame squared) in
    // curve_distance; a grenade's curve_offset above 0 lets it be thrown slower than Max_Speed.
    [[nodiscard]] constexpr math::Fixed gravity() const noexcept {
        return kind == FlightKind::grenade || kind == FlightKind::falling_bomb ? curve_distance : math::Fixed{};
    }
    [[nodiscard]] constexpr bool lobs_slower() const noexcept { return kind == FlightKind::grenade && curve_offset.raw() > 0; }
    // WPJ-44: and a straight_distance above 0 makes it stick to what it hits (Projectile_Grenade_Sticks_On_Collision).
    [[nodiscard]] constexpr bool sticks() const noexcept { return kind == FlightKind::grenade && straight_distance.raw() > 0; }
    friend bool operator==(const FlightProfile&, const FlightProfile&) = default;
};
// Empty for a supported profile; otherwise names the authored input and its failed domain.
// RFL-16: flight allowance is a scalar, not a bounded world coordinate.
[[nodiscard]] std::string_view flight_profile_error(const FlightProfile& profile) noexcept;
struct RocketSegment {
    math::Vec3 a{}, b{}, c{}, d{}; // cubic a + t*(b + t*(c + t*d))
    math::Fixed length{};
    friend bool operator==(const RocketSegment&, const RocketSegment&) = default;
};
struct FlightState {
    FlightProfile profile{};
    math::Vec3 origin{}, aim{};
    std::uint64_t age_frames{};
    math::Fixed path_distance{};
    bool path_initialized{};
    bool shield_redirected{}; // RFL-07: sticky even when entry cannot rebuild a detour
    math::Fixed shield_allowance{}; // retained target-radius allowance after a detour attempt
    std::vector<RocketSegment> path{};
    friend bool operator==(const FlightState&, const FlightState&) = default;
};

// WRB-10: a key into the immutable combat table, independent of damage ownership.
enum class ProjectileProfileKind : std::uint32_t { ordinary, ability, barrage, death, charged_blast = 4, lucky_shot = 5, maximum_firepower = 6 };
struct ProjectileProfileKey {
    TypeId type{};
    std::uint32_t weapon{};
    ProjectileProfileKind kind{};
    TypeId holder{}; // WLK-02: original holder identity survives reflection and shooter removal.
    friend bool operator==(const ProjectileProfileKey&, const ProjectileProfileKey&) = default;
};

// A projectile in flight (hashed state when the table binds damage rules).
struct Projectile {
    std::uint64_t id{};                   // creation order, from 1
    EntityId shooter{};
    PlayerId owner{};
    std::uint32_t weapon{};               // the shooter's weapon slot key (HardPoints index or object_weapon)
    EntityId target{};
    std::uint32_t target_hardpoint{};     // the hardpoint the shot aimed at, or no_hardpoint
    math::Vec3 position{};
    math::Vec3 step{};                    // displacement per frame
    math::Fixed speed{};                  // |step|; changes in flight only under an acceleration (WPJ-08)
    math::Fixed travelled{};
    math::Fixed max_travel{};
    math::Fixed damage{};
    std::uint32_t damage_type{no_type_index};
    bool shield_damage{true};
    bool hitpoint_damage{true};
    // Captured at the shot (DG-05): the shooter's allow-diminishing-firepower flag and whether the
    // projectile's internal damage type is the misc type, the default.
    bool allow_diminishing_firepower{true};
    bool internal_damage_misc{true};
    // A homing projectile (#361, MS-01 to MS-07): its facing in degrees (yaw in [0, 360), pitch
    // positive downward, FoC's convention), its turn limit, whether it still holds its target,
    // and its aim offset in the target's frame (applied only when all three parts are nonzero).
    bool homing{};
    bool locked{};
    math::Fixed turn_rate{}; // WPJ-17: also retained by direct projectiles with a positive turn limit
    math::Fixed yaw{};
    math::Fixed pitch{};
    math::Vec3 offset{};
    // Ion weapons (#561): the shot drains energy (EN-07) and stuns what it hits (IS-01).
    bool energy_damage{};
    std::optional<IonStunShot> ion_stun{};
    BlastProfile blast{};
    CombatModProfile combat_mod{}; // Projectile_Combat_Mod_*, captured at launch; applied on detonation
    bool explosion_requested{}; // WAD-05: explicit service request, never implicit deletion
    math::Fixed source_damage_factor{math::Fixed::from_raw(math::Fixed::scale)}; // WCC-44 cause term, separate from instance overrides
    std::optional<std::uint32_t> disable_engines_frames{}; // EN-08, captured at launch
    std::optional<FlightState> flight{};
    std::uint64_t muzzle_delay_until{}; // positive only: PROJ bit11, appended expiry frame
    math::Fixed damage_delay{};
    bool damages_random_hardpoints{}; // WAD-27, captured at launch; hashed only when true
    math::Fixed acceleration{}; // WPJ-08, captured at launch; hashed only when nonzero
    std::optional<ProjectileProfileKey> profile_key{}; // captured at launch, survives every deflection
    bool reflected{}; // detached from the original shooter; overrides also encode their profile key
    friend bool operator==(const Projectile&, const Projectile&) = default;
};

// Whether the segment from `from` to `to` enters `box` placed by `transform` (rotation and
// position), and the entry fraction in [0, 1] (Q24). A segment that starts inside enters at 0.
[[nodiscard]] core::Result<std::optional<math::Fixed>> segment_enters_box(
    const CollisionBox& box, const math::Mat3x4& transform, const math::Vec3& from, const math::Vec3& to);

} // namespace eawr::sim::tactical
