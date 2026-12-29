#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/units/content_selection.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/core/text.hpp"
#include "eawr/units/domain_tags.hpp"
#include "eawr/units/unit_tables.hpp"
#include "unit_internal.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// The #76 ability table: the unit tables' Unit_Abilities_Data of the modelled kinds in the shape
// the tactical session binds (docs/behaviour/space-abilities.md AB-01 to AB-04).
namespace eawr::units {
namespace {

namespace tactical = sim::tactical;

[[nodiscard]] core::Diagnostic failure(std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(diagnostic_codes::abilities);
    diagnostic.message = std::move(message);
    return diagnostic;
}

// SKP content policy (owner 11-26): a unit type is never refused for an ability value this build does not model.
// The unsupported part degrades and this warning names it, once per message.
void degrade_note(std::vector<core::Diagnostic>* const notes, std::string message) {
    if (notes == nullptr) return;
    auto note = failure(std::move(message));
    note.severity = core::Severity::warning;
    const bool known = std::any_of(notes->begin(), notes->end(),
        [&](const core::Diagnostic& other) { return other.message == note.message; });
    if (!known) notes->push_back(std::move(note));
}

[[nodiscard]] bool iequals(const std::string_view left, const std::string_view right) noexcept {
    return core::iequals(left, right);
}

// WRA-03: the ability's own reach replaces the weapon's while it is active; held like every other reach (DEV-47).
[[nodiscard]] std::optional<Fixed> held_reach(const std::optional<Fixed>& authored, core::LoadNoteBuffer* const notes,
                                              const std::string& unit) {
    if (!authored) return authored;
    return detail::held_extent(*authored, tactical::max_combat_distance, notes, unit, "Targeting_Max_Attack_Distance");
}

// AB-04, TC-05: seconds to whole frames, truncated after a binary32 product.
[[nodiscard]] std::uint32_t frames(const std::optional<Fixed>& seconds) {
    if (!seconds || seconds->raw() <= 0) return 0;
    return detail::truncated_frames(*seconds, tactical::max_ability_frames);
}

// WLU-01..04: both domains use the exact authored list and pulse clock.
tactical::LureProfile lure_profile(const Ability& ability) {
    tactical::LureProfile lure;
    lure.radius = ability.effective_radius.value_or(Fixed{});
    lure.pulse_frames = frames(ability.pulse_frequency_seconds);
    // ABG-07: this is a signed authored count, not a frame duration; negative counts never pulse.
    const auto count = *ability.max_pulses;
    lure.max_pulses = count <= static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) ? count : 0;
    for (const auto& name : ability.target_types) lure.target_types.push_back(assets::object_type_crc(name));
    std::sort(lure.target_types.begin(), lure.target_types.end());
    lure.target_types.erase(std::unique(lure.target_types.begin(), lure.target_types.end()), lure.target_types.end());
    lure.particle = ability.lure_particle;
    return lure;
}

// WAB-70..73: the nested Buzz_Droids_Ability data and the droid type it creates. Speed is the
// droid's Max_Speed under the space multiplier (MV-01, the same speed source as every ship).
[[nodiscard]] core::Result<tactical::BuzzDroidsProfile> buzz_profile(const UnitTables& tables,
    const std::string& owner, const BuzzDroids& data, const std::uint32_t damage_type) {
    using Result = core::Result<tactical::BuzzDroidsProfile>;
    const ContentTypeSelection type_selection(tables);
    const auto* droid = type_selection.find(data.object_type);
    if (droid == nullptr) return Result::failure(failure(owner + " buzz droids need their object type (WAB-71)"));
    std::optional<Fixed> multiplier;
    for (const auto& constant : tables.constants.scalars)
        if (constant.tag == domain_tag(tables.domain, DomainTag::speed_multiplier)) multiplier = constant.value;
    if (!multiplier) return Result::failure(failure(owner + " buzz droids need Object_Max_Speed_Multiplier_Space (MV-01)"));
    const auto per_frame = [](const std::optional<Fixed>& per_second) {
        const auto raw = per_second.value_or(Fixed{}).raw();
        const auto fps = static_cast<std::int64_t>(tactical::logical_frames_per_second);
        return Fixed::from_raw(raw >= 0 ? (raw + fps / 2) / fps : -((-raw + fps / 2) / fps));
    };
    tactical::BuzzDroidsProfile profile;
    profile.droid_type = assets::object_type_crc(droid->id);
    profile.min_range = data.min_range.value_or(Fixed{});
    profile.max_range = data.max_range.value_or(Fixed{});
    profile.chase_radius = data.chase_radius.value_or(Fixed{});
    profile.damage_radius = data.damage_radius.value_or(Fixed{});
    profile.enemy_damage = per_frame(data.enemy_damage_per_second);
    profile.own_damage = per_frame(data.own_damage_per_second);
    profile.activation_frames = frames(data.activation_seconds);
    auto speed = sim::math::multiply(droid->movement.max_speed.value_or(Fixed{}), *multiplier);
    if (!speed) return Result::failure(failure(owner + " buzz droid speed: " + speed.error().message));
    profile.speed = speed.value();
    profile.victim_categories = droid->special_weapon_targets;
    profile.damage_type = damage_type;
    return Result::success(profile);
}

// #4992: FoC gives each object one slot per ability kind and fills it from the type's
// Unit_Abilities_Data in authored order, so a later entry of a kind replaces an earlier
// one (debug build, object initialization). Keep the last entry of each kind, in place,
// and name the dropped kinds once per type (AaW authors ION_CANNON_SHOT twice on 33 types).
void keep_last_of_each_kind(std::vector<tactical::AbilityProfile>& abilities, const std::string& owner,
    std::vector<core::Diagnostic>* const notes) {
    std::string dropped;
    for (std::size_t index = 0; index < abilities.size();) {
        const auto kind = abilities[index].kind;
        const bool later = std::any_of(abilities.begin() + static_cast<std::ptrdiff_t>(index) + 1, abilities.end(),
            [&](const auto& other) { return other.kind == kind; });
        if (!later) { ++index; continue; }
        if (dropped.find(tactical::to_string(kind)) == std::string::npos)
            dropped += (dropped.empty() ? "" : ", ") + std::string(tactical::to_string(kind));
        abilities.erase(abilities.begin() + static_cast<std::ptrdiff_t>(index));
    }
    if (dropped.empty() || notes == nullptr) return;
    auto note = failure("unit type '" + owner + "' authors Unit_Ability " + dropped
        + " more than once; the last entry is used, as FoC does (#4992)");
    note.severity = core::Severity::warning;
    notes->push_back(std::move(note));
}

// #7940: each authored row's position in the type's unit-ability list. The debug build appends every child of
// Unit_Abilities_Data to the list in authored order (DatabaseMap case 0x39: a push_back per loaded object, no
// de-duplication), so a position is the authored index and rows the remake does not model, or drops, still take one.
// A type authored twice keeps the later row's data (#4992) but counts at its first, earliest position: the mode
// reads the ability by type, and the earliest copy is the one that can sit at entry 0 or 1.
std::vector<std::uint32_t> list_entries(const std::span<const Ability> rows) {
    std::vector<std::uint32_t> entries(rows.size(), tactical::unlisted_entry);
    for (std::size_t index = 0; index < rows.size(); ++index) {
        std::size_t first = 0;
        while (rows[first].type != rows[index].type) ++first;
        entries[index] = static_cast<std::uint32_t>(first);
    }
    return entries;
}

// AB-26: an ability's Mod_Multiplier and Mod_Flag rows onto its profile.
void apply_modifiers(tactical::AbilityProfile& entry, const Ability& ability) {
    for (const auto& modifier : ability.modifiers) {
        auto& m = entry.modifiers;
        const auto& name = modifier.modifier;
        if (iequals(name, "WEAPON_DELAY_MULTIPLIER")) m.weapon_delay = modifier.value;
        else if (iequals(name, "SCATTER_RADIUS_MULTIPLIER")) m.scatter_radius = modifier.value;
        else if (iequals(name, "FIRE_RATE_MULTIPLIER")) m.fire_rate = modifier.value;
        else if (iequals(name, "SHIELD_REGEN_MULTIPLIER")) m.shield_regen = modifier.value;
        else if (iequals(name, "SHIELD_REGEN_INTERVAL_MULTIPLIER")) m.shield_regen_interval = modifier.value;
        else if (iequals(name, "ENERGY_REGEN_MULTIPLIER")) m.energy_regen = modifier.value;
        else if (iequals(name, "ENERGY_REGEN_INTERVAL_MULTIPLIER")) m.energy_regen_interval = modifier.value;
        else if (iequals(name, "SPEED_MULTIPLIER")) m.speed = modifier.value;
        else if (iequals(name, "CAUSE_DAMAGE_MULTIPLIER")) m.cause_damage = modifier.value;
        else if (iequals(name, "TAKE_DAMAGE_MULTIPLIER")) m.take_damage = modifier.value;
        else if (iequals(name, "TARGET_SPEED_MULTIPLIER")) m.target_speed = modifier.value;
        else if (iequals(name, "TARGET_TAKE_DAMAGE_MULTIPLIER")) m.target_take_damage = modifier.value;
        // AB-26: an unknown name does not discard the ability or its other modifiers.
    }
    // AB-26: duplicate flags use the last authored value as an inferred host choice;
    // retail duplicate precedence is unverified (see the ability fidelity unknowns).
    for (const auto& flag : ability.modifier_flags) {
        auto& m = entry.modifiers;
        if (iequals(flag.modifier, "WEAPONS_ENABLED_FLAG")) m.weapons_enabled = flag.value;
        else if (iequals(flag.modifier, "CAN_BE_SQUASHED")) m.can_be_squashed = flag.value;
        else if (iequals(flag.modifier, "ALLOW_TARGET_DIMINISHING_FIREPOWER")) m.allow_target_diminishing_firepower = flag.value;
    }
}

// AB-73, WLAB-82: the name resolves like the object's own.
void apply_armor(tactical::AbilityProfile& entry, const Ability& ability, const DamageTypeIndex& types) {
    if (const auto name = ability_armor_name(ability); !name.empty()) entry.armor_type = types.armor(name);
}

tactical::SpawnedAbilityProfile projectile_ability_profile(const Projectile& projectile, const Ability& ability,
    const tactical::AbilityKind kind, const std::uint32_t damage_type, core::LoadNoteBuffer* notes, const std::string& owner) {
    tactical::SpawnedAbilityProfile spawned;
    spawned.type = assets::object_type_crc(projectile.id);
    spawned.damage = projectile.damage.value_or(Fixed{});
    spawned.damage_type = damage_type;
    spawned.blast = projectile.blast;
    spawned.weaken = projectile.weaken;
    spawned.invulnerability = projectile.invulnerability; // #10843
    spawned.heal = projectile.heal;
    if (!spawned.invulnerability.status_effect.empty())
        spawned.invulnerability.status_type = assets::object_type_crc(spawned.invulnerability.status_effect);
    if (!spawned.heal.status_effect.empty())
        spawned.heal.status_type = assets::object_type_crc(spawned.heal.status_effect);
    spawned.shield_damage = projectile.does_shield_damage;
    spawned.hitpoint_damage = projectile.does_hitpoint_damage;
    spawned.countdown_frames = frames(ability.bomb_countdown_seconds);
    spawned.reach = ability.effective_radius.value_or(Fixed{});
    spawned.z_offset = ability.target_position_z_offset.value_or(Fixed{});
    if (kind == tactical::AbilityKind::cluster_bomb || kind == tactical::AbilityKind::fow_reveal_ping) {
        spawned.speed = projectile.max_speed.value_or(Fixed{});
        spawned.acceleration = detail::held_acceleration(projectile);
        spawned.max_travel = detail::held_extent(projectile.max_flight_distance.value_or(Fixed{}), 65536, // U-10 bound
            notes, owner, "Projectile_Max_Flight_Distance");
        spawned.lifetime = projectile.max_lifetime;
        spawned.reveal_range = projectile.reveal_range;
        spawned.dense_reveal_multiplier = projectile.dense_reveal_multiplier;
    }
    return spawned;
}

} // namespace

bool runs_defend_script(const UnitType& type) noexcept {
    return iequals(type.lua_script, "ObjectScript_PowerToShields");
}

bool runs_self_destruct_script(const UnitType& type) noexcept {
    return iequals(type.lua_script, "ObjectScript_Krayt");
}

// SKP-15 (the #4666 per-type check, owner 11-26): a lenient load never drops a unit type because one part of its ability
// profile fails the sim's check. The check runs again on each nested handler and each ability alone, the parts that
// fail are dropped with a note naming them, and a profile nothing is left of is not added: the type stays without
// abilities. The profile-wide bounds (stealth hold, handler count) are clamped first. Returns whether the profile still
// has something to add.
bool neutralise_ability_profile(tactical::UnitAbilityProfile& profile, const std::string& owner,
    std::vector<core::Diagnostic>* const notes) {
    const auto valid = [](const tactical::UnitAbilityProfile& candidate) {
        return static_cast<bool>(tactical::validate_ability_profile(candidate));
    };
    if (valid(profile)) return true;
    if (profile.stealth_detection_frames > tactical::max_ability_frames) {
        profile.stealth_detection_frames = tactical::max_ability_frames;
        degrade_note(notes, "unit type '" + owner + "' stealth detection hold is above one hour: it is capped (SKP-15)");
    }
    if (profile.special.size() > 256) {
        profile.special.resize(256);
        degrade_note(notes, "unit type '" + owner + "' authors more than 256 nested ability handlers: the rest are dropped (SKP-15)");
    }
    std::vector<tactical::SpecialAbilityProfile> kept_special;
    for (auto& handler : profile.special) {
        tactical::UnitAbilityProfile probe;
        probe.type_id = profile.type_id;
        probe.stealth_detection_frames = profile.stealth_detection_frames;
        probe.special.push_back(handler);
        if (valid(probe)) {
            kept_special.push_back(std::move(handler));
        } else {
            degrade_note(notes, "unit type '" + owner + "' nested ability handler '" + handler.name
                + "' fails the ability check: the handler is dropped (SKP-15)");
        }
    }
    profile.special = std::move(kept_special);
    std::vector<tactical::AbilityProfile> kept_abilities;
    for (auto& ability : profile.abilities) {
        auto probe = profile;
        probe.abilities.assign(1, ability);
        if (valid(probe)) {
            kept_abilities.push_back(std::move(ability));
        } else {
            degrade_note(notes, "unit type '" + owner + "' ability " + std::string(tactical::to_string(ability.kind))
                + " fails the ability check: the row is dropped (SKP-15)");
        }
    }
    profile.abilities = std::move(kept_abilities);
    // A script stand-in and the deploy poses serve one ability each: they go with a dropped row.
    const auto keep_with = [&](bool& flag, const tactical::AbilityKind kind) {
        flag = flag && tactical::ability_slot(profile, kind).has_value();
    };
    keep_with(profile.defend_script, tactical::AbilityKind::defend);
    keep_with(profile.self_destruct_script, tactical::AbilityKind::self_destruct);
    keep_with(profile.mc30_script, tactical::AbilityKind::cluster_bomb);
    keep_with(profile.deploy_poses, tactical::AbilityKind::spoiler_lock);
    if (valid(profile)) return true;
    degrade_note(notes, "unit type '" + owner + "' ability profile still fails the ability check: the type keeps no abilities (SKP-15)");
    profile.abilities.clear();
    profile.special.clear();
    profile.defend_script = false;
    profile.self_destruct_script = false;
    profile.mc30_script = false;
    profile.deploy_poses = false;
    return valid(profile);
}

core::Result<tactical::AbilityTable> ability_table(const UnitTables& tables, std::span<const tactical::PlayerId> humans,
    bool (*allowed)(std::string_view, std::string_view), const bool default_autofire, const ContentErrors policy,
    std::vector<core::Diagnostic>* const skipped, core::LoadNoteBuffer* load_notes) {
    const ContentTypeSelection type_selection(tables);
    type_selection.emit_notes(tables, diagnostic_codes::abilities, load_notes);
    using Result = core::Result<tactical::AbilityTable>;
    tactical::AbilityTable table;
    const auto damage_types = damage_type_index(tables);
    table.beam_damage_type = damage_types.damage({});
    table.passive_damage_type = damage_types.damage("Damage_Force_Corruption");
    table.humans.assign(humans.begin(), humans.end());
    std::sort(table.humans.begin(), table.humans.end());
    table.humans.erase(std::unique(table.humans.begin(), table.humans.end()), table.humans.end());
    if (default_autofire) table.autofire_defaults = table.humans;
    std::uint32_t detection_frames = 30; // WST-09: default 1.0 s, trunc(seconds x 30).
    for (const auto& constant : tables.constants.scalars) {
        // FC-78: a stamp counts while its age in seconds is strictly less than the authored time.
        if (constant.tag == "Sensor_Jamming_Time" && constant.value) {
            const auto time = std::clamp<std::int64_t>(constant.value->raw(), 0, 3600 * Fixed::scale);
            auto frames = (time * 30 + Fixed::scale - 1) / Fixed::scale;
            // 0.1 s is 3 frames, although its nearest fixed-point value lies a little above 3/30.
            if (frames > 0 && ((frames - 1) * Fixed::scale + 15) / 30 >= time) --frames;
            table.sensor_jam_frames = static_cast<std::uint32_t>(frames);
        }
        if (constant.tag != "Stealth_Detection_Time") continue;
        if (!constant.value || constant.value->raw() < 0 || constant.value->raw() > 3600 * Fixed::scale) {
            if (policy == ContentErrors::strict)
                return Result::failure(failure("Stealth_Detection_Time must be in [0, 3600] seconds (WST-09)"));
            // SKP-12 (SKI-24): retail reads the constant as an unchecked float. A lenient load keeps the default for
            // unreadable text, reads a negative as 0 and caps a huge one at an hour of frames.
            degrade_note(skipped, "Stealth_Detection_Time is outside [0, 3600] seconds: "
                + std::string(!constant.value ? "the default 1.0 s applies" : constant.value->raw() < 0
                    ? "it reads as 0" : "it is capped at 3600 s") + " (SKP-12)");
            if (constant.value) detection_frames = constant.value->raw() < 0 ? 0 : frames(Fixed::from_raw(3600 * Fixed::scale));
            continue;
        }
        detection_frames = frames(constant.value);
    }
    // WAB-77: a craft that some squadron lists as a member never holds its own buzz entry (AB-60); only a craft
    // no squadron lists can fly alone and be its own container (WHE-SQ-02).
    std::vector<tactical::TypeId> squadron_member_craft;
    for (const auto& unit : tables.units)
        for (const auto& member : unit.members) squadron_member_craft.push_back(assets::object_type_crc(member.craft));
    std::sort(squadron_member_craft.begin(), squadron_member_craft.end());
    // One type's rows, built whole before they are added (#4589: a type that fails adds nothing).
    const auto build_unit = [&](const UnitType& unit) -> std::optional<core::Diagnostic> {
        // AB-15: a squadron's own Unit_Abilities_Data is not the one that acts; its craft's is.
        // AB-60 (#561): a team ability acts on the squadron's team container, which is the
        // squadron company in the session, with the team type's data.
        if (unit.kind == UnitKind::squadron) {
            tactical::UnitAbilityProfile team;
            team.type_id = assets::object_type_crc(unit.id);
            team.dispatch_defaults_to_members = true;
            team.special = unit.team_special_abilities;
            for (const auto& ability : unit.team_abilities) {
                if (allowed != nullptr && !allowed(unit.id, ability.type)) continue;
                const auto kind = tactical::ability_kind(ability.type);
                if (ability.active_by_default && (kind == tactical::AbilityKind::interdict
                        || kind == tactical::AbilityKind::replenish_wingmen)) {
                    tactical::AbilityProfile request;
                    request.kind = kind;
                    request.market_purchase_required = ability.market_purchase_required;
                    request.gui_activated_ability_name = ability.gui_activated_ability_name;
                    team.default_member_abilities.push_back(std::move(request));
                }
                if (kind != tactical::AbilityKind::ion_cannon_shot && kind != tactical::AbilityKind::buzz_droids
                    && kind != tactical::AbilityKind::lucky_shot) continue;
                tactical::AbilityProfile entry;
                entry.kind = kind;
                entry.market_purchase_required = ability.market_purchase_required;
                entry.gui_activated_ability_name = ability.gui_activated_ability_name;
                entry.recharge_frames = frames(ability.recharge_seconds);
                entry.supports_autofire = ability.supports_autofire;
                entry.targeting_max_attack_distance = held_reach(ability.targeting_max_attack_distance, load_notes, unit.id);
                entry.team = true;
                if (kind == tactical::AbilityKind::ion_cannon_shot)
                    entry.gui_activated_ability_name = ability.gui_activated_ability_name;
                if (kind == tactical::AbilityKind::lucky_shot) {
                    entry.gui_activated_ability_name = ability.gui_activated_ability_name;
                    for (const auto& modifier : ability.modifiers)
                        if (iequals(modifier.modifier, "CAUSE_DAMAGE_MULTIPLIER"))
                            entry.modifiers.cause_damage = modifier.value;
                }
                if (kind == tactical::AbilityKind::buzz_droids) {
                    // WAB-70: the team container holds it; without its nested data it is not modelled.
                    if (!unit.team_buzz_droids) continue;
                    entry.nested_market_purchase_required = unit.team_buzz_droids->market_purchase_required;
                    entry.nested_market_name = unit.team_buzz_droids->name;
                    auto buzz = buzz_profile(tables, unit.id, *unit.team_buzz_droids, table.beam_damage_type);
                    if (!buzz && policy == ContentErrors::strict) return buzz.error();
                    if (!buzz) {
                        // SKP-13 (WAB-71, MV-01): a buzz-droid row this build cannot bind is dropped, the type stays.
                        degrade_note(skipped, "unit type '" + unit.id + "': " + buzz.error().message
                            + ": the BUZZ_DROIDS row is dropped (SKP-13)");
                        continue;
                    }
                    entry.buzz = buzz.value();
                }
                team.abilities.push_back(entry);
            }
            keep_last_of_each_kind(team.abilities, unit.id, skipped);
            if (!team.abilities.empty() || !team.special.empty() || !team.default_member_abilities.empty())
                table.profiles.push_back(std::move(team));
            return std::nullopt;
        }
        tactical::UnitAbilityProfile profile;
        profile.dispatch_defaults_to_members = unit.ability_team_dispatch;
        profile.stealth_detection_frames = detection_frames;
        profile.type_id = assets::object_type_crc(unit.id);
        profile.special = unit.special_abilities;
        for (const auto& stream : unit.production.income)
            profile.income_defaults.emplace(stream.name, stream.initially_enabled);
        for (const auto& bonus : unit.production.income_bonuses)
            profile.income_defaults.emplace(bonus.name, bonus.initially_enabled);
        if (tables.domain == tactical::BattleDomain::space && !tables.campaign_scene)
            for (const auto& bonus : unit.production.battlefield_bonuses)
                if (detail::hardpoint_switches(unit, bonus)) profile.modifier_names.push_back(bonus.name);
        profile.force_sensitive = unit.force_sensitive;
        for (std::size_t index = 0; index < unit.hardpoints.size(); ++index) {
            if (unit.hardpoints[index].type == HardpointType::gravity_well)
                profile.gravity_well_hardpoints.push_back(static_cast<std::uint32_t>(index));
        }
        const auto listed = list_entries(unit.abilities);
        for (std::size_t row = 0; row < unit.abilities.size(); ++row) {
            const auto& ability = unit.abilities[row];
            if (tables.domain == tactical::BattleDomain::land) continue; // WLAB-01: land rows go through land_ability_table()
            if (allowed != nullptr && !allowed(unit.id, ability.type)) continue;
            if (unit.ability_team_dispatch && ability.active_by_default
                && tactical::ability_kind(ability.type) == tactical::AbilityKind::interdict) {
                tactical::AbilityProfile request;
                request.kind = tactical::AbilityKind::interdict;
                request.market_purchase_required = ability.market_purchase_required;
                request.gui_activated_ability_name = ability.gui_activated_ability_name;
                profile.default_member_abilities.push_back(std::move(request));
            }
            // WHE-70: keep authored display data, but execute on the owning member.
            if (unit.replenish_via_members && iequals(ability.type, "REPLENISH_WINGMEN")) {
                if (ability.active_by_default) {
                    tactical::AbilityProfile request;
                    request.kind = tactical::AbilityKind::replenish_wingmen;
                    request.market_purchase_required = ability.market_purchase_required;
                    request.gui_activated_ability_name = ability.gui_activated_ability_name;
                    profile.default_member_abilities.push_back(std::move(request));
                }
                continue;
            }
            const auto kind = tactical::ability_kind(ability.type);
            if (kind == tactical::AbilityKind::none) continue; // AB-03: not modelled
            // WAB-70: a squadron's buzz droids belong to its team container (AB-60), not each of its craft. A craft
            // no squadron lists that authors its own nested data keeps a solo-only entry (WAB-77, WHE-SQ-02).
            const bool listed_member = unit.kind == UnitKind::craft
                && std::binary_search(squadron_member_craft.begin(), squadron_member_craft.end(), assets::object_type_crc(unit.id));
            if (kind == tactical::AbilityKind::buzz_droids && (!unit.buzz_droids || listed_member)) continue;
            tactical::AbilityProfile entry;
            entry.kind = kind;
            entry.list_entry = listed[row];
            entry.solo_only = kind == tactical::AbilityKind::buzz_droids && unit.kind == UnitKind::craft;
            entry.market_purchase_required = ability.market_purchase_required;
            entry.gui_activated_ability_name = ability.gui_activated_ability_name;
            // WHD-01: a surviving point of the type, not a named beam bone.
            if (kind == tactical::AbilityKind::deploy_squad) entry.recharge_at_activation = true; // FL-18
            const auto required = kind == tactical::AbilityKind::tractor_beam ? HardpointType::tractor_beam
                : HardpointType::weapon_special;
            entry.requires_hardpoint = kind == tactical::AbilityKind::tractor_beam
                || kind == tactical::AbilityKind::blast || kind == tactical::AbilityKind::leech_shields;
            if (entry.requires_hardpoint) {
                for (std::size_t index = 0; index < unit.hardpoints.size(); ++index)
                    if (unit.hardpoints[index].type == required)
                        entry.required_hardpoints.push_back(static_cast<std::uint32_t>(index));
            }
            if (kind == tactical::AbilityKind::hunt) profile.hunt_reveal_range = unit.fow_reveal_range.value_or(Fixed{});
            entry.expiration_frames = frames(ability.expiration_seconds);
            // #10844 (AB-72): the original starts SPREAD_OUT's expiration timer only for a team container, never for a lone unit.
            if (kind == tactical::AbilityKind::spread_out) entry.expiration_frames = 0;
            // WSD-01 (#5702): retain positive sub-frame SELF_DESTRUCT expirations as one frame so the type loads.
            // BARRAGE loads like SELF_DESTRUCT; barrage-specific expiry timing is not verified against retail.
            if (entry.expiration_frames == 0 && ability.expiration_seconds && ability.expiration_seconds->raw() > 0
                && (kind == tactical::AbilityKind::self_destruct || kind == tactical::AbilityKind::barrage))
                entry.expiration_frames = 1;
            if (kind == tactical::AbilityKind::stealth && entry.expiration_frames != 0) {
                // WST-03: the cloak's own count, held to the frame limit (a saturated authored value, LSL-P1).
                entry.expiration_seconds = Fixed::from_raw(std::min<std::int64_t>(ability.expiration_seconds->raw(),
                    static_cast<std::int64_t>(tactical::max_ability_frames) * Fixed::scale / tactical::logical_frames_per_second));
            }
            entry.recharge_frames = frames(ability.recharge_seconds);
            entry.supports_autofire = ability.supports_autofire;
            entry.targeting_max_attack_distance = held_reach(ability.targeting_max_attack_distance, load_notes, unit.id);
            entry.disable_movement = ability.disable_movement;
            entry.stop_when_activated = ability.stop_when_activated;
            entry.active_by_default = ability.active_by_default && !unit.ability_team_dispatch;
            if (kind == tactical::AbilityKind::lucky_shot) {
                entry.gui_activated_ability_name = ability.gui_activated_ability_name;
                entry.expiration_frames = 0; // WLK-03: matching impact, not duration, spends the shot.
            }
            if (kind == tactical::AbilityKind::barrage) {
                entry.barrage_target_type = assets::object_type_crc("Dummy_Barrage_Target");
                entry.fixed_inaccuracy = ability.fixed_inaccuracy;
                entry.target_z_offset = ability.target_z_offset.value_or(Fixed{});
            }
            if (kind == tactical::AbilityKind::buzz_droids) {
                entry.nested_market_purchase_required = unit.buzz_droids->market_purchase_required;
                entry.nested_market_name = unit.buzz_droids->name;
                auto buzz = buzz_profile(tables, unit.id, *unit.buzz_droids, table.beam_damage_type);
                if (!buzz && policy == ContentErrors::strict) return buzz.error();
                if (!buzz) {
                    // SKP-13 (WAB-71, MV-01): a buzz-droid row this build cannot bind is dropped, the type stays.
                    degrade_note(skipped, "unit type '" + unit.id + "': " + buzz.error().message
                        + ": the BUZZ_DROIDS row is dropped (SKP-13)");
                    continue;
                }
                entry.buzz = buzz.value();
            }
            if (kind == tactical::AbilityKind::lure) {
                // WLU-01: the craft authors the pulse; without listed types it pulses nothing but still switches
                // on and off. The squadron's own entry names no data (AB-15).
                if (unit.kind == UnitKind::squadron) continue;
                if (!ability.target_types.empty() && ability.max_pulses) entry.lure = lure_profile(ability);
            }
            if (kind == tactical::AbilityKind::replenish_wingmen) {
                if (unit.replenish_team.empty()) {
                    // WHE-79 (legacy #5704): retail has no load check for REPLENISH_WINGMEN; an activation with no
                    // authored team composition simply fails. A lenient load drops the row and keeps the type.
                    if (policy == ContentErrors::strict) return failure(unit.id + " replenishment requires a team (WHE-63)");
                    if (skipped != nullptr) {
                        auto warning = failure("unit '" + unit.id + "' ability '" + ability.type
                            + "' authors no Create_Team_Type: the row is inert and was dropped (WHE-79)");
                        warning.severity = core::Severity::warning;
                        skipped->push_back(std::move(warning));
                    }
                    continue;
                }
                entry.replenish_team = assets::object_type_crc(unit.replenish_team);
                entry.replenish_particle = ability.replenish_particle;
            }
            if ((kind == tactical::AbilityKind::fow_reveal_ping || kind == tactical::AbilityKind::self_destruct)
                && ability.spawned_game_object) {
                // WFP-02 (#10210), WSD-14: the named type is a game object; the ability creates it owned.
                if (tables.find(ability.spawned_object) != nullptr) {
                    entry.spawned_object_type = assets::object_type_crc(ability.spawned_object);
                } else {
                    entry.unresolved_spawn = ability.spawned_object;
                    if (skipped != nullptr) {
                        auto warning = failure("unit '" + unit.id + "' ability '" + ability.type + "' unresolved Spawned_Object_Type '"
                            + ability.spawned_object + "': creation skipped; ability retained (WHE-61)");
                        warning.severity = core::Severity::warning;
                        skipped->push_back(std::move(warning));
                    }
                }
            } else if (kind == tactical::AbilityKind::harmonic_bomb || kind == tactical::AbilityKind::weaken_enemy
                || kind == tactical::AbilityKind::self_destruct || kind == tactical::AbilityKind::cluster_bomb
                || kind == tactical::AbilityKind::fow_reveal_ping || tactical::space_spawned_object_kind(kind)) {
                auto projectile_index = ability.spawned_projectile_index;
                if (kind == tactical::AbilityKind::cluster_bomb) {
                    if (!unit.cluster_bomb || unit.cluster_bomb->name != ability.gui_activated_ability_name
                        || unit.cluster_bomb->style != tactical::SpecialActivationStyle::user_input) continue;
                    projectile_index = unit.cluster_bomb->projectile_index;
                }
                if (projectile_index >= tables.projectiles.size()) {
                    if (projectile_index != no_index && policy == ContentErrors::strict)
                        return failure(unit.id + " inconsistent spawned projectile index (WHE-61)");
                    if (ability.target_position_z_offset.value_or(Fixed{}).raw() != 0) {
                        if (policy == ContentErrors::strict)
                            return failure(unit.id + " unsupported spawned placement offset (U-10)");
                        // SKP-14 (U-10): nothing is created below, so the offset has nothing to place.
                        degrade_note(skipped, "unit '" + unit.id + "' ability '" + ability.type
                            + "' authors Target_Position_Z_Offset with no spawnable object: the offset is ignored (SKP-14)");
                    }
                    entry.unresolved_spawn = kind == tactical::AbilityKind::cluster_bomb
                        ? unit.cluster_bomb->bomb_type : ability.spawned_object;
                    if (skipped != nullptr) {
                        // SKP-14 (WHE-61): an empty or unresolved name skips that creation only, never the type.
                        const auto tag = std::string(kind == tactical::AbilityKind::cluster_bomb ? "Bomb_Type" : "Spawned_Object_Type");
                        auto warning = failure("unit '" + unit.id + "' ability '" + ability.type
                            + (projectile_index != no_index ? "' has an inconsistent " + tag + " index "
                                        + std::to_string(projectile_index) + " ('" + *entry.unresolved_spawn + "')"
                                : entry.unresolved_spawn->empty() ? "' authors an empty " + tag
                                                               : "' unresolved " + tag + " '" + *entry.unresolved_spawn + "'")
                            + ": creation skipped; ability retained (WHE-61)");
                        warning.severity = core::Severity::warning;
                        skipped->push_back(std::move(warning));
                    }
                } else {
                    const auto& projectile = tables.projectiles[projectile_index];
                    auto spawned = projectile_ability_profile(projectile, ability, kind,
                        damage_types.damage(projectile.damage_type), load_notes, unit.id);
                    // #5696: strict keeps the old 3600 s bound for projectile abilities.
                    if (policy == ContentErrors::strict && spawned.lifetime && spawned.lifetime->raw() > 3600 * Fixed::scale)
                        return failure(unit.id + " invalid spawned projectile flight or reveal range (Projectile_Max_Lifetime above 3600 s)");
                    if (kind == tactical::AbilityKind::cluster_bomb) {
                        spawned.reach = {}; // WCB-03: Effective_Radius is not the launch ring
                        spawned.ring_count = unit.cluster_bomb->count;
                        spawned.countdown_frames = frames(unit.cluster_bomb->detonation_seconds);
                    }
                    entry.spawned = std::move(spawned);
                    // WSD-01/WHE-61 (#5696): a SELF_DESTRUCT whose named object is no area-blast projectile creates
                    // nothing when it fires; the owner still dies. Keep the ability. Retail loads exactly this shape in
                    // the stock game: the effective miscobjects.xml gives Radioactive_Contamination (l.75-87, Exp 18)
                    // and Plasma_Grenade_Contamination (l.149-157, Exp 8) a SELF_DESTRUCT naming the particle
                    // Small_Steam_Ground, and IG-88's ability spawns the first one (WLAB-64), so both types load in
                    // vanilla too (before: skipped there, which retail never does).
                    if (kind == tactical::AbilityKind::self_destruct && policy != ContentErrors::strict
                        && (!entry.spawned->blast.enabled() || entry.spawned->countdown_frames != 0
                            || entry.spawned->weaken.on_detonation || entry.spawned->z_offset.raw() != 0)) {
                        entry.unresolved_spawn = ability.spawned_object;
                        entry.spawned.reset();
                        if (skipped != nullptr) {
                            auto warning = failure("unit '" + unit.id + "' ability 'SELF_DESTRUCT' Spawned_Object_Type '"
                                + ability.spawned_object + "' is no area-blast projectile: creation skipped; ability retained (WSD-01)");
                            warning.severity = core::Severity::warning;
                            skipped->push_back(std::move(warning));
                        }
                    }
                }
            }
            if (kind == tactical::AbilityKind::concentrate_fire || kind == tactical::AbilityKind::energy_weapon
                || kind == tactical::AbilityKind::tractor_beam || kind == tactical::AbilityKind::missile_shield
                || kind == tactical::AbilityKind::sensor_jamming || kind == tactical::AbilityKind::corrupt_systems
                || kind == tactical::AbilityKind::leech_shields || kind == tactical::AbilityKind::super_laser) {
                entry.effective_radius = ability.effective_radius.value_or(Fixed{});
                entry.gui_activated_ability_name = ability.gui_activated_ability_name;
            }
            if (kind == tactical::AbilityKind::ion_cannon_shot)
                entry.gui_activated_ability_name = ability.gui_activated_ability_name;
            if (kind == tactical::AbilityKind::blast) {
                entry.gui_activated_ability_name = ability.gui_activated_ability_name;
                const auto handler = std::find_if(unit.special_abilities.begin(), unit.special_abilities.end(),
                    [&](const auto& special) { return special.kind == tactical::SpecialAbilityKind::blast
                        && special.style == tactical::SpecialActivationStyle::user_input
                        && special.name == entry.gui_activated_ability_name; });
                if (handler == unit.special_abilities.end() || !handler->charged_blast) continue;
                entry.charged_blast = handler->charged_blast;
                entry.expiration_frames = 0;
                entry.recharge_at_activation = true; // WHE-35: independent from charge/shot completion
            }
            // WJM-05: the row stays whether or not a nested handler carries its authored name; a
            // row without a matching handler is lit, runs its timers and jams nothing.
            if (kind == tactical::AbilityKind::stealth) {
                // WST-02: the nested handler named by the ability does the work; without one, or
                // without a time limit (WST-05), the ability stays out of the table (AB-26).
                entry.gui_activated_ability_name = ability.gui_activated_ability_name;
                const auto handler = std::find_if(unit.special_abilities.begin(), unit.special_abilities.end(),
                    [&](const tactical::SpecialAbilityProfile& special) {
                        return special.kind == tactical::SpecialAbilityKind::stealth
                            && special.style == tactical::SpecialActivationStyle::user_input
                            && special.name == ability.gui_activated_ability_name;
                    });
                if (handler == unit.special_abilities.end() || entry.expiration_frames == 0) continue;
            }
            if (kind == tactical::AbilityKind::leech_shields) {
                const auto handler = std::find_if(unit.special_abilities.begin(), unit.special_abilities.end(),
                    [&](const auto& special) { return special.kind == tactical::SpecialAbilityKind::leech_shields
                        && special.name == ability.gui_activated_ability_name; });
                if (handler == unit.special_abilities.end()) continue;
                entry.expiration_frames = handler->leech_duration_frames;
                entry.recharge_at_activation = true; // WLS-03
            }
            if (kind == tactical::AbilityKind::corrupt_systems) {
                const auto handler = std::find_if(unit.special_abilities.begin(), unit.special_abilities.end(),
                    [&](const auto& special) { return special.kind == tactical::SpecialAbilityKind::corrupt_systems
                        && special.name == entry.gui_activated_ability_name; });
                if (handler == unit.special_abilities.end() || handler->corrupt_duration_frames == 0) continue;
                entry.recharge_at_activation = true;
            }
            if (kind == tactical::AbilityKind::laser_defense) {
                // WLD-02, WLD-06: the nested handler's duration is the time limit and the 60 s countdown
                // starts at the switch-on. A handler the sim cannot fly (AB-26) keeps the ability out.
                entry.gui_activated_ability_name = ability.gui_activated_ability_name;
                const auto handler = std::find_if(unit.special_abilities.begin(), unit.special_abilities.end(),
                    [&](const tactical::SpecialAbilityProfile& special) {
                        return special.kind == tactical::SpecialAbilityKind::laser_defense
                            && special.name == ability.gui_activated_ability_name;
                    });
                if (handler == unit.special_abilities.end() || handler->defence_categories == 0
                    || handler->defence_duration_frames == 0) continue;
                entry.expiration_frames = handler->defence_duration_frames;
                entry.recharge_at_activation = true;
            }
            apply_modifiers(entry, ability);
            apply_armor(entry, ability, damage_types);
            // WSD-01 (#5696): retail's SELF_DESTRUCT behaviour refuses to start without an authored Expiration_Seconds
            // above 0 (a company's bare stub row), so such a row is inert: drop the row, load the type.
            // BARR-05 (legacy #5704): a bare BARRAGE row loads in retail and, once activated, runs without a time
            // limit. The remake has no unlimited barrage, so a lenient load drops the row and keeps the type: a known
            // deviation (the type loses its barrage), not an inert row.
            if (policy != ContentErrors::strict && entry.expiration_frames == 0
                && (kind == tactical::AbilityKind::self_destruct || kind == tactical::AbilityKind::barrage)) {
                if (skipped != nullptr) {
                    const bool barrage = kind == tactical::AbilityKind::barrage;
                    auto warning = failure("unit '" + unit.id + "' ability '" + ability.type
                        + "' authors no Expiration_Seconds above 0: "
                        + (barrage ? "retail runs it without a time limit, the remake has no unlimited barrage, "
                                     "so the row was dropped and the type keeps its other abilities (BARR-05)"
                                   : "the row is inert and was dropped (WSD-01)"));
                    warning.severity = core::Severity::warning;
                    skipped->push_back(std::move(warning));
                }
                continue;
            }
            profile.abilities.push_back(entry);
        }
        keep_last_of_each_kind(profile.abilities, unit.id, skipped);
        // WAB-77: the solo-only entry goes last, so the other entries keep their indices.
        std::stable_partition(profile.abilities.begin(), profile.abilities.end(),
            [](const auto& entry) { return !entry.solo_only; });
        if (profile.abilities.empty() && profile.special.empty() && !profile.force_sensitive
            && profile.income_defaults.empty() && profile.default_member_abilities.empty()
            && profile.modifier_names.empty()) return std::nullopt;
        // AB-41: the DEFEND stand-in of the PowerToShields object script, for a type with DEFEND.
        profile.defend_script = runs_defend_script(unit)
            && tactical::ability_slot(profile, tactical::AbilityKind::defend).has_value();
        // WSD-09: the Krayt object script's SELF_DESTRUCT triggers, for a type with SELF_DESTRUCT.
        profile.self_destruct_script = runs_self_destruct_script(unit)
            && tactical::ability_slot(profile, tactical::AbilityKind::self_destruct).has_value();
        // FS-29: attach the visible MC30 consumer only to its authored object script.
        profile.mc30_script = iequals(unit.lua_script, "ObjectScript_MC30")
            && tactical::ability_slot(profile, tactical::AbilityKind::cluster_bomb).has_value();
        // WDP-02: only a type whose SPOILER_LOCK clips move a weapon bone follows the switch.
        profile.deploy_poses = unit.deploy_poses.has_value()
            && tactical::ability_slot(profile, tactical::AbilityKind::spoiler_lock).has_value();
        // WSH-09 (#5696): strict keeps refusing damage (a negative amount) together with a percent heal; only a
        // lenient load takes the retail combination (WSH-04: percent x maximum + amount).
        if (policy == ContentErrors::strict) for (const auto& special : profile.special)
            if (special.kind == tactical::SpecialAbilityKind::force_healing
                && special.heal_amount.raw() < 0 && special.heal_percent.raw() > 0)
                return failure(unit.id + " invalid automatic healing data (negative Heal_Amount with Heal_Percent)");
        // #4666: each type is checked on its own, so a tolerant load skips this type, not the table.
        if (policy != ContentErrors::strict) {
            if (neutralise_ability_profile(profile, unit.id, skipped)) table.profiles.push_back(std::move(profile));
            return std::nullopt;
        }
        if (auto valid = tactical::validate_ability_profile(profile); !valid) return valid.error();
        table.profiles.push_back(std::move(profile));
        return std::nullopt;
    };
    for (const auto& unit : tables.units) {
        if (!type_selection.keeps(unit)) continue;
        if (unit.kind == UnitKind::craft) for (const auto& ability : unit.abilities) {
            const auto kind = tactical::ability_kind(ability.type);
            if (kind != tactical::AbilityKind::none)
                table.market_team_members.push_back({assets::object_type_crc(unit.id), kind,
                    ability.market_purchase_required, ability.gui_activated_ability_name});
        }
        auto error = build_unit(unit);
        if (!error) continue;
        if (policy == ContentErrors::strict) return Result::failure(std::move(*error));
        error->message = "skipped unit type '" + unit.id + "': " + error->message;
        if (skipped != nullptr) skipped->push_back(std::move(*error));
    }
    // WSH-09: a negative automatic Heal_Amount delivers Damage_Force_Corruption; content without that damage-type name
    // still loads (no armor row applies) and says so once.
    if (skipped != nullptr && table.passive_damage_type == tactical::no_type_index
        && std::any_of(table.profiles.begin(), table.profiles.end(), [](const auto& profile) {
            return std::any_of(profile.special.begin(), profile.special.end(), [](const auto& handler) {
                return handler.kind == tactical::SpecialAbilityKind::force_healing && handler.heal_amount.raw() < 0;
            });
        })) {
        auto warning = failure("negative automatic Heal_Amount: damage type 'Damage_Force_Corruption' is not in the "
            "damage-type list; no armor row applies (WSH-09)");
        warning.severity = core::Severity::warning;
        skipped->push_back(std::move(warning));
    }
    // WSD-10: the AI combat rating of a type is its AI_Combat_Power; a squadron's is the sum over its craft (PL-13).
    for (const auto& unit : tables.units) {
        if (!type_selection.keeps(unit)) continue;
        std::optional<Fixed> rating = unit.ai_combat_power;
        if (!unit.members.empty()) {
            Fixed sum{};
            for (const auto& member : unit.members) {
                if (member.craft_index >= tables.units.size()) continue;
                const auto* craft = type_selection.find(tables.units[member.craft_index].id);
                if (!craft->ai_combat_power) continue;
                sum = add_power(sum, *craft->ai_combat_power, unit.id,
                    unit.id + " squadron combat rating: ", diagnostic_codes::abilities, load_notes);
            }
            rating = sum;
        }
        if (rating && rating->raw() > 0) {
            const auto effective = bounded_power(*rating, unit.id,
                "ability table: combat ratings must strictly increase by type and stay in range",
                diagnostic_codes::abilities, load_notes);
            table.combat_ratings.emplace_back(assets::object_type_crc(unit.id), effective);
        }
    }
    std::sort(table.combat_ratings.begin(), table.combat_ratings.end(),
        [](const auto& left, const auto& right) { return left.first < right.first; });
    std::stable_sort(table.market_team_members.begin(), table.market_team_members.end(), [](const auto& a, const auto& b) {
        return std::tie(a.type, a.kind) < std::tie(b.type, b.kind);
    });
    table.combat_ratings.erase(std::unique(table.combat_ratings.begin(), table.combat_ratings.end(),
        [](const auto& left, const auto& right) { return left.first == right.first; }), table.combat_ratings.end());
    std::sort(table.profiles.begin(), table.profiles.end(),
        [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
    for (std::size_t index = 1; index < table.profiles.size(); ++index) {
        if (table.profiles[index].type_id == table.profiles[index - 1].type_id) {
            return Result::failure(failure("two unit types share type ID " + std::to_string(table.profiles[index].type_id)));
        }
    }
    auto valid = tactical::validate_abilities(table);
    if (!valid) return Result::failure(failure(valid.error().message));
    return Result::success(std::move(table));
}

// WLAB-01, WLAB-03, WLAB-09 (#3238): the land ability table. One profile per land body or company that authors a kind of
// the 75-name vocabulary. A company's profile holds its own rows and its container's (the container's row wins a kind both
// author); a member keeps its own. Timers follow WLAB-09. A row the shared validation refuses (a kind whose nested handler,
// spawned object or other data this build does not bind yet) is dropped on its own with a load note, so the type loads and
// the kind fails closed: the unit simply does not have it.
core::Result<tactical::AbilityTable> land_ability_table(const UnitTables& tables, const ContentErrors policy,
    std::vector<core::Diagnostic>* const skipped) {
    using Result = core::Result<tactical::AbilityTable>;
    if (tables.domain != tactical::BattleDomain::land) return Result::failure(failure("land_ability_table needs a land unit table"));
    tactical::AbilityTable table;
    const auto damage_types = damage_type_index(tables);
    // WSH-09: the negative amount follows the damage-type table, just as in space.
    table.passive_damage_type = damage_types.damage("Damage_Force_Corruption");
    const auto note = [&](std::string message) {
        if (skipped == nullptr) return;
        auto diagnostic = failure(std::move(message));
        diagnostic.severity = core::Severity::warning;
        skipped->push_back(std::move(diagnostic));
    };
    const auto build = [&](const std::string& owner, const std::span<const Ability> rows,
                           std::span<const tactical::SpecialAbilityProfile> handlers = {}) -> std::optional<tactical::UnitAbilityProfile> {
        tactical::UnitAbilityProfile profile;
        profile.type_id = assets::object_type_crc(owner);
        const auto listed = list_entries(rows);
        for (std::size_t row = 0; row < rows.size(); ++row) {
            const auto& ability = rows[row];
            // WLAB-20: the land body already reported a missing Hunt behaviour.
            if (ability.type.empty() && core::iequals(ability.authored_type, "HUNT")) continue;
            const auto kind = tactical::land_ability_kind(ability.type);
            if (kind == tactical::AbilityKind::none) {
                note("unit '" + owner + "' authors Unit_Ability '" + ability.authored_type
                    + "', which is not one of the 75 ability kinds: the row is ignored (WLAB-01)");
                continue;
            }
            const auto& flags = tactical::ability_kind_flags(kind);
            tactical::AbilityProfile entry;
            entry.kind = kind;
            entry.list_entry = listed[row];
            entry.team = flags.team;
            entry.land_payload = ability.land_payload;
            if (entry.land_payload && kind == tactical::AbilityKind::place_remote_bomb) {
                for (const auto& scalar : tables.constants.scalars)
                    if (core::iequals(scalar.tag, "Max_Remote_Bombs_Per_Player") && scalar.value)
                        entry.land_payload->limit = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
                            scalar.value->raw() / Fixed::scale, 0, std::numeric_limits<std::uint32_t>::max()));
            }
            // LR11-09, WHE-61: missing or non-blast objects suppress only the optional explosion.
            if (kind == tactical::AbilityKind::self_destruct && !entry.land_payload) {
                entry.land_payload.emplace();
                entry.unresolved_spawn = ability.spawned_object;
            } else if (entry.land_payload && kind == tactical::AbilityKind::self_destruct) {
                auto& blast = entry.spawned.emplace();
                blast.type = entry.land_payload->object;
                blast.blast.damage = entry.land_payload->damage;
                blast.blast.radius = entry.land_payload->radius;
            }
            entry.gui_activated_ability_name = ability.gui_activated_ability_name;
            entry.supports_autofire = ability.supports_autofire;
            entry.market_purchase_required = ability.market_purchase_required;
            entry.targeting_max_attack_distance = held_reach(ability.targeting_max_attack_distance, nullptr, owner);
            entry.disable_movement = ability.disable_movement;
            entry.stop_when_activated = ability.stop_when_activated;
            if (kind == tactical::AbilityKind::lure && !ability.target_types.empty() && ability.max_pulses)
                entry.lure = lure_profile(ability);
            // WLAB-16: JET_PACK's Effective_Radius (a negative value is unlimited); an unauthored one is read as unlimited too.
            if (kind == tactical::AbilityKind::jet_pack) entry.effective_radius = ability.effective_radius.value_or(Fixed::from_raw(-Fixed::scale));
            if (kind == tactical::AbilityKind::stim_pack) entry.activation_damage = ability.damage_percent_when_activated.value_or(Fixed{}); // WLAB-15
            const auto expiration = frames(ability.expiration_seconds);
            switch (tactical::ability_timer(kind, expiration != 0)) {
            case tactical::AbilityTimer::none: break; // WLAB-09: DEPLOY and SWAP_WEAPONS run no timer
            case tactical::AbilityTimer::expiration:
                entry.expiration_frames = expiration;
                entry.recharge_frames = frames(ability.recharge_seconds);
                break;
            case tactical::AbilityTimer::recharge_at_switch:
                entry.recharge_frames = frames(ability.recharge_seconds);
                break;
            }
            if (entry.recharge_frames && ability.recharge_seconds
                && ability.recharge_seconds->raw() <= Fixed::scale * tactical::max_ability_frames / tactical::logical_frames_per_second)
                entry.land_recharge_seconds = *ability.recharge_seconds;
            // WSD-01 (#5702): a positive sub-frame SELF_DESTRUCT expiration keeps one frame, as the space loader does.
            if (kind == tactical::AbilityKind::self_destruct && entry.expiration_frames == 0
                && ability.expiration_seconds && ability.expiration_seconds->raw() > 0) entry.expiration_frames = 1;
            if ((kind == tactical::AbilityKind::fow_reveal_ping || kind == tactical::AbilityKind::targeted_invulnerability)
                && ability.spawned_projectile_index < tables.projectiles.size()) {
                const auto& projectile = tables.projectiles[ability.spawned_projectile_index];
                entry.spawned = projectile_ability_profile(projectile, ability, kind,
                    damage_types.damage(projectile.damage_type), nullptr, owner);
            }
            // WLAB-25/26: the dropped bomb is an object of its own, with its projectile's blast.
            if (kind == tactical::AbilityKind::untargeted_sticky_bomb && entry.land_payload
                && ability.spawned_projectile_index < tables.projectiles.size()) {
                const auto& projectile = tables.projectiles[ability.spawned_projectile_index];
                entry.spawned = projectile_ability_profile(projectile, ability, kind,
                    damage_types.damage(projectile.damage_type), nullptr, owner);
                entry.spawned->countdown_frames = entry.land_payload->fuse;
            }
            // WLAB-40/41: a bomb whose projectile has no arc of its own is set down at its target instead.
            if (tactical::thrown_bomb_kind(kind) && entry.land_payload && ability.throw_point
                && ability.spawned_projectile_index < tables.projectiles.size()) {
                const auto& projectile = tables.projectiles[ability.spawned_projectile_index];
                if (const auto flight = detail::land_thrown_flight(projectile, nullptr); flight && projectile.max_speed) {
                    auto thrown = projectile_ability_profile(projectile, ability, kind, damage_types.damage(projectile.damage_type),
                        nullptr, owner);
                    thrown.speed = *projectile.max_speed;
                    thrown.acceleration = detail::held_acceleration(projectile);
                    thrown.max_travel = detail::held_extent(projectile.max_flight_distance.value_or(Fixed{}), 65536, // U-10 bound
                        nullptr, owner, "Projectile_Max_Flight_Distance");
                    thrown.flight = flight;
                    thrown.hand = *ability.throw_point;
                    // The remote bomb's blast is its Death_Explosions object's.
                    if (!thrown.blast.enabled()) {
                        thrown.blast.damage = entry.land_payload->damage;
                        thrown.blast.radius = entry.land_payload->radius;
                    }
                    entry.spawned = std::move(thrown);
                }
            }
            apply_modifiers(entry, ability);
            apply_armor(entry, ability, damage_types);
            tactical::UnitAbilityProfile single;
            single.type_id = profile.type_id;
            if (kind == tactical::AbilityKind::barrage) {
                if (ability.projectile_index == no_index) continue;
                entry.barrage_target_type = assets::object_type_crc("Dummy_Barrage_Target");
                entry.fixed_inaccuracy = ability.fixed_inaccuracy;
                entry.target_z_offset = ability.target_z_offset.value_or(Fixed{});
            }
            if (kind == tactical::AbilityKind::shield_flare) {
                if (!ability.shield_flare) continue;
                entry.shield_flare = ability.shield_flare;
                entry.expiration_frames = std::max(1U, frames(ability.shield_flare->charge_seconds));
                entry.recharge_at_activation = true;
            }
            if (kind == tactical::AbilityKind::maximum_firepower && !entry.gui_activated_ability_name.empty()) {
                const auto handler = std::find_if(handlers.begin(), handlers.end(), [&](const auto& candidate) {
                    return candidate.kind == tactical::SpecialAbilityKind::maximum_firepower
                        && core::iequals(candidate.name, entry.gui_activated_ability_name);
                });
                if (handler == handlers.end() || handler->initially_enabled == false || handler->market_purchase_required
                    || ability.projectile_index == no_index) continue;
                single.special.push_back(*handler);
            }
            if (kind == tactical::AbilityKind::laser_defense) {
                // WLAB-38, WLD-02: the named handler supplies the active window. Recharge overlaps it.
                const auto handler = std::find_if(handlers.begin(), handlers.end(), [&](const auto& candidate) {
                    return candidate.kind == tactical::SpecialAbilityKind::laser_defense
                        && core::iequals(candidate.name, entry.gui_activated_ability_name);
                });
                if (handler == handlers.end() || handler->initially_enabled == false || handler->market_purchase_required) continue;
                entry.gui_activated_ability_name = handler->name;
                entry.expiration_frames = handler->defence_duration_frames;
                entry.recharge_at_activation = true;
                single.special.push_back(*handler);
            }
            if (kind == tactical::AbilityKind::missile_shield) {
                if (!ability.effective_radius || ability.effective_radius->raw() <= 0 || !entry.expiration_frames) continue;
                entry.effective_radius = *ability.effective_radius;
            }
            if (kind == tactical::AbilityKind::stealth || kind == tactical::AbilityKind::force_cloak) {
                const auto handler = std::find_if(handlers.begin(), handlers.end(), [&](const auto& candidate) {
                    return candidate.kind == tactical::SpecialAbilityKind::stealth
                        && candidate.style == tactical::SpecialActivationStyle::user_input
                        && core::iequals(candidate.name, entry.gui_activated_ability_name);
                });
                if (handler == handlers.end() || !expiration) continue;
                entry.gui_activated_ability_name = handler->name;
                entry.expiration_seconds = ability.expiration_seconds.value_or(Fixed{});
                entry.nested_market_purchase_required = handler->market_purchase_required;
                entry.nested_market_name = handler->name;
                single.special.push_back(*handler);
            }
            single.abilities.push_back(entry);
            if (auto valid = tactical::validate_ability_profile(single); !valid) {
                note("unit '" + owner + "' ability " + std::string(tactical::to_string(kind))
                    + " needs data this build does not bind on land yet; the kind is not available: " + valid.error().message);
                continue;
            }
            if (!single.special.empty()) {
                for (const auto& constant : tables.constants.scalars)
                    if (constant.tag == "Stealth_Detection_Time" && constant.value)
                        profile.stealth_detection_frames = std::min(frames(constant.value), tactical::max_ability_frames);
                if (std::none_of(profile.special.begin(), profile.special.end(), [&](const auto& old) {
                        return old.kind == single.special.front().kind && old.name == single.special.front().name;
                    })) profile.special.push_back(single.special.front());
            }
            profile.abilities.push_back(std::move(entry));
        }
        keep_last_of_each_kind(profile.abilities, owner, skipped);
        if (profile.abilities.empty()) return std::nullopt;
        return profile;
    };
    for (const auto& unit : tables.units) {
        if (unit.abilities.empty() && unit.special_abilities.empty() && !unit.force_sensitive) continue;
        auto profile = build(unit.id, unit.abilities, unit.special_abilities);
        // Passive impacts follow their own carrier rules. Healing and Sight require a skirmish body.
        for (const auto& handler : unit.special_abilities) {
            if (tactical::takes_blaster_damage(handler.kind)) {
                if (handler.initially_enabled == false && (tables.campaign_scene || !detail::land_block_class(unit.xml_type)
                    || handler.kind != tactical::SpecialAbilityKind::redirect_blaster)) continue;
                if (profile && std::any_of(profile->abilities.begin(), profile->abilities.end(), [&](const auto& ability) {
                        return core::iequals(ability.gui_activated_ability_name, handler.name);
                    })) continue; // never satisfy WLAB-11 with an impact handler
            } else {
                if (tables.campaign_scene || unit.production.upgrade_object) continue;
                const bool heals = handler.kind == tactical::SpecialAbilityKind::force_healing
                    && tactical::automatic_ability_style(handler.style, tables.domain, true);
                const bool sights = handler.kind == tactical::SpecialAbilityKind::force_sight && handler.land_channel
                    && handler.land_channel->active_frames && handler.land_channel->windup_frames;
                if (!heals && !sights) continue;
            }
            if (!profile) profile.emplace().type_id = assets::object_type_crc(unit.id);
            profile->special.push_back(handler);
        }
        // LR11-04: even a candidate without abilities may be Force sensitive.
        if (!profile && !unit.force_sensitive) continue;
        if (!profile) profile.emplace().type_id = assets::object_type_crc(unit.id);
        profile->force_sensitive = unit.force_sensitive;
        if (tactical::ability_slot(*profile, tactical::AbilityKind::hunt))
            profile->hunt_reveal_range = unit.fow_reveal_range.value_or(Fixed{});
        table.profiles.push_back(std::move(*profile));
    }
    for (const auto& company : tables.land_companies) {
        std::vector<Ability> rows = company.abilities;
        rows.insert(rows.end(), company.team_abilities.begin(), company.team_abilities.end()); // the container's row wins (keep-last)
        if (rows.empty()) continue;
        auto profile = build(company.id, rows);
        if (!profile) continue;
        if (const auto repair = tactical::ability_slot(*profile, tactical::AbilityKind::targeted_repair)) {
            const auto& name = profile->abilities[*repair].gui_activated_ability_name;
            const auto handler = std::find_if(company.team_special_abilities.begin(), company.team_special_abilities.end(),
                [&](const auto& special) { return special.kind == tactical::SpecialAbilityKind::repair && special.land_channel
                    && core::iequals(special.name, name); });
            if (handler != company.team_special_abilities.end()) {
                const auto actor = std::find_if(tables.units.begin(), tables.units.end(), [&](const auto& member) {
                    return member.land_repairing_frames
                        && assets::object_type_crc(member.id) == handler->land_channel->team_member;
                });
                if (actor != tables.units.end()) {
                    auto bound = *handler;
                    bound.land_channel->windup_frames = actor->land_repairing_frames;
                    profile->special.push_back(std::move(bound));
                }
            }
        }
        // A company that is also a member body already has a profile of that type: the container's rows are the ones used.
        const auto existing = std::find_if(table.profiles.begin(), table.profiles.end(),
            [&](const auto& row) { return row.type_id == profile->type_id; });
        if (existing != table.profiles.end()) {
            if (policy == ContentErrors::strict) return Result::failure(failure("land company '" + company.id + "' shares a type with a land body"));
            note("land company '" + company.id + "' shares a type with a land body; the company's rows are used");
            *existing = std::move(*profile);
        } else table.profiles.push_back(std::move(*profile));
    }
    std::sort(table.profiles.begin(), table.profiles.end(),
        [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
    for (std::size_t index = 1; index < table.profiles.size(); ++index)
        if (table.profiles[index].type_id == table.profiles[index - 1].type_id)
            return Result::failure(failure("two land types share type ID " + std::to_string(table.profiles[index].type_id)));
    if (auto valid = tactical::validate_abilities(table); !valid) return Result::failure(failure(valid.error().message));
    return Result::success(std::move(table));
}

} // namespace eawr::units
