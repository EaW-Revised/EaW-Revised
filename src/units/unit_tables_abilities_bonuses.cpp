#include "unit_tables_decode.hpp"
#include "eawr/units/note_source.hpp"

#include "eawr/sim/tactical/abilities.hpp"

#include <algorithm>

namespace eawr::units::unit_tables_detail {

void Loader::load_bonus_abilities(Object& object, UnitType& unit, const std::string& name, const AbilityFields& child_text) {
    const auto& node = child_text.node;
    // BP-01: an automatic ability of the battle's own domain. On land a skirmish also runs the Skirmish_Automatic ones, as in
    // WBR-02 (the stock Underworld palace has one).
    if (iequals(node.name, "Base_Power_Ability")
        && sim::tactical::automatic_ability_style(
            sim::tactical::special_activation_style(child_text("Activation_Style")), input_.domain,
            input_.domain == sim::tactical::BattleDomain::land && !input_.campaign_scene)) {
        unit.provides_base_power = true;
    }
    if (input_.campaign_scene && input_.domain == sim::tactical::BattleDomain::space
        && iequals(node.name, "Retreat_Prevention_Ability")
        && sim::tactical::automatic_ability_style(
            sim::tactical::special_activation_style(child_text("Activation_Style")), input_.domain, false)) {
        unit.production.retreat_prevention.push_back({name, boolean(child_text("Initially_Enabled")).value_or(true)});
    }
    // WBR-01: standalone space admits the automatic reveal effect on a live body.
    // Purchase templates, carried identities and held upgrades keep their own lifecycle.
    const bool space_reveal = !input_.campaign_scene && input_.domain == sim::tactical::BattleDomain::space
        && iequals(node.name, "Battlefield_Modifier_Ability") && unit.hull.has_value()
        && unit.kind != UnitKind::squadron && !iequals(unit.xml_type, "UpgradeObject")
        && !has_behavior(object, "DUMMY_UPGRADE");
    // WBR-02: a live standalone source runs when its style is automatic in the game mode (a skirmish is a
    // multiplayer tactical game); an absent style is invalid and never automatic. A campaign scene keeps its
    // own Space_Automatic admission.
    const auto battlefield_style = child_text("Activation_Style");
    // LC-108: an unknown, repeated or nested field cannot silently turn a
    // paid handler into a subset of its authored effect. WHE-16 permits an
    // omitted category (zero), and either selector may be empty.
    const auto complete_handler = [&](const auto& supported) {
        return std::all_of(node.children.begin(), node.children.end(), [&](const auto& field) {
            if (!field.children.empty() || std::count_if(node.children.begin(), node.children.end(),
                [&](const auto& other) { return iequals(field.name, other.name); }) != 1) return false;
            if (iequals(field.name, "Activation_Style")) return true;
            if (iequals(field.name, "Initially_Enabled")) return boolean(trim(field.raw_text)).value_or(false);
            if (iequals(field.name, "Stacking_Category")) {
                const auto category = number(trim(field.raw_text));
                return category && category->raw() >= 0 && category->raw() % Fixed::scale == 0
                    && category->trunc_to_integer() <= std::numeric_limits<std::uint32_t>::max();
            }
            return supported(field);
        });
    };
    // WBR-02: these switches belong to the battlefield handler only.
    const bool land_capture = !input_.campaign_scene && input_.domain == sim::tactical::BattleDomain::land
        && iequals(unit.xml_type, "UpgradeObject") && iequals(node.name, "Battlefield_Modifier_Ability")
        && iequals(battlefield_style, "Ground_Automatic")
        && complete_handler([](const auto& field) {
            if (iequals(field.name, "Apply_To_All_Allies") || iequals(field.name, "Reverse_Application_Logic"))
                return boolean(trim(field.raw_text)).has_value();
            return iequals(field.name, "Capture_Point_Time_Multiplier") && number(field.raw_text).has_value();
        });
    // LR5-10/23: the held deployment card: a shorter unload wait, no landing vulnerability for squads, or both.
    const bool land_deploy = !input_.campaign_scene && input_.domain == sim::tactical::BattleDomain::land
        && iequals(unit.xml_type, "UpgradeObject") && iequals(node.name, "Battlefield_Modifier_Ability")
        && iequals(battlefield_style, "Ground_Automatic")
        && std::any_of(node.children.begin(), node.children.end(),
            [](const auto& field) { return iequals(field.name, "Reinforcement_Deploy_Time_Multiplier")
                || iequals(field.name, "Disable_Reinforcement_Vulnerability"); })
        && complete_handler([](const auto& field) {
            if (iequals(field.name, "Apply_To_All_Allies") || iequals(field.name, "Disable_Reinforcement_Vulnerability"))
                return boolean(trim(field.raw_text)).has_value();
            return iequals(field.name, "Reinforcement_Deploy_Time_Multiplier") && number(field.raw_text).has_value();
        });
    // LBS-01: the held base shield card. Its whole effect is the owner's (and with Apply_To_All_Allies the allies')
    // upgraded base shields.
    const bool land_shield = !input_.campaign_scene && input_.domain == sim::tactical::BattleDomain::land
        && iequals(unit.xml_type, "UpgradeObject") && iequals(node.name, "Battlefield_Modifier_Ability")
        && iequals(battlefield_style, "Ground_Automatic")
        && boolean(child_text("Base_Shield_Upgrade")).value_or(false)
        && complete_handler([](const auto& field) {
            return (iequals(field.name, "Apply_To_All_Allies") || iequals(field.name, "Base_Shield_Upgrade"))
                && boolean(trim(field.raw_text)).has_value();
        });
    // LC-68: the held bombardment card. Its only effect is the allowed term the land strike service reads.
    const bool land_bombard = !input_.campaign_scene && input_.domain == sim::tactical::BattleDomain::land
        && iequals(unit.xml_type, "UpgradeObject") && iequals(node.name, "Battlefield_Modifier_Ability")
        && iequals(battlefield_style, "Ground_Automatic")
        && std::any_of(node.children.begin(), node.children.end(), [](const auto& field) {
            return iequals(field.name, "Enable_Planetary_Bombardment") && boolean(trim(field.raw_text)).value_or(false);
        })
        && complete_handler([](const auto& field) {
            return (iequals(field.name, "Apply_To_All_Allies") || iequals(field.name, "Enable_Planetary_Bombardment"))
                && boolean(trim(field.raw_text)).has_value();
        });
    // WLEN-21: the held immunity card. LR12-05: allies get nothing from it, whatever Apply_To_All_Allies says.
    if (!input_.campaign_scene && input_.domain == sim::tactical::BattleDomain::land
        && iequals(unit.xml_type, "UpgradeObject") && iequals(node.name, "Weatherproof_Ability")
        && iequals(battlefield_style, "Ground_Automatic")
        && complete_handler([](const auto& field) {
            if (iequals(field.name, "Apply_To_All_Allies")) return boolean(trim(field.raw_text)).has_value();
            // The immunity is the player's and covers every unit, so a unit filter changes nothing.
            return iequals(field.name, "Applicable_Unit_Categories") || iequals(field.name, "Applicable_Unit_Types");
        })) unit.production.weatherproof = true;
    // LC-61: the held bombing run card. Its only effect is the allowed term the land strike service reads.
    const bool land_bombing = !input_.campaign_scene && input_.domain == sim::tactical::BattleDomain::land
        && iequals(unit.xml_type, "UpgradeObject") && iequals(node.name, "Battlefield_Modifier_Ability")
        && iequals(battlefield_style, "Ground_Automatic")
        && std::any_of(node.children.begin(), node.children.end(), [](const auto& field) {
            return iequals(field.name, "Enable_Bombing_Runs") && boolean(trim(field.raw_text)).value_or(false);
        })
        && complete_handler([](const auto& field) {
            return (iequals(field.name, "Apply_To_All_Allies") || iequals(field.name, "Enable_Bombing_Runs"))
                && boolean(trim(field.raw_text)).has_value();
        });
    // WBR-01, WST-03: a held space upgrade whose whole handler is the reveal multiplier.
    const bool space_held_reveal = !input_.campaign_scene && input_.domain == sim::tactical::BattleDomain::space
        && iequals(unit.xml_type, "UpgradeObject") && iequals(node.name, "Battlefield_Modifier_Ability")
        && complete_handler([](const auto& field) {
            if (iequals(field.name, "Apply_To_All_Allies") || iequals(field.name, "Reverse_Application_Logic"))
                return boolean(trim(field.raw_text)).has_value();
            return iequals(field.name, "FOW_Reveal_Range_Multiplier") && number(field.raw_text).has_value();
        });
    const bool land_commander = input_.domain == sim::tactical::BattleDomain::land
        && !iequals(unit.xml_type, "UpgradeObject") && !has_behavior(object, "DUMMY_UPGRADE")
        && (iequals(node.name, "Enhance_Defense_Ability") || iequals(node.name, "Battlefield_Modifier_Ability"))
        && iequals(battlefield_style, "Ground_Automatic");
    const bool admitted = input_.campaign_scene
        ? (iequals(node.name, "Enhance_Defense_Ability") || iequals(node.name, "Battlefield_Modifier_Ability"))
            && iequals(battlefield_style, automatic_activation_name(input_.domain))
        : (space_reveal || space_held_reveal || land_capture || land_deploy || land_shield || land_bombard || land_bombing
              || land_commander)
            && !battlefield_style.empty()
            && sim::tactical::automatic_ability_style(battlefield_style, input_.domain, true);
    const bool campaign_defence = !input_.campaign_scene && input_.domain == sim::tactical::BattleDomain::space
        && iequals(node.name, "Enhance_Defense_Ability")
        && iequals(battlefield_style, automatic_activation_name(input_.domain));
    if (admitted || campaign_defence) {
        BattlefieldBonus bonus; bonus.name = name;
        bonus.enabled = boolean(child_text("Initially_Enabled")).value_or(true);
        bonus.all_allies = boolean(child_text("Apply_To_All_Allies")).value_or(false);
        bonus.reverse = boolean(child_text("Reverse_Application_Logic")).value_or(false); // WBR-04
        // Stacking_Category is a signed integer tag: the C integer parse (LSA-P1), so `1.5` reads 1 and text reads 0.
        const auto category = read_integer(child_text("Stacking_Category"), report_, unit.id, "Stacking_Category");
        if (category && *category >= 0) bonus.category = static_cast<std::uint32_t>(*category);
        // WBR-01/02: a multiplier is stored as (multiplier - 1); one is no entry and a nonpositive value
        // is corrected to one, as the original's validation does.
        const auto delta_of = [&](const char* tag) {
            Fixed delta{};
            if (const auto multiplier = real(unit.id, tag, child_text(tag))) {
                const auto effective = *multiplier > Fixed{} ? *multiplier : Fixed::from_raw(Fixed::scale);
                if (*multiplier <= Fixed{}) report_.note(unit.id, tag, child_text(tag), "nonpositive multiplier; retained one");
                const auto minus_one = sim::math::subtract(effective, Fixed::from_raw(Fixed::scale));
                if (minus_one) delta = minus_one.value();
                else report_.missing(unit.id, tag, {}, "multiplier overflows");
            }
            return delta;
        };
        if (iequals(node.name, "Enhance_Defense_Ability")) bonus.defence = real(unit.id, "Enhancement_Percentage", child_text("Enhancement_Percentage")).value_or(Fixed{});
        else {
            bonus.reveal_delta = delta_of("FOW_Reveal_Range_Multiplier");
            if (!input_.campaign_scene) {
                bonus.stealth_delta = delta_of("Stealth_Duration_Multiplier");
                bonus.capture_delta = delta_of("Capture_Point_Time_Multiplier");
                bonus.special_weapons = boolean(child_text("Enable_Special_Weapons")).value_or(false);
                if (land_deploy) {
                    bonus.deploy_delta = delta_of("Reinforcement_Deploy_Time_Multiplier");
                    bonus.spares_landed_squads = boolean(child_text("Disable_Reinforcement_Vulnerability")).value_or(false);
                }
                bonus.base_shield_upgrade = land_shield;
                bonus.planetary_bombardment = land_bombard;
                bonus.bombing_runs = land_bombing;
            }
        }
        if (bonus.defence != Fixed{} || bonus.reveal_delta != Fixed{} || bonus.stealth_delta != Fixed{}
            || bonus.capture_delta != Fixed{} || bonus.deploy_delta != Fixed{} || bonus.special_weapons
            || bonus.spares_landed_squads || bonus.base_shield_upgrade || bonus.planetary_bombardment || bonus.bombing_runs)
            (admitted ? unit.production.battlefield_bonuses : unit.production.campaign_defence).push_back(std::move(bonus));
    }
    if (iequals(node.name, "Battlefield_Modifier_Ability") && iequals(child_text("Activation_Style"), automatic_activation_name(input_.domain))) {
        // WST-03: the debug build adds (multiplier - 1) to the cloak-duration list only when
        // the multiplier is not 1 (its default).
        const auto text = child_text("Stealth_Duration_Multiplier");
        const auto multiplier = real(unit.id, "Stealth_Duration_Multiplier", text);
        if (multiplier && multiplier->raw() != Fixed::scale) {
            StealthDurationBonus bonus;
            bonus.multiplier = *multiplier;
            bonus.all_allies = boolean(child_text("Apply_To_All_Allies")).value_or(false);
            const auto category = read_integer(child_text("Stacking_Category"), report_, unit.id, "Stacking_Category");
            if (category && *category >= 0) bonus.stacking_category = static_cast<std::uint32_t>(*category);
            child_text.record_source(unit, "Stealth_Duration_Multiplier", unit.production.stealth_duration_bonuses.size());
            unit.production.stealth_duration_bonuses.push_back(bonus);
        }

        UnitType::SpecialUnlock unlock;
        unlock.enable = boolean(child_text("Enable_Special_Weapons")).value_or(false);
        unlock.all_allies = boolean(child_text("Apply_To_All_Allies")).value_or(false);
        unlock.reverse = boolean(child_text("Reverse_Application_Logic")).value_or(false);
        if (unlock.enable) unit.special_unlocks.push_back(unlock);
    }
    const auto bonus_style = iequals(node.name, "Combat_Bonus_Ability")
        ? sim::tactical::special_activation_style(child_text("Activation_Style"))
        : sim::tactical::SpecialActivationStyle::unspecified;
    if (iequals(node.name, "Combat_Bonus_Ability")
        && (iequals(child_text("Activation_Style"), automatic_activation_name(input_.domain))
            || (bonus_style == sim::tactical::SpecialActivationStyle::combat_automatic
                && sim::tactical::automatic_ability_style(bonus_style, input_.domain, !input_.campaign_scene)))) {
        CombatBonus bonus;
        bonus.name = name;
        bonus.filter = unit.special_abilities.back().filter;
        bonus.enabled = unit.special_abilities.back().initially_enabled.value_or(true);
        bonus.apply_to_self = boolean(child_text("Apply_Special_Ability_To_Self_On_Creation")).value_or(false);
        bonus.specific_faction = child_text("Specific_Faction");
        for (const auto tag : {"Unique_Space_Unit", "Unique_Ground_Unit"}) {
            const auto container = trim(object.text(tag));
            if (!container.empty()) bonus.excluded_containers.push_back(assets::object_type_crc(container));
        }
        bonus.types = tokens(child_text("Applicable_Unit_Types"));
        bonus.categories = mask(child_text("Applicable_Unit_Categories"));
        const auto category = read_integer(child_text("Stacking_Category"), report_, unit.id, "Stacking_Category");
        if (category && *category >= 0) bonus.stacking_category = static_cast<std::uint32_t>(*category);
        constexpr auto& tags = combat_bonus_tags;
        // WAB-11: a land upgrade changes the duration at the next recharge start.
        const bool research = input_.domain == sim::tactical::BattleDomain::land
            && (iequals(unit.xml_type, "UpgradeObject") || has_behavior(object, "DUMMY_UPGRADE"));
        if (research) {
            constexpr std::string_view recharge_tag = "Ability_Recharge_Bonus_Percentage";
            const auto recharge = child_text(recharge_tag);
            if (!input_.campaign_scene) {
                // AbilityFields returns only the first value and conflates absent and empty.
                // A leading zero must never hide a second recharge effect.
                bool seen = false;
                for (const auto& field : node.children) {
                    if (!iequals(field.name, recharge_tag)) continue;
                    if (seen || recharge.empty() || !field.children.empty()) return;
                    seen = true;
                }
            }
            if (!recharge.empty()) {
                const auto value = number(recharge);
                if (!value || (input_.campaign_scene && *value != Fixed{})) return;
                bonus.ability_recharge = *value;
            }
            // LC-108: ordinary stat handlers retain their metadata tolerance.
            if (bonus.ability_recharge != Fixed{} && !complete_handler([&](const auto& field) {
                if (iequals(field.name, "Applicable_Unit_Types") || iequals(field.name, "Applicable_Unit_Categories"))
                    return true;
                if (iequals(field.name, recharge_tag)) return true;
                for (const auto tag : tags) if (iequals(field.name, tag)) return number(field.raw_text).has_value();
                return false;
            })) return;
        }
        for (std::size_t index = 0; index < bonus.percentages.size(); ++index) {
            child_text.record_source(unit, tags[index], unit.production.combat_bonuses.size());
            bonus.percentages[index] = real(unit.id, tags[index], child_text(tags[index])).value_or(Fixed{});
        }
        unit.production.combat_bonuses.push_back(std::move(bonus));
    } else if (iequals(node.name, "Enable_Ability")) {
        // WRB-05: the upgrade object's switch for a nested ability of its holder's units.
        if (input_.domain == sim::tactical::BattleDomain::land && !input_.campaign_scene) {
            // Leave conditional or otherwise unsupported switches inactive.
            if (!child_text.only_unique_fields({"Ability_Name", "Applicable_Unit_Types", "Applicable_Unit_Categories",
                    "Affects_All_Allies"}) || !boolean(child_text("Affects_All_Allies")).has_value()) return;
        }
        AbilityEnable enable;
        enable.ability_name = child_text("Ability_Name");
        enable.types = tokens(child_text("Applicable_Unit_Types"));
        enable.categories = mask(child_text("Applicable_Unit_Categories"));
        enable.all_allies = boolean(child_text("Affects_All_Allies")).value_or(false);
        if (enable.ability_name.empty()) report_.missing(unit.id, "Ability_Name", name, "an Enable_Ability needs a name");
        else unit.production.ability_enables.push_back(std::move(enable));
    } else if (iequals(node.name, "Starbase_Upgrade_Ability")
        && iequals(child_text("Activation_Style"), "Skirmish_Automatic")) {
        unit.production.level_up = true;
    } else if (iequals(node.name, "Income_Stream_Ability")) {
        IncomeStream stream;
        stream.name = name;
        stream.base_value = real(unit.id, "Base_Income_Value", child_text("Base_Income_Value"));
        stream.interval_seconds = real(unit.id, "Base_Interval_In_Secs", child_text("Base_Interval_In_Secs"));
        stream.split_with_allies = boolean(child_text("Split_Income_With_Allies")).value_or(false);
        stream.full_amount_to_everyone = boolean(child_text("Full_Amount_To_Everyone")).value_or(false);
        stream.initially_enabled = boolean(child_text("Initially_Enabled")).value_or(true);
        stream.activation_style = child_text("Activation_Style");
        stream.split_favors_owner = boolean(child_text("Split_Favors_Owner")).value_or(false);
        const auto percentage = real(unit.id, "Owner_Income_Percentage", child_text("Owner_Income_Percentage")).value_or(Fixed{});
        // PU-09: an out-of-range percentage leaves the constructor's zero default.
        if (percentage >= Fixed{} && percentage <= Fixed::from_raw(Fixed::scale))
            stream.owner_income_percentage = percentage;
        else report_.note(unit.id, "Owner_Income_Percentage", child_text("Owner_Income_Percentage"), "outside [0,1]; retained zero default");
        if (!stream.base_value || !stream.interval_seconds) {
            report_.missing(unit.id, "Income_Stream_Ability", name, "no Base_Income_Value or Base_Interval_In_Secs");
        }
        child_text.record_source(unit, "Base_Income_Value", unit.production.income.size());
        unit.production.income.push_back(std::move(stream));
    } else if (iequals(node.name, "Income_Stream_Mod_Ability")) {
        IncomeBonus bonus;
        bonus.name = name;
        bonus.additive = real(unit.id, "Income_Additive_Value", child_text("Income_Additive_Value"));
        bonus.multiplier = real(unit.id, "Income_Multiplier", child_text("Income_Multiplier"));
        bonus.target_source = child_text("Target_Stream_Source");
        bonus.interval_multiplier = real(unit.id, "Interval_Multiplier", child_text("Interval_Multiplier"));
        bonus.activation_style = child_text("Activation_Style");
        bonus.initially_enabled = boolean(child_text("Initially_Enabled")).value_or(true);
        bonus.all_allied_sources = boolean(child_text("Affects_All_Allied_Sources")).value_or(false);
        bonus.reverse = boolean(child_text("Reverse_Application_Logic")).value_or(false);
        const auto category = read_integer(child_text("Stacking_Category"), report_, unit.id, "Stacking_Category");
        if (category && *category >= 0) bonus.stacking_category = static_cast<std::uint32_t>(*category);
        for (const auto tag : {"Income_Additive_Value", "Income_Multiplier", "Interval_Multiplier", "Target_Stream_Source"})
            child_text.record_source(unit, tag, unit.production.income_bonuses.size());
        unit.production.income_bonuses.push_back(std::move(bonus));
    }
}

} // namespace eawr::units::unit_tables_detail
