#include "unit_tables_decode.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/sim/math/geometry.hpp"

#include <algorithm>
#include <array>

namespace eawr::units::unit_tables_detail {

[[nodiscard]] bool is_weapon(const HardpointType type) noexcept {
    return type == HardpointType::weapon_laser || type == HardpointType::weapon_missile ||
           type == HardpointType::weapon_torpedo || type == HardpointType::weapon_ion_cannon ||
           type == HardpointType::weapon_mass_driver || type == HardpointType::weapon_special;
}

// REVEAL in the object's Behavior or SpaceBehavior list (V-01, #271). A space object reveals
// only through this behaviour; there is no default.
[[nodiscard]] bool has_behavior(Object& object, const std::string_view behavior) {
    for (const auto tag : {std::string_view{"Behavior"}, std::string_view{"SpaceBehavior"}}) {
        for (const auto& token : tokens(object.text(tag))) {
            if (iequals(token, behavior)) return true;
        }
    }
    return false;
}

[[nodiscard]] bool has_reveal(Object& object) { return has_behavior(object, "REVEAL"); }
// SPACE_OBSTACLE in the Behavior or SpaceBehavior list (#71, research E71-17).
[[nodiscard]] bool has_space_obstacle(Object& object) { return has_behavior(object, "SPACE_OBSTACLE"); }

[[nodiscard]] std::vector<std::string> mask(const std::string_view text) {
    std::string spaced(text);
    std::replace(spaced.begin(), spaced.end(), '|', ' ');
    return tokens(spaced);
}

void Loader::enqueue(const std::string& id, const UnitKind kind) {
        if (!queued_.insert(lower(id)).second) return;
        queue_.emplace_back(id, kind);
        if (helper_) return; // the load that commits this type queues it again and gives the hint
        if (!input_.model_hint || input_.catalog == nullptr) return;
        // Tell the decode-ahead which model this type will ask for, by the same tag as planned_model_paths. The report is
        // thrown away: the loader reports what is wrong when it loads the unit itself.
        Report discard;
        // The hint is not the loader's own read: keep it out of the tag-use trace, so only kinds that load a model mark it used.
        const data::tag_trace::Unrecorded quiet;
        auto object = resolve(*input_.catalog, id, data::Category::game_object, id, "model", discard);
        if (!object) return;
        const auto path = model_path(object->text(domain_tag(input_.domain, DomainTag::model_name)));
        if (path.empty()) return;
        hinted_path_[lower(id)] = path;
        ++hinted_pending_[path];
        input_.model_hint(path);
    }

void Loader::release_hint(const std::string& id) {
        if (!input_.model_skipped) return;
        const auto hinted = hinted_path_.find(lower(id));
        if (hinted == hinted_path_.end()) return;
        const std::string path = std::move(hinted->second);
        hinted_path_.erase(hinted);
        const auto pending = hinted_pending_.find(path);
        if (pending != hinted_pending_.end() && --pending->second != 0) return;
        if (models_->find(path) == nullptr) input_.model_skipped(path);
    }

void Loader::want_projectile(const std::string& id) {
        if (!id.empty() && wanted_projectiles_.insert(lower(id)).second) projectile_ids_.push_back(id);
    }

bool Loader::names_game_object_class(const std::string& id) {
    if (id.empty() || input_.catalog == nullptr) return false;
    // A probe: the loader reports what is wrong when it loads the type itself; the class read is no tag use.
    Report discard;
    const data::tag_trace::Unrecorded quiet;
    const auto object = resolve(*input_.catalog, id, data::Category::game_object, id, "Spawned_Object_Type", discard);
    return object && !iequals(object->effective->type_name, "Projectile");
}

bool Loader::names_unit_class(const std::string& id) {
    if (!names_game_object_class(id)) return false;
    Report discard;
    const data::tag_trace::Unrecorded quiet;
    const auto object = resolve(*input_.catalog, id, data::Category::game_object, id, "Spawned_Object_Type", discard);
    return object && !iequals(object->effective->type_name, "Particle");
}

std::uint32_t Loader::particle_lifetime(const std::string& id) {
    if (id.empty() || input_.catalog == nullptr) return 0;
    Report discard; // the particle is presentation data; only its lifetime is read here
    auto object = resolve(*input_.catalog, id, data::Category::game_object, id, "Spawn_Effect", discard);
    if (!object) return 0;
    const std::int64_t authored = object->integer("Particle_Lifetime_Frames", discard, false).value_or(0);
    return static_cast<std::uint32_t>(std::clamp<std::int64_t>(authored, 0, std::numeric_limits<std::uint32_t>::max()));
}

void Loader::record_layers(const Object& object) {
        for (const auto* layer : object.layers) {
            const auto& source = layer->root.source;
            const auto digest = xml_digests_->find(source.logical_path);
            report_.input({source.logical_path, source.source_id, source.layer_id,
                           digest == xml_digests_->end() ? std::string{} : digest->second});
        }
    }

bool Loader::attaches_new_model(const std::string& id) {
    // A second read of the type: the loader's own object keeps its record of the tags it read.
    Report discard;
    auto object = resolve(*input_.catalog, id, data::Category::game_object, id, "HardPoints", discard);
    if (!object) return false;
    for (const auto& hardpoint : tokens(object->text("HardPoints"))) {
        const auto path = models_->attached_path(*input_.catalog, hardpoint);
        if (!path.empty() && models_->find(path) == nullptr) return true;
    }
    return false;
}

const Frames* Loader::frames(const std::string& path, const std::string& owner, const bool more) {
    if (placement_index_) return nullptr;
    core::load_profile::Scope unit_frames_scope(core::load_profile::Phase::unit_frames);
        auto* found = models_->find(path);
        if (found == nullptr) found = desk_ != nullptr ? &desk_->ask(path, more) : &models_->look_up(input_, path);
        else if (!more) settle();
        auto& slot = *found;
        if (slot.refused) std::rethrow_exception(slot.refused);
        std::call_once(slot.posed, [&slot] {
            // An exception that left this body would let the next type try again, so the first type in load order would not
            // be the one that reports it.
            try {
                if (slot.model == nullptr) {
                    slot.failure = "model is not loadable";
                    return;
                }
                slot.source_id = slot.model->source.source_id;
                slot.layer_id = slot.model->source.layer_id;
                slot.loaded = true;
                auto built = bind_frames(*slot.model);
                if (!built) {
                    slot.failure = built.error().message;
                    return;
                }
                slot.frames.frames = std::move(built).value();
                slot.frames.model = slot.model;
            } catch (...) {
                slot.pose_error = std::current_exception();
            }
        });
        if (slot.pose_error) std::rethrow_exception(slot.pose_error);
        // The first type to ask, in load order, reports the model file and a model it cannot use.
        if (asked_models_.insert(path).second) {
            if (slot.loaded) report_.input({path, slot.source_id, slot.layer_id, input_.digest ? input_.digest(path) : std::string{}});
            const auto rows = report_.unresolved.size();
            if (slot.failure) report_.missing(owner, "model", path, *slot.failure);
            if (helper_) model_requests_.emplace_back(path,
                report_.unresolved.size() > rows ? std::optional<std::size_t>(rows) : std::nullopt);
        }
        return slot.frames.model == nullptr ? nullptr : &slot.frames;
    }

    // A bone of the owner model; failing that, a bone of the hardpoint's
    // attached model (loaded only then) placed at the owner's attachment bone.
BonePoint Loader::point(const std::string& bone, const Frames* owner, const std::string& owner_id,
                    const std::string& field, const std::string& attached_path,
                    const std::optional<std::size_t> attach_bone, const bool attached_only) {
        BonePoint result;
        result.bone = bone;
        const auto note_frame = [&] {
            if (!result.axes) return;
            auto normalized = *result.axes;
            for (auto& axis : normalized) {
                const auto value = sim::math::normalize(axis);
                if (!value) return;
                axis = value.value();
            }
            for (std::size_t left = 0; left < normalized.size(); ++left) {
                for (std::size_t right = left + 1; right < normalized.size(); ++right) {
                    const auto product = sim::math::dot(normalized[left], normalized[right]);
                    if (product && (product.value().raw() < -sim::tactical::frame_tolerance_raw
                            || product.value().raw() > sim::tactical::frame_tolerance_raw)) {
                        report_.note(owner_id, field, bone, "W-07: nonorthogonal bone axes retained");
                        return;
                    }
                }
            }
        };
        if (bone.empty() || owner == nullptr) return result;
        // HPT-01: an attached turret's names belong to that model, even on a collision with its owner.
        if (const auto index = attached_only ? std::nullopt : bone_index(*owner->model, bone)) {
            result.position = translation(owner->frames[*index]);
            result.axes = axes(owner->frames[*index]);
            result.owner_bone_index = static_cast<std::uint32_t>(*index);
            note_frame();
            return result;
        }
        const Frames* attached = attached_path.empty() || !attach_bone ? nullptr : frames(attached_path, owner_id);
        if (attached != nullptr) {
            if (const auto index = bone_index(*attached->model, bone)) {
                auto frame = sim::math::compose(owner->frames[*attach_bone], attached->frames[*index]);
                if (frame) {
                    result.position = translation(frame.value());
                    result.axes = axes(frame.value());
                    result.from_attached_model = true;
                    note_frame();
                    return result;
                }
            }
        }
        report_.missing(owner_id, field, bone, "bone is not in " + owner->model->source.logical_path +
                        (attached != nullptr ? " or " + attached->model->source.logical_path : std::string{}));
        return result;
    }

std::optional<std::uint32_t> Loader::count(Object& object, const std::string_view tag, const bool required,
        const bool negative_unbounded) {
        const auto value = object.integer(tag, report_, required);
        if (!value) return std::nullopt;
        // WPR-33 is a consumer convention, applied after PR-C4 parsing.
        if (negative_unbounded && *value < 0) return std::nullopt;
        if (*value < 0) report_.note(object.effective->object_id, std::string(tag), object.text(tag),
            "PR-C4: signed integer retained in the unsigned table field");
        return static_cast<std::uint32_t>(*value);
    }

std::vector<InaccuracyEntry> Loader::inaccuracy(Object& object, const std::string_view tag) {
        std::vector<InaccuracyEntry> result;
        for (const auto* node : object.list(tag, report_)) {
            const auto row = tokens(node->raw_text);
            const auto distance = row.size() == 2 ? real(object.effective->object_id, tag, row[1]) : std::nullopt;
            if (!distance) {
                report_.missing(object.effective->object_id, std::string(tag), trim(node->raw_text),
                                "expected category, distance");
                continue;
            }
            // ML-51: an unknown category diagnoses and omits only this category/distance row.
            const auto names = mask(row[0]);
            const bool known = !names.empty() && std::all_of(names.begin(), names.end(), [&](const auto& name) {
                return std::any_of(tables_.categories.begin(), tables_.categories.end(),
                    [&](const EnumValue& value) { return iequals(value.name, name); });
            });
            if (!known) {
                report_.missing(object.effective->object_id, std::string(tag), row[0],
                    "unknown category; inaccuracy row ignored (ML-51)");
                continue;
            }
            result.push_back({row[0], *distance});
        }
        return result;
    }

std::optional<bool> Loader::flag(Object& object, const std::string_view tag, const bool required) {
        const auto* node = object.single(tag);
        if (node == nullptr) {
            if (required) report_.missing(object.effective->object_id, std::string(tag), {}, "required tag is absent");
            return std::nullopt;
        }
        const auto value = boolean(node->raw_text);
        if (!value) report_.missing(object.effective->object_id, std::string(tag), trim(node->raw_text), "not a boolean");
        return value;
    }

// FW-25/30: which types stay known in the fog, and the neutral pose of a capture point's copy.
void Loader::load_fog_memory(Object& object, UnitType& unit) {
    unit.last_state_visible_under_fow = flag(object, "Last_State_Visible_Under_FOW", false).value_or(false);
    unit.initial_state_visible_under_fow = flag(object, "Initial_State_Visible_Under_FOW", false).value_or(false);
    // FW-30: the first matching faction mapping wins; malformed rows are reported.
    for (const auto* node : object.list("Faction_Anim_Subindex", report_)) {
        const auto row = tokens(node->raw_text);
        if (row.size() != 2) {
            report_.missing(unit.id, "Faction_Anim_Subindex", trim(node->raw_text), "expected faction, index");
            continue;
        }
        const auto index = read_integer(row[1], report_, unit.id, "Faction_Anim_Subindex");
        if (index && (*index < 0 || *index > 65535))
            report_.note(unit.id, "Faction_Anim_Subindex", row[1], "PR-C4: index retained without a 16-bit restriction");
        if (index && iequals(row[0], "Neutral") && !unit.neutral_fog_animation_index)
            unit.neutral_fog_animation_index = static_cast<std::uint32_t>(*index);
    }
}

void Loader::load_unit(const std::string& id, const UnitKind hint) {
        core::load_profile::Scope type_scope(core::load_profile::Phase::unit_type_load);
        const core::load_profile::IoScope type_io(core::load_profile::Phase::unit_type_load);
        UnitType unit;
        unit.id = id;
        unit.kind = hint;
        // Duplicate names retain the first registered definition's position (PL-20); the
        // other definitions stay in the catalog, and separate duplicate type-table entries remain legacy #3741.
        // A row without a catalog entry (a map-only definition) follows every catalog row; ties keep load order, as for obstacles.
        unit.table_order = std::numeric_limits<std::uint64_t>::max();
        if (const auto* definition = input_.catalog->find(id, data::Category::game_object))
            unit.table_order = (static_cast<std::uint64_t>(definition->registry_order) << 32) | definition->definition_order;
        auto object = resolve(*input_.catalog, id, data::Category::game_object, id, "type", report_);
        if (!object) {
            tables_.units.push_back(std::move(unit));
            return;
        }
        record_layers(*object);
        unit.id = object->effective->object_id;
        unit.source = authored_source(*object);
        object->record_sources(unit.economy_sources, {
            "Capture_Point_Radius", "Capture_Point_Transition_Time_Seconds", "Minimum_Time_Before_Pad_Can_Build_Again",
            "Tactical_Build_Attachment_Bone_Name", "Tactical_Build_Time_Seconds", "Tactical_Respawn_Time_In_Secs",
            "Tactical_Build_Cost_Multiplayer", "Tactical_Build_Cost_Campaign", "Override_Bounty_SP", "Override_Bounty_MP",
            "Reinforcement_Prevention_Radius", "Layer_Z_Adjust", "Tactical_Health", "HardPoints", "Max_Speed",
            "Shield_Points", "Shield_Refresh_Rate", "Energy_Capacity", "Energy_Refresh_Rate", "Armor_Type", "Shield_Armor_Type"});
        if (const auto flags = input_.catalog->member_flags(unit.id)) {
            unit.squadron_member = flags.value().squadron_member;
            unit.ground_company_member = flags.value().ground_company_member;
        }
        unit.xml_type = object->effective->type_name;
        // WGCH-205: bribe inputs belong to ordinary ground units as well as production-capable types.
        // RGC-125 (#10144): read for every type, also the script dummies that author nothing else about production.
        unit.build_cost_credits = object->integer("Build_Cost_Credits", report_, false).value_or(0);
        unit.tactical_bribe_cost = object->fixed("Tactical_Bribe_Cost", report_, false);
        unit.bribe_corrupted_modifier = object->fixed("Bribe_Modifier_On_Corrupted_Planets", report_, false);
        unit.bribe_uncorrupted_modifier = object->fixed("Bribe_Modifier_On_Uncorrupted_Planets", report_, false);
        // SG-CLS-01: an element name that is no FoC class settled its class from the chain or the tags; never silent.
        if (!object->effective->class_origin.empty())
            report_.note(unit.id, "class", object->effective->type_name, object->effective->class_origin);
        unit.variant_chain = object->effective->chain;
        unit.movie_object = flag(*object, "Movie_Object", false).value_or(true);
        unit.glory_cinematics = tokens(object->text("Glory_Cinematics"));
        if (input_.domain == sim::tactical::BattleDomain::land)
            unit.has_land_evaluator = flag(*object, "Has_Land_Evaluator", false).value_or(false); // WLAI-04
        if (input_.domain == sim::tactical::BattleDomain::land && lower(unit.xml_type).ends_with("company")) {
            const auto loaded = tables_.land_companies.size();
            load_land_company(*object);
            if (tables_.land_companies.size() > loaded && tables_.land_companies.back().id == object->effective->object_id)
                tables_.land_companies.back().table_order = unit.table_order;
            object->note_duplicates(report_);
            return;
        }
        // PL-20: AI type metadata belongs to the purchase type, including logical squadrons, upgrades and carried heroes that
        // do not load a physical body, and a ground type of a land battle, whose land AI weighs it the same way.
        unit.tech_level = count(*object, "Tech_Level", false).value_or(0);
        // LS shoot PR 1: a ground object of a land table loads its land body (Land_Model_Name, combat and durability rows).
        // LR4-05: even an upgrade with a land model needs the logical object's nested
        // abilities and production data below, never the physical ground body alone.
        if (input_.domain == sim::tactical::BattleDomain::land && !iequals(unit.xml_type, "UpgradeObject")
            && land_ground_object(*object)) {
            load_land_body(*object, unit);
            unit.ground_structure = land_behavior(*object, "DUMMY_GROUND_STRUCTURE"); // PU-06
            load_land_nested_abilities(*object, unit);
            load_land_reflectors(*object, unit);
            load_land_weapon_swap(*object, unit); // WLAB-71 (#3239): the nested permanent weapon swap
            load_damage_stages(*object, unit); // WBS-01
            load_fog_memory(*object, unit);
            // LE-LOADER: a build pad or a construction child also decodes its pad and menu rows.
            if (land_pad_object(*object)) load_land_pad(*object, unit);
            // LR4-01/06 (#6993): a completed structure that authors a production menu (a factory, a barracks) reads its menu rows,
            // so its companies are decoded with it and the economy can offer them.
            else if (!tokens(object->text("Tactical_Buildable_Objects_Multiplayer")).empty()) load_production(*object, unit);
            load_land_placement_body(*object);
            object->note_duplicates(report_);
            tables_.units.push_back(std::move(unit));
            return;
        }
        unit.valid_target = flag(*object, "Is_Valid_Target", false).value_or(true);
        unit.special_weapon = has_behavior(*object, "SPECIAL_WEAPON");
        unit.star_base = has_behavior(*object, "DUMMY_STAR_BASE");
        unit.ai_dummy = flag(*object, "Is_Dummy", false).value_or(false);
        unit.unit_ai = has_behavior(*object, "UNIT_AI"); // WTA-29
        unit.targeting = has_behavior(*object, "TARGETING"); // EX-31
        unit.consume_after_special_fire = has_behavior(*object, "DUMMY_DESTROY_AFTER_SPECIAL_WEAPON_FIRED");
        unit.consume_after_bombard = has_behavior(*object, "DUMMY_DESTROY_AFTER_PLANETARY_BOMBARD");
        unit.consume_after_bombing = input_.domain == sim::tactical::BattleDomain::land
            && has_behavior(*object, "DUMMY_DESTROY_AFTER_BOMBING_RUN");
        // WAD-38: the target marker is content, without a hull or locomotor.
        // Its collision model remains an ordinary projectile recipient.
        if (iequals(unit.id, "Dummy_Barrage_Target") && has_behavior(*object, "MARKER")) {
            if (!flag(*object, "Immune_To_Damage", true).value_or(false)) {
                report_.missing(unit.id, "Immune_To_Damage", {}, "barrage target must be immune");
            }
            unit.model = object->text("Model_Name");
            unit.model_path = model_path(unit.model);
            const auto* model = frames(unit.model_path, unit.id);
            if (model == nullptr) unit.model_path.clear();
            unit.scale_factor = object->fixed("Scale_Factor", report_, false);
            unit.living_projectile_collision = flag(*object, "Collidable_By_Projectile_Living", false).value_or(true);
            unit.influences_capture = flag(*object, "Influences_Capture_Point", false).value_or(true);
            mask_flags(*object, unit);
            if (model != nullptr) {
                unit.collision = collision_bounds(*model->model, model->frames);
                unit.model_collision_box = collision_bounds(*model->model, model->frames, true);
                append_collision_meshes(*model->model, model->frames, sim::math::identity_matrix(), no_index,
                    unit.collision_meshes);
            }
            object->note_duplicates(report_);
            tables_.units.push_back(std::move(unit));
            return;
        }
        if (iequals(unit.xml_type, "StarBase")) unit.kind = UnitKind::station;
        else if (iequals(unit.xml_type, "Squadron")) unit.kind = UnitKind::squadron;
        else if (unit.kind == UnitKind::squadron || unit.kind == UnitKind::station) unit.kind = UnitKind::ship;
        // WHE-SQ-02: flight follows the effective locomotor, including a solo hero transport.
        if (unit.kind == UnitKind::ship && has_behavior(*object, "FIGHTER_LOCOMOTOR"))
            unit.kind = UnitKind::craft;
        unit.affiliation = object->text("Affiliation");
        load_fog_memory(*object, unit);
        load_damage_stages(*object, unit); // WBS-01: a defence satellite
        unit.never_fogged = unit.kind != UnitKind::squadron && !has_behavior(*object, "HIDE_WHEN_FOGGED") && !has_behavior(*object, "TEAM");
        // WBF-45/46: scoring uses the original type for squadron and upgrade objects too.
        // These derived result fields do not enter content identity or tactical decisions.
        unit.score_cost_credits = object->fixed("Score_Cost_Credits", report_, false);
        unit.score_combat_power = object->fixed("AI_Combat_Power", report_, false);
        unit.named_hero = flag(*object, "Is_Named_Hero", false).value_or(false);
        unit.generic_hero = flag(*object, "Is_Generic_Hero", false).value_or(false);
        unit.special_weapon_in_space = flag(*object, "Is_Special_Weapon_In_Space", false).value_or(false);
        for (const auto& token : tokens(object->text("LandBehavior")))
            if (iequals(token, "LOBBING_SUPERWEAPON")) unit.lobbing_superweapon = true;
        unit.display_contained_hero_bars = flag(*object, "Display_Contained_Hero_Grab_Bars", false).value_or(false);
        unit.redirect_damage_to_teammates = flag(*object, "Redirect_Damage_To_Teammates", false).value_or(false);
        unit.death_projectiles = tokens(object->text("Death_Projectiles"));
        if (!unit.death_projectiles.empty()) {
            for (const auto& projectile : unit.death_projectiles) want_projectile(projectile);
        }
        unit.retreat_self_destruct = trim(object->text("Retreat_Self_Destruct_Explosion"));
        want_projectile(unit.retreat_self_destruct);
        unit.capture_point = has_behavior(*object, "CAPTURE_POINT");
        unit.build_pad = has_behavior(*object, "TACTICAL_BUILD_OBJECTS");
        unit.under_construction = has_behavior(*object, "TACTICAL_UNDER_CONSTRUCTION");
        unit.tactical_sale = has_behavior(*object, "TACTICAL_SELL");
        if (unit.tactical_sale) unit.tactical_sell_percentage = object->fixed("Tactical_Sell_Percentage", report_, false);
        unit.tactical_respawn_seconds = object->fixed("Tactical_Respawn_Time_In_Secs", report_, false);
        unit.build_tab_space_units = flag(*object, "Build_Tab_Space_Units", false).value_or(false); // MAT-15
        // WBP-50/51, WAD-14: admission is opt-in on each effective object type.
        unit.living_projectile_collision = flag(*object, "Collidable_By_Projectile_Living", false).value_or(false);
        unit.influences_capture = flag(*object, "Influences_Capture_Point", false).value_or(true);
        unit.construction_blocker = !has_behavior(*object, "BASE_SHIELD")
            && !has_behavior(*object, "DUMMY_GROUND_STRUCTURE");
        unit.ai_community_property = flag(*object, "Is_Community_Property", false).value_or(false);
        if (unit.capture_point) {
            unit.capture_radius = object->fixed("Capture_Point_Radius", report_, true);
            unit.capture_seconds = object->fixed("Capture_Point_Transition_Time_Seconds", report_, true);
            unit.ownership_sticks = flag(*object, "Ownership_Sticks", false).value_or(false);
            unit.community_property = flag(*object, "Is_Community_Property", false).value_or(false);
        } else if (unit.build_pad && input_.domain == sim::tactical::BattleDomain::space) {
            load_pad_proximity(*object, unit); // WBP-01: a space pad needs no CAPTURE_POINT either
        }
        // WSU-16 / #4985: skirmish structures share selection without being capture points. A structure is a
        // StarBase or any other immobile space obstacle: a mod's shipyard is a SpaceBuildable, not a StarBase.
        // Capture points keep their own community flag above.
        const bool immobile_structure = unit.kind == UnitKind::station
            || (unit.kind == UnitKind::ship && !unit.capture_point && has_behavior(*object, "SPACE_OBSTACLE")
                && !has_behavior(*object, "SIMPLE_SPACE_LOCOMOTOR") && !has_behavior(*object, "TEAM_LOCOMOTOR"));
        if (immobile_structure) {
            unit.station_community_property = flag(*object, "Is_Community_Property", false).value_or(false);
        }
        if (unit.under_construction) {
            unit.constructed_type = trim(object->text("Tactical_Buildable_Constructed"));
            if (!unit.constructed_type.empty()) enqueue(unit.constructed_type, UnitKind::ship);
        }
        if (unit.build_pad) {
            unit.child_persists = flag(*object, "Tactically_Built_Child_Object_Persists", false).value_or(true);
            unit.destroy_when_child_dies = flag(*object, "Destroy_When_Child_Dies", false).value_or(false);
            unit.pad_rebuild_seconds = object->fixed("Minimum_Time_Before_Pad_Can_Build_Again", report_, false);
        }
        if (unit.affiliation.empty()) report_.missing(unit.id, "Affiliation", {}, "required tag is absent");
        const bool hero_company = iequals(unit.xml_type, "HeroCompany");
        // WHE-SQ-02 / WPR-33: a hero with its own space locomotor is a deployable body,
        // not a carried identity. Keep the ordinary hull and purchase gates for that body.
        const bool space_body = has_behavior(*object, "SIMPLE_SPACE_LOCOMOTOR")
            || has_behavior(*object, "FIGHTER_LOCOMOTOR");
        const bool carried_hero = (iequals(unit.xml_type, "HeroUnit") || iequals(unit.xml_type, "GenericHeroUnit"))
            && !space_body;
        if (hero_company) load_company(*object, unit);
        if (iequals(unit.xml_type, "UpgradeObject") || has_behavior(*object, "DUMMY_UPGRADE") || hero_company || carried_hero) {
            settle();
            mask_flags(*object, unit);
        } else if (unit.kind == UnitKind::squadron) {
            settle();
            load_squadron(*object, unit);
        } else if (unit.special_weapon && !unit.star_base) load_planetary_weapon(*object, unit);
        else load_body(*object, unit);
        if (unit.kind == UnitKind::squadron && unit.max_squad_size == 0) return; // FL-06: skip the invalid type only
        if (!hero_company) load_abilities(*object, unit);
        if (!placement_index_ && !hero_company && unit.kind != UnitKind::squadron) load_deploy_poses(*object, unit);
        if (!unit.destruction_survivors.empty()) unit.survivor_ejection = std::any_of(unit.abilities.begin(), unit.abilities.end(),
            [](const auto& ability) { return iequals(ability.authored_type, "EJECT_VEHICLE_THIEF"); });
        load_production(*object, unit);
        if (unit.build_pad) {
            for (const auto& group : unit.production.buildable) {
                for (const auto& child : group.types) enqueue(child, UnitKind::ship);
            }
            const auto attachment = trim(object->text("Tactical_Build_Attachment_Bone_Name"));
            if (!attachment.empty() && !unit.model_path.empty()) {
                unit.build_attachment = point(attachment, frames(unit.model_path, unit.id), unit.id,
                    "Tactical_Build_Attachment_Bone_Name");
            }
        }
        // SOS-01/19: a squadron creates a runtime team container. Its object
        // attachment comes from that resolved container, not the purchase type.
        if (unit.kind != UnitKind::squadron) unit.lua_script = object->text("Lua_Script");
        unit.script_on_type = flag(*object, "Execute_Script_On_Type", false).value_or(false);
        if (!placement_index_) object->note_duplicates(report_);
        tables_.units.push_back(std::move(unit));
    }

void Loader::load_company(Object& object, UnitType& unit) {
    unit.company_transport = trim(object.text("Company_Transport_Unit"));
    bool named_transport = false;
    if (!unit.company_transport.empty()) {
        auto transport = resolve(*input_.catalog, unit.company_transport, data::Category::game_object,
            unit.id, "Company_Transport_Unit", report_);
        if (transport) {
            record_layers(*transport);
            named_transport = flag(*transport, "Is_Named_Hero", false).value_or(false);
        }
    }
    for (const auto* node : object.list("Company_Units", report_)) {
        for (const auto& id : tokens(node->raw_text)) {
            auto member = resolve(*input_.catalog, id, data::Category::game_object, unit.id, "Company_Units", report_);
            if (!member) continue;
            record_layers(*member);
            UnitType::CompanyMember entry;
            entry.type = member->effective->object_id;
            entry.named_hero = flag(*member, "Is_Named_Hero", false).value_or(false);
            entry.generic_hero = flag(*member, "Is_Generic_Hero", false).value_or(false);
            entry.attach_to_flagship = flag(*member, "Attach_To_Flagship_During_Space_Battle", false).value_or(false);
            entry.unique_space_unit = trim(member->text("Unique_Space_Unit"));
            unit.company_members.push_back(std::move(entry));
        }
    }
    unit.deployed_space_type = unit.company_transport;
    // WHE-49: the first qualifying member wins, even when its unique mapping is absent.
    if (!named_transport) {
        for (const auto& member : unit.company_members) {
            if (!member.named_hero && !member.generic_hero) continue;
            unit.creates_carried_heroes = true;
            if (!member.unique_space_unit.empty()) unit.deployed_space_type = member.unique_space_unit;
            break;
        }
    }
    if (unit.creates_carried_heroes) {
        for (const auto& member : unit.company_members)
            if (member.named_hero || member.generic_hero) enqueue(member.type, UnitKind::ship);
    }
    if (unit.deployed_space_type.empty()) {
        report_.missing(unit.id, "Company_Transport_Unit", {}, "space company has no deployable ship");
        return;
    }
    auto ship = resolve(*input_.catalog, unit.deployed_space_type, data::Category::game_object,
        unit.id, "space deployment", report_);
    if (!ship) return;
    record_layers(*ship);
    // WHE-49: a unique ship may form an authored team during creation.
    if (flag(*ship, "Create_Team", false).value_or(false)) {
        const auto team = trim(ship->text("Create_Team_Type"));
        // WHE-49/WHE-SQ-02: an unnamed creation team does not remove the
        // transport body. Its fighter profile supplies the ordinary self group.
        if (team.empty()) enqueue(unit.deployed_space_type, UnitKind::ship);
        else {
            unit.deployed_space_type = team;
            enqueue(team, UnitKind::squadron);
        }
    } else enqueue(unit.deployed_space_type, UnitKind::ship);
}

    // WHZ-01a: whether one of the type's hardpoints is a weapon that names its projectile.
bool Loader::authors_weapon_hardpoint(Object& object) {
        Report discard; // an unresolved hardpoint is reported when the type itself loads
        for (const auto& id : tokens(object.text("HardPoints"))) {
            auto mount = resolve(*input_.catalog, id, data::Category::hardpoint, id, "HardPoints", discard);
            if (!mount || mount->text("Fire_Projectile_Type").empty()) continue;
            const auto authored = trim(mount->text("Type"));
            for (const auto& [name, type] : hardpoint_types)
                if (iequals(name, authored) && is_weapon(type)) return true;
        }
        return false;
    }

    // #71: a map object type's footprint alone.
void Loader::load_obstacle(const std::string& id) {
        if (input_.domain == sim::tactical::BattleDomain::land) {
            auto object = resolve(*input_.catalog, id, data::Category::game_object, id, "land static object", report_);
            if (object) { record_layers(*object); load_land_static(*object); }
            return;
        }
        if (tables_.find(id) != nullptr) return; // live capture type already supplies its footprint
        auto object = resolve(*input_.catalog, id, data::Category::game_object, id, "obstacle", report_);
        if (!object) return;
        record_layers(*object);
        ObstacleType obstacle;
        // Map-only definitions without catalog ordinals follow global definitions; ties keep map order.
        obstacle.table_order = std::numeric_limits<std::uint64_t>::max();
        if (const auto* definition = input_.catalog->find(id, data::Category::game_object))
            obstacle.table_order = (static_cast<std::uint64_t>(definition->registry_order) << 32) | definition->definition_order;
        obstacle.id = object->effective->object_id;
        obstacle.source = authored_source(*object);
        obstacle.xml_type = object->effective->type_name;
        obstacle.space_layer = trim(object->text(domain_tag(input_.domain, DomainTag::layer)));
        obstacle.scale_factor = object->fixed("Scale_Factor", report_, false);
        obstacle.influences_capture = flag(*object, "Influences_Capture_Point", false).value_or(true);
        obstacle.living_projectile_collision = flag(*object, "Collidable_By_Projectile_Living", false).value_or(false);
        obstacle.construction_blocker = !has_behavior(*object, "BASE_SHIELD")
            && !has_behavior(*object, "DUMMY_GROUND_STRUCTURE");
        const Frames* model = nullptr;
        if (const auto name = object->text("Space_Model_Name"); !name.empty()) {
            obstacle.model_path = model_path(name);
            model = frames(obstacle.model_path, obstacle.id);
            if (model == nullptr) obstacle.model_path.clear();
        }
        obstacle.footprint = read_footprint(*object, model);
        if (obstacle.footprint.hazard.impassable_asteroid) {
            if (model != nullptr) {
                obstacle.collision = collision_bounds(*model->model, model->frames);
                obstacle.model_collision_box = collision_bounds(*model->model, model->frames, true);
                append_collision_meshes(*model->model, model->frames, sim::math::identity_matrix(), no_index,
                    obstacle.collision_meshes);
            }
            if (!obstacle.model_collision_box && obstacle.collision_meshes.empty()) {
                report_.note(obstacle.id, "Space_Model_Name", obstacle.model_path,
                    "FD-10: solid asteroid has no model collision shape; fighter avoidance uses its footprint sphere");
            }
        }
        // WSU-13: a drawn hazard volume does not automatically admit a mouse contact.
        UnitType selection;
        load_selection(*object, selection);
        obstacle.selectable = selection.selectable;
        obstacle.selection_denied = selection.selection_denied;
        obstacle.mouse_sensitive = selection.mouse_sensitive;
        obstacle.last_state_visible_under_fow = flag(*object, "Last_State_Visible_Under_FOW", false).value_or(false);
        obstacle.initial_state_visible_under_fow = flag(*object, "Initial_State_Visible_Under_FOW", false).value_or(false);
        object->note_duplicates(report_);
        tables_.obstacles.push_back(std::move(obstacle));
    }

SpaceFootprint Loader::read_footprint(Object& object, const Frames* model) {
        SpaceFootprint footprint;
        footprint.space_obstacle = has_space_obstacle(object);
        footprint.custom_hard_x = object.fixed("Custom_Hard_XExtent", report_, false);
        footprint.custom_hard_y = object.fixed("Custom_Hard_YExtent", report_, false);
        footprint.custom_hard_x_deployed = object.fixed("Custom_Hard_XExtent_Deployed", report_, false);
        footprint.custom_hard_y_deployed = object.fixed("Custom_Hard_YExtent_Deployed", report_, false);
        footprint.custom_soft_radius = object.fixed("Custom_Soft_Footprint_Radius", report_, false);
        footprint.obstacle_radius = object.fixed("Space_Obstacle_Radius", report_, false);
        footprint.special_submit = flag(object, "Use_Special_Submit_Rules", false).value_or(false);
        auto& hazard = footprint.hazard;
        hazard.behavior = tokens(object.text("Behavior"));
        hazard.space_behavior = tokens(object.text("SpaceBehavior"));
        hazard.asteroid_field = flag(object, "Is_Asteroid_Field", false).value_or(false);
        hazard.ion_storm = flag(object, "Is_Ion_Storm", false).value_or(false);
        hazard.nebula = flag(object, "Is_Nebula", false).value_or(false);
        hazard.impassable_asteroid = flag(object, "Is_Impassable_Asteroid", false).value_or(false);
        hazard.asteroid_damage = has_behavior(object, "ASTEROID_FIELD_DAMAGE");
        hazard.nebula_service = has_behavior(object, "NEBULA");
        // LSL-12: each part is a retail float parse; a missing part keeps its zero default, extra parts are ignored.
        hazard.obstacle_offset = retail_vec3(report_, object.effective->object_id, "Space_Obstacle_Offset",
                                             object.text("Space_Obstacle_Offset"));
        if (model != nullptr) {
            if (const auto extents = collision_half_extents(*model->model, model->frames)) {
                footprint.collision_x = extents->first;
                footprint.collision_y = extents->second;
            }
        }
        return footprint;
    }

ProjectileUse build_projectile_use(const UnitTables& tables) {
    ProjectileUse use;
    for (const auto& unit : tables.units) {
        for (const auto& entry : unit.death_projectiles) use.death.insert(entry);
        use.retreat.insert(unit.retreat_self_destruct);
        for (const auto* list : {&unit.abilities, &unit.team_abilities}) for (const auto& ability : *list) {
            use.spawned.insert(ability.spawned_object);
            use.fired.insert(ability.projectile_override);
        }
        if (unit.weapon) use.fired.insert(unit.weapon->projectile);
        if (!unit.alternate_projectile.empty()) use.fired.insert(unit.alternate_projectile);
        for (const auto& point : unit.hardpoints) if (point.weapon) use.fired.insert(point.weapon->projectile);
    }
    return use;
}

const ProjectileUse& Loader::projectile_use() {
    if (!projectile_use_) projectile_use_ = build_projectile_use(tables_);
    return *projectile_use_;
}

void Loader::load_projectile(const std::string& id) {
        auto object = resolve(*input_.catalog, id, data::Category::game_object, id, "projectile", report_);
        if (!object) return;
        record_layers(*object);
        Projectile projectile;
        projectile.id = object->effective->object_id;
        // Which loaded unit rows name this projectile: one case-folded lookup per role instead of a walk over every unit.
        const auto& use = projectile_use();
        const bool death_payload = use.death.contains(projectile.id);
        const bool retreat_payload = use.retreat.contains(projectile.id);
        const bool spawned = use.spawned.contains(projectile.id);
        const bool fired = use.fired.contains(projectile.id);
        // WHE-61/62: an ordinary ability creates its object directly; gun flight/category
        // fields are not prerequisites for that creation or its countdown detonation.
        const bool spawned_only = spawned && !fired;
        projectile.damage = object->fixed("Projectile_Damage", report_, true);
        projectile.damage_type = object->text("Damage_Type");
        projectile.max_speed = object->fixed("Max_Speed", report_, true);
        projectile.max_rate_of_turn = object->fixed("Max_Rate_Of_Turn", report_, false);
        projectile.max_flight_distance = object->fixed("Projectile_Max_Flight_Distance", report_, !spawned_only);
        projectile.category = object->text("Projectile_Category");
        // WFP-01: REVEAL is an object behaviour, including on a stationary projectile.
        const auto behaviours = tokens(object->text("Behavior"));
        if (std::any_of(behaviours.begin(), behaviours.end(), [](const auto& value) { return iequals(value, "REVEAL"); })) {
            projectile.reveal_range = object->fixed(domain_tag(input_.domain, DomainTag::reveal_range), report_, true);
            projectile.dense_reveal_multiplier = object->fixed("Dense_FOW_Reveal_Range_Multiplier", report_, false)
                .value_or(Fixed::from_raw(Fixed::scale / 2));
        }
        // RFL-01..08: retain authored endpoints; unsupported rocket constructions
        // remain a combat-conversion error, never silently become straight missiles.
        projectile.max_lifetime = object->fixed("Projectile_Max_Lifetime", report_, false);
        projectile.acceleration_per_frame = object->fixed("Projectile_Acceleration_Per_Frame", report_, false);
        projectile.explode_at_target_radius = flag(*object, "Explode_When_Reached_Target_Radius", false);
        const bool land = input_.domain == sim::tactical::BattleDomain::land;
        if (iequals(projectile.category, "ROCKET") || (land && iequals(projectile.category, "MPTL_ROCKET"))) {
            // RFL-17: only the land path reads it.
            if (land) projectile.target_point_on_terrain = flag(*object, "Projectile_Target_Point_On_Terrain", false).value_or(false);
            projectile.rocket_curve_distance = object->fixed("Projectile_Rocket_Curve_Distance", report_, false);
            projectile.rocket_curve_offset = object->fixed("Projectile_Rocket_Curve_Offset", report_, false);
            projectile.rocket_straight_distance = object->fixed("Projectile_Rocket_Straight_Distance", report_, false);
        }
        if (land && iequals(projectile.category, "GRENADE")) {
            projectile.grenade_gravity = object->fixed("Projectile_Grenade_Gravity", report_, false);
            projectile.grenade_gravity_mod = object->fixed("Projectile_Grenade_Gravity_Lob_Mod", report_, false);
            projectile.grenade_lobs_slower = flag(*object, "Projectile_Grenade_Can_Lob_Slower", false).value_or(false);
            projectile.grenade_sticks = flag(*object, "Projectile_Grenade_Sticks_On_Collision", false).value_or(false);
        }
        if (land && iequals(projectile.category, "BOMB"))
            projectile.bomb_fall_rate = object->fixed("Projectile_Bomb_Fall_Accel_Rate", report_, false);
        // WNO-30: the created death payload has flight/lifetime but no authored category.
        if (projectile.category.empty() && !spawned_only && !((death_payload || retreat_payload) && !fired))
            report_.missing(projectile.id, "Projectile_Category", {}, "required tag is absent");
        projectile.does_shield_damage = flag(*object, "Projectile_Does_Shield_Damage", true).value_or(false);
        projectile.does_energy_damage = flag(*object, "Projectile_Does_Energy_Damage", false).value_or(false);
        projectile.disables_engines_when_power_drained =
            flag(*object, "Projectile_Disables_Engines_When_Power_Drained", false).value_or(false);
        if (projectile.disables_engines_when_power_drained) {
            projectile.disable_engines_duration = object->fixed("Projectile_Disable_Engines_Duration", report_, false);
        }
        projectile.does_hitpoint_damage = flag(*object, "Projectile_Does_Hitpoint_Damage", true).value_or(false);
        projectile.energy_per_shot = object->fixed("Projectile_Energy_Per_Shot", report_, false);
        projectile.weaken.on_detonation = flag(*object, "Projectile_Weaken_Enemy_On_Detonation", false).value_or(false);
        if (projectile.weaken.on_detonation) {
            auto& weaken = projectile.weaken;
            weaken.radius = object->fixed("Projectile_Weaken_Enemy_Radius", report_, true).value_or(Fixed{});
            weaken.take_damage_increase = object->fixed("Projectile_Weaken_Enemy_Take_Damage_Increase_Percent", report_, false).value_or(Fixed{});
            weaken.cause_damage_reduction = object->fixed("Projectile_Weaken_Enemy_Cause_Damage_Reduction_Percent", report_, false).value_or(Fixed{});
            const auto duration = object->fixed("Projectile_Weaken_Enemy_Duration_Seconds", report_, true).value_or(Fixed{});
            weaken.duration_frames = static_cast<std::uint32_t>(std::clamp<std::int64_t>(duration.raw(), 0, 3600 * Fixed::scale)
                * sim::tactical::logical_frames_per_second / Fixed::scale);
            weaken.categories = enum_bits(tables_.categories, mask(object->text("Projectile_Weaken_Enemy_Targets_Category_Mask")),
                projectile.id, "Projectile_Weaken_Enemy_Targets_Category_Mask", report_);
            weaken.status_effect = object->text("Projectile_Weaken_Enemy_Spawn_Effect");
        }
        // #10843, LR11-12: Projectile_Cause_Invulnerability_*; the original target is always handled, further allies need
        // capacity, a positive radius and the category mask. The duration is authored in frames.
        projectile.invulnerability.on_detonation =
            flag(*object, "Projectile_Cause_Invulnerability_On_Detonation", false).value_or(false);
        if (projectile.invulnerability.on_detonation) {
            auto& invulnerability = projectile.invulnerability;
            invulnerability.radius = object->fixed("Projectile_Cause_Invulnerability_Radius", report_, false).value_or(Fixed{});
            const auto clamp_count = [](const std::int64_t value) {
                return static_cast<std::uint32_t>(std::clamp<std::int64_t>(value, 0, 65536));
            };
            invulnerability.duration_frames = clamp_count(
                object->integer("Projectile_Cause_Invulnerability_Duration_Frames", report_, false).value_or(0));
            invulnerability.max_targets = clamp_count(
                object->integer("Projectile_Cause_Invulnerability_Max_Targets", report_, false).value_or(0));
            invulnerability.categories = enum_bits(tables_.categories,
                mask(object->text("Projectile_Cause_Invulnerability_Targets_Category_Mask")),
                projectile.id, "Projectile_Cause_Invulnerability_Targets_Category_Mask", report_);
            invulnerability.status_effect = object->text("Projectile_Cause_Invulnerability_Spawn_Effect");
            invulnerability.status_frames = particle_lifetime(invulnerability.status_effect);
        }
        // #10843, LR11-13: Projectile_Instant_Heal_*: one hull-health write; the duration tag has no reader on this path.
        projectile.heal.on_detonation = flag(*object, "Projectile_Instant_Heal_On_Detonation", false).value_or(false);
        if (projectile.heal.on_detonation) {
            auto& heal = projectile.heal;
            heal.radius = object->fixed("Projectile_Instant_Heal_Radius", report_, false).value_or(Fixed{});
            const std::int64_t increase = object->integer("Projectile_Instant_Heal_Health_Increase", report_, false).value_or(0);
            constexpr std::int64_t health_bound = 65536; // the representation bound of the Q24 hull, not a retail value
            heal.health_increase = Fixed::from_raw(std::clamp(increase, -health_bound, health_bound) * Fixed::scale);
            heal.categories = enum_bits(tables_.categories, mask(object->text("Projectile_Instant_Heal_Targets_Category_Mask")),
                projectile.id, "Projectile_Instant_Heal_Targets_Category_Mask", report_);
            heal.status_effect = object->text("Projectile_Instant_Heal_Spawn_Effect");
            heal.status_frames = particle_lifetime(heal.status_effect);
        }
        // Projectile_Combat_Mod_*: the original reads the modifier at detonation, when it hands it to nearby enemies;
        // Projectile_Combat_Mod_Radius has no reader there, the blast area range is the radius.
        if (const auto name = object->text("Projectile_Combat_Mod"); !name.empty()) {
            using Stat = sim::tactical::CombatBonusStat;
            static constexpr std::array<std::pair<std::string_view, Stat>, 7> stats{{
                {"COMBAT_MOD_HEALTH", Stat::health}, {"COMBAT_MOD_DAMAGE", Stat::damage},
                {"COMBAT_MOD_ENERGY", Stat::energy}, {"COMBAT_MOD_SHIELD", Stat::shield},
                {"COMBAT_MOD_DEFENSE", Stat::defense}, {"COMBAT_MOD_SPEED", Stat::speed},
                {"COMBAT_MOD_FIRE_RANGE", Stat::fire_range}}};
            const auto found = std::find_if(stats.begin(), stats.end(),
                [&](const auto& entry) { return iequals(entry.first, name); });
            if (found == stats.end()) {
                report_.note(projectile.id, "Projectile_Combat_Mod", name,
                    "modifier list has no matching combat bonus statistic; not applied");
            } else {
                auto& mod = projectile.combat_mod;
                mod.enabled = true;
                mod.stat = static_cast<std::uint32_t>(found->second);
                mod.value = object->fixed("Projectile_Combat_Mod_Value", report_, false).value_or(Fixed{});
                const auto duration = object->fixed("Projectile_Combat_Mod_Duration", report_, false).value_or(Fixed{});
                mod.duration_frames = static_cast<std::uint32_t>(std::clamp<std::int64_t>(duration.raw(), 0, 3600 * Fixed::scale)
                    * sim::tactical::logical_frames_per_second / Fixed::scale);
                mod.categories = enum_bits(tables_.categories, mask(object->text("Projectile_Combat_Mod_Category_Mask")),
                    projectile.id, "Projectile_Combat_Mod_Category_Mask", report_);
                projectile.combat_mod_effect = object->text("Projectile_Combat_Mod_Effect");
                mod.key = assets::object_type_crc(object->effective->object_id);
            }
        }
        // WAD-01: resolve variants first, then apply the debug-build defaults.
        projectile.blast.damage = object->fixed("Projectile_Blast_Area_Damage", report_, false).value_or(Fixed{});
        projectile.blast.radius = object->fixed("Projectile_Blast_Area_Range", report_, false).value_or(Fixed{});
        projectile.blast.dropoff = flag(*object, "Projectile_Blast_Area_Dropoff", false).value_or(false);
        const auto signed_count = [&](const std::string_view tag, const std::int32_t fallback) {
            return object->integer(tag, report_, false).value_or(fallback);
        };
        projectile.blast.tiers = signed_count("Projectile_Blast_Area_Dropoff_Tiers", 5);
        projectile.blast.max_victims = signed_count("Projectile_Blast_Area_Max_Victims", 5000);
        projectile.blast.max_delay = object->fixed("Max_Secs_For_AE_Delayed_Damage", report_, false)
            .value_or(projectile.blast.max_delay);
        projectile.blast_immune_faction = object->text("Projectile_Blast_Area_Immune_Faction");
        projectile.damage_delay = object->fixed("Projectile_Damage_Delay_Secs", report_, false).value_or(Fixed{});
        projectile.damages_random_hardpoints = flag(*object, "Projectile_Damages_Random_Hard_Points", false).value_or(false); // WAD-27
        if (!projectile.blast_immune_faction.empty()) {
            auto faction = resolve(*input_.catalog, projectile.blast_immune_faction, data::Category::faction,
                projectile.id, "blast immune faction", report_);
            if (faction) projectile.blast.immune_faction = assets::object_type_crc(faction->effective->object_id);
        }
        projectile.ai_combat_power = object->fixed("AI_Combat_Power", report_, false);
        projectile.ion_stun = flag(*object, "Projectile_Ion_Stun_On_Detonation", false).value_or(false);
        if (projectile.ion_stun) {
            projectile.ion_stun_duration = object->fixed("Projectile_Ion_Stun_Duration", report_, false);
            projectile.ion_stun_speed_reduction = object->fixed("Projectile_Ion_Stun_Speed_Reduction_Percent", report_, false);
            projectile.ion_stun_shot_rate_reduction =
                object->fixed("Projectile_Ion_Stun_Shot_Rate_Reduction_Percent", report_, false);
            projectile.ion_stun_stack_duration = flag(*object, "Projectile_Ion_Stun_Stack_Duration", false).value_or(false);
            projectile.ion_stun_radius = object->fixed("Projectile_Ion_Stun_Radius", report_, false);
        }
        object->note_duplicates(report_);
        tables_.projectiles.push_back(std::move(projectile));
    }

} // namespace eawr::units::unit_tables_detail
