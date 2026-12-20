#include "unit_tables_decode.hpp"

#include <algorithm>
#include <limits>

namespace eawr::units::unit_tables_detail {

std::string AbilityFields::operator()(const std::string_view tag) const {
    for (const auto& child : node.children) {
        if (iequals(child.name, tag)) {
            // WBP-22/23: nested ability reads also enter load-time tag diagnostics.
            data::tag_trace::used(child);
            return trim(child.raw_text);
        }
    }
    return {};
}

void Loader::load_unit_abilities(Object& object, UnitType& unit) {
    // WLAB-01 (#3238): a land object keeps the authored rows of the whole vocabulary; the projectile and object requests of
    // the space kinds (barrage target, override and spawned projectiles) belong to the later land groups, not to this load.
    const bool land = input_.domain == sim::tactical::BattleDomain::land;
    for (const auto* data : object.ability_lists("Unit_Abilities_Data")) {
        for (const auto& node : data->children) {
            if (!iequals(node.name, "Unit_Ability")) continue;
            data::tag_trace::used(node);
            Ability ability;
            const bool spatial_radius = std::any_of(node.children.begin(), node.children.end(), [](const auto& child) {
                if (!iequals(child.name, "Type")) return false;
                const auto kind = trim(child.raw_text);
                return iequals(kind, "CONCENTRATE_FIRE") || iequals(kind, "WEAKEN_ENEMY")
                    || iequals(kind, "MISSILE_SHIELD") || iequals(kind, "SENSOR_JAMMING") || iequals(kind, "LURE")
                    || iequals(kind, "JET_PACK"); // WLAB-16: the farthest point a jump may name
            });
            for (const auto& child : node.children) {
                const auto value = trim(child.raw_text);
                // #628: a field counts as used where it is read (each branch below), so a field
                // added here is read and traced together; no list of names to keep in step.
                if (iequals(child.name, "Type")) {
                    data::tag_trace::used(child);
                    ability.authored_type = value;
                    ability.type = upper(value);
                } else if (iequals(child.name, "Expiration_Seconds")) {
                    data::tag_trace::used(child);
                    ability.expiration_seconds = real(unit.id, child.name, value);
                } else if (iequals(child.name, "Recharge_Seconds")) {
                    data::tag_trace::used(child);
                    ability.recharge_seconds = real(unit.id, child.name, value);
                } else if (spatial_radius && iequals(child.name, "Effective_Radius")) {
                    data::tag_trace::used(child);
                    ability.effective_radius = real(unit.id, child.name, value);
                } else if (iequals(child.name, "Targeting_Max_Attack_Distance")) {
                    data::tag_trace::used(child);
                    ability.targeting_max_attack_distance = real(unit.id, child.name, value);
                } else if (iequals(child.name, "Damage_Percent_When_Activated")) {
                    data::tag_trace::used(child);
                    ability.damage_percent_when_activated = real(unit.id, child.name, value);
                    if (ability.damage_percent_when_activated && ability.damage_percent_when_activated->raw() < 0) {
                        ability.damage_percent_when_activated.reset();
                        report_.note(unit.id, child.name, value, "negative percentage: the value stays unset");
                    }
                } else if (iequals(child.name, "GUI_Activated_Ability_Name")) {
                    data::tag_trace::used(child);
                    ability.gui_activated_ability_name = value;
                } else if (iequals(child.name, "Mod_Multiplier")) {
                    data::tag_trace::used(child);
                    const auto row = tokens(value);
                    const auto factor = row.size() == 2 ? real(unit.id, "Mod_Multiplier", row[1]) : std::nullopt;
                    if (!factor) {
                        report_.missing(unit.id, "Mod_Multiplier", value, "expected modifier, decimal");
                    } else {
                        ability.modifiers.push_back({row[0], *factor});
                        // AB-26: unknown names keep the ability. Recognized inert names
                        // carry an informational note rather than an implementation gap.
                        const auto name = upper(row[0]);
                        if (name == "TARGET_SPEED_MULTIPLIER" || name == "TARGET_TAKE_DAMAGE_MULTIPLIER") {
                            report_.note(unit.id, child.name, value, "original ignores recognized modifier (AB-26)");
                        } else if (name != "WEAPON_DELAY_MULTIPLIER" && name != "SCATTER_RADIUS_MULTIPLIER"
                            && name != "FIRE_RATE_MULTIPLIER" && name != "SHIELD_REGEN_MULTIPLIER"
                            && name != "SHIELD_REGEN_INTERVAL_MULTIPLIER" && name != "ENERGY_REGEN_MULTIPLIER"
                            && name != "ENERGY_REGEN_INTERVAL_MULTIPLIER" && name != "SPEED_MULTIPLIER"
                            && name != "CAUSE_DAMAGE_MULTIPLIER" && name != "TAKE_DAMAGE_MULTIPLIER") {
                            ability.modifiers.pop_back();
                            report_.note(unit.id, child.name, value, "unknown modifier ignored; ability retained (AB-26)");
                        }
                    }
                } else if (iequals(child.name, "Mod_Flag")) {
                    data::tag_trace::used(child);
                    const auto row = tokens(value);
                    const auto flag = row.size() == 2 ? boolean(row[1]) : std::nullopt;
                    if (!flag) {
                        report_.missing(unit.id, child.name, value, "expected modifier, boolean");
                    } else {
                        const auto name = upper(row[0]);
                        if (name == "WEAPONS_ENABLED_FLAG" || name == "CAN_BE_SQUASHED"
                            || name == "ALLOW_TARGET_DIMINISHING_FIREPOWER") {
                            ability.modifier_flags.push_back({row[0], *flag});
                            report_.note(unit.id, child.name, value, "retained flag has no consumer (AB-26)");
                        } else {
                            report_.note(unit.id, child.name, value, "unknown modifier flag ignored; ability retained (AB-26)");
                        }
                    }
                } else if (iequals(child.name, "Supports_Autofire")) {
                    data::tag_trace::used(child);
                    ability.supports_autofire = boolean(value).value_or(false);
                } else if (iequals(child.name, "Active_By_Default")) {
                    data::tag_trace::used(child);
                    // FS-51: only kinds with a creation-time activation consumer read the default; another kind
                    // keeps it unread and says so at load. WSD-13: a space SELF_DESTRUCT starts its countdown.
                    const auto kind = sim::tactical::ability_kind(ability.type);
                    if (kind == sim::tactical::AbilityKind::interdict || kind == sim::tactical::AbilityKind::replenish_wingmen
                        || (kind == sim::tactical::AbilityKind::self_destruct
                            && input_.domain == sim::tactical::BattleDomain::space))
                        ability.active_by_default = boolean(value).value_or(false);
                    else
                        report_.note(unit.id, child.name, value,
                            "Active_By_Default is applied only to INTERDICT, REPLENISH_WINGMEN and space SELF_DESTRUCT; "
                            "ignored on this ability kind (FS-51, #6244)");
                } else if (iequals(child.name, "Must_Be_Bought_On_Black_Market")) {
                    data::tag_trace::used(child);
                    ability.market_purchase_required = boolean(value).value_or(false);
                } else if ((ability.type == "INTERDICT" || ability.type == "MISSILE_SHIELD")
                    && iequals(child.name, "Disable_Movement")) {
                    data::tag_trace::used(child);
                    ability.disable_movement = boolean(value).value_or(false);
                } else if (ability.type == "SELF_DESTRUCT" && iequals(child.name, "Stop_When_Activated")) {
                    data::tag_trace::used(child);
                    ability.stop_when_activated = boolean(value).value_or(true);
                } else if (iequals(child.name, "Projectile_Types_Override")) {
                    data::tag_trace::used(child);
                    ability.projectile_override = value;
                    if (!land) want_projectile(value);
                } else if ((ability.type == "HARMONIC_BOMB" || ability.type == "WEAKEN_ENEMY" || ability.type == "SELF_DESTRUCT"
                    || ability.type == "FOW_REVEAL_PING"
                    || (!land && (ability.type == "TARGETED_INVULNERABILITY" || ability.type == "AREA_EFFECT_HEAL"))) // #10843
                    && iequals(child.name, "Spawned_Object_Type")) {
                    data::tag_trace::used(child);
                    ability.spawned_object = value;
                    // WFP-02 (#10210): the ability creates one object of the named type; whether that is a projectile or a
                    // game object follows the type's own class. A FOW_REVEAL_PING naming a non-projectile class becomes
                    // a real owned object (a mod's deployable pad), loaded like a pad child, not a projectile.
                    // WSD-14: a SELF_DESTRUCT naming a unit creates it too. A particle stays no object here.
                    if (!land && ((ability.type == "FOW_REVEAL_PING" && names_game_object_class(value))
                            || (ability.type == "SELF_DESTRUCT" && names_unit_class(value)))) {
                        ability.spawned_game_object = true;
                        enqueue(value, UnitKind::ship);
                    } else if (!land) want_projectile(value);
                } else if (ability.type == "HARMONIC_BOMB" && iequals(child.name, "Bomb_Countdown_Seconds")) {
                    data::tag_trace::used(child);
                    ability.bomb_countdown_seconds = real(unit.id, child.name, value);
                } else if (ability.type == "WEAKEN_ENEMY" && iequals(child.name, "Target_Position_Z_Offset")) {
                    data::tag_trace::used(child);
                    ability.target_position_z_offset = real(unit.id, child.name, value);
                } else if (iequals(child.name, "Area_Effect_Decal_Distance")) {
                    data::tag_trace::used(child);
                    ability.area_effect_decal_distance = real(unit.id, child.name, value);
                    if (ability.type == "CORRUPT_SYSTEMS") ability.effective_radius = ability.area_effect_decal_distance;
                } else if (iequals(child.name, "Targeting_Fire_Inaccuracy_Fixed_Radius_Override")) {
                    data::tag_trace::used(child);
                    ability.fixed_inaccuracy = real(unit.id, child.name, value);
                } else if (iequals(child.name, "Target_Position_Z_Offset")) {
                    data::tag_trace::used(child);
                    ability.target_z_offset = real(unit.id, child.name, value);
                } else if (ability.type == "REPLENISH_WINGMEN" && iequals(child.name, "Particle_Effect")) {
                    data::tag_trace::used(child);
                    ability.replenish_particle = value;
                } else if (ability.type == "CONCENTRATE_FIRE" && iequals(child.name, "Particle_Effect")) {
                    data::tag_trace::used(child);
                    ability.concentrate_particle = value;
                } else if (ability.type == "LURE" && iequals(child.name, "Target_Types")) {
                    // WLU-04: exact type names, in authored order (the service looks each one up).
                    data::tag_trace::used(child);
                    for (auto& name : tokens(value)) ability.target_types.push_back(std::move(name));
                } else if (ability.type == "LURE" && iequals(child.name, "Pulse_Frequency_Secs")) {
                    data::tag_trace::used(child);
                    ability.pulse_frequency_seconds = real(unit.id, child.name, value);
                } else if (ability.type == "LURE" && iequals(child.name, "Max_Number_Of_Pulses")) {
                    data::tag_trace::used(child);
                    if (const auto count = read_integer(child.raw_text, report_, unit.id, child.name)) {
                        if (*count < 0) report_.note(unit.id, child.name, value,
                            "PR-C4: signed pulse count retained in the unsigned table field");
                        ability.max_pulses = static_cast<std::uint32_t>(*count);
                    }
                } else if (ability.type == "LURE" && iequals(child.name, "Is_Pulsing")) {
                    // WLU-03: read for the registry; the lure service pulses whatever it says.
                    data::tag_trace::used(child);
                    ability.is_pulsing = boolean(value);
                } else if (ability.type == "LURE" && iequals(child.name, "Particle_Effect")) {
                    data::tag_trace::used(child);
                    ability.lure_particle = value;
                }
            }
            if (ability.type.empty()) report_.missing(unit.id, "Unit_Ability", {}, "ability has no Type");
            if (!land && iequals(ability.type, "BARRAGE")) enqueue("Dummy_Barrage_Target", UnitKind::ship);
            unit.abilities.push_back(std::move(ability));
        }
    }
    unit.ability_team_dispatch = has_behavior(object, "TEAM");
    if (!land && std::any_of(unit.abilities.begin(), unit.abilities.end(), [](const Ability& ability) {
            return ability.type == "REPLENISH_WINGMEN";
        })) {
        // WHE-70: a TEAM's declaration supplies its display button, not a local refill.
        // Only the member executing the ability reads its own Create_Team_Type.
        unit.replenish_via_members = has_behavior(object, "TEAM");
        if (unit.replenish_via_members) {
            report_.note(unit.id, "Unit_Ability", "REPLENISH_WINGMEN",
                "TEAM dispatches replenishment to members owning the ability; no local team binding (WHE-70)");
            return;
        }
        unit.replenish_team = trim(object.text("Create_Team_Type"));
        if (unit.replenish_team.empty()) report_.missing(unit.id, "Create_Team_Type", {}, "wingman replenishment requires an authored team");
        else enqueue(unit.replenish_team, UnitKind::squadron);
    }
}

void Loader::load_bounty_ability(UnitType& unit, const AbilityFields& child_text) {
    const auto& node = child_text.node;
    // Campaign sources, and the held land skirmish research (the Underworld palace card).
    if ((input_.campaign_scene || (input_.domain == sim::tactical::BattleDomain::land && iequals(unit.xml_type, "UpgradeObject")))
        && iequals(node.name, "Bounty_On_Faction_Ability")) {
        Production::Bounty bounty;
        bounty.percentage = std::max(Fixed{}, real(unit.id, "Bounty_Percentage_Amount", child_text("Bounty_Percentage_Amount")).value_or(Fixed{}));
        if (const auto category = read_integer(child_text("Stacking_Category"), report_, unit.id, "Stacking_Category"))
            bounty.category = *category;
        bounty.factions = tokens(child_text("Target_Faction_Names"));
        bounty.all_allies = boolean(child_text("Apply_To_All_Allies")).value_or(false);
        unit.production.bounties.push_back(std::move(bounty));
    }
}

void Loader::load_cluster_bomb_ability(UnitType& unit, const std::string& name, const AbilityFields& child_text) {
    const auto& node = child_text.node;
    if (iequals(node.name, "Cluster_Bomb_Ability")) {
        ClusterBomb cluster;
        cluster.name = name;
        cluster.style = sim::tactical::special_activation_style(child_text("Activation_Style"));
        cluster.bomb_type = child_text("Bomb_Type");
        // Number_Of_Bombs is a signed integer tag: the C integer parse (LSA-P1), `2.5` reads 2.
        const auto count = read_integer(child_text("Number_Of_Bombs"), report_, unit.id, "Number_Of_Bombs");
        const auto seconds = real(unit.id, "Detonation_Time_In_Secs", child_text("Detonation_Time_In_Secs"));
        // WCB-03: invalid nonpositive inputs fall back to one bomb / one second.
        if (count && *count > 0 && *count <= 65536) cluster.count = static_cast<std::uint32_t>(*count);
        else report_.missing(unit.id, "Number_Of_Bombs", {}, "expected a positive bounded count; using one");
        if (seconds && seconds->raw() > 0) cluster.detonation_seconds = *seconds;
        else report_.missing(unit.id, "Detonation_Time_In_Secs", {}, "expected positive seconds; using one");
        if (cluster.bomb_type.empty()) report_.missing(unit.id, "Bomb_Type", {}, "cluster bombs need a projectile type");
        else want_projectile(cluster.bomb_type);
        unit.cluster_bomb = std::move(cluster);
    }
}

void Loader::load_buzz_droids_ability(UnitType& unit, const std::string& name, const AbilityFields& child_text) {
    const auto& node = child_text.node;
    if (iequals(node.name, "Buzz_Droids_Ability")) {
        // WAB-70/71: the nested data Apply copies onto the droid object it creates.
        BuzzDroids buzz;
        buzz.market_purchase_required = boolean(child_text("Must_Be_Bought_On_Black_Market")).value_or(false);
        buzz.name = name;
        const auto read = [&](const std::string_view tag) -> std::optional<Fixed> {
            const auto value = child_text(tag);
            return real(unit.id, tag, value);
        };
        buzz.min_range = read("Activation_Min_Range");
        buzz.max_range = read("Activation_Max_Range");
        buzz.chase_radius = read("Chase_Radius");
        buzz.damage_radius = read("Damage_Radius");
        buzz.enemy_damage_per_second = read("Enemy_Damage_Per_Second");
        buzz.own_damage_per_second = read("Own_Damage_Per_Second");
        buzz.activation_seconds = read("Activation_Time_In_Seconds");
        buzz.object_type = child_text("Object_Type");
        buzz.activate_sfx = child_text("Activate_SFX");
        if (buzz.object_type.empty()) report_.missing(unit.id, "Object_Type", {}, "buzz droids need an object type");
        else enqueue(buzz.object_type, UnitKind::ship);
        unit.buzz_droids = std::move(buzz);
    }
}

bool Loader::load_special_ability(UnitType& unit, const std::string& name, const AbilityFields& child_text) {
    const auto& node = child_text.node;
    const auto special_kind = sim::tactical::special_ability_kind(node.name);
    // WSH-10: retain automatic healers for this domain; multiplayer admission is a session decision.
    if (special_kind == sim::tactical::SpecialAbilityKind::force_healing
        && !sim::tactical::automatic_ability_style(
            sim::tactical::special_activation_style(child_text("Activation_Style")), input_.domain, true)) return false;
    if (special_kind != sim::tactical::SpecialAbilityKind::none) {
        sim::tactical::SpecialAbilityProfile special;
        special.name = name;
        special.market_purchase_required = boolean(child_text("Must_Be_Bought_On_Black_Market")).value_or(false);
        special.kind = special_kind;
        if (special_kind == sim::tactical::SpecialAbilityKind::enable_radar) {
            const auto allies = child_text("Affects_All_Allies");
            if (!allies.empty()) {
                const auto parsed = boolean(allies);
                if (!parsed) report_.missing(unit.id, "Affects_All_Allies", allies, "not a boolean");
                else special.affects_all_allies = *parsed;
            }
        }
        const auto style = child_text("Activation_Style");
        // AB-70: the ion constructor defaults to the attack trigger, overriding the base's unspecified style.
        special.style = style.empty() && special_kind == sim::tactical::SpecialAbilityKind::ion_cannon_shot
            ? sim::tactical::SpecialActivationStyle::special_attack : sim::tactical::special_activation_style(style);
        special.service_interval = sim::tactical::special_service_interval(special_kind);
        if (special_kind == sim::tactical::SpecialAbilityKind::sensor_jamming) {
            special.initially_enabled = true; // WRB-05: absent Initially_Enabled is taken as on; unverified.
            const auto duration = child_text("Duration_In_Secs");
            if (!duration.empty()) {
                const auto parsed = real(unit.id, "Duration_In_Secs", duration);
                if (parsed && parsed->raw() < 0) report_.note(unit.id, "Duration_In_Secs", duration, "negative duration: the jamming window stays unset");
                else if (parsed) {
                    const auto raw = static_cast<std::uint64_t>(parsed->raw());
                    constexpr auto scale = static_cast<std::uint64_t>(Fixed::scale);
                    const auto count = (raw / scale) * sim::tactical::logical_frames_per_second
                        + (raw % scale) * sim::tactical::logical_frames_per_second / scale;
                    // LSL-P1: a duration beyond the frame field (a saturated authored value) is held at the limit, so the
                    // jammer still activates for an effectively permanent window.
                    if (count > std::numeric_limits<std::uint32_t>::max()) {
                        report_.note(unit.id, "Duration_In_Secs", duration, "longer than the supported frame count: held at the limit");
                        special.jamming_duration_frames = std::numeric_limits<std::uint32_t>::max();
                    } else special.jamming_duration_frames = static_cast<std::uint32_t>(count);
                }
            }
        }
        const auto enabled = child_text("Initially_Enabled");
        if (!enabled.empty()) {
            special.initially_enabled = boolean(enabled);
            if (!special.initially_enabled) report_.missing(unit.id, "Initially_Enabled", enabled, "not a boolean");
        }
        const auto despawn = child_text("Causes_Despawn");
        if (!despawn.empty()) {
            const auto parsed = boolean(despawn);
            if (!parsed) report_.missing(unit.id, "Causes_Despawn", despawn, "not a boolean");
            else special.causes_despawn = *parsed;
        }
        const auto exact_types = [&](const std::string_view tag) {
            std::vector<sim::tactical::TypeId> ids;
            for (const auto& id : tokens(child_text(tag))) ids.push_back(assets::object_type_crc(id));
            std::sort(ids.begin(), ids.end());
            ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
            return ids;
        };
        special.filter.applicable_types = exact_types("Applicable_Unit_Types");
        special.filter.excluded_types = exact_types("Excluded_Unit_Types");
        special.filter.applicable_categories = enum_bits(tables_.categories, mask(child_text("Applicable_Unit_Categories")),
            unit.id, "Applicable_Unit_Categories", report_);
        special.filter.excluded_categories = enum_bits(tables_.categories, mask(child_text("Excluded_Unit_Categories")),
            unit.id, "Excluded_Unit_Categories", report_);
        load_special_healing(unit, special, child_text);
        if (special_kind == sim::tactical::SpecialAbilityKind::force_healing) {
            UnitType::HealingBlob blob;
            blob.material = child_text("Heal_Range_Blob_Material");
            blob.range = special.heal_range;
            blob.style = special.style;
            const auto values = tokens(child_text("Blob_Color"));
            if (!values.empty()) {
                if (values.size() != blob.colour.size()) {
                    report_.missing(unit.id, "Blob_Color", child_text("Blob_Color"), "expected four channels");
                    blob.material.clear();
                } else {
                    for (std::size_t i = 0; i < values.size(); ++i) {
                        const auto value = real(unit.id, "Blob_Color", values[i]);
                        if (!value || value->raw() < 0 || value->raw() > 255 * Fixed::scale) {
                            report_.missing(unit.id, "Blob_Color", child_text("Blob_Color"), "invalid channel");
                            blob.material.clear();
                            break;
                        }
                        blob.colour[i] = static_cast<std::uint8_t>(value->raw() / Fixed::scale);
                    }
                }
            }
            unit.healing_blobs.push_back(std::move(blob));
        }
        load_special_beam(unit, special, child_text);
        load_special_blast(unit, special, child_text);
        load_special_stealth(unit, special, child_text);
        load_special_leech(unit, special, child_text);
        load_special_super_laser(unit, special, child_text);
        load_special_corrupt(unit, special, child_text);
        load_special_laser_defense(unit, special, child_text);
        load_special_redirect(unit, special, child_text);
        // WRB-01, WABS-01: no object class is tested (debug build), so every space object with its own body takes the handler,
        // whatever its element (a GenericHeroUnit ship, a mod's station or transport). A carried hero has no body and
        // is never hit. Land content still takes SpaceUnit and UniqueUnit only.
        if (!sim::tactical::takes_blaster_damage(special_kind) || iequals(unit.xml_type, "SpaceUnit")
            || iequals(unit.xml_type, "UniqueUnit")
            || (input_.domain == sim::tactical::BattleDomain::space && !unit.model.empty()))
            unit.special_abilities.push_back(std::move(special));
    }
    return true;
}

// The ordinary accessor takes the first match. A paid effect must also
// reject contradictory duplicates and nested or unimplemented conditions.
bool AbilityFields::only_unique_fields(std::initializer_list<std::string_view> names) const {
    return std::all_of(node.children.begin(), node.children.end(), [&](const auto& field) {
        return field.children.empty()
            && std::any_of(names.begin(), names.end(), [&](auto name) { return iequals(name, field.name); })
            && std::count_if(node.children.begin(), node.children.end(),
                [&](const auto& other) { return iequals(field.name, other.name); }) == 1;
    });
}

// GroundVehicle passives use the separate land body reader below.
// WRB-01..06. Take_Damage runs at impact on the physical vehicle.
void Loader::load_land_reflectors(Object& object, UnitType& unit) {
    for (const auto* abilities : object.ability_lists("Abilities")) for (const auto& node : abilities->children) {
        if (!iequals(node.name, "Redirect_Blaster_Ability")) continue;
        const AbilityFields read{node};
        if (!read.only_unique_fields({"Activation_Style", "Initially_Enabled", "Redirect_Chance", "Block_Chance",
                "Turn_To_Face_Unblockable_Shots", "Applicable_Unit_Categories", "Applicable_Unit_Types",
                "Reaction_Arc_In_Degrees", "Max_Projectile_Redirection_Angle_In_Degrees", "SFXEvent_Activate"})) continue;
        if (!iequals(read("Activation_Style"), "Take_Damage") || boolean(read("Initially_Enabled")) != false
            || number(read("Redirect_Chance")) != Fixed{} || boolean(read("Turn_To_Face_Unblockable_Shots")) != false
            || !read("Applicable_Unit_Types").empty()) continue;
        sim::tactical::SpecialAbilityProfile handler;
        for (const auto& attribute : node.attributes) if (iequals(attribute.name, "Name")) {
            data::tag_trace::used_attribute(node, attribute.name);
            handler.name = trim(attribute.value);
        }
        if (handler.name.empty()) continue;
        handler.kind = sim::tactical::SpecialAbilityKind::redirect_blaster;
        handler.initially_enabled = false;
        const auto categories = mask(read("Applicable_Unit_Categories"));
        handler.filter.applicable_categories = enum_bits(tables_.categories, categories, unit.id, "Applicable_Unit_Categories", report_);
        if (std::any_of(categories.begin(), categories.end(),
                [&](const auto& name) { return !enum_value(tables_.categories, name); })) continue;
        const auto angle = number(read("Max_Projectile_Redirection_Angle_In_Degrees"));
        load_special_redirect(unit, handler, read);
        if (handler.filter.applicable_categories && handler.block_chance > Fixed{} && handler.reaction_arc > Fixed{}
            && angle == handler.max_redirect_angle)
            unit.special_abilities.push_back(std::move(handler));
    }
}

void Loader::load_land_income_abilities(Object& object, UnitType& unit) {
    for (const auto* abilities : object.ability_lists("Abilities")) {
        for (const auto& node : abilities->children) {
            if (!iequals(node.name, "Income_Stream_Ability") && !iequals(node.name, "Income_Stream_Mod_Ability")) continue;
            std::string name;
            for (const auto& attribute : node.attributes) {
                if (iequals(attribute.name, "Name")) {
                    data::tag_trace::used_attribute(node, attribute.name);
                    name = attribute.value;
                }
            }
            load_bonus_abilities(object, unit, name, AbilityFields{node});
        }
    }
}

// WLAB-71 (#3239): the one nested handler of a land object that G2 decodes on its own (the rest of the nested decode is
// G3's, WLAB-11). Weapon_Index is the projectile index the weapon is held at; Initially_Enabled defaults to Yes (the stock
// value; the unauthored default was not read, a reading); only an automatic style is serviced (the walk gives Ground_Automatic).
// A value that cannot be a row is reported and the type keeps none. A second block of the kind is reported and ignored.
void Loader::load_land_weapon_swap(Object& object, UnitType& unit) {
    for (const auto* abilities : object.ability_lists("Abilities")) {
        for (const auto& node : abilities->children) {
            if (!iequals(node.name, "Permanent_Weapon_Swap_Ability")) continue;
            const AbilityFields child_text{node};
            UnitType::PermanentWeaponSwap swap;
            for (const auto& attribute : node.attributes) {
                if (iequals(attribute.name, "Name")) {
                    data::tag_trace::used_attribute(node, attribute.name);
                    swap.name = attribute.value;
                }
            }
            if (unit.permanent_weapon_swap) {
                report_.note(unit.id, node.name, swap.name, "a second Permanent_Weapon_Swap_Ability is ignored (WLAB-71)");
                continue;
            }
            const auto index_text = child_text("Weapon_Index");
            // Weapon_Index is a signed integer tag: the C integer parse (LSA-P1), so `1.5` reads 1.
            const auto index = read_integer(index_text, report_, unit.id, "Weapon_Index");
            if (!index || *index < 0 || *index > 1) {
                report_.missing(unit.id, "Weapon_Index", index_text, "expected the projectile index 0 or 1 (WLAB-71); the type has no permanent swap");
                continue;
            }
            swap.weapon_index = static_cast<std::uint32_t>(*index);
            swap.initially_enabled = boolean(child_text("Initially_Enabled")).value_or(true);
            swap.automatic = sim::tactical::automatic_ability_style(
                sim::tactical::special_activation_style(child_text("Activation_Style")), input_.domain, true);
            unit.permanent_weapon_swap = std::move(swap);
        }
    }
}

// WSL-38: the squadrons a held upgrade adds to its owner's free garrison. Apply_To_All_Allies defaults to No. The
// listed types join the closure, so the station can launch them.
void Loader::load_garrison_upgrade(UnitType& unit, const AbilityFields& child_text) {
    if (!sim::tactical::automatic_ability_style(
            sim::tactical::special_activation_style(child_text("Activation_Style")), input_.domain, true)) return;
    Production::GarrisonUpgrade garrison;
    const auto allies = child_text("Apply_To_All_Allies");
    if (!allies.empty()) {
        const auto parsed = boolean(allies);
        if (!parsed) report_.missing(unit.id, "Apply_To_All_Allies", allies, "not a boolean");
        else garrison.all_allies = *parsed;
    }
    for (const auto& name : tokens(child_text("Additional_Garrison_Units"))) {
        const auto* definition = input_.catalog->find(name, data::Category::game_object);
        if (definition == nullptr) {
            report_.missing(unit.id, "Additional_Garrison_Units", name, "no such game object; it is not added");
            continue;
        }
        garrison.units.push_back(definition->id);
        production_ids_.push_back(definition->id);
    }
    if (!garrison.units.empty()) unit.production.garrison_upgrades.push_back(std::move(garrison));
}

void Loader::load_nested_abilities(Object& object, UnitType& unit) {
    for (const auto* abilities : object.ability_lists("Abilities")) {
        for (const auto& node : abilities->children) {
            std::string name;
            for (const auto& attribute : node.attributes) {
                if (iequals(attribute.name, "Name")) {
                    data::tag_trace::used_attribute(node, attribute.name);
                    name = attribute.value;
                }
            }
            unit.inactive_abilities.push_back(node.name + (name.empty() ? "" : " " + name));
            // #530: a skirmish station's income stream and its bonus (PU-02 to PU-04).
            const AbilityFields child_text{node};
            // WPR-78: retain authored mode metadata for the whole-upgrade menu decision.
            // Decoding remains unchanged, including handlers alongside unknown effects.
            if (input_.domain == sim::tactical::BattleDomain::space
                && (iequals(unit.xml_type, "UpgradeObject") || has_behavior(object, "DUMMY_UPGRADE"))
                && iequals(child_text("Activation_Style"), "Ground_Automatic")) {
                ++unit.ground_only_abilities;
            }
            if (input_.domain == sim::tactical::BattleDomain::space
                && iequals(node.name, "Garrison_Upgrade_Ability")) load_garrison_upgrade(unit, child_text);
            load_bounty_ability(unit, child_text);
            load_cluster_bomb_ability(unit, name, child_text);
            load_buzz_droids_ability(unit, name, child_text);
            if (!load_special_ability(unit, name, child_text)) continue;
            load_bonus_abilities(object, unit, name, child_text);
        }
    }
    for (const auto& ability : unit.abilities) {
        if (ability.type != "SENSOR_JAMMING") continue;
        const auto& name = ability.gui_activated_ability_name;
        const auto handler = std::find_if(unit.special_abilities.begin(), unit.special_abilities.end(),
            [&](const auto& special) { return special.kind == sim::tactical::SpecialAbilityKind::sensor_jamming
                && special.name == name; });
        if (name.empty() || handler == unit.special_abilities.end())
            report_.missing(unit.id, "GUI_Activated_Ability_Name", name,
                "no nested Sensor_Jamming_Ability carries this name: the ability stays lit and jams nothing (WJM-05)");
    }
}

} // namespace eawr::units::unit_tables_detail
