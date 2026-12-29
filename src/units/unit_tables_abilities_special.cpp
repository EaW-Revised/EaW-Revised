#include "unit_tables_decode.hpp"

#include "eawr/units/attack_clip.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <limits>
#include <optional>

namespace eawr::units::unit_tables_detail {

sim::tactical::AbilityLook Loader::ability_look(const std::string& owner, const AbilityFields& read) {
    using LightKind = sim::tactical::HealingLightKind;
    const auto light = [&](const std::string& side) {
        sim::tactical::AbilityLight result;
        const auto kind = read(side + "_Light_Effect_Type");
        if (iequals(kind, "Linear_Pulse")) result.kind = LightKind::linear_pulse;
        else if (iequals(kind, "Two_Way_Pulse")) result.kind = LightKind::two_way_pulse;
        else if (!iequals(kind, "Color_Flash")) return result;
        const auto colour = [&](const std::string& tag) {
            std::array<Fixed, 3> channels{};
            const auto values = tokens(read(tag));
            for (std::size_t i = 0; i < std::min(values.size(), channels.size()); ++i)
                channels[i] = real(owner, tag, values[i]).value_or(Fixed{});
            return channels;
        };
        const auto number = [&](const std::string& tag, const std::int64_t absent) {
            const auto value = read(tag);
            return value.empty() ? absent : real(owner, tag, value).value_or(Fixed{}).raw();
        };
        result.colour = colour(side + "_Light_Effect_Color");
        if (result.kind == LightKind::two_way_pulse) result.colour2 = colour(side + "_Light_Effect_Color2");
        constexpr std::int64_t rate = sim::tactical::logical_frames_per_second;
        const auto seconds = std::clamp<std::int64_t>(number(side + "_Light_Effect_Duration", 0), 0,
            static_cast<std::int64_t>(sim::tactical::max_ability_frames) * Fixed::scale / rate);
        result.frames = static_cast<std::uint32_t>((seconds * rate + Fixed::scale / 2) / Fixed::scale);
        result.pulses = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
            number(side + "_Light_Effect_Pulse_Count", Fixed::scale) / Fixed::scale, 1, 65535));
        return result;
    };
    sim::tactical::AbilityLook look;
    look.activate_sfx = read("SFXEvent_Activate");
    look.target_sfx = read("SFXEvent_Target_Affected");
    look.owner_particle = read("Owner_Particle_Effect");
    look.target_particle = read("Target_Particle_Effect");
    look.owner_bones = tokens(read("Owner_Particle_Bone_Name"));
    look.target_bones = tokens(read("Target_Particle_Bone_Name"));
    look.owner_light = light("Owner");
    look.target_light = light("Target");
    return look;
}

void Loader::load_special_healing(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text) {
    const auto special_kind = special.kind;
    if (special_kind == sim::tactical::SpecialAbilityKind::force_healing) {
        const auto read = [&](const std::string_view tag, const Fixed fallback = {}) {
            const auto value = child_text(tag);
            if (value.empty()) return fallback;
            return real(unit.id, tag, value).value_or(fallback);
        };
        const auto frame_count = [&](const Fixed seconds) {
            const auto bounded = std::clamp<std::int64_t>(seconds.raw(), 0,
                static_cast<std::int64_t>(sim::tactical::max_ability_frames) * Fixed::scale
                    / sim::tactical::logical_frames_per_second);
            return static_cast<std::uint32_t>(std::clamp<std::int64_t>(
                (bounded * sim::tactical::logical_frames_per_second + Fixed::scale / 2) / Fixed::scale,
                0, sim::tactical::max_ability_frames));
        };
        special.heal_range = std::max(read("Heal_Range"), Fixed{});
        // #5724: a range above the sim's distance bound (Stargate authors 999999 for a map-wide effect) saturates
        // at the bound, which is already larger than any map; debug build: only a negative range is refused
        // (reset to zero), there is no upper bound.
        if (constexpr auto limit = sim::tactical::max_combat_distance * Fixed::scale; special.heal_range.raw() > limit) {
            report_.note(unit.id, "Heal_Range", child_text("Heal_Range"),
                "#5724: saturated at the supported maximum distance " + std::to_string(sim::tactical::max_combat_distance));
            special.heal_range = Fixed::from_raw(limit);
        }
        special.heal_percent = std::max(read("Heal_Percent"), Fixed{});
        special.heal_amount = read("Heal_Amount");
        auto interval = read("Heal_Interval_In_Secs");
        if (interval.raw() <= 0) interval = Fixed::from_raw(10 * Fixed::scale); // WSH-06
        special.heal_interval_frames = frame_count(interval);
        special.single_target_heal = boolean(child_text("Single_Target_Heal")).value_or(false);
        special.initially_enabled = special.initially_enabled.value_or(true);
        special.heal_sfx = child_text("SFXEvent_Target_Affected");
        special.heal_particle = child_text("Target_Particle_Effect");
        special.heal_owner_particle = child_text("Owner_Particle_Effect");
        special.heal_target_bones = tokens(child_text("Target_Particle_Bone_Name"));
        special.heal_owner_bone = child_text("Owner_Particle_Bone_Name");
        special.heal_lightning = child_text("Lighting_Effect_Name");
        const auto colour = [&](const std::string_view tag) {
            std::array<Fixed, 3> result{};
            const auto values = tokens(child_text(tag));
            for (std::size_t i = 0; i < std::min(values.size(), result.size()); ++i)
                result[i] = real(unit.id, tag, values[i]).value_or(Fixed{});
            return result;
        };
        const bool target_linear = iequals(child_text("Target_Light_Effect_Type"), "Linear_Pulse");
        const bool owner_linear = iequals(child_text("Owner_Light_Effect_Type"), "Linear_Pulse");
        const bool target_two_way = iequals(child_text("Target_Light_Effect_Type"), "Two_Way_Pulse");
        const bool owner_two_way = iequals(child_text("Owner_Light_Effect_Type"), "Two_Way_Pulse");
        if (target_two_way || target_linear || iequals(child_text("Target_Light_Effect_Type"), "Color_Flash")) {
            if (target_linear) special.heal_target_light_kind = sim::tactical::HealingLightKind::linear_pulse;
            if (target_two_way) {
                special.heal_target_light_kind = sim::tactical::HealingLightKind::two_way_pulse;
                special.heal_target_colour2 = colour("Target_Light_Effect_Color2");
            }
            special.heal_target_colour = colour("Target_Light_Effect_Color");
            special.heal_target_light_frames = frame_count(read("Target_Light_Effect_Duration"));
            special.heal_target_light_pulses = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
                read("Target_Light_Effect_Pulse_Count", Fixed::from_raw(Fixed::scale)).raw() / Fixed::scale, 1, 65535));
        }
        if (owner_two_way || owner_linear || iequals(child_text("Owner_Light_Effect_Type"), "Color_Flash")) {
            if (owner_linear) special.heal_owner_light_kind = sim::tactical::HealingLightKind::linear_pulse;
            if (owner_two_way) {
                special.heal_owner_light_kind = sim::tactical::HealingLightKind::two_way_pulse;
                special.heal_owner_colour2 = colour("Owner_Light_Effect_Color2");
            }
            special.heal_owner_colour = colour("Owner_Light_Effect_Color");
            special.heal_owner_light_frames = frame_count(read("Owner_Light_Effect_Duration"));
            special.heal_owner_light_pulses = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
                read("Owner_Light_Effect_Pulse_Count", Fixed::from_raw(Fixed::scale)).raw() / Fixed::scale, 1, 65535));
        }
    }
}

void Loader::load_special_beam(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text) {
    const auto special_kind = special.kind;
    if (special_kind == sim::tactical::SpecialAbilityKind::concentrate_fire
        || special_kind == sim::tactical::SpecialAbilityKind::tractor_beam
        || special_kind == sim::tactical::SpecialAbilityKind::energy_weapon) {
        const auto read_percent = [&](const std::string_view tag) {
            const auto value = child_text(tag);
            return real(unit.id, tag, value).value_or(Fixed{});
        };
        special.target_damage_increase = read_percent("Target_Damage_Increase_Percent");
        special.target_speed_decrease = read_percent("Target_Speed_Decrease_Percent");
        if (special_kind != sim::tactical::SpecialAbilityKind::concentrate_fire) {
            special.beam_min_range = read_percent("Activation_Min_Range");
            special.beam_max_range = read_percent("Activation_Max_Range");
            special.damage_per_frame = read_percent("Damage_Per_Frame");
            special.beam_owner_particle = child_text("Owner_Particle_Effect");
            special.beam_owner_bone = child_text("Owner_Particle_Bone_Name");
            if (special_kind == sim::tactical::SpecialAbilityKind::tractor_beam)
                special.doubled_speed_categories = enum_bits(tables_.categories, {"Corvette"},
                    unit.id, "Tractor_Corvette_Exception", report_);
        }
        const auto text = child_text("Stacking_Category");
        // Stacking_Category is a signed integer tag: the C integer parse (LSA-P1), so `1.5` reads 1; a negative value is not
        // an unsigned category and files a row.
        const auto category = read_integer(text, report_, unit.id, "Stacking_Category");
        if (category && *category >= 0) special.concentrate_stacking_category = static_cast<std::uint32_t>(*category);
        else if (category) report_.missing(unit.id, "Stacking_Category", text, "not an unsigned integer");
    }
}

void Loader::load_special_super_laser(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text) {
    if (special.kind != sim::tactical::SpecialAbilityKind::super_laser) return;
    // WSPL-01: absent range and damage tags read as 0; a malformed number is reported, not guessed.
    const auto read = [&](const std::string_view tag) {
        const auto value = child_text(tag);
        return real(unit.id, tag, value).value_or(Fixed{});
    };
    special.beam_min_range = read("Activation_Min_Range");
    special.beam_max_range = read("Activation_Max_Range");
    special.damage_per_frame = read("Damage_Per_Frame");
    // WSPL-03: Fire_Delay seconds x logical frames per second, truncated.
    const auto delay = std::clamp<std::int64_t>(read("Fire_Delay").raw(), 0,
        static_cast<std::int64_t>(sim::tactical::max_ability_frames) * Fixed::scale / sim::tactical::logical_frames_per_second);
    special.fire_delay_frames = static_cast<std::uint32_t>(delay * sim::tactical::logical_frames_per_second / Fixed::scale);
    special.beam_owner_particle = child_text("Owner_Particle_Effect");
    special.beam_owner_bone = child_text("Owner_Particle_Bone_Name");
    // WSPL-06: the authored line colour defaults to white.
    special.leech_colour.fill(255);
    special.leech_texture = child_text("Beam_Texture_Name");
    special.leech_beam_width = read("Line_Width");
    special.leech_beam_frames = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
        read("Num_Anim_Frames").raw() / Fixed::scale, 0, sim::tactical::max_ability_frames));
    // WSPL-08: the aiming and firing controls keep the retail constructor defaults when a tag is absent.
    const auto read_or = [&](const std::string_view name, const Fixed fallback) {
        return child_text(name).empty() ? fallback : read(name);
    };
    if (const auto face = boolean(child_text("Face_Target"))) special.laser_face_target = *face;
    special.laser_can_turn = unit.tactical_super_weapon.has_value();
    special.laser_turn_rate = read_or("Turn_Rate", special.laser_turn_rate);
    special.laser_firing_cone = read_or("Firing_Cone", special.laser_firing_cone);
    special.laser_fire_frame = read("Fire_Frame");
    const auto sub_index = read("Attack_Anim_Sub_Index").raw() / Fixed::scale;
    special.laser_anim_sub_index = static_cast<std::uint32_t>(std::clamp<std::int64_t>(sub_index, 0, 0xffff));
    const auto continuation = std::clamp<std::int64_t>(read("Fire_Continuation").raw(), 0,
        static_cast<std::int64_t>(sim::tactical::max_ability_frames) * Fixed::scale / sim::tactical::logical_frames_per_second);
    special.laser_continuation_frames = static_cast<std::uint32_t>(continuation * sim::tactical::logical_frames_per_second / Fixed::scale);
    // WSPL-08: the model's attack clip `<model stem>_attack_NN.ala` (NN = Attack_Anim_Sub_Index) times Fire_Frame.
    // A model without that clip fires as soon as the aiming gate passes.
    // The viewer plays the file this shared resolution names (eawr::units::attack_clip_path).
    if (const auto path = attack_clip_path(unit.model_path, sub_index); input_.filesystem && !path.empty()) {
        if (const auto clip = assets::load_animation(*input_.filesystem, path)) {
            special.attack_clip_frames = clip.value().stored_frame_count;
            const auto clip_fps = clip_frames_per_second(clip.value());
            special.attack_clip_fps = clip_fps.value_or(Fixed{});
            if (special.attack_clip_fps.raw() <= 0) {
                // A clip that never advances would hold the fire stage for ever: treat it as a model without the clip.
                report_.note(unit.id, "Attack_Anim_Sub_Index", child_text("Attack_Anim_Sub_Index"),
                    "the attack clip has no positive frame rate: it is ignored and the beam fires as soon as the aiming gate passes (WSPL-08)");
                special.attack_clip_frames = 0;
                special.attack_clip_fps = Fixed{};
            }
            if (special.attack_clip_frames >= 2 && special.laser_fire_frame.raw() > static_cast<std::int64_t>(special.attack_clip_frames - 2) * Fixed::scale)
                report_.note(unit.id, "Fire_Frame", child_text("Fire_Frame"), "beyond the last playable frame of the attack clip: the beam never fires (WSPL-08)");
        }
    }
    constexpr std::string_view tag = "Line_Color";
    const auto colour = tokens(child_text(tag));
    for (std::size_t channel = 0; channel < colour.size() && channel < special.leech_colour.size(); ++channel) {
        const auto parsed = real(unit.id, tag, colour[channel]).value_or(Fixed{});
        special.leech_colour[channel] = static_cast<std::uint8_t>(std::clamp<std::int64_t>(parsed.raw() / Fixed::scale, 0, 255));
    }
}

void Loader::load_special_blast(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text) {
    const auto special_kind = special.kind;
    if (special_kind == sim::tactical::SpecialAbilityKind::blast) {
        // WHE-35/36, FC-62: the handler's admitted-service charge and direct multiplier.
        sim::tactical::ChargedBlastProfile blast;
        const auto read = [&](const std::string_view tag, const Fixed fallback) {
            const auto value = child_text(tag);
            if (value.empty()) {
                report_.missing(unit.id, std::string(tag), value, "required BLAST field is absent");
                return fallback;
            }
            return real(unit.id, tag, value).value_or(fallback);
        };
        const auto charge = read("Charge_Up_Seconds", Fixed{});
        if (charge.raw() < 0 || charge.raw() > 3600 * Fixed::scale)
            report_.note(unit.id, "Charge_Up_Seconds", child_text("Charge_Up_Seconds"), "outside the supported charge range: held to it");
        blast.charge_frames = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
            charge.raw(), 0, 3600 * Fixed::scale) * sim::tactical::logical_frames_per_second / Fixed::scale);
        blast.damage_multiplier = read("Damage_Multiplier", Fixed::from_raw(Fixed::scale));
        blast.charging_effect = child_text("Charging_Effect");
        blast.charged_effect = child_text("Charged_Effect");
        blast.activate_sfx = child_text("SFXEvent_Activate");
        special.charged_blast = std::move(blast);
    }
}

void Loader::load_special_stealth(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text) {
    const auto special_kind = special.kind;
    if (special_kind == sim::tactical::SpecialAbilityKind::stealth) {
        // WST-12: the cloak's presentation, its fade time and end colour.
        const bool force = iequals(child_text.node.name, "Force_Cloak_Ability");
        const auto time_tag = force ? "Force_Cloak_Transition_In_Secs" : "Stealth_Transition_Time";
        const auto colour_tag = force ? "Force_Cloak_Color" : "Stealth_Color";
        const auto transition = child_text(time_tag);
        if (!transition.empty()) {
            const auto parsed = real(unit.id, time_tag, transition);
            if (parsed && parsed->raw() >= 0) special.stealth_transition = *parsed;
            else report_.note(unit.id, time_tag, transition, "negative fade time: the cloak keeps its default");
        }
        const auto colour = tokens(child_text(colour_tag));
        for (std::size_t channel = 0; channel < colour.size() && channel < special.stealth_colour.size(); ++channel) {
            const auto parsed = real(unit.id, colour_tag, colour[channel]).value_or(Fixed{});
            special.stealth_colour[channel] = static_cast<std::uint8_t>(
                std::clamp<std::int64_t>(parsed.raw() / Fixed::scale, 0, 255));
        }
    }
}

void Loader::load_special_leech(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text) {
    const auto special_kind = special.kind;
    if (special_kind == sim::tactical::SpecialAbilityKind::leech_shields) {
        // WLS-01..05: the named handler owns its range, duration, drain and beam.
        const auto read = [&](const std::string_view tag) {
            const auto value = child_text(tag);
            return real(unit.id, tag, value).value_or(Fixed{});
        };
        special.beam_min_range = read("Activation_Min_Range");
        special.beam_max_range = read("Activation_Max_Range");
        const auto duration = read("Duration_In_Secs");
        const auto bounded_duration = std::clamp<std::int64_t>(duration.raw(), 0,
            static_cast<std::int64_t>(sim::tactical::max_ability_frames) * Fixed::scale
                / sim::tactical::logical_frames_per_second);
        special.leech_duration_frames = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
            bounded_duration * sim::tactical::logical_frames_per_second / Fixed::scale,
            0, sim::tactical::max_ability_frames));
        const auto damage = read("Shield_Damage_Per_Second");
        special.damage_per_frame = Fixed::from_raw(damage.raw() / 30 + (damage.raw() % 30 + 15) / 30);
        special.leech_damage_bonus = read("Damage_Multiplier");
        special.beam_owner_bone = child_text("Beam_Bone_Name");
        special.leech_beam_frames = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
            read("Beam_Frames").raw() / Fixed::scale, 0, sim::tactical::max_ability_frames));
        special.leech_beam_width = read("Beam_Width");
        special.leech_texture = child_text("Beam_Texture_Name");
        special.leech_lightning = child_text("Beam_Effect_Name");
        special.leech_effect = child_text("Leech_Effect");
        const auto colour = tokens(child_text("Beam_Color"));
        for (std::size_t channel = 0; channel < colour.size() && channel < special.leech_colour.size(); ++channel) {
            const auto parsed = real(unit.id, "Beam_Color", colour[channel]).value_or(Fixed{});
            special.leech_colour[channel] = static_cast<std::uint8_t>(
                std::clamp<std::int64_t>(parsed.raw() / Fixed::scale, 0, 255));
        }
    }
}

void Loader::load_special_corrupt(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text) {
    const auto special_kind = special.kind;
    if (special_kind == sim::tactical::SpecialAbilityKind::corrupt_systems) {
        const auto read = [&](const std::string_view tag) {
            const auto value = child_text(tag);
            return real(unit.id, tag, value).value_or(Fixed{});
        };
        const auto read_distance = [&](const std::string_view tag) {
            return ability_distance(report_, unit.id, tag, child_text(tag), read(tag));
        };
        special.corrupt_min_range = read_distance("Activation_Min_Range");
        special.corrupt_max_range = read_distance("Activation_Max_Range");
        if (special.corrupt_min_range > special.corrupt_max_range) {
            // The ability table refuses a minimum above the maximum: the minimum is lowered to the maximum.
            report_.note(unit.id, "Activation_Min_Range", child_text("Activation_Min_Range"),
                "a minimum range above the maximum is kept at the maximum so the type still loads (LSL-P1)");
            special.corrupt_min_range = special.corrupt_max_range;
        }
        const auto duration = std::min(read("Duration_In_Seconds"), Fixed::from_raw(
            static_cast<std::int64_t>(sim::tactical::max_ability_frames) * Fixed::scale
                / sim::tactical::logical_frames_per_second));
        special.corrupt_duration_frames = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
            duration.raw() / Fixed::scale * sim::tactical::logical_frames_per_second
                + duration.raw() % Fixed::scale * sim::tactical::logical_frames_per_second / Fixed::scale, 1,
            sim::tactical::max_ability_frames));
        special.corrupt_drain_per_frame = ability_distance(report_, unit.id, "Shield_Drain_Per_Second",
            child_text("Shield_Drain_Per_Second"),
            Fixed::from_raw(read("Shield_Drain_Per_Second").raw() / sim::tactical::logical_frames_per_second));
        special.corrupt_inaccuracy = read_distance("Inaccuracy_Radius");
        special.corrupt_target_particle = child_text("Target_Particle_Effect");
        special.corrupt_owner_particle = child_text("Owner_Particle_Effect");
        special.corrupt_activate_sfx = child_text("SFXEvent_Activate");
    }
}

void Loader::load_special_laser_defense(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text) {
    const auto special_kind = special.kind;
    if (special_kind == sim::tactical::SpecialAbilityKind::laser_defense) {
        // WLD-02..WLD-09, WLD-12: the point-defence handler's own timing, reach and look.
        const auto read_number = [&](const std::string_view tag) {
            const auto value = child_text(tag);
            return real(unit.id, tag, value).value_or(Fixed{});
        };
        // WLD-02a (debug build): the engine converts seconds x 30 to a signed 32-bit count of 1/30 s frames. A product
        // that integer cannot hold, of either sign, converts to its smallest value; nullopt here. A negative count in
        // range runs no frame (the original services it once).
        const auto read_frames = [&](const std::string_view tag) -> std::optional<std::uint32_t> {
            const auto seconds = read_number(tag);
            constexpr auto limit = static_cast<std::uint64_t>(sim::tactical::max_defence_frames);
            const auto raw = seconds.raw();
            const auto magnitude = raw < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(raw) : static_cast<std::uint64_t>(raw);
            // The first bound keeps the product in 64 bits.
            if (magnitude / Fixed::scale > limit / sim::tactical::logical_frames_per_second) return std::nullopt;
            const auto frames = magnitude * sim::tactical::logical_frames_per_second / Fixed::scale;
            if (frames > limit) return std::nullopt;
            return raw < 0 ? std::uint32_t{0} : static_cast<std::uint32_t>(frames);
        };
        // The run counter stops only at zero and ends below one after its step down, so the smallest integer wraps to
        // the largest and the shield stays up; the look counter looks whenever it is below one, so it looks every frame.
        special.defence_duration_frames = read_frames("Defense_Duration_In_Secs").value_or(sim::tactical::max_defence_frames);
        const auto look = read_frames("Recharge_Time_In_Secs").value_or(0U);
        special.defence_look_frames = std::min(look, sim::tactical::max_ability_frames);
        special.defence_radius = ability_distance(report_, unit.id, "Protection_Radius", child_text("Protection_Radius"),
            read_number("Protection_Radius"), true);
        special.defence_min_travel = ability_distance(report_, unit.id, "Projectile_Dist_Travelled",
            child_text("Projectile_Dist_Travelled"), read_number("Projectile_Dist_Travelled"));
        special.defence_beam_width = read_number("Laser_Beam_Width");
        const auto beam_frames = child_text("Laser_Beam_Frames");
        if (const auto parsed = read_integer(beam_frames, report_, unit.id, "Laser_Beam_Frames")) {
            if (*parsed <= 0 || *parsed > static_cast<std::int64_t>(sim::tactical::max_ability_frames))
                report_.note(unit.id, "Laser_Beam_Frames", beam_frames, "PR-C4: frame count retained without a positive ability-duration restriction");
            special.defence_beam_frames = static_cast<std::uint32_t>(*parsed);
        }
        bool every_category_known = true;
        for (const auto& category : tokens(child_text("Projectile_Types_Targeted"))) {
            if (iequals(category, "MISSILE")) special.defence_categories |= sim::tactical::defence_category_missile;
            else if (iequals(category, "ROCKET")) special.defence_categories |= sim::tactical::defence_category_rocket;
            else if (iequals(category, "MPTL_ROCKET")) special.defence_categories |= sim::tactical::defence_category_mptl_rocket;
            else {
                every_category_known = false;
                report_.missing(unit.id, "Projectile_Types_Targeted", category, "projectile category is not modelled");
            }
        }
        // AB-26: a handler with a category the sim cannot match stays out of the table.
        if (!every_category_known) special.defence_categories = 0;
        const auto colour = tokens(child_text("Laser_Color"));
        for (std::size_t channel = 0; channel < colour.size() && channel < special.defence_colour.size(); ++channel) {
            const auto parsed = real(unit.id, "Laser_Color", colour[channel]).value_or(Fixed{});
            special.defence_colour[channel] = static_cast<std::uint8_t>(
                std::clamp<std::int64_t>(parsed.raw() / Fixed::scale, 0, 255));
        }
        special.defence_bones = tokens(child_text("Bone_Names"));
        special.defence_beam_texture = child_text("Laser_Beam_Texture");
        special.defence_lightning_effect = child_text("Lightning_Effect_Name");
        special.defence_zap_sfx = child_text("Zap_SFXEvent");
    }
}

void Loader::load_special_redirect(UnitType& unit, sim::tactical::SpecialAbilityProfile& special, const AbilityFields& child_text) {
    const auto special_kind = special.kind;
    if (special_kind == sim::tactical::SpecialAbilityKind::redirect_blaster) {
        // WRB-01..WRB-04: Validate_Data's ranges; a value outside them is reported and cleared.
        const auto read_range = [&](const std::string_view tag, const std::int64_t whole_max, const Fixed fallback,
                                    const bool clamp = false) {
            const auto value = child_text(tag);
            const auto parsed = real(unit.id, tag, value);
            if (!parsed) return fallback;
            if (parsed->raw() < 0 || parsed->raw() > whole_max * Fixed::scale) {
                report_.missing(unit.id, std::string(tag), value, "outside the authored range");
                return clamp ? Fixed::from_raw(std::clamp<std::int64_t>(parsed->raw(), 0, whole_max * Fixed::scale)) : Fixed{};
            }
            return *parsed;
        };
        special.redirect_chance = read_range("Redirect_Chance", 1, Fixed{});
        special.block_chance = read_range("Block_Chance", 1, Fixed{});
        special.reaction_arc = read_range("Reaction_Arc_In_Degrees", 360, Fixed{});
        special.max_redirect_angle = read_range("Max_Projectile_Redirection_Angle_In_Degrees", 180,
            Fixed::from_raw(180 * Fixed::scale), true);
        const auto turn = child_text("Turn_To_Face_Unblockable_Shots");
        if (!turn.empty()) {
            const auto parsed = boolean(turn);
            if (!parsed) report_.missing(unit.id, "Turn_To_Face_Unblockable_Shots", turn, "not a boolean");
            else special.turn_to_face_unblockable = *parsed;
        }
        special.redirect_activate_sfx = child_text("SFXEvent_Activate");
    }
    if (special_kind == sim::tactical::SpecialAbilityKind::absorb_blaster) {
        // WABS-02: Validate_Data reports a value outside its range and clears it to zero. The amount has no
        // upper bound there; ours saturates at the largest health.
        const auto read_range = [&](const std::string_view tag, const std::int64_t whole_max, const bool saturate) {
            const auto value = child_text(tag);
            const auto parsed = real(unit.id, tag, value);
            if (!parsed) return Fixed{};
            const auto limit = whole_max * Fixed::scale;
            if (parsed->raw() >= 0 && parsed->raw() <= limit) return *parsed;
            report_.missing(unit.id, std::string(tag), value, "outside the authored range");
            return saturate && parsed->raw() > limit ? Fixed::from_raw(limit) : Fixed{};
        };
        special.absorb_chance = read_range("Absorb_Chance", 1, false);
        special.absorb_percentage = read_range("Damage_Absorb_Percentage", 1, false);
        special.absorb_amount = read_range("Damage_Absorb_Amount", sim::tactical::max_durability_health, true);
        special.absorb_activate_sfx = child_text("SFXEvent_Activate");
    }
}

} // namespace eawr::units::unit_tables_detail
