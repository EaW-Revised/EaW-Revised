#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/core/from_chars.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/vfs/vfs.hpp"
#include "battle_effects.hpp"
#include "particle_texture_load.hpp"
#include "particle_detail_threshold.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"

#include "eawr/presentation/space/space.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/sim/tactical/abilities.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <locale>
#include <memory>
#include <sstream>
#include <set>
#include <utility>

#include "battle_effects_internal.hpp"
#include "particle_prewarm.hpp"
#include "particle_workers.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace battle_effects_detail;

namespace {

[[nodiscard]] std::string trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return std::string(text);
}

[[nodiscard]] std::string lower(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (const char character : text) {
        result.push_back(character == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    return result;
}

[[nodiscard]] std::string tag(const data::EffectiveObject& object, const std::string_view name) {
    const data::EffectiveValue* value = object.value(name);
    return value == nullptr ? std::string{} : trim(value->value.raw_text);
}

[[nodiscard]] bool truthy(const std::string& text) {
    const std::string value = lower(text);
    return value == "1" || value == "yes" || value == "true";
}

// Whether the model has a sub-object named SHIELD (BP-17, the debug build; the lookup ignores
// case).
[[nodiscard]] bool has_shield_mesh(const assets::Model& model) {
    return std::any_of(model.meshes.begin(), model.meshes.end(),
                       [](const assets::Mesh& mesh) { return lower(mesh.name) == "shield"; });
}

// What a projectile of a shielded unit can hit (BP-19): the collidable meshes and, while the
// shield is up, the SHIELD mesh, as model-space triangles in the bind pose, each mesh placed by
// its bone's bind frame.
[[nodiscard]] std::vector<space::ShieldTriangle> collision_triangles(const assets::Model& model,
    const bool shield_only = false, std::vector<std::uint32_t>* bones = nullptr) {
    std::vector<space::ShieldTriangle> result;
    const auto wanted = [&](const assets::Mesh& mesh) {
        const bool shield = lower(mesh.name) == "shield";
        return shield || (mesh.collidable && !shield_only);
    };
    std::size_t count = 0;
    for (const assets::Mesh& mesh : model.meshes) {
        if (!wanted(mesh)) continue;
        for (const assets::Submesh& submesh : mesh.submeshes) count += submesh.indices.size() / 3;
    }
    result.reserve(count); // kept for the whole battle: no spare room
    if (bones != nullptr) bones->reserve(count);
    const auto frames = units::bind_frames(model);
    for (const assets::Mesh& mesh : model.meshes) {
        if (!wanted(mesh)) continue;
        std::array<std::array<double, 4>, 3> frame{{{1.0, 0.0, 0.0, 0.0}, {0.0, 1.0, 0.0, 0.0}, {0.0, 0.0, 1.0, 0.0}}};
        if (frames && mesh.bone >= 0 && static_cast<std::size_t>(mesh.bone) < frames.value().size()) {
            const sim::math::Mat3x4& bone = frames.value()[static_cast<std::size_t>(mesh.bone)];
            for (std::size_t row = 0; row < 3; ++row) {
                for (std::size_t column = 0; column < 4; ++column) frame[row][column] = to_float(bone.rows[row][column]);
            }
        }
        const auto place = [&frame](const assets::Vec3f& point) {
            space::Vec3d placed{};
            for (std::size_t row = 0; row < 3; ++row) {
                placed[row] = frame[row][0] * point.x + frame[row][1] * point.y + frame[row][2] * point.z + frame[row][3];
            }
            return placed;
        };
        const auto first = result.size();
        append_triangles(mesh, place, result);
        if (bones != nullptr) bones->insert(bones->end(), result.size() - first,
            mesh.bone < 0 ? 0U : static_cast<std::uint32_t>(mesh.bone));
    }
    return result;
}

// BP-63: every entry of a type-list tag: each of its tags (in XML order), split on commas and
// white space.
[[nodiscard]] std::vector<std::string> type_list(const data::EffectiveObject& object, const std::string_view name) {
    std::vector<std::string> result;
    for (const data::EffectiveValue& value : object.values) {
        if (lower(value.value.name) != lower(name)) continue;
        std::string token;
        const auto flush = [&] {
            if (!token.empty()) result.push_back(token);
            token.clear();
        };
        for (const char character : value.value.raw_text) {
            if (character == ',' || std::isspace(static_cast<unsigned char>(character))) flush();
            else token.push_back(character);
        }
        flush();
    }
    return result;
}
} // namespace

// PS-45 uses binary32 equality, so the Q24 XML reader would lose a boundary.
// Use the locale-independent numeric-prefix pattern of the UI XML readers.
float particle_detail_threshold(const data::EffectiveObject& object) {
    const auto threshold = object.single("No_Particle_Below_Detail_Level");
    if (!threshold) return 0.0F;
    data::tag_trace::used(threshold->value);
    auto text = core::trim_view(threshold->value.raw_text);
    if (!text.empty() && text.front() == '+') text.remove_prefix(1);
    float value{};
    const auto parsed = eawr::core::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc::result_out_of_range) return value;

    // from_chars leaves its output unchanged on overflow AND underflow. Preserve
    // their C float-read admission outcomes without consulting the process locale.
    std::istringstream input{std::string(text)};
    input.imbue(std::locale::classic());
    long double wide{};
    input >> wide;
    constexpr auto limit = static_cast<long double>(std::numeric_limits<float>::max());
    if (wide > limit) return std::numeric_limits<float>::infinity();
    if (wide < -limit) return -std::numeric_limits<float>::infinity();
    return static_cast<float>(wide);
}

const assets::Texture* BattleEffectsData::resolve_texture(const std::string_view authored) {
    const std::size_t slash = authored.find_last_of("/\\");
    const std::string name = lower(slash == std::string_view::npos ? authored : authored.substr(slash + 1));
    auto found = textures_.find(name);
    if (found == textures_.end()) {
        std::optional<assets::Texture> decoded;
        if (const auto ahead = ahead_textures_.find(name); ahead != ahead_textures_.end()) {
            decoded = std::move(ahead->second);
            ahead_textures_.erase(ahead);
        } else {
            decoded = decode_particle_texture(name);
        }
        found = textures_.emplace(name, std::move(decoded)).first;
    }
    return found->second ? &*found->second : nullptr;
}

std::optional<assets::Texture> BattleEffectsData::decode_particle_texture(const std::string& name) const {
    return load_authored_particle_texture(*filesystem_, name, "battle effect");
}

void BattleEffectsData::prepare_effect_constants() {
    laser_scales_ = presentation_constants::load_lasers(*filesystem_);
    if (auto constants = data::load_document(*filesystem_, "data/xml/gameconstants.xml")) {
        // OF-01/02: retain the authored effects and space scale, including mod overrides.
        constexpr std::array<std::string_view, 4> tags{"GUI_Move_Command_Ack_Effect",
            "GUI_Double_Click_Move_Command_Ack_Effect", "GUI_Attack_Move_Command_Ack_Effect",
            "GUI_Guard_Move_Command_Ack_Effect"};
        for (const auto& child : constants.value().root.children) {
            for (std::size_t index = 0; index < tags.size(); ++index) {
                if (lower(child.name) != lower(tags[index])) continue;
                data::tag_trace::used(child);
                move_particles_[index] = trim(child.raw_text);
            }
            if (lower(child.name) == "gui_move_acknowledge_scale_space") {
                data::tag_trace::used(child);
                const auto values = numbers(child.raw_text);
                if (!values.empty() && values.front() > 0.0F) move_scale_ = values.front();
            }
        }
        for (const auto& particle : move_particles_) {
            const auto* type = particle_type(particle);
            if (!type || !type->system) continue;
            for (const auto& emitter : type->system->emitters) {
                static_cast<void>(resolve_texture(emitter.color_texture));
                if (!emitter.normal_texture.empty()) static_cast<void>(resolve_texture(emitter.normal_texture));
            }
        }
        for (std::size_t index = 0; index < hero_beams_.size(); ++index) {
            auto& look = hero_beams_[index];
            const std::string prefix = index == 0 ? "Energy_Beam_" : "Tractor_Beam_";
            for (const auto& child : constants.value().root.children) {
                if (lower(child.name) == lower(prefix + "Texture")) {
                    data::tag_trace::used(child); look.texture = trim(child.raw_text);
                } else if (lower(child.name) == lower(prefix + "Width")) {
                    data::tag_trace::used(child);
                    const auto values = numbers(child.raw_text);
                    if (!values.empty()) look.width = std::max(0.0F, values.front());
                } else if (lower(child.name) == lower(prefix + "Color")) {
                    data::tag_trace::used(child);
                    const auto values = numbers(child.raw_text);
                    // TBF-01: these authored channels are bytes, not HDR multipliers.
                    const auto channel = [](const float value) { return std::clamp(value, 0.0F, 255.0F) / 255.0F; };
                    if (values.size() >= 3) look.colour = {channel(values[0]), channel(values[1]), channel(values[2]),
                        values.size() >= 4 ? channel(values[3]) : 1.0F};
                } else if (index == 1 && lower(child.name) == lower(prefix + "Frames")) {
                    data::tag_trace::used(child);
                    const std::string value = trim(child.raw_text);
                    std::int32_t frames{};
                    const auto parsed = eawr::core::from_chars(value.data(), value.data() + value.size(), frames);
                    if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) look.frames = frames;
                }
            }
        }
    }
}

template <typename LookOf>
void BattleEffectsData::prepare_unit_looks(const units::UnitTables& tables, const sim::tactical::CombatTable& combat, LookOf& look_of,
                                           const scene::VfsAssetCache::StoreHandle& store, const viewer::AheadControl* control,
                                           const unsigned model_readers) {
    scene::VfsAssetCache model_cache(*filesystem_, store);
    // Reading, parsing and building the models is nearly all of this job's time. The readers do it into the same store, in
    // the order the loop below asks and inside ModelPrefetch's window; a model none of them has yet is this thread's own.
    models_ahead_ = {};
    std::unique_ptr<scene::ModelPrefetch> readers;
    if (model_readers != 0) {
        scene::ModelPrefetchOptions options;
        options.fixed_readers = model_readers;
        options.store = store;
        try {
            readers = std::make_unique<scene::ModelPrefetch>(*filesystem_, options);
            for (const units::UnitType& type : tables.units) readers->offer(type.model_path);
        } catch (const std::exception&) {
            readers.reset(); // no reader threads: this one reads every model
        }
    }
    std::map<std::string, std::map<tactical::TypeId, std::string>> lucky_projectiles;
    for (const auto& holder : tables.units) {
        const auto& abilities = holder.kind == units::UnitKind::squadron ? holder.team_abilities : holder.abilities;
        for (const auto& ability : abilities) {
            if (tactical::ability_kind(ability.type) != tactical::AbilityKind::lucky_shot || ability.projectile_override.empty()) continue;
            if (holder.kind != units::UnitKind::squadron) lucky_projectiles[holder.id].insert_or_assign(battle::type_id(holder.id), ability.projectile_override);
            else for (const auto& member : holder.members)
                if (member.craft_index < tables.units.size())
                    lucky_projectiles[tables.units[member.craft_index].id].insert_or_assign(battle::type_id(holder.id), ability.projectile_override);
        }
    }
    std::map<std::string, std::string> ability_projectiles;
    for (const units::UnitType& squadron : tables.units) {
        if (squadron.kind != units::UnitKind::squadron) continue;
        for (const units::Ability& ability : squadron.team_abilities) {
            if (ability.type != "ION_CANNON_SHOT" || ability.projectile_override.empty()) continue;
            for (const units::SquadronMember& member : squadron.members) {
                if (member.craft_index >= tables.units.size()) continue;
                ability_projectiles.emplace(tables.units[member.craft_index].id, ability.projectile_override);
            }
        }
    }
    // One hit shape per model, and per model's SHIELD mesh alone: many unit types are variants of one model.
    std::map<std::pair<std::string, bool>, std::shared_ptr<const CollisionLook>> collision_looks;
    const auto collision_look = [&](const std::string& path, const assets::Model& model, const bool shield_only) {
        auto& entry = collision_looks[{path, shield_only}];
        if (!entry) {
            auto built = std::make_shared<CollisionLook>();
            auto triangles = collision_triangles(model, shield_only, &built->bones);
            built->mesh = space::make_shield_collision_mesh(std::move(triangles));
            entry = std::move(built);
        }
        return entry;
    };
    for (const units::UnitType& type : tables.units) {
        if (control && control->stopped()) return;
        TypeLooks looks;
        if (land_muzzles_) {
            // The simulation skips unresolved positions when building its muzzle list.
            for (const auto& muzzle : type.muzzle_bones)
                if (muzzle.position) looks.land_muzzle_bones.push_back(muzzle.owner_bone_index);
        }
        // ABG-18: heal events index the runtime team handlers, not the purchase template.
        looks.healing = type.kind == units::UnitKind::squadron ? type.team_special_abilities : type.special_abilities;
        for (const auto& handler : looks.healing) {
            if (handler.kind != tactical::SpecialAbilityKind::force_healing || handler.heal_lightning.empty()
                || healing_lightning_.contains(handler.heal_lightning)) continue;
            const auto document = data::load_document(*filesystem_, "data/xml/lightningeffecttypes.xml");
            if (!document) continue;
            for (const auto& effect : document.value().root.children) {
                const auto name = std::find_if(effect.attributes.begin(), effect.attributes.end(), [](const auto& attribute) {
                    return lower(attribute.name) == "name";
                });
                if (name == effect.attributes.end() || lower(name->value) != lower(handler.heal_lightning)) continue;
                HealLightning look;
                const auto read = [&](const std::string_view tag_name) {
                    for (const auto& child : effect.children) if (lower(child.name) == lower(tag_name)) {
                        data::tag_trace::used(child); return numbers(child.raw_text);
                    }
                    return std::vector<float>{};
                };
                const auto scalar = [&](const std::string_view tag_name) { const auto v = read(tag_name); return v.empty() ? 0.0F : v[0]; };
                for (const auto& child : effect.children) if (lower(child.name) == "texture_name") {
                    data::tag_trace::used(child); look.texture = trim(child.raw_text);
                }
                look.width_min = scalar("Width_Min"); look.width_max = scalar("Width_Max");
                look.fade_min = scalar("Fadeout_Time_Min"); look.fade_max = scalar("Fadeout_Time_Max");
                look.interval_min = scalar("Bolt_Creation_Interval_Min"); look.interval_max = scalar("Bolt_Creation_Interval_Max");
                look.detail = static_cast<std::uint32_t>(std::clamp(scalar("Detail"), 1.0F, 64.0F));
                look.bolts = static_cast<std::uint32_t>(std::clamp(scalar("Number_Bolts"), 0.0F, 128.0F));
                const auto displacement = read("Displace");
                for (std::size_t i = 0; i < std::min(displacement.size(), look.displacement.size()); ++i) look.displacement[i] = displacement[i];
                const auto colour = [&](const std::string_view tag_name) {
                    const auto v = read(tag_name);
                    return v.size() >= 4 ? particles::Color{v[0] / 255.0F, v[1] / 255.0F, v[2] / 255.0F, v[3] / 255.0F} : particles::Color{};
                };
                look.start = colour("Color_Start"); look.end = colour("Color_End");
                healing_lightning_.emplace(handler.heal_lightning, std::move(look));
            }
        }
        if (type.ranged_target_z_adjust) looks.target_height = to_float(*type.ranged_target_z_adjust);
        for (const auto& special : type.special_abilities) {
            if (special.kind != tactical::SpecialAbilityKind::corrupt_systems) continue;
            looks.corrupt_target_particle = special.corrupt_target_particle;
            looks.corrupt_owner_particle = special.corrupt_owner_particle;
        }
        for (std::size_t index = 0; index < type.death_projectiles.size(); ++index) {
            looks.weapons.emplace(tactical::death_projectile_slot_flag | static_cast<std::uint32_t>(index),
                look_of(type.death_projectiles[index]));
        }
        // RP-09: the station's retreat explosion is looked up by its own weapon slot.
        if (!type.retreat_self_destruct.empty())
            looks.weapons.emplace(tactical::retreat_explosion_slot_flag, look_of(type.retreat_self_destruct));
        for (const auto& ability : type.abilities)
            if (ability.type == "REPLENISH_WINGMEN") looks.replenish_particle = ability.replenish_particle;
            else if (ability.type == "LURE") looks.lure_particle = ability.lure_particle;
            else if (ability.type == "CONCENTRATE_FIRE") {
                looks.concentrate_particle = ability.concentrate_particle;
                if (const auto particle = catalog_->resolve(looks.concentrate_particle, data::Category::game_object); particle) {
                    const auto authored_scale = numbers(tag(particle.value(), "Scale_Factor"));
                    if (!authored_scale.empty()) looks.concentrate_scale = authored_scale.front();
                }
            }
        const tactical::CombatProfile* profile = combat.find(battle::type_id(type.id));
        const auto ability_projectile = ability_projectiles.find(type.id);
        // The shot's frame step (Max_Speed per frame), for where its flight meets a shield (BP-19).
        const auto step_of = [profile](const std::uint32_t slot) {
            if (profile == nullptr) return 0.0;
            for (const tactical::WeaponProfile& weapon : profile->weapons) {
                if (weapon.hardpoint == slot && weapon.shot) return static_cast<double>(to_float(weapon.shot->speed));
            }
            return 0.0;
        };
        for (std::size_t index = 0; index < type.hardpoints.size(); ++index) {
            const units::Hardpoint& hardpoint = type.hardpoints[index];
            if (hardpoint.weapon && !hardpoint.weapon->projectile.empty()) {
                ProjectileLook look = look_of(hardpoint.weapon->projectile);
                look.step_length = step_of(static_cast<std::uint32_t>(index));
                looks.weapons.emplace(static_cast<std::uint32_t>(index), std::move(look));
                if (!hardpoint.weapon->charged_projectile.empty()) {
                    ProjectileLook charged = look_of(hardpoint.weapon->charged_projectile);
                    if (profile) for (const auto& gun : profile->weapons)
                        if (gun.hardpoint == index && gun.charged_shot)
                            charged.step_length = static_cast<double>(to_float(gun.charged_shot->speed));
                    looks.charged_weapons.emplace(static_cast<std::uint32_t>(index), std::move(charged));
                }
                // AB-66: a weapon the simulation gave an ability shot draws it with the override's look.
                const tactical::WeaponProfile* weapon = nullptr;
                if (profile != nullptr) {
                    for (const tactical::WeaponProfile& entry : profile->weapons) {
                        if (entry.hardpoint == index && entry.ability_shot) weapon = &entry;
                    }
                }
                if (weapon != nullptr && ability_projectile != ability_projectiles.end()) {
                    ProjectileLook ability = look_of(ability_projectile->second);
                    ability.step_length = static_cast<double>(to_float(weapon->ability_shot->speed));
                    looks.ability_weapons.emplace(static_cast<std::uint32_t>(index), std::move(ability));
                }
            }
            auto object = catalog_->resolve(hardpoint.id, data::Category::hardpoint);
            looks.hardpoint_explosions.push_back(object ? tag(object.value(), "Death_Explosion_Particles") : std::string{});
        }
        if (type.weapon && !type.weapon->projectile.empty()) {
            ProjectileLook look = look_of(type.weapon->projectile);
            look.step_length = step_of(tactical::object_weapon);
            looks.weapons.emplace(tactical::object_weapon, std::move(look));
        }
        if (profile) if (const auto lucky = lucky_projectiles.find(type.id); lucky != lucky_projectiles.end()) {
            for (const auto& weapon : profile->weapons) {
                for (const auto& [holder, projectile] : lucky->second) {
                    const auto& shot = tactical::lucky_shot(weapon, holder);
                    if (!shot) continue;
                    auto look = look_of(projectile);
                    look.step_length = static_cast<double>(to_float(shot->speed));
                    looks.lucky_weapons[holder].emplace(weapon.hardpoint, std::move(look));
                }
            }
        }
        for (const units::Ability& ability : type.abilities) {
            const auto kind = tactical::ability_kind(ability.type);
            const bool focus = kind == tactical::AbilityKind::maximum_firepower;
            if ((!focus && kind != tactical::AbilityKind::barrage) || ability.projectile_override.empty() || !profile) continue;
            auto& overrides = focus ? looks.maximum_firepower_weapons : looks.barrage_weapons;
            for (const tactical::WeaponProfile& weapon : profile->weapons) {
                const auto& shot = focus ? weapon.maximum_firepower_shot : weapon.barrage_shot;
                if (!shot) continue;
                ProjectileLook look = look_of(ability.projectile_override);
                look.step_length = static_cast<double>(to_float(shot->speed));
                overrides.emplace(weapon.hardpoint, std::move(look));
            }
        }
        if (auto object = catalog_->resolve(type.id, data::Category::game_object)) {
            // Death_Explosions may list alternatives; FoC's pick among them is not modelled, the
            // first is shown (fidelity list).
            const std::string explosions = tag(object.value(), "Death_Explosions");
            looks.death_explosion = trim(std::string_view(explosions).substr(0, explosions.find(',')));
            // WLAB-70: a mine's entry is a projectile. The session creates it, and its own detonation is what shows.
            if (std::any_of(type.death_projectiles.begin(), type.death_projectiles.end(),
                    [&](const auto& name) { return lower(name) == lower(looks.death_explosion); })) looks.death_explosion.clear();
            // #447 SP-03: the explosion a craft that spins away shows when it is killed; the
            // first of a list, as for Death_Explosions.
            const std::string spin = tag(object.value(), "Spin_Away_On_Death_Explosion");
            looks.spin_explosion = trim(std::string_view(spin).substr(0, spin.find(',')));
            if (land_) {
                looks.own_wreck = lower(type.id);
                add_wreck_look(type.id);
                for (const data::EffectiveValue& entry : object.value().values) {
                    if (lower(entry.value.name) != "death_clone") continue;
                    looks.death_clones.push_back(entry.value.raw_text);
                    const auto comma = entry.value.raw_text.find(',');
                    if (comma != std::string::npos) add_wreck_look(trim(std::string_view(entry.value.raw_text).substr(comma + 1)));
                }
            }
            looks.damage_hits = type_list(object.value(), "Damage_Hit_Particles");
            looks.shield_hits = type_list(object.value(), "Shield_Hit_Particles");
            looks.asteroid_hits = type_list(object.value(), "Asteroid_Damage_Hit_Particles");
        }
        const tactical::TypeId id = battle::type_id(type.id);
        if (type.scale_factor) looks.scale = to_float(*type.scale_factor);
        // BP-17, BP-19: only a shield takes a hit whole, so only shielded types need their
        // collision meshes and whether they have a SHIELD sub-object.
        if (!type.model_path.empty()) {
            if (auto model = model_cache.shared_model(type.model_path)) {
                looks.shield_mesh = has_shield_mesh(*model.value());
                for (std::size_t bone = 0; bone < model.value()->bones.size(); ++bone)
                    looks.named_bones.emplace(lower(model.value()->bones[bone].name), static_cast<std::uint32_t>(bone));
                if (type.shielded || !looks.asteroid_hits.empty()) {
                    looks.collision = collision_look(type.model_path, *model.value(), false);
                }
                // PS-02: the event's damaged hardpoint names the contact mesh; absent mesh uses bone 0.
                for (const units::Hardpoint& hardpoint : type.hardpoints) {
                    const auto mesh = std::find_if(model.value()->meshes.begin(), model.value()->meshes.end(),
                        [&](const assets::Mesh& entry) { return lower(entry.name) == lower(hardpoint.collision_mesh); });
                    looks.hardpoint_contact_bones.push_back(mesh == model.value()->meshes.end() || mesh->bone < 0
                        ? 0U : static_cast<std::uint32_t>(mesh->bone));
                }
                if (!looks.asteroid_hits.empty() || !looks.shield_hits.empty()) looks.asteroid_collision =
                    collision_look(type.model_path, *model.value(), looks.shield_mesh);
            } else {
                unresolved_.push_back("model " + type.model_path + ": " + core::format_diagnostic(model.error()));
            }
            if (readers) readers->taken(type.model_path);
            shield_meshes_[type.id] = {looks.shield_mesh, looks.collision ? looks.collision->mesh.triangles.size() : 0U};
        }
        looks.hardpoint_points.assign(type.hardpoints.size(), sim::math::Vec3{});
        if (profile != nullptr) {
            for (const tactical::TargetHardpoint& point : profile->hardpoints) {
                if (point.hardpoint < looks.hardpoint_points.size()) looks.hardpoint_points[point.hardpoint] = point.position;
            }
        }
        for (const auto& nested : type.special_abilities) {
            if (nested.kind == tactical::SpecialAbilityKind::blast && nested.charged_blast) {
                looks.blast_charging_particle = nested.charged_blast->charging_effect;
                looks.blast_charged_particle = nested.charged_blast->charged_effect;
            }
            if (nested.kind == tactical::SpecialAbilityKind::laser_defense) {
                // WLD-12: the beam's authored look; the origin is the bone nearest the shot at draw time.
                auto& defence = looks.defence;
                defence.texture = nested.defence_beam_texture;
                defence.width = std::max(0.0F, to_float(nested.defence_beam_width));
                const auto channel = [&](const std::size_t index) { return static_cast<float>(nested.defence_colour[index]) / 255.0F; };
                defence.colour = {channel(0), channel(1), channel(2), channel(3)};
                defence.frames = nested.defence_beam_frames;
                if (!type.model_path.empty()) {
                    if (auto model = model_cache.shared_model(type.model_path)) {
                        const auto frames = units::bind_frames(*model.value());
                        if (frames) for (const auto& name : nested.defence_bones) {
                            for (std::size_t bone = 0; bone < model.value()->bones.size(); ++bone) {
                                if (lower(model.value()->bones[bone].name) != lower(name)) continue;
                                const auto& frame = frames.value()[bone];
                                // Keep bind points in model space; the zap consumer applies the quarter turn.
                                defence.bones.push_back({to_float(frame.rows[0][3]) * looks.scale,
                                    to_float(frame.rows[1][3]) * looks.scale, to_float(frame.rows[2][3]) * looks.scale});
                                break;
                            }
                        }
                    }
                }
                continue;
            }
            if (nested.kind != tactical::SpecialAbilityKind::energy_weapon && nested.kind != tactical::SpecialAbilityKind::tractor_beam
                && nested.kind != tactical::SpecialAbilityKind::leech_shields
                && nested.kind != tactical::SpecialAbilityKind::super_laser) continue;
            // WSPL-06: the super laser draws as a textured beam, like the shield leech's.
            const auto beam = nested.kind == tactical::SpecialAbilityKind::energy_weapon ? 0U
                : (nested.kind == tactical::SpecialAbilityKind::leech_shields
                    || nested.kind == tactical::SpecialAbilityKind::super_laser) ? 2U : 1U;
            if (beam == 2) {
                auto& look = leech_beams_[id];
                look.texture = nested.leech_texture;
                look.width = to_float(nested.leech_beam_width);
                look.frames = static_cast<std::int32_t>(nested.leech_beam_frames);
                const auto& c = nested.leech_colour;
                look.colour = {c[0] / 255.0F, c[1] / 255.0F, c[2] / 255.0F, c[3] / 255.0F};
                if (nested.kind == tactical::SpecialAbilityKind::super_laser) looks.laser_owner_particle = nested.beam_owner_particle;
                else looks.leech_effect = nested.leech_effect;
            }
            if (beam == 0) looks.energy_owner_particle = nested.beam_owner_particle;
            // TBF-05: tractor uses the conventional model socket, not Beam_Bone_Name.
            const auto origin_bone = beam == 1 ? std::string{"HP_trac_bone"} : nested.beam_owner_bone;
            if (!origin_bone.empty() && !type.model_path.empty()) {
                if (auto model = model_cache.shared_model(type.model_path)) {
                    const auto frames = units::bind_frames(*model.value());
                    if (frames) for (std::size_t bone = 0; bone < model.value()->bones.size(); ++bone) {
                        if (lower(model.value()->bones[bone].name) != lower(origin_bone)) continue;
                        const auto& frame = frames.value()[bone];
                        looks.beam_bones[beam] = static_cast<std::uint32_t>(bone);
                        // live_model_point applies the model quarter-turn; keep this fallback in asset space.
                        looks.beam_origins[beam] = {to_float(frame.rows[0][3]) * looks.scale,
                            to_float(frame.rows[1][3]) * looks.scale, to_float(frame.rows[2][3]) * looks.scale};
                        break;
                    }
                }
            }
            if (beam != 0) {
                auto& lightning = (beam == 2 ? leech_beams_[id] : hero_beams_[beam]).lightning;
                const std::string effect_name = beam == 1 ? "Tractor_Beam" : nested.leech_lightning;
                load_lightning(effect_name, lightning);
            }
        }
        // ABG-19: ROOT is a name, not a fixed bone index; resolve once for this model.
        if (const auto root = looks.named_bones.find("root"); root != looks.named_bones.end()) looks.root_bone = root->second;
        // ABG-06: owner candidates are invariant for this model; choose once, in authored order.
        for (const auto& handler : looks.healing) {
            std::uint32_t chosen = looks.root_bone;
            std::string_view remaining = handler.heal_owner_bone;
            constexpr std::string_view separators = ", \t\r\n\v\f";
            for (;;) {
                const auto first = remaining.find_first_not_of(separators);
                if (first == std::string_view::npos) break;
                remaining.remove_prefix(first);
                const auto end = remaining.find_first_of(separators);
                const auto candidate = looks.named_bones.find(lower(remaining.substr(0, end)));
                if (candidate != looks.named_bones.end()) { chosen = candidate->second; break; }
                if (end == std::string_view::npos) break;
                remaining.remove_prefix(end);
            }
            looks.healing_owner_bones.push_back(chosen);
        }
        types_.emplace(id, std::move(looks));
    }
    if (readers) {
        readers->finish();
        models_ahead_ = readers->stats();
    }
}

void BattleEffectsData::add_wreck_look(const std::string& type) {
    const auto [entry, added] = wrecks_.try_emplace(lower(type));
    if (!added) return;
    const auto object = catalog_->resolve_shared(type, data::Category::game_object);
    if (!object) return;
    const auto number = [&](const std::string_view name, const double fallback) {
        const auto values = numbers(tag(*object.value(), name));
        return values.empty() ? fallback : static_cast<double>(values.front());
    };
    WreckLook& look = entry->second;
    // The first of a list, as for the unit's own Death_Explosions.
    if (const auto names = type_list(*object.value(), "Death_Explosions"); !names.empty()) look.start_explosion = names.front();
    if (const auto names = type_list(*object.value(), "Death_Explosions_End"); !names.empty()) look.end_explosion = names.front();
    look.height = number("Ranged_Target_Z_Adjust", 0.0);
    const double scale = number("Scale_Factor", 1.0);
    look.extent = {std::max(0.0, number("Custom_Hard_XExtent", 0.0)) * scale,
        std::max(0.0, number("Custom_Hard_YExtent", 0.0)) * scale};
}

std::vector<const std::string*> BattleEffectsData::prewarm_references() const {
    std::vector<const std::string*> result;
    const auto warm = [&result](const std::string& name) { result.push_back(&name); };
    for (const auto& name : move_particles_) warm(name);
    for (const auto& entry : status_particles_) { warm(entry.second.weaken); warm(entry.second.attached); }
    for (const auto& entry : combat_mod_particles_) warm(entry.second);
    for (const auto& entry : land_casts_) { warm(entry.second.target_particle); warm(entry.second.owner_particle); }
    for (const auto& entry : land_ability_looks_) {
        warm(entry.second.owner_particle);
        // The model's particle children are loaded with it, under names of their own.
        const auto type = particle_types_.find(entry.second.owner_particle);
        if (type == particle_types_.end() || !type->second.model) continue;
        const std::string prefix = type->first + '/';
        for (auto child = particle_types_.lower_bound(prefix); child != particle_types_.end() && child->first.starts_with(prefix); ++child)
            warm(child->first);
    }
    for (const auto& entry : wrecks_) { warm(entry.second.start_explosion); warm(entry.second.end_explosion); }
    for (const auto& entry : types_) {
        const auto& looks = entry.second;
        std::vector<const std::map<std::uint32_t, ProjectileLook>*> modes{&looks.weapons, &looks.ability_weapons,
                &looks.barrage_weapons, &looks.maximum_firepower_weapons, &looks.charged_weapons};
        for (const auto& [holder, weapons] : looks.lucky_weapons) modes.push_back(&weapons);
        for (const auto* weapons : modes) {
            for (const auto& weapon : *weapons) {
                const auto& look = weapon.second;
                for (const auto* name : {&look.detonation, &look.lifetime_detonation, &look.ground_detonation,
                        &look.death_explosion, &look.armor_reduced, &look.shield_absorbed}) warm(*name);
            }
        }
        for (const auto* name : {&looks.death_explosion, &looks.spin_explosion, &looks.leech_effect, &looks.laser_owner_particle,
                &looks.energy_owner_particle, &looks.replenish_particle, &looks.corrupt_target_particle,
                &looks.corrupt_owner_particle, &looks.lure_particle, &looks.concentrate_particle, &looks.blast_charging_particle,
                &looks.blast_charged_particle}) warm(*name);
        for (const auto* names : {&looks.hardpoint_explosions, &looks.damage_hits,
                &looks.shield_hits, &looks.asteroid_hits}) {
            for (const auto& name : *names) warm(name);
        }
        for (const auto& handler : looks.healing) {
            warm(handler.heal_particle);
            warm(handler.heal_owner_particle);
        }
    }
    return result;
}

void BattleEffectsData::decode_prewarm_textures(const viewer::AheadControl* control) {
    // The texture half of prewarm_effect_programs, for the data thread: the same references, the same textures, decoded
    // into the side table instead of the backend's cache. Definitions loaded only for this pass are dropped again.
    // The prewarm skips every reference once the backend holds its program limit; this pass keeps the same count (the
    // backend's own budget class, fed the plans' programs in the same order), so it decodes nothing the prewarm will
    // never ask for. This backend has no fog callbacks, which is the fog state material_for is asked with.
    std::set<std::string> seen;
    detail::ParticleProgramWarmBudget programs;
    for (const std::string* const reference : prewarm_references()) {
        if (control && control->stopped()) return;
        const std::string& name = *reference;
        if (name.empty() || !seen.insert(name).second) continue;
        if (programs.full()) break;
        const bool cached = particle_types_.contains(name);
        const auto* type = particle_type(name);
        const auto ahead = [this, control](const std::string& authored) {
            if (control && control->stopped()) return;
            const std::size_t slash = authored.find_last_of("/\\");
            const std::string key = lower(slash == std::string::npos ? authored : authored.substr(slash + 1));
            if (textures_.find(key) != textures_.end() || ahead_textures_.find(key) != ahead_textures_.end()) return;
            ahead_textures_.emplace(key, decode_particle_texture(key));
        };
        if (type != nullptr && type->system) {
            for (const auto& plan : particles::plan_system(*type->system)) {
                if (!plan.drawable) continue;
                const auto material = GodotParticleBackend::material_for(plan, false);
                if (validate_material(material) && programs.admits(material.program)) programs.commit(material.program);
                ahead(plan.texture);
                if (plan.blend == particles::Blend::bump_alpha && !plan.normal_texture.empty()) ahead(plan.normal_texture);
            }
        }
        if (type != nullptr && type->model) for (const auto& mesh : type->model->meshes) ahead(mesh.texture);
        if (!cached) particle_types_.erase(name);
    }
}

void BattleEffects::prewarm_effect_programs() {
    // Warm programs from the references this battle's loaded looks actually use.
    // Resource holds are bounded by the backend; definitions decoded only for
    // this pass are released so the lazy CPU effect cache does not grow here.
    const auto warm_start = std::chrono::steady_clock::now();
    std::set<std::string_view> seen;
    const auto warm = [&](const std::string& name) {
        if (name.empty() || !seen.emplace(name).second) return;
        if (!backend_->begin_prewarm_reference()) return;
        const bool cached = particle_types_.contains(name);
        const auto lookup_start = std::chrono::steady_clock::now();
        const auto* type = particle_type(name);
        backend_->record_prewarm_lookup(std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - lookup_start).count(), !cached && type != nullptr && bool(type->system));
        if (type != nullptr && type->system) {
            for (const auto& plan : particles::plan_system(*type->system)) {
                if (!plan.drawable) continue;
                static_cast<void>(backend_->prewarm_program(plan));
                // MT-03: every texture this battle's effects can draw is decoded, and its mip chain completed, here, so
                // the first detonation or hit in the battle only takes a cache hit.
                static_cast<void>(resolve_texture(plan.texture));
                if (plan.blend == particles::Blend::bump_alpha && !plan.normal_texture.empty())
                    static_cast<void>(resolve_texture(plan.normal_texture));
            }
        }
        if (type != nullptr && type->model) for (const auto& mesh : type->model->meshes) {
            static_cast<void>(backend_->prewarm_program(effect_mesh_plan(mesh.texture)));
            static_cast<void>(resolve_texture(mesh.texture));
        }
        if (!cached) particle_types_.erase(name);
    };
    for (const std::string* const reference : prewarm_references()) warm(*reference);
    backend_->finish_program_prewarm(std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - warm_start).count());
}

void BattleEffects::prepare(const units::UnitTables& tables, const tactical::CombatTable& combat) {
    prepare_data(tables, combat);
    finish_prepare();
}

bool BattleEffects::prepare_death_effects(const std::set<tactical::TypeId>& types, const ParticleWorkers& workers) {
    // The general program pass drops its temporary definitions. Keep just the
    // explosions on the placed structures themselves. Separate death clones
    // have their own models and are outside this pass.
    std::vector<particles::EmitterRenderPlan> plans;
    const auto collect = [&] {
        std::set<std::string_view> seen;
        for (const auto id : types) {
            const auto found = types_.find(id);
            if (found == types_.end()) continue;
            const auto& name = found->second.death_explosion;
            if (name.empty() || !seen.insert(name).second) continue;
            const auto* type = particle_type(name);
            if (!type || !type->system) continue;
            for (auto& plan : particles::plan_system(*type->system)) {
                if (!plan.drawable) continue;
                static_cast<void>(resolve_texture(plan.texture));
                if (plan.blend == particles::Blend::bump_alpha && !plan.normal_texture.empty())
                    static_cast<void>(resolve_texture(plan.normal_texture));
                plans.push_back(std::move(plan));
            }
        }
        return true;
    };
    if (workers.start_job(collect)) {
        if (!workers.join_job()) return false;
    } else collect();
    for (const auto& plan : plans) {
        if (!backend_->prewarm_resources(plan)) static_cast<void>(backend_->prewarm_program(plan));
    }
    return true;
}

void BattleEffectsData::prepare_data(const units::UnitTables& tables, const tactical::CombatTable& combat,
                                     const scene::VfsAssetCache::StoreHandle& store, viewer::AheadControl* control,
                                     const unsigned model_readers) {
    core::load_profile::Scope load_scope(core::load_profile::Phase::particles);
    prepare_effect_constants();
    const auto look_of = [&](const std::string& projectile) {
        ProjectileLook look;
        look.projectile = projectile;
        auto object = catalog_->resolve(projectile, data::Category::game_object);
        if (!object) {
            unresolved_.push_back("projectile " + projectile + ": " + core::format_diagnostic(object.error()));
            return look;
        }
        const data::EffectiveObject& value = object.value();
        const auto behaviours = type_list(value, "Behavior");
        look.hide_when_fogged = std::any_of(behaviours.begin(), behaviours.end(),
            [](const auto& name) { return lower(name) == "hide_when_fogged"; });
        look.immediate_fog = truthy(tag(value, "Last_State_Visible_Under_FOW"));
        const auto visible_to_enemy = tag(value, "Model_Visible_To_Enemy");
        look.visible_to_enemy = visible_to_enemy.empty() || truthy(visible_to_enemy);
        // BP-01: Projectile_Custom_Render 1 is the laser beam, 2 the laser kite; anything else
        // draws the battle domain's model tag.
        const int custom = presentation_constants::custom_render(tag(value, "Projectile_Custom_Render"));
        look.render = custom == 1 ? Render::beam : custom == 2 ? Render::kite
            : live::battle_model_name(tag(value, "Land_Model_Name"), tag(value, "Space_Model_Name"), land_).empty()
                ? Render::none : Render::model;
        const auto width = numbers(tag(value, "Projectile_Width"));
        const auto length_value = numbers(tag(value, "Projectile_Length"));
        const auto slot = numbers(tag(value, "Projectile_Texture_Slot"));
        const auto colour = numbers(tag(value, "Projectile_Laser_Color"));
        if (!width.empty()) look.width = width.front();
        if (!length_value.empty()) look.length = length_value.front();
        if (slot.size() >= 2) look.slot = {slot[0], slot[1]};
        if (colour.size() >= 4) look.colour = {colour[0] / 255.0F, colour[1] / 255.0F, colour[2] / 255.0F, colour[3] / 255.0F};
        look.detonation = tag(value, "Projectile_Object_Detonation_Particle");
        look.lifetime_detonation = tag(value, "Projectile_Lifetime_Detonation_Particle");
        look.ground_detonation = tag(value, "Projectile_Ground_Detonation_Particle");
        const auto death_explosions = type_list(value, "Death_Explosions");
        if (!death_explosions.empty()) look.death_explosion = death_explosions.front();
        look.armor_reduced = tag(value, "Projectile_Object_Armor_Reduced_Detonation_Particle");
        look.shield_absorbed = tag(value, "Projectile_Absorbed_By_Shields_Particle");
        return look;
    };
    for (const auto& projectile : tables.projectiles)
        if (projectile.combat_mod.enabled && !projectile.combat_mod_effect.empty())
            combat_mod_particles_[projectile.combat_mod.key] = projectile.combat_mod_effect;
    for (const auto& type : tables.units) for (const auto& ability : type.abilities) {
        if (ability.spawned_object.empty()) continue;
        const auto id = battle::type_id(ability.spawned_object);
        types_[id].weapons.emplace(tactical::object_weapon, look_of(ability.spawned_object));
        if (ability.spawned_projectile_index < tables.projectiles.size()) {
            const auto& projectile = tables.projectiles[ability.spawned_projectile_index];
            status_particles_[id] = live::status_particle_names(projectile.weaken, projectile.invulnerability, projectile.heal);
        }
    }
    // #862 (space-abilities AB-60, AB-66): the craft of a squadron whose team holds
    // ION_CANNON_SHOT fire its Projectile_Types_Override while it is on; craft type -> projectile.
    for (const units::UnitType& type : tables.units) {
        if (!type.cluster_bomb) continue;
        // WCB-01: the real bomb authors object death effects for either terminal path.
        auto look = look_of(type.cluster_bomb->bomb_type);
        if (look.detonation.empty()) look.detonation = look.death_explosion;
        if (look.lifetime_detonation.empty()) look.lifetime_detonation = look.death_explosion;
        types_[battle::type_id(type.cluster_bomb->bomb_type)].weapons.emplace(tactical::object_weapon,
            std::move(look));
    }
    const auto looks_began = std::chrono::steady_clock::now();
    prepare_unit_looks(tables, combat, look_of, store, control, model_readers);
    for (const auto& [key, authored] : live::land_cast_looks(tables)) {
        auto& look = land_casts_.insert_or_assign(key, *authored).first->second;
        look.source_bone = lower(look.source_bone);
        look.target_bone = lower(look.target_bone);
        for (auto* bones : {&look.owner_bones, &look.target_bones}) for (auto& bone : *bones) bone = lower(bone);
        if (!look.lightning.empty()) load_lightning(look.lightning, land_beams_[look.lightning]);
    }
    if (land_) for (const auto& type : tables.units) for (const auto& row : type.land_ability_sounds) {
        if (row.look.owner_particle.empty()) continue;
        auto& look = land_ability_looks_.insert_or_assign({battle::type_id(type.id), row.kind}, row.look).first->second;
        for (auto& bone : look.owner_bones) bone = lower(bone);
        static_cast<void>(particle_type(look.owner_particle)); // kept: the first cast must not read a model
    }
    model_looks_ms_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - looks_began).count();
    model_looks_digest_ = model_looks_digest();
    if (control) control->inputs_read();
    // The prewarm's texture decodes (and mip chains) happen here, on the data thread; finish_prepare only takes them.
    decode_prewarm_textures(control);
}

void BattleEffectsData::load_lightning(const std::string& effect_name, HeroBeamLook::Lightning& lightning) const {
    if (effect_name.empty() || !lightning.name.empty()) return;
    const auto document = data::load_document(*filesystem_, "data/xml/lightningeffecttypes.xml");
    if (!document) return;
    for (const auto& effect : document.value().root.children) {
        const auto name = std::find_if(effect.attributes.begin(), effect.attributes.end(), [](const auto& attribute) {
            return lower(attribute.name) == "name";
        });
        if (name == effect.attributes.end() || lower(name->value) != lower(effect_name)) continue;
        lightning.name = effect_name;
        const auto text = [&](const std::string_view key) {
            for (const auto& child : effect.children) if (lower(child.name) == lower(key)) {
                data::tag_trace::used(child); return trim(child.raw_text);
            }
            return std::string{};
        };
        const auto scalar = [&](const std::string_view key, const float fallback) {
            const auto values = numbers(text(key)); return values.empty() ? fallback : values.front();
        };
        // TBF-07: defaults are engine defaults, not bounds inferred from retail data.
        // TBF-09: the definition is read, but the retail draw resolves this
        // conventional texture through the active data stack for every bolt.
        static_cast<void>(text("Texture_Name"));
        lightning.texture = "lightning_default.tga";
        lightning.width_min = scalar("Width_Min", 20.0F); lightning.width_max = scalar("Width_Max", 5.0F);
        lightning.fade_min = scalar("Fadeout_Time_Min", 3.0F); lightning.fade_max = scalar("Fadeout_Time_Max", 1.0F);
        lightning.interval_min = scalar("Bolt_Creation_Interval_Min", 0.05F);
        lightning.interval_max = scalar("Bolt_Creation_Interval_Max", 0.3F);
        lightning.detail = scalar("Detail", 10.0F);
        lightning.count = static_cast<std::uint32_t>(std::clamp(static_cast<double>(scalar("Number_Bolts", 10.0F)),
            0.0, static_cast<double>(std::numeric_limits<std::uint32_t>::max())));
        lightning.cycles = scalar("Cycles_Per_Distance", 0.0F);
        lightning.rotations = scalar("Rotations_Per_Second", 0.0F);
        lightning.radius = scalar("Radius", 0.0F);
        lightning.repeat = scalar("Texture_Repeat", 0.0F); lightning.scroll = scalar("Texture_Scroll", 0.0F);
        lightning.update_all = truthy(text("Update_All")); lightning.replace_faded = truthy(text("Replace_Faded"));
        const auto displacement = numbers(text("Displace"));
        for (std::size_t axis = 0; axis < 3; ++axis)
            lightning.displacement[axis] = std::clamp(axis < displacement.size() ? displacement[axis] : 0.4F, 0.0F, 1.0F);
        const auto colour = [&](const std::string_view key, const particles::Color fallback) {
            const auto v = numbers(text(key));
            return v.size() >= 4 ? particles::Color{v[0] / 255.0F, v[1] / 255.0F, v[2] / 255.0F, v[3] / 255.0F} : fallback;
        };
        lightning.start = colour("Color_Start", {100.0F / 255.0F, 100.0F / 255.0F, 1.0F, 1.0F});
        lightning.end = colour("Color_End", {0.0F, 0.0F, 0.0F, 0.0F});
        break;
    }
}

std::uint64_t BattleEffectsData::model_looks_digest() const {
    std::uint64_t hash = 14695981039346656037ULL;
    const auto number = [&hash](const std::uint64_t value) {
        hash = (hash ^ value) * 1099511628211ULL;
        hash ^= hash >> 32U;
    };
    const auto text = [&](const std::string_view value) {
        number(value.size());
        for (const char character : value) number(static_cast<std::uint8_t>(character));
    };
    const auto real = [&](const double value) { number(std::bit_cast<std::uint64_t>(value)); };
    const auto point = [&](const space::Vec3d& value) { for (const double axis : value) real(axis); };
    const auto collision = [&](const std::shared_ptr<const CollisionLook>& look) {
        number(look ? 1U : 0U);
        if (!look) return;
        number(look->mesh.triangles.size());
        for (const auto& triangle : look->mesh.triangles) { point(triangle.a); point(triangle.b); point(triangle.c); }
        number(look->mesh.chunks.size());
        point(look->mesh.centre);
        real(look->mesh.radius);
        number(look->bones.size());
        for (const std::uint32_t bone : look->bones) number(bone);
    };
    number(types_.size());
    for (const auto& [id, looks] : types_) {
        number(static_cast<std::uint64_t>(id));
        number(looks.shield_mesh ? 1U : 0U);
        number(looks.named_bones.size());
        for (const auto& [name, bone] : looks.named_bones) { text(name); number(bone); }
        number(looks.hardpoint_contact_bones.size());
        for (const std::uint32_t bone : looks.hardpoint_contact_bones) number(bone);
        collision(looks.collision);
        collision(looks.asteroid_collision);
    }
    number(shield_meshes_.size());
    for (const auto& [id, shield] : shield_meshes_) { text(id); number(shield.first ? 1U : 0U); number(shield.second); }
    number(unresolved_.size());
    for (const std::string& row : unresolved_) text(row);
    return hash;
}

std::string BattleEffectsData::model_looks_line() const {
    std::ostringstream out;
    out << "digest=" << std::hex << model_looks_digest_ << std::dec << " types=" << types_.size() << " unresolved=" << unresolved_.size()
        << " looks_ms=" << model_looks_ms_ << " readers=" << models_ahead_.readers << " planned=" << models_ahead_.planned
        << " served_ready=" << models_ahead_.served_ready << " served_inflight=" << models_ahead_.served_inflight
        << " served_unstarted=" << models_ahead_.served_unstarted << " held_bytes_peak=" << models_ahead_.held_bytes_peak;
    return out.str();
}

void BattleEffects::adopt(BattleEffectsData&& prepared) { static_cast<BattleEffectsData&>(*this) = std::move(prepared); }

void BattleEffects::finish_prepare() {
    heal_target_bones_.clear();
    prewarm_effect_programs();
    ahead_textures_.clear(); // what the prewarm did not ask for is decoded again on demand, as before
}

const BattleEffectsData::ParticleType* BattleEffectsData::particle_type(const std::string& name) {
    if (name.empty()) return nullptr;
    auto found = particle_types_.find(name);
    if (found != particle_types_.end()) return &found->second;
    ParticleType type;
    const auto load_system = [this](ParticleType& into) {
        if (auto bytes = filesystem_->open(into.model_path); !bytes) {
            into.cause = core::format_diagnostic(bytes.error());
        } else if (auto system = particles::load_alo(bytes.value(), into.model_path); !system) {
            into.cause = core::format_diagnostic(system.error());
        } else if (system.value().emitters.empty()) {
            into.cause = "particle system declares no emitters";
        } else {
            into.system = std::make_shared<const particles::SystemDefinition>(std::move(system).value());
        }
    };
    auto object = catalog_->resolve(name, data::Category::game_object);
    if (!object) {
        type.cause = "not in the XML catalog";
    } else {
        const std::string land_model = tag(object.value(), "Land_Model_Name");
        const std::string space_model = tag(object.value(), "Space_Model_Name");
        const std::string_view model = live::battle_model_name(land_model, space_model, land_);
        type.lifetime_frames = particle_lifetime_frames(object.value());
        type.minimum_detail = particle_detail_threshold(object.value());
        type.attached_to_collision = truthy(tag(object.value(), "Particle_Attach_To_Collision"));
        type.decoration = truthy(tag(object.value(), "Is_Decoration"));
        if (model.empty()) {
            type.cause = "no model name";
        } else {
            type.model_path = assets::resolve_model(*filesystem_, model, "battle effect particle");
            if (type.model_path.empty()) {
                type.cause = "model file not found";
            } else {
                load_system(type);
                if (!type.system) if (const auto mesh = assets::load_named_model(*filesystem_, model, "battle effect model"); mesh)
                    if (auto built = live::effect_model(mesh.value()); built && !(built->meshes.empty() && built->children.empty())) {
                        type.steps = std::make_shared<const std::vector<live::EffectStep>>(live::effect_steps(
                            dynamic_transform(object.value(), land_), scale_factor(object.value()), type.lifetime_frames));
                        for (const auto& child : built->children) {
                            ParticleType part;
                            part.lifetime_frames = type.lifetime_frames; // the children go when the object does
                            part.minimum_detail = type.minimum_detail;
                            part.surface_offset = child.surface_offset;
                            part.model_path = assets::resolve_model(*filesystem_, child.name, "battle effect model child");
                            if (part.model_path.empty()) part.cause = "model file not found";
                            else load_system(part);
                            part.surface = live::child_surface(child, part.system.get());
                            particle_types_.insert_or_assign(name + '/' + child.name, std::move(part));
                        }
                        type.model = std::make_shared<const live::EffectModel>(std::move(*built));
                        type.cause = "a mesh model: drawn as an ability's owner effect only";
                    }
            }
        }
    }
    return &particle_types_.emplace(name, std::move(type)).first->second;
}

} // namespace eawr::presentation::godot_backend
