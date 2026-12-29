#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/motion.hpp"

#include "../replay_internal.hpp"
#include "tactical_internal.hpp"

#include <algorithm>
#include <array>
#include "eawr/core/ascii.hpp"
#include <functional>
#include <limits>
#include <utility>
#include <cstdlib>
#include <string>

namespace eawr::sim::tactical {
namespace {

using math::Fixed;

constexpr std::int64_t one_raw = Fixed::scale;
// WAB-24: cover ordinary rates and formation deceleration, which admits the coordinate bound.
constexpr std::int64_t speed_limit_raw = std::numeric_limits<std::int64_t>::max()
    / std::max(max_motion_rate, max_motion_coordinate);

struct KindName {
    AbilityKind kind;
    std::string_view name;
};

constexpr std::array<KindName, 35> kind_names{{
    {AbilityKind::defend, "DEFEND"},
    {AbilityKind::turbo, "TURBO"},
    {AbilityKind::power_to_weapons, "POWER_TO_WEAPONS"},
    {AbilityKind::spoiler_lock, "SPOILER_LOCK"},
    {AbilityKind::ion_cannon_shot, "ION_CANNON_SHOT"},
    {AbilityKind::invulnerability, "INVULNERABILITY"},
    {AbilityKind::concentrate_fire, "CONCENTRATE_FIRE"},
    {AbilityKind::barrage, "BARRAGE"},
    {AbilityKind::energy_weapon, "ENERGY_WEAPON"},
    {AbilityKind::tractor_beam, "TRACTOR_BEAM"},
    {AbilityKind::harmonic_bomb, "HARMONIC_BOMB"},
    {AbilityKind::weaken_enemy, "WEAKEN_ENEMY"},
    {AbilityKind::replenish_wingmen, "REPLENISH_WINGMEN"},
    {AbilityKind::hunt, "HUNT"},
    {AbilityKind::missile_shield, "MISSILE_SHIELD"},
    {AbilityKind::sensor_jamming, "SENSOR_JAMMING"},
    {AbilityKind::buzz_droids, "BUZZ_DROIDS"},
    {AbilityKind::laser_defense, "LASER_DEFENSE"},
    {AbilityKind::full_salvo, "FULL_SALVO"},
    {AbilityKind::stealth, "STEALTH"},
    {AbilityKind::self_destruct, "SELF_DESTRUCT"},
    {AbilityKind::corrupt_systems, "CORRUPT_SYSTEMS"},
    {AbilityKind::leech_shields, "LEECH_SHIELDS"},
    {AbilityKind::lure, "LURE"},
    {AbilityKind::interdict, "INTERDICT"},
    {AbilityKind::cluster_bomb, "CLUSTER_BOMB"},
    {AbilityKind::fow_reveal_ping, "FOW_REVEAL_PING"},
    {AbilityKind::blast, "BLAST"},
    {AbilityKind::rocket_attack, "ROCKET_ATTACK"},
    {AbilityKind::super_laser, "SUPER_LASER"},
    {AbilityKind::deploy_squad, "DEPLOY_SQUAD"},
    {AbilityKind::lucky_shot, "LUCKY_SHOT"},
    {AbilityKind::targeted_invulnerability, "TARGETED_INVULNERABILITY"}, // #10843: spawned-object kinds, space too
    {AbilityKind::area_effect_heal, "AREA_EFFECT_HEAL"},
    // #10844: SPREAD_OUT on a space unit; the land session keeps its own vocabulary (land_ability_kind).
    {AbilityKind::spread_out, "SPREAD_OUT"},
}};

[[nodiscard]] bool iequals(const std::string_view left, const std::string_view right) noexcept {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (core::ascii_upper(static_cast<unsigned char>(left[index])) != core::ascii_upper(static_cast<unsigned char>(right[index]))) {
            return false;
        }
    }
    return true;
}

// frames x multiplier, rounded half up, saturating at the largest frame count; the multiplier is non-negative here.
// Split into whole and fraction so no product leaves int64: frames x whole is at most 2^32 x 2^36 / 2^24, frames x
// fraction is below 2^32 x 2^24 (WAB-65).
[[nodiscard]] std::uint32_t scaled_frames(const std::uint32_t frames, const Fixed multiplier) noexcept {
    if (multiplier.raw() <= 0) return 0;
    const auto whole_part = multiplier.raw() / one_raw;
    const auto fraction = multiplier.raw() % one_raw;
    const auto count = static_cast<std::int64_t>(frames);
    // frames x whole may itself pass int64 for a factor near the representable bound and a saturated frame count.
    if (whole_part != 0 && count > std::numeric_limits<std::int64_t>::max() / whole_part) return std::numeric_limits<std::uint32_t>::max();
    const auto scaled = count * whole_part + (count * fraction + one_raw / 2) / one_raw;
    return static_cast<std::uint32_t>(std::min<std::int64_t>(scaled, std::numeric_limits<std::uint32_t>::max()));
}

[[nodiscard]] core::Result<Fixed> speed_product(const Fixed left, const Fixed right) {
    auto result = math::multiply(left, right);
    if (!result) return result;
    // WAB-24: retain positive half-away rounding. Unsigned wrap preserves the low 25 product bits;
    // a half tie with an even truncated quotient is the only difference from math's ties-to-even.
    const auto low = static_cast<std::uint64_t>(left.raw()) * static_cast<std::uint64_t>(right.raw());
    if ((low & (2 * one_raw - 1)) == one_raw / 2)
        return core::Result<Fixed>::success(Fixed::from_raw(result.value().raw() + 1));
    return result;
}

[[nodiscard]] Fixed modifier_of(const AbilityModifiers& modifiers, const AbilityModifier modifier) noexcept {
    switch (modifier) {
    case AbilityModifier::weapon_delay: return modifiers.weapon_delay;
    case AbilityModifier::shield_regen: return modifiers.shield_regen;
    case AbilityModifier::shield_regen_interval: return modifiers.shield_regen_interval;
    case AbilityModifier::energy_regen: return modifiers.energy_regen;
    case AbilityModifier::energy_regen_interval: return modifiers.energy_regen_interval;
    case AbilityModifier::speed: return modifiers.speed;
    case AbilityModifier::scatter_radius: return modifiers.scatter_radius;
    case AbilityModifier::cause_damage: return modifiers.cause_damage;
    case AbilityModifier::take_damage: return modifiers.take_damage;
    case AbilityModifier::fire_rate: return modifiers.fire_rate;
    }
    return Fixed::from_raw(one_raw);
}

} // namespace

core::Result<Fixed> ability_product(const Fixed left, const Fixed right) {
    // WAB-65: speed_product rounds positive ties away from zero; apply it to magnitudes so negative ties do too.
    const auto negative = (left.raw() < 0) != (right.raw() < 0);
    auto magnitude = speed_product(Fixed::from_raw(left.raw() < 0 ? -left.raw() : left.raw()),
        Fixed::from_raw(right.raw() < 0 ? -right.raw() : right.raw()));
    if (!magnitude || !negative) return magnitude;
    return core::Result<Fixed>::success(Fixed::from_raw(-magnitude.value().raw()));
}

std::string_view to_string(const AbilityKind kind) noexcept {
    for (const auto& entry : kind_names) {
        if (entry.kind == kind) return entry.name;
    }
    // WLAB-01: the rest of the 75-name vocabulary (the appended land kinds).
    for (const auto& entry : ability_vocabulary()) {
        if (entry.kind == kind) return entry.name;
    }
    return "NONE";
}

std::string_view to_string(const AbilityEndCause cause) noexcept {
    switch (cause) {
    case AbilityEndCause::none: return "none";
    case AbilityEndCause::expired: return "expired";
    case AbilityEndCause::switched_off: return "switched_off";
    case AbilityEndCause::new_order: return "new_order";
    case AbilityEndCause::shield_depleted: return "shield_depleted";
    case AbilityEndCause::stunned: return "stunned";
    case AbilityEndCause::engines_lost: return "engines_lost";
    case AbilityEndCause::nebula: return "nebula";
    case AbilityEndCause::target_lost: return "target_lost";
    case AbilityEndCause::spent: return "spent";
    case AbilityEndCause::owner_changed: return "owner_changed";
    case AbilityEndCause::unavailable: return "unavailable";
    }
    return "unknown";
}

std::string_view to_string(const AbilityAction action) noexcept {
    switch (action) {
    case AbilityAction::activate: return "activate";
    case AbilityAction::deactivate: return "deactivate";
    case AbilityAction::autofire_on: return "autofire_on";
    case AbilityAction::autofire_off: return "autofire_off";
    }
    return "unknown";
}

std::uint32_t projectile_defence_category(const Projectile& shot) noexcept {
    return (shot.homing ? defence_category_missile : 0U)
        | (shot.flight && is_rocket(shot.flight->profile.kind) ? defence_category_rocket : 0U);
}

AbilityKind ability_kind(const std::string_view name) noexcept {
    for (const auto& entry : kind_names) {
        if (iequals(entry.name, name)) return entry.kind;
    }
    return AbilityKind::none;
}

SpecialAbilityKind special_ability_kind(const std::string_view name) noexcept {
    constexpr std::array<std::pair<std::string_view, SpecialAbilityKind>, 22> names{{
        {"Combat_Bonus_Ability", SpecialAbilityKind::combat_bonus},
        {"Reduce_Production_Price_Ability", SpecialAbilityKind::production_price},
        {"Concentrate_Fire_Attack_Ability", SpecialAbilityKind::concentrate_fire},
        {"Tractor_Beam_Attack_Ability", SpecialAbilityKind::tractor_beam},
        {"Energy_Weapon_Attack_Ability", SpecialAbilityKind::energy_weapon},
        {"Sensor_Jamming_Ability", SpecialAbilityKind::sensor_jamming},
        {"Corrupt_Systems_Ability", SpecialAbilityKind::corrupt_systems},
        {"Blast_Ability", SpecialAbilityKind::blast},
        {"Stealth_Ability", SpecialAbilityKind::stealth},
        {"Find_Weakness_Ability", SpecialAbilityKind::find_weakness},
        {"Maximum_Firepower_Attack_Ability", SpecialAbilityKind::maximum_firepower},
        {"Laser_Defense_Ability", SpecialAbilityKind::laser_defense},
        {"Leech_Shields_Ability", SpecialAbilityKind::leech_shields},
        {"Redirect_Blaster_Ability", SpecialAbilityKind::redirect_blaster},
        {"Absorb_Blaster_Ability", SpecialAbilityKind::absorb_blaster},
        {"Force_Healing_Ability", SpecialAbilityKind::force_healing},
        {"Enable_Radar_Ability", SpecialAbilityKind::enable_radar},
        {"Super_Laser_Ability", SpecialAbilityKind::super_laser},
        {"Lucky_Shot_Attack_Ability", SpecialAbilityKind::lucky_shot},
        {"Ion_Cannon_Shot_Attack_Ability", SpecialAbilityKind::ion_cannon_shot},
        {"Force_Sight_Ability", SpecialAbilityKind::force_sight},
        {"Repair_Ability", SpecialAbilityKind::repair},
    }};
    for (const auto& [spelling, kind] : names) if (iequals(name, spelling)) return kind;
    return SpecialAbilityKind::none;
}
SpecialActivationStyle special_activation_style(const std::string_view name) noexcept {
    constexpr std::array<std::pair<std::string_view, SpecialActivationStyle>, 9> names{{
        {"Space_Automatic", SpecialActivationStyle::space_automatic},
        {"Ground_Automatic", SpecialActivationStyle::ground_automatic},
        {"Ground_Activated", SpecialActivationStyle::ground_activated},
        {"Galactic_Automatic", SpecialActivationStyle::galactic_automatic},
        {"User_Input", SpecialActivationStyle::user_input},
        {"Skirmish_Automatic", SpecialActivationStyle::skirmish_automatic},
        {"Global_Automatic", SpecialActivationStyle::global_automatic},
        {"Combat_Automatic", SpecialActivationStyle::combat_automatic},
        {"Special_Attack", SpecialActivationStyle::special_attack},
    }};
    for (const auto& [spelling, style] : names) if (iequals(name, spelling)) return style;
    return SpecialActivationStyle::unspecified;
}
std::uint32_t special_service_interval(const SpecialAbilityKind kind) noexcept {
    // WHE-09: five traced active handlers use one logical frame; the base uses zero. WLD-03: the point
    // defence counts logical frames, so it services every frame too.
    return kind == SpecialAbilityKind::energy_weapon || kind == SpecialAbilityKind::concentrate_fire
        || kind == SpecialAbilityKind::tractor_beam || kind == SpecialAbilityKind::sensor_jamming
        || kind == SpecialAbilityKind::blast || kind == SpecialAbilityKind::stealth
        || kind == SpecialAbilityKind::laser_defense || kind == SpecialAbilityKind::leech_shields
        || kind == SpecialAbilityKind::force_healing || kind == SpecialAbilityKind::super_laser
        || kind == SpecialAbilityKind::ion_cannon_shot ? 1U : 0U; // WST-04, WLS-02, WSH-06, AB-70
}
bool special_type_matches(const SpecialAbilityFilter& filter, const TypeId type, const std::uint64_t categories) noexcept {
    // WHE-14: explicit inclusion precedes both category admission and exclusions.
    if (std::binary_search(filter.applicable_types.begin(), filter.applicable_types.end(), type)) return true;
    return (filter.applicable_categories & categories) != 0 && (filter.excluded_categories & categories) == 0
        && !std::binary_search(filter.excluded_types.begin(), filter.excluded_types.end(), type);
}
bool special_target_admitted(const SpecialAbilityProfile& handler, const SpecialTargetState& target, const bool activation) noexcept {
    if (!special_type_matches(handler.filter, target.type, target.categories)) return false;
    switch (handler.kind) {
    case SpecialAbilityKind::energy_weapon: return target.living && !target.in_nebula && target.projectile_collision;
    case SpecialAbilityKind::leech_shields: return target.living && !target.in_nebula && (!activation || target.shields_up);
    // U-09: only the supported space-ship locomotor is admitted until the virtual exclusion is identified.
    case SpecialAbilityKind::tractor_beam: return target.living && !target.in_nebula && target.ship_locomotor;
    case SpecialAbilityKind::super_laser:
    case SpecialAbilityKind::lucky_shot: return target.living && !target.in_nebula;
    case SpecialAbilityKind::ion_cannon_shot: return !target.in_nebula;
    default: return true; // the other handlers gate on the authored filter alone
    }
}
SpecialAbilityState initial_special_abilities(const std::span<const SpecialAbilityProfile> profiles, const bool default_enabled) {
    SpecialAbilityState state;
    state.slots.resize(profiles.size());
    for (std::size_t slot = 0; slot < profiles.size(); ++slot)
        state.slots[slot].enabled = profiles[slot].initially_enabled.value_or(default_enabled);
    return state;
}

namespace {
std::string lock_name(const std::string_view name) {
    std::string result(name);
    for (auto& character : result)
        character = static_cast<char>(core::ascii_lower(static_cast<unsigned char>(character)));
    return result;
}
}

bool set_named_ability_lock(NamedAbilityLocks& locks, const PlayerId owner, const UnitAbilityProfile& profile,
    const std::string_view name, const bool locked) {
    if (name.empty() || (std::none_of(profile.special.begin(), profile.special.end(),
        [&](const auto& special) { return iequals(special.name, name); })
        && std::none_of(profile.income_defaults.begin(), profile.income_defaults.end(),
            [&](const auto& entry) { return iequals(entry.first, name); })
        && std::none_of(profile.modifier_names.begin(), profile.modifier_names.end(),
            [&](const auto& entry) { return iequals(entry, name); }))) return false;
    const auto key = std::tuple{owner, profile.type_id, lock_name(name)};
    const auto found = locks.find(key);
    if (found != locks.end() && found->second == locked) return false;
    locks.insert_or_assign(key, locked);
    return true;
}

bool has_named_ability_lock(const NamedAbilityLocks& locks, const PlayerId owner, const TypeId type,
    const std::string_view name) {
    return locks.find(std::tuple{owner, type, lock_name(name)}) != locks.end();
}

bool named_ability_enabled(const NamedAbilityLocks& locks, const PlayerId owner, const TypeId type,
    const SpecialAbilityProfile& special) {
    return named_ability_enabled(locks, owner, type, lock_name(special.name), special.initially_enabled.value_or(true));
}

bool named_ability_enabled(const NamedAbilityLocks& locks, const PlayerId owner, const TypeId type,
    const std::string_view name, const bool initially_enabled) {
    const auto found = locks.find(std::tuple{owner, type, name});
    return found == locks.end() ? initially_enabled : !found->second;
}

bool automatic_ability_style(const std::string_view style, const BattleDomain domain, const bool multiplayer) {
    // PU-08: both income handlers default to Combat_Automatic. Explicit/event styles
    // remain dormant until their trigger dispatch is implemented (legacy #6266).
    return style.empty() || iequals(style, "Global_Automatic") || iequals(style, "Combat_Automatic")
        || (iequals(style, "Space_Automatic") && domain == BattleDomain::space)
        || (iequals(style, "Ground_Automatic") && domain == BattleDomain::land)
        || (iequals(style, "Skirmish_Automatic") && multiplayer);
}
IncomeEventStyle income_event_style(const std::string_view style) noexcept {
    if (iequals(style, "Special_Attack")) return IncomeEventStyle::special_attack;
    if (iequals(style, "Take_Damage")) return IncomeEventStyle::take_damage;
    if (iequals(style, "User_Input")) return IncomeEventStyle::user_input;
    return IncomeEventStyle::none;
}
bool automatic_ability_style(const SpecialActivationStyle style, const BattleDomain domain, const bool multiplayer) {
    // WSH-10: share the automatic mode admission with income; unspecified healing never auto-starts.
    switch (style) {
    case SpecialActivationStyle::space_automatic: return automatic_ability_style("Space_Automatic", domain, multiplayer);
    case SpecialActivationStyle::ground_automatic: return automatic_ability_style("Ground_Automatic", domain, multiplayer);
    case SpecialActivationStyle::global_automatic: return automatic_ability_style("Global_Automatic", domain, multiplayer);
    case SpecialActivationStyle::combat_automatic: return automatic_ability_style("Combat_Automatic", domain, multiplayer);
    case SpecialActivationStyle::skirmish_automatic: return automatic_ability_style("Skirmish_Automatic", domain, multiplayer);
    default: return false;
    }
}
std::size_t activate_special_abilities(const std::span<const SpecialAbilityProfile> profiles, SpecialAbilityState& state,
    const SpecialActivationStyle style, const SpecialActivationContext& context, const bool first_only, SpecialAbilityHandler& handler) {
    if (state.service_cancelled || profiles.size() != state.slots.size() || !context.owner_exists || !context.type_exists
        || style == SpecialActivationStyle::unspecified) return 0;
    std::size_t succeeded = 0;
    for (std::size_t slot = 0; slot < profiles.size(); ++slot) {
        const auto& profile = profiles[slot];
        auto& current = state.slots[slot];
        // WHE-10: retain declared order and short-circuit the gates in retail order.
        if (profile.style != style || !handler.ready(slot, context) || !handler.appropriate_mode(slot, context.mode)
            || !current.enabled || current.cancelled || !handler.appropriate_target(slot, context)
            || !handler.available(slot, context)) continue;
        current.context = context;
        struct ClearContext {
            SpecialAbilitySlot& slot;
            ~ClearContext() { slot.context.reset(); }
        } clear{current};
        if (!handler.apply(slot, current, context)) continue;
        ++succeeded;
        current.despawn_success = profile.causes_despawn;
        if (first_only) break;
    }
    return succeeded;
}
std::size_t service_special_abilities(const std::span<const SpecialAbilityProfile> profiles, SpecialAbilityState& state,
    const SpecialActivationContext& context, const std::uint64_t frame, SpecialAbilityHandler& handler) {
    // WHE-09: no catch-up loop and no base-interval polling.
    if (state.service_cancelled || profiles.size() != state.slots.size() || !context.owner_exists || !context.type_exists
        || context.death_clone || context.map_editor
        || std::all_of(state.slots.begin(), state.slots.end(), [](const auto& slot) { return slot.cancelled; })) return 0;
    std::size_t calls = 0;
    for (std::size_t slot = 0; slot < profiles.size(); ++slot) {
        const auto interval = profiles[slot].service_interval;
        auto& current = state.slots[slot];
        if (interval == 0 || !current.enabled || current.cancelled || current.next_service_frame > frame) continue;
        current.next_service_frame = frame <= UINT64_MAX - interval ? frame + interval : UINT64_MAX;
        handler.service(slot, current, frame);
        ++calls;
    }
    return calls;
}
void delete_special_owner(const std::span<const SpecialAbilityProfile> profiles, SpecialAbilityState& state,
    const SpecialAbilityMode mode, SpecialAbilityHandler& handler) {
    state.service_cancelled = true;
    if (profiles.size() != state.slots.size()) return;
    // WHE-12: sparse tracked recipients only, never a scan of the world.
    for (std::size_t slot = 0; slot < profiles.size(); ++slot) {
        auto& current = state.slots[slot];
        if (!current.enabled || !handler.appropriate_mode(slot, mode) || current.despawn_success) continue;
        for (const auto target : current.targets)
            if (handler.target_live(target)) handler.remove_effect(slot, target);
        current.targets.clear();
        current.context.reset();
        handler.terminate(slot);
    }
}
void delete_special_target(SpecialAbilityState& state, const EntityId target) {
    for (auto& slot : state.slots) std::erase(slot.targets, target);
}
void append_special_abilities(std::vector<std::uint8_t>& bytes, const SpecialAbilityState& state) {
    sim::detail::append_u32(bytes, state.service_cancelled ? 1U : 0U);
    sim::detail::append_u32(bytes, 0);
    sim::detail::append_u64(bytes, state.slots.size());
    for (const auto& slot : state.slots) {
        // WSPL-08: bit 8 announces a SUPER_LASER use block, so every other handler keeps its bytes.
        const bool laser = slot.laser_face || slot.laser_anim_started || slot.laser_fired || slot.laser_ending
            || slot.laser_face_target != 0 || slot.laser_fire_start != 0 || slot.laser_anim_tick != 0 || slot.laser_end_tick != 0;
        sim::detail::append_u32(bytes, (slot.enabled ? 1U : 0U) | (slot.cancelled ? 2U : 0U) | (slot.despawn_success ? 4U : 0U)
            | (laser ? 8U : 0U));
        sim::detail::append_u32(bytes, slot.context ? 1U : 0U);
        sim::detail::append_u64(bytes, slot.next_service_frame);
        if (slot.context) {
            const auto& context = *slot.context;
            sim::detail::append_u64(bytes, context.owner); sim::detail::append_u64(bytes, context.target);
            sim::detail::append_u32(bytes, static_cast<std::uint32_t>(context.mode));
            sim::detail::append_u32(bytes, (context.owner_exists ? 1U : 0U) | (context.type_exists ? 2U : 0U)
                | (context.death_clone ? 4U : 0U) | (context.map_editor ? 8U : 0U));
        }
        sim::detail::append_u64(bytes, slot.targets.size());
        for (const auto target : slot.targets) sim::detail::append_u64(bytes, target);
        if (laser) {
            sim::detail::append_u32(bytes, (slot.laser_face ? 1U : 0U) | (slot.laser_anim_started ? 2U : 0U)
                | (slot.laser_fired ? 4U : 0U) | (slot.laser_ending ? 8U : 0U));
            sim::detail::append_u64(bytes, slot.laser_face_target);
            sim::detail::append_u64(bytes, slot.laser_fire_start);
            sim::detail::append_u64(bytes, slot.laser_anim_tick);
            sim::detail::append_u64(bytes, slot.laser_end_tick);
        }
    }
    if (std::any_of(state.slots.begin(), state.slots.end(), [](const auto& slot) {
        return slot.jammer_initialized || slot.jammer_registered || slot.jammer_unregistered
            || slot.jammer_disabled_registration;
    })) {
        sim::detail::append_u32(bytes, 0x4d414a53U);
        for (const auto& slot : state.slots) {
            sim::detail::append_u32(bytes, (slot.jammer_initialized ? 1U : 0U) | (slot.jammer_active ? 2U : 0U)
                | (slot.jammer_unregistered ? 4U : 0U) | (slot.jammer_registered ? 8U : 0U)
                | (slot.jammer_disabled_registration ? 16U : 0U));
            sim::detail::append_u32(bytes, slot.jammer_remaining);
        }
    }
}

const UnitAbilityProfile* AbilityTable::find(const TypeId type_id) const noexcept {
    const auto found = std::lower_bound(profiles.begin(), profiles.end(), type_id,
        [](const UnitAbilityProfile& profile, const TypeId value) { return profile.type_id < value; });
    return found != profiles.end() && found->type_id == type_id ? &*found : nullptr;
}

math::Fixed AbilityTable::combat_rating(const TypeId type_id) const noexcept {
    const auto found = std::lower_bound(combat_ratings.begin(), combat_ratings.end(), type_id,
        [](const auto& row, const TypeId value) { return row.first < value; });
    return found != combat_ratings.end() && found->first == type_id ? found->second : math::Fixed{};
}

bool AbilityTable::human(const PlayerId player) const noexcept {
    return std::binary_search(humans.begin(), humans.end(), player);
}

bool AbilityTable::autofire_default(const PlayerId player) const noexcept {
    return std::binary_search(autofire_defaults.begin(), autofire_defaults.end(), player);
}

core::Result<void> validate_ability_profile(const UnitAbilityProfile& profile) {
    const auto invalid = [](const std::string& message) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "ability table: " + message));
    };
    const auto bounded = [](const Fixed value, const bool positive) {
        return value.raw() <= max_ability_multiplier * one_raw && value.raw() >= -max_ability_multiplier * one_raw
            && (!positive || value.raw() > 0);
    };
    // WAB-65: the seven ordinary non-speed modifiers share the representation-derived limit.
    const auto wide = [](const Fixed value, const bool positive) {
        return value.raw() <= max_ability_value_raw && value.raw() >= -max_ability_value_raw
            && (!positive || value.raw() > 0);
    };
    const auto type = " (type " + std::to_string(profile.type_id) + ")";
    if (profile.abilities.empty() && profile.special.empty() && !profile.force_sensitive && profile.income_defaults.empty()
        && profile.default_member_abilities.empty() && profile.modifier_names.empty()) {
        return invalid("a type has an ability, a nested handler or is force sensitive" + type);
    }
    if (profile.stealth_detection_frames > max_ability_frames) return invalid("stealth detection hold exceeds one hour" + type);
    if (profile.special.size() > 256) return invalid("too many nested handlers" + type);
    for (const auto& special : profile.special) {
        const auto sorted_unique = [](const auto& ids) {
            return std::adjacent_find(ids.begin(), ids.end(), std::greater_equal<TypeId>{}) == ids.end()
                && (ids.empty() || ids.front() != 0);
        };
        if (special.name.empty() || special.kind == SpecialAbilityKind::none
            || static_cast<unsigned>(special.kind) > static_cast<unsigned>(SpecialAbilityKind::repair)
            || static_cast<unsigned>(special.style) > static_cast<unsigned>(SpecialActivationStyle::special_attack)
            || special.service_interval > max_ability_frames
            || !sorted_unique(special.filter.applicable_types) || !sorted_unique(special.filter.excluded_types))
            return invalid("invalid nested handler" + type);
        if (special.land_channel && (special.land_channel->windup_frames > max_ability_frames
            || special.land_channel->active_frames > max_ability_frames
            || special.land_channel->min_range.raw() < 0
            || special.land_channel->max_range < special.land_channel->min_range
            || special.land_channel->max_range.raw() > max_combat_distance * one_raw))
            return invalid("invalid land channel duration or range" + type);
        if (special.kind == SpecialAbilityKind::redirect_blaster
            && (special.redirect_chance.raw() < 0 || special.redirect_chance.raw() > one_raw
                || special.block_chance.raw() < 0 || special.block_chance.raw() > one_raw
                || special.reaction_arc.raw() < 0 || special.reaction_arc.raw() > 360 * one_raw
                || special.max_redirect_angle.raw() < 0 || special.max_redirect_angle.raw() > 180 * one_raw))
            return invalid("invalid redirect blaster chance, arc or angle" + type);
        if (special.kind == SpecialAbilityKind::absorb_blaster
            && (special.absorb_chance.raw() < 0 || special.absorb_chance.raw() > one_raw
                || special.absorb_percentage.raw() < 0 || special.absorb_percentage.raw() > one_raw
                || special.absorb_amount.raw() < 0 || special.absorb_amount.raw() > max_durability_health * one_raw))
            return invalid("invalid absorb blaster chance, percentage or amount" + type);
        if (special.kind == SpecialAbilityKind::force_healing
            && (special.heal_range.raw() < 0 || special.heal_range.raw() > max_combat_distance * one_raw
                || special.heal_percent.raw() < 0 || special.heal_percent.raw() > 64 * one_raw
                // WSH-09: a negative amount is passive damage (debug build); only its size is bounded.
                || special.heal_amount.raw() < -max_hit_damage * one_raw || special.heal_amount.raw() > max_durability_health * one_raw
                || special.heal_interval_frames > max_ability_frames))
            return invalid("invalid automatic healing data" + type);
    }
    // #4666: any number of abilities, one per kind; distinct modelled kinds also bound the count.
    for (std::size_t first = 0; first < profile.abilities.size(); ++first) {
        for (std::size_t second = first + 1; second < profile.abilities.size(); ++second) {
            if (profile.abilities[first].kind == profile.abilities[second].kind) {
                return invalid("a type's abilities are of distinct kinds" + type);
            }
        }
    }
    auto speed_envelope = Fixed::from_raw(one_raw);
    constexpr std::array<AbilityModifier, 7> ordinary_modifiers{AbilityModifier::weapon_delay, AbilityModifier::shield_regen,
        AbilityModifier::shield_regen_interval, AbilityModifier::energy_regen, AbilityModifier::energy_regen_interval,
        AbilityModifier::scatter_radius, AbilityModifier::fire_rate};
    // The authored tag of each ordinary modifier, for the refusal messages.
    constexpr std::array<std::string_view, 7> ordinary_tags{"WEAPON_DELAY_MULTIPLIER", "SHIELD_REGEN_MULTIPLIER",
        "SHIELD_REGEN_INTERVAL_MULTIPLIER", "ENERGY_REGEN_MULTIPLIER", "ENERGY_REGEN_INTERVAL_MULTIPLIER",
        "SCATTER_RADIUS_MULTIPLIER", "FIRE_RATE_MULTIPLIER"};
    const auto limit_text = std::to_string(max_ability_value_raw / one_raw);
    std::array<Fixed, 7> ordinary_envelope{};
    ordinary_envelope.fill(Fixed::from_raw(one_raw));
    for (const auto& ability : profile.abilities) {
        if (ability.kind == AbilityKind::none || to_string(ability.kind) == "NONE") {
            return invalid("unknown ability kind" + type);
        }
        if ((ability.kind == AbilityKind::missile_shield || ability.kind == AbilityKind::sensor_jamming)
            && (ability.effective_radius.raw() < 0 || ability.effective_radius.raw() > max_combat_distance * one_raw))
            return invalid("projectile defence radius out of range" + type);
        if (ability.kind == AbilityKind::stealth) {
            // WST-02: the nested Stealth_Ability named by GUI_Activated_Ability_Name does the work.
            const auto handler = std::find_if(profile.special.begin(), profile.special.end(), [&](const auto& special) {
                return special.name == ability.gui_activated_ability_name && special.kind == SpecialAbilityKind::stealth
                    && special.style == SpecialActivationStyle::user_input;
            });
            if (handler == profile.special.end() || ability.expiration_frames == 0 || ability.team
                || handler->stealth_transition.raw() < 0 || handler->stealth_transition.raw() > 60 * one_raw)
                return invalid("invalid stealth handler, time limit or transition" + type);
        }
        if (ability.kind == AbilityKind::laser_defense) {
            const auto handler = std::find_if(profile.special.begin(), profile.special.end(), [&](const auto& special) {
                return special.name == ability.gui_activated_ability_name
                    && special.kind == SpecialAbilityKind::laser_defense
                    && special.style == SpecialActivationStyle::user_input;
            });
            if (handler == profile.special.end() || !ability.recharge_at_activation
                || ability.expiration_frames == 0 || ability.expiration_frames != handler->defence_duration_frames
                || handler->defence_radius.raw() <= 0 || handler->defence_radius.raw() > max_combat_distance * one_raw
                || handler->defence_min_travel.raw() < 0 || handler->defence_min_travel.raw() > max_combat_distance * one_raw
                || handler->defence_categories == 0 || handler->defence_beam_frames == 0
                || handler->defence_look_frames > max_ability_frames || handler->defence_beam_frames > max_ability_frames)
                return invalid("invalid laser defence handler, radius, duration or categories" + type);
        } else if (ability.kind == AbilityKind::shield_flare && ability.shield_flare) {
            const auto& flare = *ability.shield_flare;
            if (!ability.recharge_at_activation || !ability.expiration_frames || ability.gui_activated_ability_name.empty()
                || flare.radius.raw() <= 0 || flare.radius.raw() > max_combat_distance * one_raw
                || flare.max_damage.raw() <= 0 || flare.max_damage.raw() > max_hit_damage * one_raw
                || flare.charge_seconds.raw() < 0 || flare.charge_seconds.raw() > 3600 * one_raw)
                return invalid("invalid shield flare" + type);
        } else if (ability.recharge_at_activation && ability.kind != AbilityKind::corrupt_systems
            && ability.kind != AbilityKind::leech_shields && ability.kind != AbilityKind::blast
            && ability.kind != AbilityKind::deploy_squad) {
            return invalid("this ability cannot recharge from activation" + type);
        }
        if (ability.kind == AbilityKind::blast) {
            const auto handler = std::find_if(profile.special.begin(), profile.special.end(), [&](const auto& special) {
                return special.name == ability.gui_activated_ability_name && special.kind == SpecialAbilityKind::blast
                    && special.style == SpecialActivationStyle::user_input;
            });
            if (handler == profile.special.end() || !ability.charged_blast || !handler->charged_blast
                || ability.charged_blast != handler->charged_blast || ability.team || !ability.recharge_at_activation
                || ability.expiration_frames != 0 || ability.charged_blast->charge_frames > max_ability_frames
                || ability.charged_blast->damage_multiplier.raw() < 0
                || ability.charged_blast->damage_multiplier.raw() > max_damage_factor_raw)
                return invalid("invalid BLAST handler, charge or multiplier" + type);
        } else if (ability.charged_blast) return invalid("charged profile belongs to BLAST" + type);
        if (ability.kind == AbilityKind::corrupt_systems) {
            const auto handler = std::find_if(profile.special.begin(), profile.special.end(), [&](const auto& special) {
                return special.name == ability.gui_activated_ability_name && special.kind == SpecialAbilityKind::corrupt_systems
                    && special.style == SpecialActivationStyle::user_input;
            });
            const auto distance = [](const math::Fixed value) { return value.raw() >= 0 && value.raw() <= max_combat_distance * one_raw; };
            if (handler == profile.special.end() || !ability.recharge_at_activation || ability.expiration_frames != 0
                || !distance(ability.effective_radius) || !distance(handler->corrupt_min_range)
                || !distance(handler->corrupt_max_range) || !distance(handler->corrupt_inaccuracy)
                || handler->corrupt_min_range > handler->corrupt_max_range
                || handler->corrupt_drain_per_frame.raw() < 0 || handler->corrupt_drain_per_frame.raw() > max_combat_distance * one_raw
                || handler->corrupt_duration_frames == 0 || handler->corrupt_duration_frames > max_ability_frames)
                return invalid("invalid corrupt-systems handler, range, duration or drain" + type);
        }
        if (ability.kind == AbilityKind::replenish_wingmen && ability.replenish_team == 0)
            return invalid("wingman replenishment requires an authored team" + type);
        const bool spawns = ability.kind == AbilityKind::harmonic_bomb || ability.kind == AbilityKind::weaken_enemy
            || ability.kind == AbilityKind::cluster_bomb || ability.kind == AbilityKind::fow_reveal_ping
            || ability.kind == AbilityKind::self_destruct || space_spawned_object_kind(ability.kind);
        if (ability.unresolved_spawn && (!spawns || ability.spawned))
            return invalid("inconsistent unresolved spawned reference" + type);
        if (ability.spawned_object_type != 0 && ((ability.kind != AbilityKind::fow_reveal_ping
                && ability.kind != AbilityKind::self_destruct) || ability.spawned || ability.unresolved_spawn))
            return invalid("inconsistent spawned game object (WFP-02, WSD-14)" + type);
        if ((ability.kind == AbilityKind::harmonic_bomb || ability.kind == AbilityKind::weaken_enemy
            || ability.kind == AbilityKind::cluster_bomb || ability.kind == AbilityKind::fow_reveal_ping
            || space_spawned_object_kind(ability.kind))
            && !ability.unresolved_spawn && ability.spawned_object_type == 0) {
            if (!ability.spawned || ability.spawned->type == 0 || ability.spawned->damage.raw() < 0
                || ability.spawned->countdown_frames > max_ability_frames || ability.spawned->reach.raw() < 0
                || ability.spawned->reach.raw() > 65536 * one_raw || ability.spawned->z_offset.raw() != 0)
                return invalid("invalid spawned ability profile or unsupported placement offset (U-10)" + type);
            const auto& spawn = *ability.spawned;
            const auto distance = [](const Fixed value) { return value.raw() >= 0 && value.raw() <= 65536 * one_raw; };
            if (!distance(spawn.speed) || !distance(spawn.max_travel) || !distance(math::Fixed::from_raw(std::abs(spawn.acceleration.raw())))
                || (spawn.lifetime && (spawn.lifetime->raw() < 0 || spawn.lifetime->raw() > (std::int64_t{1} << 18) * one_raw))
                || (spawn.reveal_range && !distance(*spawn.reveal_range))
                || spawn.dense_reveal_multiplier.raw() < 0 || spawn.dense_reveal_multiplier.raw() > one_raw)
                return invalid("invalid spawned projectile flight or reveal range" + type);
            if (ability.kind == AbilityKind::cluster_bomb
                && (spawn.ring_count == 0 || spawn.ring_count > 65536 || spawn.countdown_frames == 0 || spawn.speed.raw() <= 0))
                return invalid("invalid cluster ring or countdown (WCB-03)" + type);
            // WFP-02: this creates the authored object; REVEAL is that object's independent behaviour.
            if (ability.kind == AbilityKind::fow_reveal_ping && spawn.ring_count != 0)
                return invalid("reveal ping cannot use a cluster ring (WFP-02)" + type);
            const auto& invulnerability = ability.spawned->invulnerability;
            const auto& heal = ability.spawned->heal;
            if ((invulnerability.on_detonation && (invulnerability.radius.raw() < 0
                    || invulnerability.radius.raw() > 65536 * one_raw || invulnerability.duration_frames > max_ability_frames))
                || (heal.on_detonation && (heal.radius.raw() < 0 || heal.radius.raw() > 65536 * one_raw)))
                return invalid("invalid invulnerability or instant-heal projectile data (#10843)" + type);
            const auto& weaken = ability.spawned->weaken;
            if (weaken.on_detonation && (weaken.radius.raw() <= 0 || weaken.radius.raw() > 65536 * one_raw
                || weaken.duration_frames == 0 || weaken.duration_frames > max_ability_frames || weaken.categories == 0
                || weaken.take_damage_increase.raw() < 0 || weaken.take_damage_increase.raw() > 4 * one_raw
                // WHE-62: negate the signed percentage at application; negative reductions raise damage.
                // WAB-66: a positive reduction floors the victim's damage at zero, so it only needs the representation
                // bound; a negative one raises the victim's damage and keeps the 64 ceiling.
                || weaken.cause_damage_reduction.raw() < -max_ability_multiplier * one_raw
                || weaken.cause_damage_reduction.raw() > max_damage_factor_raw))
                return invalid("invalid weaken radius, duration, categories or contribution" + type);
        }
        // WSD-01: the countdown needs an authored expiration, and the blast object an enabled area blast.
        if (ability.kind == AbilityKind::self_destruct
            && (ability.expiration_frames == 0 || (!ability.unresolved_spawn && ability.spawned_object_type == 0
                && (!ability.spawned || ability.spawned->type == 0
                    || !ability.spawned->blast.enabled() || ability.spawned->countdown_frames != 0
                    || ability.spawned->weaken.on_detonation || ability.spawned->z_offset.raw() != 0))))
            return invalid("self destruct requires an expiration and a blast object" + type);
        if (ability.kind == AbilityKind::energy_weapon || ability.kind == AbilityKind::tractor_beam
            || ability.kind == AbilityKind::leech_shields || ability.kind == AbilityKind::super_laser) {
            const auto expected = ability.kind == AbilityKind::energy_weapon
                ? SpecialAbilityKind::energy_weapon : ability.kind == AbilityKind::leech_shields
                    ? SpecialAbilityKind::leech_shields : ability.kind == AbilityKind::super_laser
                        ? SpecialAbilityKind::super_laser : SpecialAbilityKind::tractor_beam;
            const auto handler = std::find_if(profile.special.begin(), profile.special.end(), [&](const auto& special) {
                return special.name == ability.gui_activated_ability_name && special.kind == expected;
            });
            if (handler == profile.special.end() || handler->beam_min_range.raw() < 0
                || handler->beam_max_range.raw() < 0
                || handler->damage_per_frame.raw() < 0 || handler->damage_per_frame.raw() > 65536 * one_raw
                || handler->target_speed_decrease.raw() < 0 || handler->target_speed_decrease.raw() > one_raw)
                return invalid("invalid beam handler, range or target contribution" + type);
            if (ability.kind == AbilityKind::leech_shields && (!ability.recharge_at_activation
                || handler->leech_duration_frames == 0 || handler->leech_duration_frames > max_ability_frames
                || ability.expiration_frames != handler->leech_duration_frames
                || handler->leech_damage_bonus.raw() <= 0 || handler->leech_damage_bonus.raw() > max_damage_factor_raw))
                return invalid("invalid shield leech duration or damage contribution" + type);
        }
        if (ability.kind == AbilityKind::concentrate_fire) {
            const auto handler = std::find_if(profile.special.begin(), profile.special.end(), [&](const auto& special) {
                return special.name == ability.gui_activated_ability_name
                    && special.kind == SpecialAbilityKind::concentrate_fire;
            });
            if (ability.effective_radius.raw() < 0 || handler == profile.special.end()
                || handler->target_damage_increase.raw() < 0 || handler->target_damage_increase.raw() > max_damage_factor_raw
                || handler->target_speed_decrease.raw() < 0 || handler->target_speed_decrease.raw() > one_raw) {
                return invalid("invalid concentrate-fire radius, handler or target modifiers" + type);
            }
        }
        // AB-60, WAB-70: ION_CANNON_SHOT and BUZZ_DROIDS are team abilities, without a time limit.
        // WLAB-03: the team kinds of the table (adds TARGETED_HACK and TARGETED_REPAIR for land containers).
        const bool team_kind = ability_kind_flags(ability.kind).team;
        if ((ability.team && !team_kind) || (team_kind && ability.expiration_frames != 0)) {
            return invalid("only the team kinds (ION_CANNON_SHOT, BUZZ_DROIDS, LUCKY_SHOT, TARGETED_HACK, TARGETED_REPAIR) are team abilities, without a time limit" + type);
        }
        if (ability.kind == AbilityKind::buzz_droids) {
            const auto in = [](const Fixed value) { return value.raw() >= 0 && value.raw() <= 65536 * one_raw; };
            const auto& buzz = ability.buzz;
            // WAB-70: the activation range is an authored distance without a ceiling (debug build); only negative is wrong.
            if (!buzz || buzz->droid_type == 0 || buzz->min_range.raw() < 0 || buzz->max_range.raw() < 0 || !in(buzz->chase_radius)
                || !in(buzz->damage_radius) || !in(buzz->enemy_damage) || !in(buzz->own_damage) || !in(buzz->speed)
                || buzz->activation_frames > max_ability_frames)
                return invalid("invalid buzz-droid profile (WAB-70)" + type);
        } else if (ability.buzz) {
            return invalid("buzz-droid data on another ability" + type);
        }
        if (ability.kind == AbilityKind::lure) {
            // WLU-01: the craft's own pulse data, absent when it lists no type; a team container never holds it.
            const auto& lure = ability.lure;
            if (lure && (ability.team || lure->radius.raw() < 0 || lure->radius.raw() > max_combat_distance * one_raw
                || lure->pulse_frames > max_ability_frames
                || lure->target_types.empty()
                || std::adjacent_find(lure->target_types.begin(), lure->target_types.end(), std::greater_equal<TypeId>{})
                    != lure->target_types.end()
                || lure->target_types.front() == 0))
                return invalid("invalid lure radius, pulse or target types (WLU-01)" + type);
        } else if (ability.lure) {
            return invalid("lure data on another ability" + type);
        }
        const auto longest_run = ability.kind == AbilityKind::laser_defense ? max_defence_frames : max_ability_frames; // WLD-02a
        if (ability.expiration_frames > longest_run || ability.recharge_frames > max_ability_frames) {
            return invalid("expiration and recharge frames are at most " + std::to_string(max_ability_frames) + type);
        }
        const auto& m = ability.modifiers;
        // WLK-03: only the shot-specific cause-damage input bypasses the ordinary mode cap.
        // AB-22/AB-23: an interval multiplier of 0 is accepted (the interval then floors at one frame); negative is not.
        // WLAB-37: a zero delay on maximum firepower allows a shot every service.
        const bool continuous = ability.kind == AbilityKind::maximum_firepower && m.weapon_delay.raw() == 0;
        for (std::size_t kind = 0; kind < ordinary_modifiers.size(); ++kind) {
            const auto factor = modifier_of(m, ordinary_modifiers[kind]);
            const auto positive = (!continuous && ordinary_modifiers[kind] == AbilityModifier::weapon_delay)
                || ordinary_modifiers[kind] == AbilityModifier::scatter_radius;
            if (!wide(factor, positive)) {
                return invalid(std::string(ordinary_tags[kind]) + " value " + std::to_string(factor.raw() / one_raw)
                    + " is outside the supported range (up to just under " + limit_text + ")" + type);
            }
        }
        if (!wide(m.weapon_delay, !continuous) || !wide(m.shield_regen, false) || !wide(m.shield_regen_interval, false)
            || m.shield_regen_interval.raw() < 0 || !wide(m.energy_regen, false) || !wide(m.energy_regen_interval, false)
            || m.energy_regen_interval.raw() < 0 || m.speed.raw() < 0 || m.speed.raw() > speed_limit_raw
            || !wide(m.scatter_radius, true)
            || (ability.kind != AbilityKind::lucky_shot && !bounded(m.cause_damage, false)) || !bounded(m.take_damage, false)
            || !wide(m.fire_rate, false) || m.cause_damage.raw() < 0 || m.take_damage.raw() < 0) {
            return invalid("a multiplier is out of bounds" + type);
        }
        // WAB-65: like speed, multiply only the magnitudes above one in authored order. This bounds every active
        // subset and intermediate product of each ordinary modifier, so the live product never overflows.
        if (ability.kind != AbilityKind::lucky_shot) {
            for (std::size_t kind = 0; kind < ordinary_envelope.size(); ++kind) {
                const auto factor = modifier_of(m, ordinary_modifiers[kind]);
                const auto magnitude = Fixed::from_raw(factor.raw() < 0 ? -factor.raw() : factor.raw());
                if (magnitude.raw() <= one_raw) continue;
                const auto combined = ability_product(ordinary_envelope[kind], magnitude);
                if (!combined || combined.value().raw() > max_ability_value_raw)
                    return invalid(std::string(ordinary_tags[kind]) + " factors combine beyond the supported limit of just under "
                        + limit_text + type);
                ordinary_envelope[kind] = combined.value();
            }
        }
        // WAB-24: omitting every factor <= 1 bounds every active subset, including intermediate
        // products before a later zero or reduction. Lucky Shot never contributes ordinary modes.
        if (ability.kind != AbilityKind::lucky_shot && m.speed.raw() > one_raw) {
            const auto combined = speed_product(speed_envelope, m.speed);
            if (!combined || combined.value().raw() > speed_limit_raw)
                return invalid("speed multiplier combination exceeds the Q24 motion range" + type);
            speed_envelope = combined.value();
        }
        if (ability.kind == AbilityKind::barrage
            && (ability.barrage_target_type == 0 || ability.expiration_frames == 0
                || (ability.fixed_inaccuracy && (ability.fixed_inaccuracy->raw() < 0
                    || ability.fixed_inaccuracy->raw() > (std::int64_t{1} << 18) * one_raw))
                || std::abs(ability.target_z_offset.raw()) > (std::int64_t{1} << 18) * one_raw)) {
            return invalid("invalid barrage target or accuracy" + type);
        }
    }
    return core::Result<void>::success();
}

core::Result<void> validate_abilities(const AbilityTable& table) {
    const auto invalid = [](const std::string& message) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "ability table: " + message));
    };
    for (std::size_t index = 1; index < table.profiles.size(); ++index) {
        if (table.profiles[index - 1].type_id >= table.profiles[index].type_id) {
            return invalid("type IDs must strictly increase");
        }
    }
    if (table.sensor_jam_frames > max_ability_frames) return invalid("the sensor jamming time is out of range");
    for (std::size_t index = 1; index < table.humans.size(); ++index) {
        if (table.humans[index - 1] >= table.humans[index]) return invalid("humans must strictly increase");
    }
    if (!std::is_sorted(table.market_team_members.begin(), table.market_team_members.end(), [](const auto& a, const auto& b) {
            return std::tie(a.type, a.kind) < std::tie(b.type, b.kind);
        })) return invalid("market team member identities must be ordered");
    for (std::size_t index = 0; index < table.combat_ratings.size(); ++index) {
        if ((index != 0 && table.combat_ratings[index - 1].first >= table.combat_ratings[index].first)
            || table.combat_ratings[index].second.raw() < 0
            || table.combat_ratings[index].second.raw() > max_weapon_combat_power * one_raw) {
            return invalid("combat ratings must strictly increase by type and stay in range");
        }
    }
    for (std::size_t index = 0; index < table.autofire_defaults.size(); ++index) {
        if ((index != 0 && table.autofire_defaults[index - 1] >= table.autofire_defaults[index])
            || !table.human(table.autofire_defaults[index])) {
            return invalid("autofire defaults must strictly increase and name human owners");
        }
    }
    for (const auto& profile : table.profiles) {
        if (auto valid = validate_ability_profile(profile); !valid) return valid;
    }
    return core::Result<void>::success();
}

AbilityState initial_abilities(const UnitAbilityProfile& profile, const bool autofire_default) {
    AbilityState state;
    state.slots.resize(profile.abilities.size());
    // AB-45: the creation preference arms supported abilities without activating them.
    for (std::size_t index = 0; index < profile.abilities.size(); ++index) {
        state.slots[index].autofire = autofire_default && profile.abilities[index].supports_autofire;
    }
    state.special = initial_special_abilities(profile.special);
    return state;
}

std::optional<std::size_t> ability_slot(const UnitAbilityProfile& profile, const AbilityKind kind) noexcept {
    for (std::size_t index = 0; index < profile.abilities.size(); ++index) {
        if (profile.abilities[index].kind == kind) return index;
    }
    return std::nullopt;
}

std::optional<math::Fixed> ability_attack_distance(const UnitAbilityProfile& profile, const AbilityState& state) noexcept {
    for (std::size_t index = 0; index < state.slots.size() && index < profile.abilities.size(); ++index) {
        const auto& range = profile.abilities[index].targeting_max_attack_distance;
        if (state.slots[index].active && range && range->raw() > 0) return range;
    }
    return std::nullopt;
}

bool ability_movement_disabled(const UnitAbilityProfile& profile, const AbilityState& state) noexcept {
    for (std::size_t index = 0; index < state.slots.size() && index < profile.abilities.size(); ++index) {
        if (state.slots[index].active && (profile.abilities[index].disable_movement
            || (profile.abilities[index].kind == AbilityKind::self_destruct
                && profile.abilities[index].stop_when_activated))) return true;
    }
    return false;
}

bool ability_hardpoints_online(const AbilityProfile& profile, const AbilityGate& gate) noexcept {
    // Existing loss latches also include temporary offline state (AB-16/17, WIN-02).
    if (profile.kind == AbilityKind::interdict && !gate.gravity_well_online) return false;
    if ((profile.kind == AbilityKind::turbo || profile.kind == AbilityKind::spoiler_lock) && !gate.engines_online) return false;
    if (profile.kind == AbilityKind::defend && !gate.shields_online) return false;
    if (!profile.requires_hardpoint) return true;
    if (!gate.hardpoint_profile || !gate.hardpoint_state) return false;
    return std::any_of(profile.required_hardpoints.begin(), profile.required_hardpoints.end(), [&](const auto index) {
        return index < gate.hardpoint_profile->hardpoints.size() && index < gate.hardpoint_state->hardpoints.size()
            && !hardpoint_destroyed(*gate.hardpoint_profile, *gate.hardpoint_state, index)
            && !hardpoint_disabled(*gate.hardpoint_state, index);
    });
}

bool market_ability_available(const MarketAbilityPolicy* policy, const PlayerId owner, const bool required,
    const std::string_view name) noexcept {
    if (!policy || !required) return true;
    const auto same = [](const std::string_view a, const std::string_view b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const char x, const char y) {
            return core::ascii_upper(static_cast<unsigned char>(x)) == core::ascii_upper(static_cast<unsigned char>(y));
        });
    };
    for (const auto& item : policy->items) {
        if (std::none_of(item.abilities.begin(), item.abilities.end(), [&](const auto& entry) { return same(name, entry); })) continue;
        const auto player = std::find_if(policy->owners.begin(), policy->owners.end(), [&](const auto& entry) { return entry.player == owner; });
        return player != policy->owners.end() && std::find(player->purchased.begin(), player->purchased.end(), item.item) != player->purchased.end();
    }
    return true;
}

bool ability_ready(const AbilityProfile& profile, const AbilitySlot& slot, const AbilityGate& gate,
    const std::uint64_t tick) noexcept {
    if (gate.market) {
        const auto member_slot = gate.market_team_member ? ability_slot(*gate.market_team_member, profile.kind) : std::nullopt;
        const auto& market_ability = member_slot ? gate.market_team_member->abilities[*member_slot] : profile;
        const auto* authored = gate.market_member_abilities;
        const auto authored_end = authored ? authored + gate.market_member_ability_count : authored;
        if (authored) {
            const auto target = std::pair{gate.market_member_type, profile.kind};
            authored = std::upper_bound(authored, authored_end, target, [](const auto& key, const auto& item) {
                return key < std::pair{item.type, item.kind};
            });
            if (authored != gate.market_member_abilities) --authored;
            if (authored == authored_end || authored->type != target.first || authored->kind != target.second)
                authored = authored_end;
        }
        const bool has_authored = authored && authored != authored_end;
        if (!market_ability_available(gate.market, gate.market_owner,
                has_authored ? authored->required : market_ability.market_purchase_required,
                has_authored ? authored->name : market_ability.gui_activated_ability_name)) return false;
        if (!market_ability_available(gate.market, gate.market_owner, profile.nested_market_purchase_required, profile.nested_market_name)) return false;
        if (gate.market_profile) for (const auto& special : gate.market_profile->special) {
            if (special.name == profile.gui_activated_ability_name
                && !market_ability_available(gate.market, gate.market_owner, special.market_purchase_required, special.name)) return false;
        }
    }
    if (profile.kind == AbilityKind::deploy_squad && !gate.deploy_squad_ready) return false;
    if (gate.in_nebula || gate.corrupted) return false; // WHZ-25, WHE-65
    if (!ability_hardpoints_online(profile, gate)) return false; // WHD-01
    // AB-13: a recharging ability is not ready; an active one is (switching it on again does nothing).
    if (slot.lucky_spent || (!slot.active && tick < slot.ready_tick)) return false;
    // AB-14: DEFEND needs a shield that is online and outside its depletion effect.
    if (profile.kind == AbilityKind::defend) {
        return gate.shielded && gate.shields_online && !gate.shield_depleted && !gate.ion_stunned && !gate.in_ion_storm;
    }
    return true;
}

// AB-20 (#7940): a speed change only moves the unit's speed when the ability sits at list entry 0 or 1. A profile not
// built from a list (unlisted entry) keeps the earlier behaviour: the ability may count, so the replan stays on.
static bool speed_switches(const AbilityProfile& profile) noexcept {
    return profile.modifiers.speed.raw() != one_raw
        && (profile.list_entry == unlisted_entry || profile.list_entry < mode_entry_count);
}

AbilitySwitch activate_ability(const AbilityProfile& profile, AbilitySlot& slot, const AbilityGate& gate,
    const std::uint64_t tick) noexcept {
    if (slot.active || !ability_ready(profile, slot, gate, tick)) return {};
    slot.active = true;
    slot.started_tick = tick;
    slot.expires_tick = profile.expiration_frames != 0 ? tick + profile.expiration_frames : 0;
    // WLD-06: LASER_DEFENSE starts its countdown to the next use now, whatever happens to the run.
    if (profile.recharge_at_activation) slot.ready_tick = tick + profile.recharge_frames;
    return {true, speed_switches(profile)};
}

AbilitySwitch deactivate_ability(const AbilityProfile& profile, AbilitySlot& slot, const std::uint64_t tick,
    const AbilityEndCause cause, const std::optional<std::uint32_t> recharge_frames) noexcept {
    if (!slot.active) return {};
    slot.active = false;
    slot.ended = {cause, tick};
    if (profile.recharge_at_activation) { // WLD-06: switching off early changes nothing about the countdown
        slot.expires_tick = 0;
        return {true, speed_switches(profile)};
    }
    // AB-12: an ability without a running time limit ends without a recharge; one ended early
    // recharges for the share of its duration that ran, rounded half up (none in its first tick).
    if (slot.expires_tick != 0 && profile.expiration_frames != 0) {
        const auto elapsed = std::min<std::uint64_t>(tick - slot.started_tick, profile.expiration_frames);
        const auto frames = (2 * elapsed * recharge_frames.value_or(profile.recharge_frames) + profile.expiration_frames)
            / (2 * static_cast<std::uint64_t>(profile.expiration_frames));
        slot.ready_tick = tick + frames;
    }
    slot.expires_tick = 0;
    return {true, speed_switches(profile)};
}

AbilitySwitch expire_abilities(const UnitAbilityProfile& profile, AbilityState& state, const std::uint64_t tick) noexcept {
    AbilitySwitch result;
    for (std::size_t index = 0; index < state.slots.size() && index < profile.abilities.size(); ++index) {
        auto& slot = state.slots[index];
        if (!slot.active || slot.expires_tick == 0 || tick < slot.expires_tick) continue;
        const auto& ability = profile.abilities[index];
        // WSD-04: a self destruct that has run out stays on: its detonation service ends it with the unit.
        if (ability.kind == AbilityKind::self_destruct && !ability.land_payload) continue;
        slot.active = false;
        slot.ended = {AbilityEndCause::expired, tick};
        slot.expires_tick = 0;
        if (!ability.recharge_at_activation) slot.ready_tick = tick + ability.recharge_frames; // WLD-06
        result.changed = true;
        result.speed = result.speed || (counts_for_mode(profile, index) && ability.modifiers.speed.raw() != one_raw);
    }
    return result;
}

void end_recharges(AbilityState& state, const std::uint64_t tick) noexcept {
    for (auto& slot : state.slots)
        if (slot.ready_tick > tick) slot.ready_tick = tick + 1;
}

bool counts_for_mode(const UnitAbilityProfile& profile, const std::size_t index) noexcept {
    if (index >= profile.abilities.size()) return false;
    const auto entry = profile.abilities[index].list_entry;
    return (entry == unlisted_entry ? index : entry) < mode_entry_count;
}

std::optional<std::size_t> mode_slot(const UnitAbilityProfile& profile, const std::uint32_t entry) noexcept {
    for (std::size_t index = 0; index < profile.abilities.size(); ++index) {
        const auto listed = profile.abilities[index].list_entry;
        if ((listed == unlisted_entry ? index : listed) == entry) return index;
    }
    return std::nullopt;
}

Fixed ability_multiplier(const UnitAbilityProfile& profile, const AbilityState& state, const AbilityModifier modifier,
                         const std::optional<std::size_t> opening_barrage) noexcept {
    auto value = Fixed::from_raw(one_raw);
    for (std::size_t index = 0; index < state.slots.size() && index < profile.abilities.size(); ++index) {
        // AB-20 (#7940): only the type's first two listed abilities (primary, secondary) carry mode multipliers.
        if (!counts_for_mode(profile, index)) continue;
        // WLK-03: the Lucky multiplier belongs to its first matching impact only.
        // The weapon schedules its next pulse before the launch event starts the timed mode.
        const bool opening = modifier == AbilityModifier::fire_rate && opening_barrage == index
            && profile.abilities[index].kind == AbilityKind::barrage;
        if ((!state.slots[index].active && !opening) || profile.abilities[index].kind == AbilityKind::lucky_shot) continue;
        const auto factor = modifier_of(profile.abilities[index].modifiers, modifier);
        // WAB-24: validated speed envelopes make every active subset representable. The checked
        // wide intermediate is needed even when its final Q24 value fits (e.g. 200 x 200).
        value = value.raw() == one_raw ? factor : modifier == AbilityModifier::speed
            ? speed_product(value, factor).value() : ability_product(value, factor).value();
    }
    return value;
}

std::optional<std::uint32_t> ability_armor_type(const UnitAbilityProfile& profile, const AbilityState& state) noexcept {
    std::optional<std::uint32_t> armor;
    std::uint32_t best = mode_entry_count;
    for (std::size_t index = 0; index < state.slots.size() && index < profile.abilities.size(); ++index) {
        const auto& ability = profile.abilities[index];
        if (!counts_for_mode(profile, index) || !state.slots[index].active || !ability.armor_type) continue;
        const auto entry = ability.list_entry == unlisted_entry ? static_cast<std::uint32_t>(index) : ability.list_entry;
        if (entry < best) {
            best = entry;
            armor = ability.armor_type;
        }
    }
    return armor;
}

bool lure_pulses(const LureProfile& lure, const std::uint64_t started, const std::uint64_t tick) noexcept {
    // WLU-03: the first pulse is due at the switch-on, then every trunc(frequency x 30) frames
    // (a zero period pulses every frame), until the pulse count reaches the authored maximum.
    if (tick < started) return false;
    const auto elapsed = tick - started;
    const auto period = static_cast<std::uint64_t>(lure.pulse_frames == 0 ? 1U : lure.pulse_frames);
    return elapsed % period == 0 && elapsed / period < lure.max_pulses;
}

core::Result<math::Vec3> hunt_destination(const math::Vec3 position,
    const std::optional<std::array<Fixed, 4>>& bounds, const Fixed reveal_range,
    const bool force_sensitive, const std::span<const HuntEnemy> enemies,
    const std::function<bool(math::Vec3)>& fogged, CombatRandom& random) {
    bool valid = true;
    const auto add = [&](Fixed a, Fixed b) { Fixed value; valid = math::try_add(a, b, value) && valid; return value; };
    const auto sub = [&](Fixed a, Fixed b) { Fixed value; valid = math::try_subtract(a, b, value) && valid; return value; };
    const auto mul = [&](Fixed a, Fixed b) { Fixed value; valid = math::try_multiply(a, b, value) && valid; return value; };
    const auto div = [&](Fixed a, Fixed b) { Fixed value; valid = math::try_divide(a, b, value) && valid; return value; };
    const auto units = [](std::int64_t n) { return Fixed::from_raw(n * Fixed::scale); };
    const auto draw = [&](Fixed low, Fixed high) {
        const auto fraction = Fixed::from_raw(random.uniform(0, static_cast<std::uint32_t>(Fixed::scale - 1)));
        return add(low, mul(sub(high, low), fraction));
    };
    auto destination = position;
    bool selected = false;
    if (bounds) {
        const auto& area = *bounds;
        // WAB-54: the branch draw precedes both point draws, even for a force-sensitive hunter.
        const auto chance = draw(Fixed{}, units(1));
        if (!force_sensitive && chance.raw() > Fixed::scale / 2) {
            std::vector<math::Vec3> points;
            const auto dx = div(sub(area[2], area[0]), units(100));
            const auto dy = div(sub(area[3], area[1]), units(100));
            for (std::int64_t cell = 0; cell < 99; ++cell) {
                const auto x = add(area[0], mul(dx, units(cell)));
                const auto y = add(area[1], mul(dy, units(cell)));
                math::Vec3 point{draw(x, add(x, dx)), draw(y, add(y, dy)), position.z};
                if (fogged(point)) points.push_back(point);
            }
            if (!points.empty()) {
                destination = points[random.uniform(0, static_cast<std::uint32_t>(points.size() - 1))];
                selected = true;
            }
        }
        if (!selected && !enemies.empty()) {
            std::vector<std::size_t> hidden, sensitive;
            const auto count = std::min<std::size_t>(128, enemies.size());
            for (std::size_t i = 0; i < count; ++i) {
                if (enemies[i].fogged) hidden.push_back(i);
                if (enemies[i].force_sensitive) sensitive.push_back(i);
            }
            if (force_sensitive && !sensitive.empty()) {
                destination = enemies[sensitive[random.uniform(0, static_cast<std::uint32_t>(sensitive.size() - 1))]].position;
            } else if (!hidden.empty()) {
                destination = enemies[hidden[random.uniform(0, static_cast<std::uint32_t>(hidden.size() - 1))]].position;
            } else {
                destination = enemies[random.uniform(0, static_cast<std::uint32_t>(count - 1))].position;
            }
            selected = true;
        }
        if (!selected) {
            destination = {draw(area[0], area[2]), draw(area[1], area[3]), Fixed{}};
            const math::Vec3 direction{sub(destination.x, position.x), sub(destination.y, position.y), sub(destination.z, position.z)};
            const auto length = math::length(direction);
            if (!length) return core::Result<math::Vec3>::failure(length.error());
            if (length.value() < units(500) || length.value() > units(1000)) {
                const auto distance = draw(units(500), units(1000));
                if (length.value().raw() != 0) {
                    destination = {add(position.x, mul(div(direction.x, length.value()), distance)),
                        add(position.y, mul(div(direction.y, length.value()), distance)),
                        add(position.z, mul(div(direction.z, length.value()), distance))};
                } else destination = position;
                // Only the adjusted fallback is clamped, before the positive offsets (WAB-54).
                const auto half = Fixed::from_raw(reveal_range.raw() / 2);
                const auto clamp = [&](Fixed value, Fixed low, Fixed high) {
                    low = add(low, half); high = sub(high, half);
                    return low <= high ? std::clamp(value, low, high) : low;
                };
                destination.x = clamp(destination.x, area[0], area[2]);
                destination.y = clamp(destination.y, area[1], area[3]);
            }
        }
    }
    if (!force_sensitive) {
        destination.x = add(destination.x, draw(units(30), units(400)));
        destination.y = add(destination.y, draw(units(30), units(400)));
        destination.z = position.z;
    }
    if (!valid) return core::Result<math::Vec3>::failure(detail::diagnostic(diagnostic_codes::worker_failure, "hunt destination exceeds fixed-point range"));
    return core::Result<math::Vec3>::success(destination);
}

std::uint32_t scaled_weapon_delay(const std::uint32_t frames, const Fixed multiplier, const bool full) noexcept {
    if (multiplier.raw() == one_raw || (full && multiplier.raw() >= one_raw)) return frames;
    return scaled_frames(frames, multiplier);
}

std::uint32_t scaled_interval(const std::uint32_t frames, const Fixed multiplier) noexcept {
    if (multiplier.raw() == one_raw) return frames;
    return std::max<std::uint32_t>(1, scaled_frames(frames, multiplier));
}

bool rate_window_closes(const std::uint64_t tick) noexcept {
    return tick % rate_window_frames == 0;
}

void close_rate_window(DurabilityState& state) noexcept {
    // AB-42, WCC-82: damage over a 30-frame window, per second (x 30 / 30): the window's sum.
    state.damage_rate = state.window_damage;
    state.window_damage = Fixed{};
}

void append_abilities(std::vector<std::uint8_t>& bytes, const AbilityState& state) {
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(state.slots.size()));
    for (const auto& slot : state.slots) {
        // Bit 2 (#561): the slot holds a target, whose ID and hardpoint follow the ticks.
        const bool aimed = slot.target != invalid_entity_id;
        sim::detail::append_u32(bytes, (slot.active ? 1U : 0U) | (slot.autofire ? 2U : 0U) | (aimed ? 4U : 0U) | (slot.lucky_spent ? 8U : 0U) | (slot.lucky_autofire_set ? 16U : 0U));
        sim::detail::append_u64(bytes, slot.started_tick);
        sim::detail::append_u64(bytes, slot.expires_tick);
        sim::detail::append_u64(bytes, slot.ready_tick);
        if (aimed) {
            sim::detail::append_u64(bytes, slot.target);
            sim::detail::append_u32(bytes, slot.target_hardpoint);
        }
    }
    sim::detail::append_u32(bytes, state.replan_due ? 1U : 0U);
}

void service_charged_blast(std::optional<ChargedBlastState>& state, const std::uint32_t eligible_specials) noexcept {
    if (!state) return;
    if (!state->charged_presentation) {
        if (state->charge_remaining != 0) --state->charge_remaining;
        if (state->charge_remaining == 0) {
            state->shots_remaining = eligible_specials;
            state->charged_presentation = true; // FSC-58: even a zero-gun completion publishes once
        }
    } else if (state->shots_remaining == 0) {
        state.reset(); // FD-55: only the next admitted poll clears presentation
    }
}

} // namespace eawr::sim::tactical
