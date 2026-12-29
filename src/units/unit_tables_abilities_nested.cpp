#include "unit_tables_decode.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <utility>

namespace eawr::units::unit_tables_detail {

void AbilityFields::record_source(UnitType& unit, std::string_view tag, std::size_t slot) const {
    // AbilityFields reads the first matching child, unlike a top-level scalar.
    for (const auto& child : node.children) {
        if (!iequals(child.name, tag)) continue;
        unit.economy_sources.push_back({tag, authored_source(child.source), slot});
        return;
    }
}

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

void Loader::bind_land_payload(Object& object, UnitType& unit, Ability& ability, const AbilityFields& row) {
    const auto& kind = ability.type;
    const bool attack = iequals(row.node.name, "Spawn_Ability");
    const bool deploy = kind == "DEPLOY_TROOPERS";
    const bool drop = kind == "UNTARGETED_STICKY_BOMB";
    const bool self = kind == "SELF_DESTRUCT";
    const bool mine = kind == "PROXIMITY_MINES";
    const bool remote = kind == "PLACE_REMOTE_BOMB";
    const bool grenade = kind == "STICKY_BOMB";
    const bool summon = kind == "SUMMON";
    const bool spray = kind == "RADIOACTIVE_CONTAMINATE";
    if (!(attack || deploy || drop || self || mine || remote || grenade || summon || spray) || !input_.catalog) return;

    sim::tactical::LandPayloadProfile payload;
    const auto number = [&](const AbilityFields& fields, std::string_view tag) {
        const auto text = fields(tag);
        return text.empty() ? Fixed{} : real(unit.id, tag, text).value_or(Fixed{});
    };
    const auto positive = [](Fixed value) {
        return static_cast<std::uint32_t>(std::clamp<std::int64_t>(value.raw() / Fixed::scale, 0,
            std::numeric_limits<std::uint32_t>::max()));
    };
    const auto ticks = [](Fixed seconds, std::int64_t rounding = 0) {
        constexpr auto rate = sim::tactical::logical_frames_per_second;
        return static_cast<std::uint32_t>((std::clamp<std::int64_t>(seconds.raw(), 0,
            Fixed::scale * sim::tactical::max_ability_frames / rate) * rate + rounding) / Fixed::scale);
    };
    std::string name;
    std::optional<Vec3> thrown_from;
    if (attack) {
        name = row("Object_Type");
        payload.min_range = number(row, "Activation_Min_Range");
        payload.max_range = number(row, "Activation_Max_Range");
        payload.trigger_radius = number(row, "Self_Destruct_Radius");
        payload.delay = ticks(number(row, "Creation_Delay_In_Seconds"));
        payload.interval = ticks(number(row, "Recharge_Time_In_Seconds"));
        if (!payload.interval || payload.trigger_radius.raw() <= 0) return;
    } else if (deploy || drop || self) {
        name = row("Spawned_Object_Type");
        // WLAB-26: the countdown rounds to the nearest frame.
        if (drop) payload.fuse = ticks(number(row, "Bomb_Countdown_Seconds"), Fixed::scale / 2);
        if (deploy) {
            payload.count = positive(number(row, "Max_Num_Spawned_Objects"));
            ability.drop_attachments = tokens(row("Owner_Attachment_Bone"));
        }
    } else {
        const auto tag = mine ? "Proximity_Mines_Ability" : remote ? "Remote_Bomb_Ability"
            : grenade ? "Grenade_Attack_Ability" : summon ? "Summon_Ability" : "Radioactive_Contaminate_Ability";
        for (const auto* list : object.ability_lists("Abilities")) for (const auto& node : list->children) {
            if (!iequals(node.name, tag) || ability.gui_activated_ability_name.empty()) continue;
            if (std::none_of(node.attributes.begin(), node.attributes.end(), [&](const auto& attr) {
                return iequals(attr.name, "Name") && iequals(trim(attr.value), ability.gui_activated_ability_name);
            })) continue;
            const AbilityFields fields{node};
            name = fields(mine ? "Mine_Type" : remote ? "Bomb_Type" : grenade ? "Grenade_Type"
                : summon ? "Object_Type" : "Contamination_Object_Name");
            payload.min_range = number(fields, "Activation_Min_Range");
            payload.max_range = number(fields, "Activation_Max_Range");
            if (mine) {
                payload.trigger_radius = number(fields, "Trigger_Radius");
                payload.count = positive(number(fields, "Number_Of_Mines"));
                ability.mine_activate_sfx = fields("Activate_SFX");
                payload.delay = ticks(number(fields, "Activation_Time_In_Seconds"));
            } else if (grenade || remote) {
                payload.delay = positive(number(fields, grenade ? "Grenade_Spawn_Frame" : "Spawn_Frame"));
                thrown_from = land_throw_point(unit, object, fields(grenade ? "Grenade_Spawn_Bone" : "Spawn_Bone"),
                    lower(fields(grenade ? "Grenade_Toss_Anim" : "Toss_Anim")), payload.delay);
                if (grenade) {
                    payload.fuse = ticks(number(fields, "Grenade_Explode_Timer_In_Secs"));
                    payload.categories = enum_bits(tables_.categories, mask(fields("Applicable_Unit_Categories")),
                        unit.id, "Applicable_Unit_Categories", report_);
                }
            } else if (summon) payload.delay = std::max(1U, ticks(number(fields, "Creation_Delay_In_Seconds")));
        }
    }
    if (name.empty() || !payload.count || (mine && payload.trigger_radius.raw() <= 0)) return;
    Report probe;
    auto source = resolve(*input_.catalog, name, data::Category::game_object, unit.id, "Spawned_Object_Type", probe);
    if (!source) return;
    payload.object = assets::object_type_crc(name);
    if (deploy || summon || attack) {
        enqueue(name, UnitKind::ship);
        if (!lower(source->effective->type_name).ends_with("company") && !land_release_roots_.contains(lower(name)))
            load_land_company(*source, true);
    }
    if (mine) {
        // WLAB-70: a mine is a body of its own, and its death makes the blast. A type without the behaviour places nothing.
        if (payload.count > sim::tactical::max_units_per_command || !land_behavior(*source, "PROXIMITY_MINE")) return;
        payload.scatter = number(row, "Area_Effect_Decal_Distance");
        // WLAB-70: the order aims at this marker object, whose own size widens the range. A model without a collidable mesh
        // has a box of one unit either side (AV-05), which Scale_Factor makes large. The single-axis form: a missing custom
        // extent takes the box's other axis.
        if (auto marker = resolve(*input_.catalog, "Dummy_Barrage_Target", data::Category::game_object, unit.id, "Type", probe)) {
            auto model_name = trim(marker->text("Land_Model_Name"));
            if (model_name.empty()) model_name = trim(marker->text("Model_Name"));
            const auto* model = model_name.empty() ? nullptr : frames(model_path(model_name), marker->effective->object_id);
            const auto box = model ? collision_half_extents(*model->model, model->frames) : std::nullopt;
            const auto scale = marker->fixed("Scale_Factor", report_, false).value_or(Fixed::from_raw(Fixed::scale));
            const auto half = [&](const std::string_view tag, const Fixed other_axis) {
                const auto custom = marker->fixed(tag, report_, false);
                Fixed size;
                return sim::math::try_multiply(custom && custom->raw() > 0 ? *custom : other_axis, scale, size) ? size : Fixed{};
            };
            payload.mark_front = half("Custom_Hard_XExtent", box ? box->second : Fixed{});
            payload.mark_side = half("Custom_Hard_YExtent", box ? box->first : Fixed{});
        }
        enqueue(name, UnitKind::ship);
        ability.land_payload = payload;
        return;
    }
    if (spray) {
        // WLAB-64: the sprayer's animation and the released object's lifetime are independent.
        for (const auto* list : source->ability_lists("Unit_Abilities_Data")) for (const auto& node : list->children) {
            if (!iequals(node.name, "Unit_Ability")) continue;
            const AbilityFields fields{node};
            if (!iequals(fields("Type"), "SELF_DESTRUCT")) continue;
            const auto duration = number(fields, "Expiration_Seconds");
            if (duration.raw() > 0) payload.fuse = std::max(1U, ticks(duration));
        }
        for (const auto* list : source->ability_lists("Abilities")) for (const auto& node : list->children) {
            if (!iequals(node.name, "Force_Healing_Ability")) continue;
            const AbilityFields fields{node};
            const auto heal = number(fields, "Heal_Amount");
            if (heal.raw() >= 0 || !sim::math::try_subtract(Fixed{}, heal, payload.damage)) continue;
            payload.categories = enum_bits(tables_.categories, mask(fields("Applicable_Unit_Categories")),
                unit.id, "Applicable_Unit_Categories", report_);
            payload.radius = number(fields, "Heal_Range");
            payload.interval = ticks(number(fields, "Heal_Interval_In_Secs"));
        }
        if (!payload.interval || !payload.fuse) return;
    } else if (!deploy && !summon) {
        const auto blast = attack ? row("Explosion_Type") : source->text("Death_Explosions");
        if ((attack || remote) && !blast.empty())
            source = resolve(*input_.catalog, blast, data::Category::game_object, unit.id, "Death_Explosions", probe);
        if (!source) return;
        payload.radius = source->fixed("Projectile_Blast_Area_Range", report_, false).value_or(Fixed{});
        payload.damage = source->fixed("Projectile_Blast_Area_Damage", report_, false).value_or(Fixed{});
    }
    if (!deploy && !summon && (payload.damage.raw() <= 0 || payload.radius.raw() <= 0)) return;
    if (attack) { unit.spawn_attack = payload; return; }
    ability.land_payload = payload;
    if (grenade || remote) {
        // WLAB-40/41: the bomb is a projectile the unit throws.
        ability.spawned_object = name;
        ability.throw_point = thrown_from;
        want_projectile(name);
    } else if (drop && iequals(source->effective->type_name, "Projectile")) {
        // WLAB-25: the unit leaves the object itself where it stands.
        ability.spawned_object = name;
        want_projectile(name);
    }
}

void Loader::load_unit_abilities(Object& object, UnitType& unit) {
    // WLAB-01: land rows request only the projectile overrides consumed by their combat service.
    const bool land = input_.domain == sim::tactical::BattleDomain::land;
    if (land) for (const auto* list : object.ability_lists("Abilities")) for (const auto& node : list->children) {
        const bool force = iequals(node.name, "Force_Cloak_Ability");
        if (!force && !iequals(node.name, "Stealth_Ability")) continue;
        const AbilityFields read{node};
        sim::tactical::SpecialAbilityProfile handler;
        for (const auto& attribute : node.attributes) if (iequals(attribute.name, "Name")) {
            data::tag_trace::used_attribute(node, attribute.name);
            handler.name = trim(attribute.value);
        }
        handler.kind = sim::tactical::SpecialAbilityKind::stealth;
        handler.style = sim::tactical::special_activation_style(read("Activation_Style"));
        if (handler.name.empty() || handler.style != sim::tactical::SpecialActivationStyle::user_input) continue;
        handler.market_purchase_required = boolean(read("Must_Be_Bought_On_Black_Market")).value_or(false);
        handler.initially_enabled = boolean(read("Initially_Enabled"));
        handler.service_interval = sim::tactical::special_service_interval(handler.kind);
        load_special_stealth(unit, handler, read);
        unit.special_abilities.push_back(std::move(handler));
    }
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
                } else if (iequals(child.name, "Armor_Type")) {
                    data::tag_trace::used(child);
                    ability.armor_type = value;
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
                            if (!land || name != "CAN_BE_SQUASHED")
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
                    if (!land || ability.type == "MAXIMUM_FIREPOWER" || ability.type == "BARRAGE") want_projectile(value);
                } else if ((ability.type == "HARMONIC_BOMB" || ability.type == "WEAKEN_ENEMY" || ability.type == "SELF_DESTRUCT"
                    || (land && ability.type == "AREA_EFFECT_CONVERT")
                    || ability.type == "FOW_REVEAL_PING" || (land && ability.type == "AREA_EFFECT_STUN")
                    || ability.type == "TARGETED_INVULNERABILITY" || (!land && ability.type == "AREA_EFFECT_HEAL")) // WLAB-25, #10843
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
                    } else if (!land || ability.type == "FOW_REVEAL_PING"
                        || ability.type == "TARGETED_INVULNERABILITY") want_projectile(value);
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
            if (land) bind_land_payload(object, unit, ability, AbilityFields{node});
            if (ability.type.empty()) report_.missing(unit.id, "Unit_Ability", {}, "ability has no Type");
            if (land && ability.type == "SHIELD_FLARE" && !ability.gui_activated_ability_name.empty()) {
                for (const auto* list : object.ability_lists("Abilities")) for (const auto& nested : list->children) {
                    if (!iequals(nested.name, "Shield_Flare_Ability")) continue;
                    const AbilityFields read{nested};
                    const auto name = std::find_if(nested.attributes.begin(), nested.attributes.end(), [&](const auto& key) {
                        return iequals(key.name, "Name") && iequals(trim(key.value), ability.gui_activated_ability_name);
                    });
                    if (name == nested.attributes.end() || !iequals(read("Activation_Style"), "User_Input")
                        || boolean(read("Initially_Enabled")) == false || boolean(read("Must_Be_Bought_On_Black_Market")) == true)
                        continue;
                    data::tag_trace::used(nested);
                    data::tag_trace::used_attribute(nested, name->name);
                    const auto radius = real(unit.id, "Damage_Radius", read("Damage_Radius"));
                    const auto damage = real(unit.id, "Max_Damage_Per_Victim", read("Max_Damage_Per_Victim"));
                    const auto charge = real(unit.id, "Charge_Up_Seconds", read("Charge_Up_Seconds"));
                    if (radius && damage && charge)
                        ability.shield_flare = sim::tactical::ShieldFlareProfile{*radius, *damage, *charge};
                }
            }
            if (!land && iequals(ability.type, "BARRAGE")) enqueue("Dummy_Barrage_Target", UnitKind::ship);
            if (land && iequals(ability.type, "BARRAGE")) {
                // WLAB-35: the guns aim above the mark by its type's Ranged_Target_Z_Adjust, 6 when it authors none. The
                // land mark is no loaded unit, so its height joins the ability's own offset here.
                std::optional<Fixed> height;
                if (input_.catalog != nullptr) {
                    Report discard;
                    if (auto mark = resolve(*input_.catalog, "Dummy_Barrage_Target", data::Category::game_object, unit.id,
                            "Unit_Ability", discard)) height = mark->fixed("Ranged_Target_Z_Adjust", report_, false);
                }
                const auto aim = sim::math::add(ability.target_z_offset.value_or(Fixed{}),
                    height.value_or(Fixed::from_raw(6 * Fixed::scale)));
                if (aim) ability.target_z_offset = aim.value();
            }
            unit.abilities.push_back(std::move(ability));
        }
    }
    if (land) for (const auto* list : object.ability_lists("Abilities")) for (const auto& node : list->children) {
        if (!iequals(node.name, "Spawn_Ability")) continue;
        const AbilityFields fields{node};
        if (!iequals(fields("Activation_Style"), "Special_Attack")) continue;
        Ability scratch;
        bind_land_payload(object, unit, scratch, fields);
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
        child_text.record_source(unit, "Bounty_Percentage_Amount", unit.production.bounties.size());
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
        // WAB-70 (debug build, Validate_Data): each of these five resets to 0 when negative, and a damage radius larger than the
        // chase radius trades places with it. A radius the data leaves out is not compared.
        for (const auto& [tag, value] : {std::pair{"Activation_Min_Range", &buzz.min_range}, std::pair{"Activation_Max_Range", &buzz.max_range},
                 std::pair{"Activation_Time_In_Seconds", &buzz.activation_seconds}, std::pair{"Chase_Radius", &buzz.chase_radius},
                 std::pair{"Damage_Radius", &buzz.damage_radius}}) {
            if (!*value || (*value)->raw() >= 0) continue;
            report_.note(unit.id, tag, child_text(tag), "a negative buzz-droid value reads 0, as FoC resets it (WAB-70)");
            *value = Fixed{};
        }
        if (buzz.chase_radius && buzz.damage_radius && *buzz.damage_radius > *buzz.chase_radius) {
            report_.note(unit.id, "Damage_Radius", child_text("Damage_Radius"),
                "a damage radius above the chase radius trades places with it, as in FoC (WAB-70)");
            std::swap(buzz.chase_radius, buzz.damage_radius);
        }
        buzz.object_type = child_text("Object_Type");
        buzz.activate_sfx = child_text("Activate_SFX");
        if (buzz.object_type.empty()) report_.missing(unit.id, "Object_Type", {}, "buzz droids need an object type");
        else enqueue(buzz.object_type, UnitKind::ship);
        unit.buzz_droids = std::move(buzz);
    }
}

bool Loader::load_special_ability(UnitType& unit, const std::string& name, const AbilityFields& child_text,
    const bool land_body) {
    const auto& node = child_text.node;
    using Kind = sim::tactical::SpecialAbilityKind;
    const auto special_kind = sim::tactical::special_ability_kind(node.name);
    if ((special_kind == Kind::force_sight || special_kind == Kind::repair)
        && input_.domain != sim::tactical::BattleDomain::land) return false;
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
        if (special_kind == Kind::force_sight || special_kind == Kind::repair) {
            if (special.style != sim::tactical::SpecialActivationStyle::user_input) return false;
            auto& channel = special.land_channel.emplace();
            if (special_kind == Kind::force_sight) {
                constexpr auto tag = "Force_Sight_Duration_In_Secs";
                const auto seconds = real(unit.id, tag, child_text(tag)).value_or(Fixed{});
                const auto bounded = std::clamp(seconds.raw(), std::int64_t{0},
                    Fixed::scale * sim::tactical::max_ability_frames / sim::tactical::logical_frames_per_second);
                channel.active_frames = static_cast<std::uint32_t>(bounded * sim::tactical::logical_frames_per_second / Fixed::scale);
            } else {
                const auto member = child_text("Team_Member_With_Ability");
                if (!member.empty()) channel.team_member = assets::object_type_crc(member);
                constexpr auto min_tag = "Activation_Min_Range";
                constexpr auto max_tag = "Activation_Max_Range";
                channel.min_range = real(unit.id, min_tag, child_text(min_tag)).value_or(Fixed{});
                channel.max_range = real(unit.id, max_tag, child_text(max_tag)).value_or(Fixed{});
                channel.look = ability_look(unit.id, child_text);
                channel.look.lightning = child_text("Lightning_Effect_Name");
                channel.look.source_bone = child_text("Lightning_Source_Bone_Name");
                channel.look.target_bone = child_text("Lightning_Target_Bone_Name");
            }
        }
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
        // is never hit. On land only physical bodies opt into the Take_Damage reader.
        if (land_body || !sim::tactical::takes_blaster_damage(special_kind) || iequals(unit.xml_type, "SpaceUnit")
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

// WRB-01..06, WLAB-59: impact handlers run on the physical body in authored order.
void Loader::load_land_reflectors(Object& object, UnitType& unit) {
    for (const auto* abilities : object.ability_lists("Abilities")) for (const auto& node : abilities->children) {
        const auto kind = sim::tactical::special_ability_kind(node.name);
        const AbilityFields read{node};
        const auto load_named = [&] {
            for (const auto& attribute : node.attributes) if (iequals(attribute.name, "Name")) {
                data::tag_trace::used_attribute(node, attribute.name);
                const auto name = trim(attribute.value);
                if (!name.empty()) load_special_ability(unit, name, read, true);
                break;
            }
        };
        if ((kind == sim::tactical::SpecialAbilityKind::laser_defense || kind == sim::tactical::SpecialAbilityKind::maximum_firepower)
            && iequals(read("Activation_Style"), "User_Input")) {
            load_named();
            continue;
        }
        if (!sim::tactical::takes_blaster_damage(kind)) continue;
        if (!iequals(read("Activation_Style"), "Take_Damage")) continue;
        const auto enabled = read("Initially_Enabled");
        if (enabled.empty() || boolean(enabled) == true) {
            if (!read.only_unique_fields({"Activation_Style", "Initially_Enabled", "Redirect_Chance", "Block_Chance",
                    "Turn_To_Face_Unblockable_Shots", "Applicable_Unit_Categories", "Applicable_Unit_Types",
                    "Excluded_Unit_Categories", "Excluded_Unit_Types", "Reaction_Arc_In_Degrees",
                    "Max_Projectile_Redirection_Angle_In_Degrees", "SFXEvent_Activate", "Absorb_Chance",
                    "Damage_Absorb_Percentage", "Damage_Absorb_Amount"})) continue;
            load_named();
            continue;
        }
        // Keep paid research on its stricter admission path.
        if (input_.campaign_scene || !detail::land_block_class(unit.xml_type)
            || kind != sim::tactical::SpecialAbilityKind::redirect_blaster) continue;
        if (!read.only_unique_fields({"Activation_Style", "Initially_Enabled", "Redirect_Chance", "Block_Chance",
                "Turn_To_Face_Unblockable_Shots", "Applicable_Unit_Categories", "Applicable_Unit_Types",
                "Reaction_Arc_In_Degrees", "Max_Projectile_Redirection_Angle_In_Degrees", "SFXEvent_Activate"})) continue;
        if (boolean(enabled) != false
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

void Loader::load_land_nested_abilities(Object& object, UnitType& unit) {
    using Kind = sim::tactical::SpecialAbilityKind;
    if (std::any_of(unit.abilities.begin(), unit.abilities.end(),
            [](const auto& ability) { return iequals(ability.type, "TARGETED_REPAIR"); }))
        unit.land_repairing_frames = land_ability_clip_frames(unit, object, "repairing");
    for (const auto* abilities : object.ability_lists("Abilities")) {
        for (const auto& node : abilities->children) {
            const bool combat_bonus = iequals(node.name, "Combat_Bonus_Ability");
            const bool healing = iequals(node.name, "Force_Healing_Ability");
            const auto kind = sim::tactical::special_ability_kind(node.name);
            const bool channel = kind == Kind::force_sight || kind == Kind::repair;
            if (!combat_bonus && !healing && !channel && !iequals(node.name, "Income_Stream_Ability") && !iequals(node.name, "Income_Stream_Mod_Ability")
                && !iequals(node.name, "Battlefield_Modifier_Ability") && !iequals(node.name, "Enhance_Defense_Ability")
                && !iequals(node.name, "Base_Power_Ability")) continue;
            std::string name;
            for (const auto& attribute : node.attributes) {
                if (iequals(attribute.name, "Name")) {
                    data::tag_trace::used_attribute(node, attribute.name);
                    name = attribute.value;
                }
            }
            const AbilityFields fields{node};
            if (healing || channel) {
                const auto count = unit.special_abilities.size();
                if (load_special_ability(unit, name, fields) && kind == Kind::force_sight && unit.special_abilities.size() != count) {
                    unit.special_abilities.back().land_channel->windup_frames
                        = land_ability_clip_frames(unit, object, "force_reveal_begin");
                }
                continue;
            }
            // WHE-13: the combat handler supplies the ordinary tactical recipient filter.
            const auto prior = unit.special_abilities.size();
            if (combat_bonus && (!load_special_ability(unit, name, fields) || unit.special_abilities.size() == prior))
                continue;
            load_bonus_abilities(object, unit, name, fields);
            if (combat_bonus) unit.special_abilities.pop_back(); // the command ledger owns these automatic rows
        }
    }
}

// WLAB-44..46: player casts only. The target-count curve belongs to automatic Whirlwind.
void Loader::load_land_attacks(Object& object, UnitType& unit) {
    using Kind = sim::tactical::AbilityKind;
    // WLAB-27: this untargeted switch names a projectile, with no GUI handler.
    for (const auto& ability : unit.abilities) {
        if (ability.type != "AREA_EFFECT_STUN" || ability.spawned_object.empty() || !input_.catalog) continue;
        auto blast = resolve(*input_.catalog, ability.spawned_object, data::Category::game_object, unit.id,
            "Spawned_Object_Type", report_);
        if (!blast || !flag(*blast, "Projectile_Stun_On_Detonation", false).value_or(false)) continue;
        record_layers(*blast);
        sim::tactical::LandAttackProfile attack;
        attack.kind = Kind::area_effect_stun;
        attack.name = ability.spawned_object;
        attack.duration = count(*blast, "Projectile_Stun_Duration_Frames", false).value_or(0);
        attack.radius = blast->fixed("Projectile_Stun_Radius", report_, false).value_or(Fixed{});
        attack.filter.applicable_categories = enum_bits(tables_.categories,
            mask(blast->text("Projectile_Stun_Victims_Category_Mask")), unit.id, "Projectile_Stun_Victims_Category_Mask", report_);
        for (const auto& name : tokens(blast->text("Projectile_Stun_Victims_Unit_Types")))
            attack.filter.applicable_types.push_back(assets::object_type_crc(name));
        std::sort(attack.filter.applicable_types.begin(), attack.filter.applicable_types.end());
        if (attack.duration && attack.radius > Fixed{}) unit.land_attacks.push_back(std::move(attack));
    }
    for (const auto* list : object.ability_lists("Abilities")) for (const auto& node : list->children) {
        sim::tactical::LandAttackProfile attack;
        if (iequals(node.name, "Force_Telekinesis_Ability")) attack.kind = Kind::force_telekinesis;
        else if (iequals(node.name, "Force_Whirlwind_Ability")) attack.kind = Kind::force_whirlwind;
        else if (iequals(node.name, "Personal_Flame_Thrower_Ability")) attack.kind = Kind::flame_thrower;
        else if (iequals(node.name, "Berserker_Ability")) attack.kind = Kind::berserker;
        else if (iequals(node.name, "Infection_Ability")) attack.kind = Kind::infection;
        else if (iequals(node.name, "Saber_Throw_Ability")) attack.kind = Kind::saber_throw;
        else if (iequals(node.name, "Force_Lightning_Ability")) attack.kind = Kind::force_lightning;
        else if (iequals(node.name, "Earthquake_Attack_Ability")) attack.style = sim::tactical::LandAttackStyle::earthquake;
        else if (iequals(node.name, "Generic_Attack_Ability")) attack.style = sim::tactical::LandAttackStyle::generic;
        else if (iequals(node.name, "Eat_Attack_Ability")) attack.style = sim::tactical::LandAttackStyle::eat;
        else if (iequals(node.name, "Arc_Sweep_Attack_Ability")) attack.style = sim::tactical::LandAttackStyle::sweep;
        else if (iequals(node.name, "Stun_Ability")) attack.kind = Kind::stun;
        else if (iequals(node.name, "Drain_Life_Ability")) attack.kind = Kind::drain_life;
        else continue;
        const AbilityFields field{node};
        for (const auto& attr : node.attributes) if (iequals(attr.name, "Name")) {
            data::tag_trace::used_attribute(node, attr.name);
            attack.name = trim(attr.value);
        }
        const bool charged = attack.kind == Kind::drain_life && iequals(field("Activation_Style"), "Special_Attack");
        if (attack.name.empty() || !boolean(field("Initially_Enabled")).value_or(true)) continue;
        if (attack.kind == Kind::none) {
            const auto style = field("Activation_Style");
            if (!style.empty() && !iequals(style, "Special_Attack")) continue;
        } else if (!charged && (!iequals(field("Activation_Style"), "User_Input")
            || std::none_of(unit.abilities.begin(), unit.abilities.end(), [&](const auto& row) {
                return sim::tactical::land_ability_kind(row.type) == attack.kind
                    && iequals(row.gui_activated_ability_name, attack.name);
            }))) continue;
        const auto read = [&](const char* tag) {
            const auto value = field(tag);
            return value.empty() ? std::optional<Fixed>{} : real(unit.id, tag, value);
        };
        const auto frames = [&](const char* tag, bool truncate = false) {
            const auto raw = read(tag).value_or(Fixed{}).raw();
            if (raw <= 0) return std::uint32_t{};
            constexpr auto rate = sim::tactical::logical_frames_per_second;
            const auto count = raw / Fixed::scale * rate + (raw % Fixed::scale * rate + (truncate ? 0 : Fixed::scale / 2)) / Fixed::scale;
            return static_cast<std::uint32_t>(std::clamp<std::int64_t>(count, truncate ? 0 : 1, std::numeric_limits<std::uint32_t>::max()));
        };
        attack.range.activation_min = read("Activation_Min_Range");
        attack.range.activation_max = read("Activation_Max_Range");
        attack.amount = read("Damage_Amount").value_or(Fixed{});
        const auto types = [&](const char* tag) {
            std::vector<sim::tactical::TypeId> ids;
            for (const auto& id : tokens(field(tag))) ids.push_back(assets::object_type_crc(id));
            std::sort(ids.begin(), ids.end());
            ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
            return ids;
        };
        attack.filter.applicable_types = types("Applicable_Unit_Types");
        attack.filter.excluded_types = types("Excluded_Unit_Types");
        attack.filter.applicable_categories = enum_bits(tables_.categories, mask(field("Applicable_Unit_Categories")),
            unit.id, "Applicable_Unit_Categories", report_);
        attack.filter.excluded_categories = enum_bits(tables_.categories, mask(field("Excluded_Unit_Categories")),
            unit.id, "Excluded_Unit_Categories", report_);
        using Style = sim::tactical::LandAttackStyle;
        if (attack.style == Style::generic || attack.style == Style::eat || attack.style == Style::sweep) {
            attack.percentage = read("Damage_Percentage").value_or(Fixed{});
            attack.chance = read("Activation_Chance").value_or(Fixed{});
            attack.damage_kind = sim::tactical::damage_kind(field("Damage_Type"));
            const auto speed = read("Attack_Animation_Speedup").value_or(Fixed::from_raw(Fixed::scale));
            // WLAB-48..50: the handlers' own load bounds; an absent chance is certain.
            const auto unit_interval = [](Fixed value) { return std::clamp(value, Fixed{}, Fixed::from_raw(Fixed::scale)); };
            const auto not_negative = [](std::optional<Fixed>& value) { if (value && *value < Fixed{}) value = Fixed{}; };
            if (field("Activation_Chance").empty()) attack.chance = Fixed::from_raw(Fixed::scale);
            attack.chance = unit_interval(attack.chance);
            attack.percentage = unit_interval(attack.percentage);
            attack.amount = std::max(attack.amount, Fixed{});
            not_negative(attack.range.activation_min);
            not_negative(attack.range.activation_max);
            if (speed <= Fixed{} || attack.chance <= Fixed{}) continue;
            const auto frame = [&](const char* tag) {
                Fixed adjusted;
                const auto n = read(tag);
                if (!n || !sim::math::try_divide(*n, speed, adjusted) || adjusted <= Fixed{}) return std::uint32_t{};
                return static_cast<std::uint32_t>(std::min<std::int64_t>(1 + (adjusted.raw() - 1) / Fixed::scale,
                    std::numeric_limits<std::uint32_t>::max()));
            };
            if (attack.style == Style::generic) attack.damage_frame = frame("Damage_Frame_Number");
            if (attack.style == Style::eat) {
                attack.damage_frame = frame("Target_Destruction_Frame");
                attack.attach_frame = frame("Attachment_Frame");
                attack.heal_amount = read("Health_Per_Victim").value_or(Fixed{});
                // WLAB-49: the destruction frame deals a fixed amount; the authored share and amount are unused.
                attack.percentage = Fixed{};
                attack.amount = Fixed::from_raw(999999 * Fixed::scale);
                if (attack.attach_frame > attack.damage_frame) continue;
            }
            if (attack.style == Style::sweep) {
                attack.damage_frame = frame("Begin_Applying_Damage_Frame");
                const auto whole = [](std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); };
                attack.arc_min = read("Arc_Min_Range").value_or(whole(10));
                attack.arc_max = read("Arc_Max_Range").value_or(whole(90));
                const auto degrees = read("Arc_Width_In_Degrees").value_or(whole(90));
                attack.arc_width = Fixed::from_raw(degrees.raw() / 360);
                attack.reverse_sweep = boolean(field("Apply_Damage_Right_To_Left")).value_or(true);
                if (attack.arc_max < attack.arc_min || attack.arc_width <= Fixed{}) continue;
                // WLAB-48: each service advances width x speedup / (sweep time x frame rate) until the
                // whole width is covered, so the last slice may reach past the arc's far edge.
                const auto seconds = read("Damage_Sweep_Time_In_Secs").value_or(whole(1));
                attack.arc_step = attack.arc_width;
                attack.travel = 1;
                if (seconds > Fixed{}) {
                    Fixed spread, span;
                    if (!sim::math::try_multiply(attack.arc_width, speed, spread)
                        || !sim::math::try_multiply(seconds, whole(sim::tactical::logical_frames_per_second), span)
                        || !sim::math::try_divide(spread, span, attack.arc_step)) continue;
                    attack.arc_step = std::max(attack.arc_step, Fixed::from_raw(1));
                    // The slice count is the exact ceiling of sweep time x frame rate / speedup, not of the rounded step.
                    const auto slices = span.raw() / speed.raw() + (span.raw() % speed.raw() != 0 ? 1 : 0);
                    const auto limit = std::min<std::int64_t>(std::numeric_limits<std::uint32_t>::max(),
                        attack.arc_width.raw() / attack.arc_step.raw() * 2);
                    attack.travel = static_cast<std::uint32_t>(std::clamp<std::int64_t>(slices, 1, std::max<std::int64_t>(limit, 1)));
                }
            }
        } else if (attack.kind == Kind::force_telekinesis || attack.style == Style::earthquake) {
            attack.percentage = read("Damage_Percentage").value_or(Fixed{});
            attack.interval = frames("Damage_Interval_In_Secs");
            attack.chance = read("Activation_Chance").value_or(Fixed{});
            attack.terminate_on_move = boolean(field("Terminate_Effect_On_Move_Command")).value_or(false);
            if (!attack.interval || attack.chance <= Fixed{} || (attack.percentage <= Fixed{} && attack.amount <= Fixed{})) continue;
        } else if (attack.kind == Kind::flame_thrower) {
            attack.radius = attack.range.activation_max.value_or(Fixed{});
            attack.arc_width = Fixed::from_raw(read("Damage_Arc_In_Degrees").value_or(Fixed{}).raw() / 360);
            attack.duration = frames("Fire_Time_In_Secs");
            attack.damage_frame = frames("Damage_Delay_In_Secs");
            if (attack.arc_width <= Fixed{} || attack.duration <= attack.damage_frame || attack.amount <= Fixed{}) continue;
        } else if (attack.kind == Kind::berserker) {
            attack.radius = read("Berserker_Damage_Range").value_or(Fixed{});
            attack.amount = read("Berserker_Damage").value_or(Fixed{});
            attack.duration = frames("Berserker_Duration_In_Secs", true);
            // Keep the XML units until land content binds the movement multiplier. UNVERIFIED: incomplete rushes are refused.
            attack.speed = read("Berserker_Speed").value_or(Fixed{});
            if (attack.radius <= Fixed{} || attack.speed <= Fixed{} || !attack.duration || attack.amount <= Fixed{}) continue;
        } else if (attack.kind == Kind::infection || attack.kind == Kind::saber_throw) {
            const bool saber = attack.kind == Kind::saber_throw;
            const auto* tag = saber ? "Saber_Name" : "Projectile_Type";
            const auto projectile = field(tag);
            if (projectile.empty() || !input_.catalog) continue;
            auto missile = resolve(*input_.catalog, projectile, data::Category::game_object, unit.id, tag, report_);
            if (!missile) continue;
            record_layers(*missile);
            attack.speed = missile->fixed("Max_Speed", report_, false).value_or(Fixed{});
            attack.amount = missile->fixed("Projectile_Damage", report_, false).value_or(Fixed{});
            if (attack.speed <= Fixed{} || attack.amount <= Fixed{}) continue;
            // UNVERIFIED: absent offsets, spread and catch distances default to zero.
            // Nonpositive projectile speed/damage or infection timing and rate disable the handler.
            attack.projectile_damage = missile->text("Damage_Type");
            attack.shield_damage = flag(*missile, "Projectile_Does_Shield_Damage", true).value_or(false);
            attack.hitpoint_damage = flag(*missile, "Projectile_Does_Hitpoint_Damage", true).value_or(false);
            if (saber) {
                attack.damage_frame = land_ability_clip_frames(unit, object, "sword_throw");
                attack.catch_distance = read("Catch_Dist").value_or(Fixed{});
                attack.radius = missile->fixed("Projectile_Stun_Radius", report_, false).value_or(Fixed{});
            } else {
                if (!flag(*missile, "Causes_Infection", false).value_or(false)) continue;
                attack.filter.applicable_categories = enum_bits(tables_.categories, mask(field("Infection_CategoryMask")),
                    unit.id, "Infection_CategoryMask", report_);
                attack.radius = read("Distance_To_Infect").value_or(Fixed{});
                attack.duration = frames("Duration_Of_Infection", true);
                attack.interval = frames("Seconds_To_Infect", true);
                const auto spawn = read("Spawn_Frame").value_or(Fixed{}).raw() / Fixed::scale;
                if (spawn < 0 || spawn > std::numeric_limits<std::uint32_t>::max()) continue;
                const auto toss = lower(field("Shoot_Anim"));
                if (!toss.empty()) attack.toss_release_frame = land_ability_clip_frames(unit, object, toss, true);
                // WLAB-66: Spawn_Frame is a frame of the toss clip, not a game tick.
                if (attack.toss_release_frame && spawn)
                    attack.damage_frame = land_ability_clip_frames(unit, object, toss, true, static_cast<std::uint32_t>(spawn));
                attack.periodic_damage = read("Damage_Per_Second").value_or(Fixed{});
                if (!attack.duration || !attack.interval || attack.periodic_damage <= Fixed{}) continue;
            }
        } else if (attack.kind == Kind::force_lightning) {
            attack.radius = read("Lightning_Targets_Radius").value_or(Fixed{});
            const auto count = read_integer(field("Lightning_Max_Targets"), report_, unit.id, "Lightning_Max_Targets");
            attack.max_victims = count && *count > 0 ? static_cast<std::uint32_t>(*count) : 1U; // WLAB-43
            // WLAB-42: the handler's own names stand where the tag is absent; an empty tag names nothing.
            const auto named = [&](const char* tag, const char* absent) {
                return std::any_of(node.children.begin(), node.children.end(),
                    [&](const auto& child) { return iequals(child.name, tag); }) ? field(tag) : std::string(absent);
            };
            attack.look = ability_look(unit.id, field);
            attack.look.lightning = named("Lightning_Effect_Name", "Force_Lightning");
            attack.look.source_bone = named("Lightning_Source_Bone_Name", "B_HAND_L");
            attack.look.target_bone = named("Lightning_Target_Bone_Name", "B_PELVIS");
            attack.cast_frames = land_ability_clip_frames(unit, object, "fl_attack");
            // The first clip frame at or past the authored number.
            const auto start = read("Start_Lightning_Frame_Number").value_or(Fixed{}).raw();
            if (start > 0) attack.bolt_frames = land_ability_clip_frames(unit, object, "fl_attack", false,
                static_cast<std::uint32_t>(std::min<std::int64_t>((start - 1) / Fixed::scale + 1, sim::tactical::max_ability_frames)));
        } else if (attack.kind == Kind::stun) {
            attack.radius = read("Stun_Range").value_or(Fixed{});
            attack.travel = frames("Stun_Travel_Time_In_Secs");
            attack.duration = frames("Stun_Time_In_Secs", true);
            if (attack.radius <= Fixed{} || !attack.duration) continue;
        } else if (attack.kind == Kind::drain_life) {
            if (charged) {
                attack.charge_frames = frames("Charging_Time_In_Seconds", true);
                if (!attack.charge_frames) continue;
            }
            attack.radius = read("Drain_Radius").value_or(Fixed{});
            attack.duration = frames("Duration_In_Seconds", true);
            attack.heal = boolean(field("Should_Heal")).value_or(false);
            attack.look = ability_look(unit.id, field);
            attack.look.lightning = field("Drain_Effect_Name");
            attack.look.source_bone = field("Drain_Source_Bone_Name");
            attack.look.target_bone = field("Drain_Target_Bone_Name");
            if (const auto count = field("Max_Drain_Victims"); !count.empty()) {
                const auto parsed = read_integer(count, report_, unit.id, "Max_Drain_Victims");
                if (!parsed || *parsed <= 0) continue;
                attack.max_victims = static_cast<std::uint32_t>(*parsed);
            }
            const auto dps = read("Damage_Per_Second").value_or(Fixed{});
            attack.amount = Fixed::from_raw(dps.raw() / sim::tactical::logical_frames_per_second);
            if (attack.amount <= Fixed{} || attack.radius <= Fixed{} || !attack.duration) continue;
        } else {
            attack.radius = read("Damage_Range").value_or(Fixed{});
            attack.travel = frames("Travel_Time_In_Secs");
            if (attack.radius <= Fixed{} || attack.amount <= Fixed{}) continue;
        }
        data::tag_trace::used(node);
        unit.land_attacks.push_back(std::move(attack));
    }
}

// WLAB-85: a mod can author every sound on any handler, so the tags are read apart from the handlers' own gates. A handler
// that is not bound gives no cue.
void Loader::load_land_ability_sounds(Object& object, UnitType& unit) {
    using Kind = sim::tactical::AbilityKind;
    static constexpr std::array<std::pair<Kind, std::string_view>, 11> handlers{{
        {Kind::force_whirlwind, "Force_Whirlwind_Ability"}, {Kind::force_confuse, "Force_Confuse_Ability"},
        {Kind::force_telekinesis, "Force_Telekinesis_Ability"}, {Kind::stun, "Stun_Ability"},
        {Kind::shield_flare, "Shield_Flare_Ability"}, {Kind::sticky_bomb, "Grenade_Attack_Ability"},
        {Kind::flame_thrower, "Personal_Flame_Thrower_Ability"}, {Kind::capture_vehicle, "Vehicle_Thief_Ability"},
        {Kind::tactical_bribe, "Tactical_Bribe_Ability"}, {Kind::radioactive_contaminate, "Radioactive_Contaminate_Ability"},
        {Kind::summon, "Summon_Ability"},
    }};
    for (const auto* list : object.ability_lists("Abilities")) for (const auto& node : list->children) {
        auto kind = Kind::none;
        if (!iequals(node.name, "Earthquake_Attack_Ability")) {
            const auto handler = std::find_if(handlers.begin(), handlers.end(),
                [&](const auto& row) { return iequals(node.name, row.second); });
            if (handler == handlers.end()) continue;
            kind = handler->first;
            const auto name = std::find_if(node.attributes.begin(), node.attributes.end(),
                [](const auto& attribute) { return iequals(attribute.name, "Name"); });
            if (name == node.attributes.end() || std::none_of(unit.abilities.begin(), unit.abilities.end(), [&](const auto& row) {
                    return sim::tactical::land_ability_kind(row.type) == kind
                        && iequals(row.gui_activated_ability_name, trim(name->value));
                })) continue;
        }
        if (std::any_of(unit.land_ability_sounds.begin(), unit.land_ability_sounds.end(),
                [&](const auto& row) { return row.kind == kind; })) continue;
        const AbilityFields read{node};
        UnitType::AbilitySounds sounds;
        sounds.kind = kind;
        if (kind == Kind::tactical_bribe) {
            sounds.look.success_sfx = read("SFXEvent_Success");
            sounds.look.fail_sfx = read("SFXEvent_Fail");
        } else if (kind == Kind::summon) {
            sounds.look.object_sfx = read("SFXEvent_Unit_Summoned");
        } else if (kind == Kind::shield_flare) {
            sounds.look = ability_look(unit.id, read); // WLAB-86: its particle and light start with the sound
        } else {
            sounds.look.activate_sfx = read("SFXEvent_Activate");
            sounds.look.target_sfx = read("SFXEvent_Target_Affected");
        }
        if (kind == Kind::radioactive_contaminate) {
            sounds.look.object_sfx = read("SFXEvent_Radioactive");
            constexpr auto tag = "Spray_Time_In_Secs";
            const auto time = read(tag);
            const auto seconds = time.empty() ? Fixed{} : real(unit.id, tag, time).value_or(Fixed{});
            constexpr auto rate = sim::tactical::logical_frames_per_second;
            sounds.loop_frames = static_cast<std::uint32_t>(std::clamp<std::int64_t>(seconds.raw(), 0,
                Fixed::scale * sim::tactical::max_ability_frames / rate) * rate / Fixed::scale);
        }
        unit.land_ability_sounds.push_back(std::move(sounds));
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
            swap.market_purchase_required = boolean(child_text("Must_Be_Bought_On_Black_Market")).value_or(false);
            swap.initially_enabled = boolean(child_text("Initially_Enabled")).value_or(true);
            swap.automatic = sim::tactical::automatic_ability_style(
                sim::tactical::special_activation_style(child_text("Activation_Style")), input_.domain, true);
            unit.permanent_weapon_swap = std::move(swap);
        }
    }
}

// WSL-49: the squadrons a held upgrade adds to its owner's free garrison. Apply_To_All_Allies defaults to No. The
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
