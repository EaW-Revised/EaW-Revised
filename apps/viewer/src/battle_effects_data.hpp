#pragma once

#include "ahead_job.hpp"
#include "eawr/scene/model_prefetch.hpp"
#include "presentation_constants.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/data/xml_fwd.hpp"
#include "eawr/presentation/live/effect_model.hpp"
#include "eawr/presentation/live/land_casts.hpp"
#include "eawr/presentation/live/status_particles.hpp"
#include "eawr/presentation/particles/render.hpp"
#include "eawr/presentation/space/shield_hits.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

// The data half of the battle's effects (BattleEffects): each unit type's looks, resolved from the tables and the XML
// catalog, and the decoded textures its effects draw. Made on any thread without an engine call, for one battle: by the
// battle's own load, or ahead of Start by the skirmish preparation (battle_source_local.cpp) and then adopted.
class BattleEffectsData {
public:
    BattleEffectsData(const vfs::Vfs& filesystem, const data::Catalog& catalog) : filesystem_(&filesystem), catalog_(&catalog) {}
    BattleEffectsData(BattleEffectsData&&) = default;
    BattleEffectsData& operator=(BattleEffectsData&&) = default;
    BattleEffectsData(const BattleEffectsData&) = delete;
    BattleEffectsData& operator=(const BattleEffectsData&) = delete;
    ~BattleEffectsData() = default;

    // Never fails: what does not resolve is reported. `store`: the decoded-model store to use (null: the mount's).
    // `control` (work ahead of Start only) stops it between unit types and textures, which leaves the data partial, and is
    // told when the tables have been read for the last time. `model_readers`: threads that read the unit types' models
    // ahead of this one, which keeps its order and does everything else (0: it reads them itself). Same data either way.
    void prepare_data(const units::UnitTables& tables, const sim::tactical::CombatTable& combat,
                      const scene::VfsAssetCache::StoreHandle& store = {}, viewer::AheadControl* control = nullptr,
                      unsigned model_readers = 0);
    // One line for the log: a digest of all it took from the unit types' models, and what the readers of the last prepare_data did.
    [[nodiscard]] std::string model_looks_line() const;

    // Where a unit the local player sees stands this frame: the session's pose interpolated for
    // the frame (source units; facing yaw in degrees about +Z, forward +X).
    struct UnitFrame final {
        std::array<double, 3> position{};
        double yaw_degrees{};
        sim::tactical::TypeId type{};
        double roll_degrees{};  // bank about the forward axis (#351)
        double pitch_degrees{};  // a squadron craft's pitch (#506); zero for other units
    };

protected:
    enum class Render : std::uint8_t { none, model, beam, kite };
    struct ModelPoolBase {}; // BattleEffects::ModelPool, which only the battle itself knows
    struct ProjectileLook final {
        std::string projectile;
        ModelPoolBase* pool{};         // a model projectile's slots (pools are never removed); set by the battle, later
        Render render{Render::none};
        float width{};
        float length{};
        std::array<float, 2> slot{};
        std::array<float, 4> colour{1.0F, 1.0F, 1.0F, 1.0F};
        std::string detonation;        // Projectile_Object_Detonation_Particle
        std::string lifetime_detonation; // Projectile_Lifetime_Detonation_Particle
        std::string ground_detonation;   // Projectile_Ground_Detonation_Particle (land shots meeting the terrain)
        std::string death_explosion;    // Death_Explosions for countdown death (BP-70)
        std::string armor_reduced;     // Projectile_Object_Armor_Reduced_Detonation_Particle
        std::string shield_absorbed;   // Projectile_Absorbed_By_Shields_Particle
        double step_length{};          // the shot's Max_Speed: its frame step (0: unknown)
        bool hide_when_fogged{};
        bool immediate_fog{};
        bool visible_to_enemy{true}; // WFP-01: Model_Visible_To_Enemy
    };
    // What a shot can hit of one model, in model space (bind pose), and the bone of each triangle. Unit types with the same
    // model share it.
    struct CollisionLook final {
        space::ShieldCollisionMesh mesh;
        std::vector<std::uint32_t> bones;
    };
    struct TypeLooks final {
        std::vector<sim::tactical::SpecialAbilityProfile> healing;
        std::vector<std::uint32_t> healing_owner_bones;
        std::vector<std::optional<std::uint32_t>> land_muzzle_bones;
        std::map<std::string, std::uint32_t> named_bones;
        std::uint32_t root_bone{};
        std::array<space::Vec3d, 3> beam_origins{};
        std::array<std::optional<std::uint32_t>, 3> beam_bones{};
        double target_height{}; // Ranged_Target_Z_Adjust: how far above its position a beam end without a bone lies, as for a shot
        std::string leech_effect;
        std::string laser_owner_particle;  // WSPL-14: attached anew on every frame of the beam
        // WLD-12: LASER_DEFENSE's beam: texture, width, colour, how many logical frames it stays, and the
        // model-space bind points of its Bone_Names (the beam starts at the one nearest the shot).
        struct DefenceLook final {
            std::string texture;
            float width{};
            particles::Color colour{1.0F, 1.0F, 1.0F, 1.0F};
            std::uint32_t frames{5};
            std::vector<space::Vec3d> bones;
        } defence;
        std::string energy_owner_particle;
        std::string replenish_particle;
        std::string concentrate_particle;
        float concentrate_scale{1.0F};
        std::string corrupt_target_particle, corrupt_owner_particle;
        std::string lure_particle; // WLU-09: the LURE craft's Particle_Effect
        std::string blast_charging_particle, blast_charged_particle;
        std::map<std::uint32_t, ProjectileLook> weapons; // by weapon slot key (HardPoints index or object_weapon)
        // #862 (space-abilities AB-66): the weapon's ability shot, the squadron's
        // ION_CANNON_SHOT override projectile, by weapon slot key.
        std::map<std::uint32_t, ProjectileLook> ability_weapons;
        std::map<sim::tactical::TypeId, std::map<std::uint32_t, ProjectileLook>> lucky_weapons;
        // WAD-38: BARRAGE retains its own override beside ordinary and ion shots.
        std::map<std::uint32_t, ProjectileLook> barrage_weapons;
        std::map<std::uint32_t, ProjectileLook> maximum_firepower_weapons;
        std::map<std::uint32_t, ProjectileLook> charged_weapons;
        std::string death_explosion;                     // Death_Explosions
        std::string spin_explosion;                      // Spin_Away_On_Death_Explosion (#447)
        std::string own_wreck;                           // land: the type's own key in wrecks_
        std::vector<std::string> death_clones;           // land: its Death_Clone entries, in XML order
        std::vector<std::string> hardpoint_explosions;   // Death_Explosion_Particles, HardPoints order
        std::vector<sim::math::Vec3> hardpoint_points;   // combat points, HardPoints order (none: origin)
        // BP-63: Damage_Hit_Particles and Shield_Hit_Particles, in XML order.
        std::vector<std::string> damage_hits;
        std::vector<std::string> shield_hits;
        std::vector<std::string> asteroid_hits;
        std::shared_ptr<const CollisionLook> asteroid_collision; // null: the type has no such list
        // Whether the model has a SHIELD sub-object (BP-17); what a projectile can hit (its
        // collidable meshes and the SHIELD mesh, BP-19) in model space (bind pose), built once
        // per model and cast against in model space (null: nothing to hit); the type's Scale_Factor.
        bool shield_mesh{};
        std::shared_ptr<const CollisionLook> collision;
        std::vector<std::uint32_t> hardpoint_contact_bones;
        double scale{1.0};
    };
    struct ParticleType final {
        std::string model_path;   // logical ALO path, empty when unresolved
        float minimum_detail{};  // PS-45: global detail must exceed this at object creation.
        std::uint32_t lifetime_frames{};
        bool attached_to_collision{};  // Particle_Attach_To_Collision (BP-18)
        bool decoration{};            // WPJ-40: only decorations use terminal culls.
        std::shared_ptr<const particles::SystemDefinition> system;
        // WLAB-86: a mesh model in place of a particle system. Only an ability's owner effect draws one; its particle children
        // are types of their own, named "<effect>/<child>".
        std::shared_ptr<const live::EffectModel> model;
        std::shared_ptr<const std::vector<live::EffectStep>> steps;
        // Such a child's mesh to be born on, and that mesh's place as seen from the child.
        std::shared_ptr<const particles::MeshBinding> surface;
        particles::EmitterFrame surface_offset{};
        [[nodiscard]] std::optional<particles::MeshBinding> surface_at(const particles::EmitterFrame& frame) const {
            if (!surface) return std::nullopt;
            const auto place = particles::contact_world_frame(frame, surface_offset);
            return particles::MeshBinding{surface->geometry, {place.origin, place.basis}};
        }
        std::string cause;
    };
    struct Batch final {
        std::uint64_t resource{};
        particles::VertexStream stream;
    };
    struct HeroBeamLook {
        Batch batch;
        Batch sparks;
        // TBF-06..08: a separate authored lightning layer, on the presentation clock.
        struct Lightning {
            Batch batch;
            std::string name, texture;
            float width_min{}, width_max{}, fade_min{}, fade_max{}, interval_min{}, interval_max{};
            float detail{}, cycles{}, rotations{}, radius{}, repeat{}, scroll{};
            std::array<float, 3> displacement{};
            particles::Color start{}, end{};
            std::uint32_t count{};
            bool update_all{}, replace_faded{};
            struct Bolt {
                double born{}, lifetime{};
                float width{}, phase{};
                particles::Vec3 start{}, end{}, side{}, normal{};
                std::vector<particles::Vec3> points;
            };
            struct Source {
                sim::EntityId target{};
                double next{}, sampled{-1.0};
                std::uint32_t created{};
                std::vector<Bolt> bolts;
            };
            std::map<sim::EntityId, Source> sources;
            std::uint64_t segments_drawn{}, bolts_created{}, active_at_release{};
            std::array<float, 3> last_start{}, last_end{};
            std::array<float, 6> last_uv_ends{};
        } lightning;
        std::string texture;
        float width{};
        std::int32_t frames{};
        particles::Color colour{1.0F, 1.0F, 1.0F, 1.0F};
        std::map<sim::EntityId, std::pair<sim::EntityId, std::uint64_t>> births;
        std::array<particles::ParticleVertex, 4> last_quad{};
        UnitFrame last_source{};
        space::Vec3d last_bind_origin{};
        bool last_origin_from_pose{};
        std::uint64_t active_at_release{};
        std::uint64_t sparks_drawn{};
        std::uint64_t moving_samples{};
        float last_spark_fraction{};
    };
    struct HealLightning {
        Batch batch;
        std::string texture;
        float width_min{}, width_max{}, fade_min{}, fade_max{}, interval_min{}, interval_max{};
        std::array<float, 3> displacement{};
        particles::Color start{}, end{};
        std::uint32_t detail{}, bolts{};
    };

    [[nodiscard]] const ParticleType* particle_type(const std::string& name);
    [[nodiscard]] const assets::Texture* resolve_texture(std::string_view name);

    const vfs::Vfs* filesystem_;
    const data::Catalog* catalog_;
    bool land_{};
    bool land_muzzles_{}; // a land battle that looks its muzzles up by bone
    presentation_constants::Lasers laser_scales_;
    std::array<HeroBeamLook, 2> hero_beams_;
    std::map<sim::tactical::TypeId, HeroBeamLook> leech_beams_;
    std::map<std::string, HeroBeamLook::Lightning> land_beams_; // WLAB-87: by lightning definition
    std::map<live::LandCastKey, sim::tactical::AbilityLook> land_casts_; // bone names in lower case
    // WLAB-86: what an ability shows on its caster when it starts, by the type that authors the handler; bones in lower case.
    std::map<std::pair<sim::tactical::TypeId, sim::tactical::AbilityKind>, sim::tactical::AbilityLook> land_ability_looks_;
    // Reads the named definition of lightningeffecttypes.xml (TBF-07); a missing one leaves the look without a name.
    void load_lightning(const std::string& effect_name, HeroBeamLook::Lightning& lightning) const;
    std::array<std::string, 4> move_particles_; // move, double click, attack move, guard
    float move_scale_{1.0F};
    std::map<sim::tactical::TypeId, live::StatusParticleNames> status_particles_;
    // Projectile_Combat_Mod_Effect by the projectile type key (its name CRC): the status particle attached to a recipient.
    std::map<std::uint32_t, std::string> combat_mod_particles_;
    std::map<std::string, HealLightning> healing_lightning_;
    std::map<std::string, std::optional<assets::Texture>, std::less<>> textures_;
    // Textures decoded ahead by decode_prewarm_textures and not yet asked for; resolve_texture moves them into textures_.
    std::map<std::string, std::optional<assets::Texture>, std::less<>> ahead_textures_;
    std::map<sim::tactical::TypeId, TypeLooks> types_;
    // UA-17: what the object a destroyed land unit leaves behind explodes with, by lowercase type name.
    struct WreckLook final {
        std::string start_explosion, end_explosion; // Death_Explosions, Death_Explosions_End
        double height{};                            // Ranged_Target_Z_Adjust
        std::array<double, 2> extent{};             // the scaled hard extents ahead and to the left
    };
    std::map<std::string, WreckLook> wrecks_;
    void add_wreck_look(const std::string& type);
    std::map<std::string, ParticleType> particle_types_;
    // Shielded unit type -> whether its model has a SHIELD sub-object, its collision triangles.
    std::map<std::string, std::pair<bool, std::size_t>> shield_meshes_;
    std::vector<std::string> unresolved_;
    // Every particle reference the prewarm pass asks about, in its order (names may repeat).
    [[nodiscard]] std::vector<const std::string*> prewarm_references() const;

private:
    // Of everything prepare_data took from the unit types' models, by type, and of what did not resolve, in order.
    [[nodiscard]] std::uint64_t model_looks_digest() const;
    scene::ModelPrefetchStats models_ahead_;
    std::uint64_t model_looks_digest_{};
    double model_looks_ms_{};
    void prepare_effect_constants();
    template <typename LookOf>
    void prepare_unit_looks(const units::UnitTables& tables, const sim::tactical::CombatTable& combat, LookOf& look_of,
                            const scene::VfsAssetCache::StoreHandle& store, const viewer::AheadControl* control,
                            unsigned model_readers);
    // The data half of the prewarm: decodes (and chains) the textures the references draw into `ahead_textures_`, which
    // resolve_texture takes from, so the main thread's prewarm finds them decoded.
    void decode_prewarm_textures(const viewer::AheadControl* control);
    [[nodiscard]] std::optional<assets::Texture> decode_particle_texture(const std::string& lowered_name) const;
};

// The same data made ahead of Start, beside the preparation's own work.
using BattleEffectsAhead = viewer::AheadJob<std::unique_ptr<BattleEffectsData>>;

} // namespace eawr::presentation::godot_backend
