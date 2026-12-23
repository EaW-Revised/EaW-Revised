#pragma once

#include "eawr/diagnostics/memory_capacity.hpp"
#include "eawr/core/flat_id_map.hpp"

#include "laser_point.hpp"
#include "projectile_sample.hpp"
#include "presentation_constants.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/data/xml_fwd.hpp"
#include "eawr/platform/live_session.hpp"
#include "particle_adapter.hpp"
#include "space_populate.hpp"

#include "eawr/presentation/particles/render.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/presentation/live/projectiles.hpp"
#include "eawr/presentation/live/unit_fade.hpp"
#include "eawr/presentation/ui/selection.hpp"
#include "eawr/presentation/space/shield_hits.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <godot_cpp/classes/node3d.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <tuple>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

// The live battle's presentation (#80, docs/behaviour/battle-presentation.md): what FoC draws for
// the authoritative tactical session's shots, hits, shield hits and deaths. It only reads the
// published snapshots (TacticalSnapshot projectiles, combat events and destruction events) and
// never feeds anything back: the session's hashes are the same with or without it.
//
// - Projectiles in flight are drawn by their type's Projectile_Custom_Render (BP-01): laser kites
//   (p_particle_master.tga, Projectile_Laser_Color) and laser beams (W_Laser_Pill.tga), batched
//   per texture as additive quads/triangles through the particle backend (PrimAdditive), with
//   FoC's camera-facing geometry (BP-02 to BP-09).
// - Projectiles whose type draws its Space_Model_Name (BP-01; the concussion missile) are drawn
//   as that model (BP-60 to BP-62): each flies on a reusable placed ship grown from visible
//   demand, posed along the projectile's
//   facing every frame, and its model's particle proxies run through UnitEmitters like a unit's.
// - A projectile hit spawns Projectile_Absorbed_By_Shields_Particle when the shield took all of
//   it, else the armor-reduced or the plain detonation particle (BP-10, BP-11), at the contact
//   point the hit event carries, also for the lethal hit whose target left the session that tick.
//   A shield hit moves to where the projectile's flight, cast from its frame-step start, first
//   meets the target's collision meshes (the SHIELD mesh among them) and faces that triangle's
//   normal when the model has a SHIELD sub-object; without one it faces back along the flight
//   (BP-17 to BP-19).
// - A hit also spawns one entry of the target type's Damage_Hit_Particles (a shield hit: of its
//   Shield_Hit_Particles), drawn by the presentation from the projectile's ID (BP-63, BP-64).
// - A destroyed unit spawns its Death_Explosions particle, a destroyed hardpoint its
//   Death_Explosion_Particles.
// Particle effects run on the presentation clock (30 Hz samples) and detach after their
// Particle_Lifetime_Frames, draining their particles. An event of tick t is born at presented
// tick t - 1 (the frame starts moving towards t), so when a frame reaches several ticks each
// effect is aged only by the samples after its own tick. The clock starts at the first frame,
// or at the oldest event that frame reaches when the session ran ahead of it (#370 re-review 2);
// an effect whose lifetime is already over by the frame that reaches its tick is not spawned.
class BattleEffects final {
public:
    // Where a unit the local player sees stands this frame: the session's pose interpolated for
    // the frame (source units; facing yaw in degrees about +Z, forward +X).
    struct UnitFrame final {
        std::array<double, 3> position{};
        double yaw_degrees{};
        sim::tactical::TypeId type{};
        double roll_degrees{};  // bank about the forward axis (#351)
        double pitch_degrees{};  // a squadron craft's pitch (#506); zero for other units
    };
    using UnitLookup = std::function<std::optional<UnitFrame>(sim::EntityId)>;
    struct ContactBoneFrame final { particles::EmitterFrame frame; bool visible{}; };
    using BoneLookup = std::function<std::optional<ContactBoneFrame>(sim::EntityId, std::uint32_t)>;
    struct TerminalSound final {
        std::string projectile;
        std::array<double, 3> position{};
        bool death_payload{};
    };
    // WPJ-35/37: consumed once by audio, only after the lifetime effect was created.
    [[nodiscard]] std::vector<TerminalSound> take_terminal_sounds() {
        return std::exchange(terminal_sounds_, {});
    }
    using MuzzleLookup = std::function<std::optional<particles::Vec3>(sim::EntityId, std::uint32_t,
        const sim::tactical::TacticalSnapshot* birth_pose)>;
    void set_land_muzzle_lookup(MuzzleLookup lookup) { land_muzzle_lookup_ = std::move(lookup); }
    using ProjectileObserver = std::function<bool(sim::tactical::PlayerId, const sim::math::Vec3&, std::uint64_t, bool)>;
    void observe_projectiles(const sim::tactical::TacticalSnapshot& previous,
                             const sim::tactical::TacticalSnapshot& latest, double presented_tick,
                             ProjectileObserver observer);
    [[nodiscard]] bool projectile_terminal_admitted(const sim::tactical::CombatEvent& event) const;
    [[nodiscard]] float projectile_model_opacity(std::size_t ship) const;
    [[nodiscard]] bool is_projectile_model(std::size_t ship) const { return model_ship_slot_.contains(ship); }
    // Successful poses only, in the order appended to the live scene this frame.
    struct PosedModel final { std::size_t ship; float opacity; };
    [[nodiscard]] std::span<const PosedModel> posed_model_ships() const noexcept { return posed_ships_; }

    BattleEffects(godot::Node3D& host, const vfs::Vfs& filesystem, const data::Catalog& catalog);
    ~BattleEffects();
    BattleEffects(const BattleEffects&) = delete;
    BattleEffects& operator=(const BattleEffects&) = delete;

    // Resolves each unit type's weapon slots to a projectile look and its death explosion from
    // the tables and the XML catalog. Never fails the view: what does not resolve is reported.
    void prepare(const units::UnitTables& tables, const sim::tactical::CombatTable& combat);
    // Data preparation performs no engine calls; the engine prewarm remains on the main thread.
    void prepare_data(const units::UnitTables& tables, const sim::tactical::CombatTable& combat);
    void finish_prepare();
    void move_feedback(const sim::math::Vec3& point, ui::OrderMode mode, bool double_click, std::uint64_t tick);

    // BP-62: prepare one immutable recipe host per discovered model projectile type.
    // Visible demand grows reusable slots through the scene's shared-asset proxy seam.
    void plan_projectile_models(std::vector<SpacePopulation::Options::PlacedShip>& placed_ships);
    // #456 BP-60 to BP-62: the model projectiles in flight this frame, from LiveSessionView::frame
    // before it poses the population: each one the local player sees (BP-09) keeps or takes a
    // slot and is appended to `live` at its interpolated pose.
    void pose_projectile_models(const sim::tactical::TacticalSnapshot& previous,
                                const sim::tactical::TacticalSnapshot& latest, double alpha, const UnitLookup& units,
                                std::vector<SpacePopulation::LivePose>& live,
                                BattleScene* population = nullptr, GodotRenderer* renderer = nullptr);
    using SnapshotAt = std::function<std::shared_ptr<const sim::tactical::TacticalSnapshot>(std::uint64_t)>;
    // Birth of the currently bound projectile, independent of the previous-frame pose binding.
    [[nodiscard]] std::optional<std::pair<double, std::uint64_t>> projectile_model_birth(std::size_t ship,
        const sim::tactical::TacticalSnapshot& latest, const SnapshotAt& snapshot_at);
    // The pose of the projectile placed ship `ship` holds at presented tick `tick`, from the
    // snapshots of that tick (for UnitEmitters' catch-up samples); nullopt when `ship` is no
    // model slot, holds nothing, or its projectile was not in flight then.
    [[nodiscard]] std::optional<ProjectileSample> projectile_model_pose_at(
        const SpacePopulation& population, std::size_t ship, const SnapshotAt& snapshot_at, double tick) const;
    void record_projectile_pose(ProjectileSample::Stamp posed);

    // One presentation frame. `reached` holds the events of the ticks newly reached since the
    // last frame (they fire now, oldest first); `previous`/`latest` and `alpha` place the
    // projectiles in flight; `units` finds the units the local player sees. `camera` is the view
    // this frame renders. The effect clock follows `presented_tick` (one 30 Hz sample per tick),
    // so effects keep battle time in a paced capture. False (failure() set) when the particle
    // backend failed.
    // `snapshot_at` finds the projectile a hit ended (BP-64).
    // #862 (space-abilities AB-66): finds the projectiles the ticks in `reached` launched as a
    // weapon's ability shot, so they pose, draw and hit with that shot's look. Idempotent per
    // tick: the live session calls it before the model projectiles pose, frame() again.
    void note_ability_shots(std::span<const platform::LiveTickEvents> reached,
                            const sim::tactical::TacticalSnapshot& latest, const SnapshotAt& snapshot_at);
    [[nodiscard]] bool frame(std::span<const platform::LiveTickEvents> reached,
        const sim::tactical::TacticalSnapshot& previous, const sim::tactical::TacticalSnapshot& latest, double alpha,
        const UnitLookup& units, const FixedCamera& camera, double presented_tick, const SnapshotAt& snapshot_at,
        const BoneLookup& bones = {}, const FixedCamera* laser_camera = nullptr);
    // #638: the pool the particle systems step on (null: the main thread alone); it must outlive
    // this object's frames. The backend packs its instanced rows on it too.
    void set_workers(const particles::StepExecutor* workers) noexcept {
        registry_->set_executor(workers);
        if (backend_) backend_->set_executor(workers);
    }
    // L1.2: the render backend, for the frame's latches (ParticleLatches); null once released.
    [[nodiscard]] GodotParticleBackend* particle_backend() noexcept { return backend_.get(); }
    void measure_particles(bool on) noexcept {
        registry_->begin_measurement(on);
        measure_owner_ = on;
        owner_timings_ = {};
        owner_counts_ = {};
    }
    // Fine diagnostic only: setup, unit lookup, abilities, contacts, events,
    // projectiles, final advance, cleanup; shield casts overlap the events lap.
    [[nodiscard]] const std::array<double, 9>& owner_timings() const noexcept { return owner_timings_; }
    [[nodiscard]] const std::array<std::uint64_t, 3>& owner_counts() const noexcept { return owner_counts_; }
    [[nodiscard]] const particles::RegistryTimings& particle_timings() const noexcept { return registry_->timings(); }
    [[nodiscard]] core::Result<void> set_particle_detail(const particles::ParticleDetail detail) {
        return registry_->set_detail(detail);
    }
    [[nodiscard]] particles::ParticleDetail particle_detail() const noexcept { return registry_->detail(); }
    void measure_preparation(bool enabled) noexcept { measure_preparation_ = enabled; projectile_prepare_ms_ = 0.0; }
    [[nodiscard]] double projectile_prepare_ms() const noexcept { return projectile_prepare_ms_; }
    // BP-68: perspective axis measurements are capture diagnostics, off in normal play.
    void collect_axis_diagnostics(bool enabled) noexcept { collect_axis_diagnostics_ = enabled; }
    void release();
    [[nodiscard]] const std::string& failure() const noexcept { return failure_; }
    // The report's "battle_effects" member, followed by ",\n".
    [[nodiscard]] diagnostics::MemoryCapacity memory_capacity() const;
    void write_report(std::ostream& output) const;
    // --eawr-perf-trace (#601): the effects alive and their particles after the last clock sample.
    [[nodiscard]] std::size_t live_effects() const noexcept { return effects_.size(); }
    [[nodiscard]] std::uint64_t particles() const noexcept { return particles_; }

private:
    void prepare_effect_constants();
    template <typename LookOf>
    void prepare_unit_looks(const units::UnitTables& tables, const sim::tactical::CombatTable& combat, LookOf& look_of);
    void prewarm_effect_programs();
    // Calls `warm` with every particle reference the prewarm pass asks about, in its order (names may repeat).
    void for_each_prewarm_reference(const std::function<void(const std::string&)>& warm) const;
    // The data thread's share of the prewarm: decodes (and chains) the textures the references draw into `ahead_textures_`,
    // which resolve_texture takes from, so the main thread's prewarm finds them decoded. Touches no engine object.
    void decode_prewarm_textures();
    template <typename SampleOf>
    bool update_corrupt_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const double presented_tick, SampleOf& sample_of);
    bool update_concentrate_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units);
    template <typename SampleOf>
    bool update_lure_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const double presented_tick, SampleOf& sample_of);
    template <typename SampleOf>
    bool update_charged_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const double presented_tick, SampleOf& sample_of);
    void remember_effect_units(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units);
    template <typename SnapshotFor>
    bool present_combat_effects(const platform::LiveTickEvents& record, const BoneLookup& bones, const FixedCamera& camera, SnapshotFor& snapshot_for);
    template <typename SampleOf, typename SnapshotFor>
    bool present_reached_effects(const std::span<const platform::LiveTickEvents> reached, const UnitLookup& units, const BoneLookup& bones, const FixedCamera& camera, const std::uint64_t due, SampleOf& sample_of, SnapshotFor& snapshot_for);
    template <typename ViewFrame, typename Random>
    bool draw_healing_lightning(const UnitLookup& units, const ViewFrame& view, Random& random);
    template <typename ViewFrame>
    bool draw_flying_projectiles(const sim::tactical::TacticalSnapshot& previous, const sim::tactical::TacticalSnapshot& latest, const double alpha, const ViewFrame& view);
    bool update_weaken_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units);
    template <typename ViewFrame>
    bool draw_defence_beams(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const ViewFrame& view);
    template <typename ViewFrame, typename Random>
    bool draw_ability_beams(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const ViewFrame& view, Random& random);
    bool measure_owner_{};
    std::array<double, 9> owner_timings_{};
    std::array<std::uint64_t, 3> owner_counts_{};
    bool measure_preparation_{};
    double projectile_prepare_ms_{};
    enum class Render : std::uint8_t { none, model, beam, kite };
    struct ProjectileLook final {
        std::string projectile;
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
    // #491: each model projectile's last posed tick (this frame's own draw or a catch-up sample,
    // whichever is later): a regression check that a trail runs to its projectile's true last
    // tick whatever --eawr-live-step paces the session at (BP-62).
    std::map<std::uint64_t, std::uint64_t> model_last_posed_tick_;
    struct ProjectileVisibility final {
        live::ProjectileHide hide;
        sim::tactical::PlayerId owner{};
        const ProjectileLook* look{};
        std::optional<sim::tactical::ProjectileProfileKey> look_profile;
        bool model_denied{};
        std::optional<particles::Vec3> land_launch;
        std::uint64_t launch_tick{};
        // Per projectile, never per reusable ship. The report map above is
        // insert-only and its nodes outlive all visibility rows.
        std::uint64_t* last_model_tick{};
    };
    std::map<std::uint64_t, ProjectileVisibility> projectile_visibility_;
    ProjectileObserver projectile_observer_;
    MuzzleLookup land_muzzle_lookup_;
    [[nodiscard]] std::optional<particles::Vec3> posed_land_launch(const sim::tactical::Projectile& projectile,
        sim::tactical::TypeId shooter_type, const sim::tactical::TacticalSnapshot& birth, bool skipped_birth) const;
    struct TypeLooks final {
        std::vector<sim::tactical::SpecialAbilityProfile> healing;
        std::vector<std::uint32_t> healing_owner_bones;
        std::vector<std::optional<std::uint32_t>> land_muzzle_bones;
        std::map<std::string, std::uint32_t> named_bones;
        std::uint32_t root_bone{};
        std::array<space::Vec3d, 3> beam_origins{};
        std::array<std::optional<std::uint32_t>, 3> beam_bones{};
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
        std::vector<std::string> hardpoint_explosions;   // Death_Explosion_Particles, HardPoints order
        std::vector<sim::math::Vec3> hardpoint_points;   // combat points, HardPoints order (none: origin)
        // BP-63: Damage_Hit_Particles and Shield_Hit_Particles, in XML order.
        std::vector<std::string> damage_hits;
        std::vector<std::string> shield_hits;
        std::vector<std::string> asteroid_hits;
        space::ShieldCollisionMesh asteroid_collision;
        // Whether the model has a SHIELD sub-object (BP-17); what a projectile can hit (its
        // collidable meshes and the SHIELD mesh, BP-19) in model space (bind pose), built once
        // per type and cast against in model space; the type's Scale_Factor.
        bool shield_mesh{};
        space::ShieldCollisionMesh collision;
        std::vector<std::uint32_t> collision_bones;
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
        std::string cause;
    };
    struct LiveEffect final {
        particles::EffectHandle handle{};
        std::string particle;
        std::uint64_t born{};  // the first clock sample that advances it
        std::uint32_t age{};
        std::uint32_t lifetime{};
        bool detached{};
        bool drawn{};
        std::size_t log{};  // its spawn_log_ row, or spawn_log_limit
        struct Contact final {
            sim::EntityId owner{};
            std::uint32_t bone{};
            particles::EmitterFrame offset;
            particles::EmitterFrame last;
            bool hidden{};
        };
        std::optional<Contact> contact;
        std::uint32_t drain_from{};
        particles::EmitterFrame frame;
        sim::EntityId corrupt_target{};
        sim::EntityId concentrate_owner{}, concentrate_target{};
        sim::EntityId lure_team{}; // WLU-09: the luring team it follows
        sim::EntityId blast_owner{};
        bool blast_charged{};
    };
    // One spawned effect: the tick of its event, reason:particle, its age when a frame first
    // drew it (none: gone before one did).
    struct SpawnRow final {
        std::uint64_t tick{};
        std::string key;
        std::optional<std::uint32_t> first_age;
        std::optional<particles::EmitterFrame> frame;
        sim::EntityId owner{};
        std::uint32_t bone{};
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
            float detail{}, cycles{}, rotations{}, repeat{}, scroll{};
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
    std::array<HeroBeamLook, 2> hero_beams_;
    std::map<sim::tactical::TypeId, HeroBeamLook> leech_beams_;
    std::map<sim::EntityId, particles::EffectHandle> leech_effects_;
    std::map<sim::EntityId, std::uint64_t> laser_particle_ticks_; // the last tick a beam attached its particle (WSPL-14)
    // #6554 (WSPL-06, WSPL-09): the point a SUPER_LASER beam keeps for use after its target is gone, twice the
    // owner-to-target offset from the owner. The sim keeps none (a presentation point), so the viewer computes it while
    // the target lives and draws a continuing beam to it. A session restored mid-continuation has none, and that beam
    // is not drawn.
    std::map<sim::EntityId, laser_point::Stored> laser_endpoints_;
    std::uint64_t laser_continuation_beams_{};  // drawn frames of continuing beams (a frame is not a sim tick)
    std::set<std::uint64_t> laser_continuation_ticks_; // the distinct sim ticks a continuing beam was drawn on
    std::uint64_t laser_beams_before_fire_{};   // SUPER_LASER beams drawn while aiming or playing the clip: stays zero (WSPL-04)
    std::uint64_t leech_beams_drawn_{};
    std::uint64_t laser_beam_tiles_{}, laser_particles_{};
    std::array<std::string, 4> move_particles_; // move, double click, attack move, guard
    float move_scale_{1.0F};
    std::map<sim::EntityId, particles::EffectHandle> energy_owner_effects_;
    std::map<std::uint64_t, sim::tactical::TypeId> spawned_projectile_types_;
    std::map<sim::tactical::TypeId, std::string> weaken_particles_;
    // Projectile_Combat_Mod_Effect by the projectile type key (its name CRC): the status particle attached to a recipient.
    std::map<std::uint32_t, std::string> combat_mod_particles_;
    std::map<std::pair<std::uint64_t, sim::EntityId>, particles::EffectHandle> weaken_effects_;
    std::uint64_t energy_beams_drawn_{}, tractor_beams_drawn_{};
    // WLD-12: point-defence zaps still inside their beam frames, and one additive batch per beam texture.
    struct DefenceZap final {
        sim::EntityId shooter{};
        sim::tactical::TypeId type{};
        std::uint64_t tick{};
        std::array<double, 3> aim{};
    };
    std::vector<DefenceZap> defence_zaps_;
    std::map<std::string, Batch> defence_batches_;
    std::uint64_t defence_beams_drawn_{};
    struct HealBolt {
        sim::EntityId source{}, target{};
        std::string effect;
        double birth{};
        std::uint32_t source_bone{}, target_bone{};
    };
    struct HealLightning {
        Batch batch;
        std::string texture;
        float width_min{}, width_max{}, fade_min{}, fade_max{}, interval_min{}, interval_max{};
        std::array<float, 3> displacement{};
        particles::Color start{}, end{};
        std::uint32_t detail{}, bolts{};
    };
    std::map<std::string, HealLightning> healing_lightning_;
    std::vector<HealBolt> healing_bolts_;
    std::uint64_t healing_pulses_{}, healing_particles_{}, healing_bolt_samples_{};
    double healing_presented_tick_{};

    [[nodiscard]] const ParticleType* particle_type(const std::string& name);
    [[nodiscard]] const assets::Texture* resolve_texture(std::string_view name);
    [[nodiscard]] std::optional<assets::Texture> decode_particle_texture(const std::string& lowered_name) const;
    enum class SpawnState : std::uint8_t { spawned, skipped, refused, fatal };
    struct SpawnOutcome final {
        SpawnState state{SpawnState::skipped};
        particles::EffectRegistry::Refusal reason{particles::EffectRegistry::Refusal::none};
    };
    [[nodiscard]] SpawnOutcome spawn(const std::string& particle, const std::array<double, 3>& position,
                             const particles::Basis3& basis, const std::string& reason, std::uint64_t tick,
                             sim::EntityId owner = sim::invalid_entity_id, std::uint32_t bone = 0,
                             bool* created = nullptr);
    [[nodiscard]] bool process_spawn(const std::string& particle, const std::array<double, 3>& position,
        const particles::Basis3& basis, const std::string& reason, std::uint64_t tick,
        sim::EntityId owner = sim::invalid_entity_id, std::uint32_t bone = 0, bool* created = nullptr) {
        return spawn(particle, position, basis, reason, tick, owner, bone, created).state != SpawnState::fatal;
    }
    struct RefusedEffect final {
        std::uint64_t tick{}, birth{};
        std::uint32_t lifetime{};
        std::string key;
        particles::EffectRegistry::Refusal reason{};
        std::size_t requested_bytes{}, admitted_bytes{};
    };
    std::vector<RefusedEffect> refused_effects_;
    std::uint64_t eligible_effects_{};
    std::vector<TerminalSound> terminal_sounds_;
    [[nodiscard]] bool follow_contacts(const sim::tactical::TacticalSnapshot& latest);
    [[nodiscard]] bool draw_projectiles(const sim::tactical::TacticalSnapshot& previous,
        const sim::tactical::TacticalSnapshot& latest, double alpha, const UnitLookup& units, const FixedCamera& camera);
    // Runs the effect clock up to `target` samples; each effect takes the samples from its birth.
    [[nodiscard]] bool advance_until(std::uint64_t target);
    // One 30 Hz sample of one effect; `gone` when it was released.
    [[nodiscard]] bool step_effect(LiveEffect& effect, bool& gone, std::uint32_t elapsed = 1);
    // What follows an effect's advance: its age, its detach at the end of its lifetime and its
    // release once drained; `gone` when it was released.
    void after_step(LiveEffect& effect, const particles::EffectFrameStats& advanced, bool& gone, std::uint32_t elapsed = 1);
    [[nodiscard]] Batch* batch(Render render);
    // The look of a projectile's weapon: its shooter's type (remembered while it flies, the
    // shooter may have died) and weapon slot. Null when unknown.
    [[nodiscard]] const ProjectileLook* look_of(const sim::tactical::Projectile& projectile) const;
    [[nodiscard]] const ProjectileLook* flight_look(const sim::tactical::Projectile& projectile,
                                                   const ProjectileVisibility& state) const;
    void note_types(const sim::tactical::TacticalSnapshot& previous, const sim::tactical::TacticalSnapshot& latest);
    // BP-63, BP-64: one entry of `list` for the hit `event` ended, drawn from its projectile's ID.
    [[nodiscard]] const std::string* hit_pick(const std::vector<std::string>& list, live::HitParticleList kind,
        const sim::tactical::CombatEvent& event, std::optional<std::uint64_t> projectile);

    godot::Node3D* host_;
    const vfs::Vfs* filesystem_;
    presentation_constants::Lasers laser_scales_;
    float max_kite_width_{}, max_beam_width_{};
    const data::Catalog* catalog_;
    std::map<std::string, std::optional<assets::Texture>, std::less<>> textures_;
    // Textures decoded ahead by decode_prewarm_textures and not yet asked for; resolve_texture moves them into textures_.
    std::map<std::string, std::optional<assets::Texture>, std::less<>> ahead_textures_;
    std::unique_ptr<GodotParticleBackend> backend_;
    std::unique_ptr<particles::EffectRegistry> registry_;
    // #638: the handles of one batched advance or present and their statistics, reused.
    std::vector<particles::EffectHandle> batch_handles_;
    std::vector<particles::EffectFrameStats> batch_stats_;
    std::map<sim::tactical::TypeId, TypeLooks> types_;
    std::map<std::string, ParticleType> particle_types_;
    std::vector<LiveEffect> effects_;
    BoneLookup contact_bones_;
    std::uint64_t contact_attached_{}, contact_missing_{}, contact_hidden_{}, contact_removed_{};
    struct ContactSample final {
        std::uint64_t sample{};
        particles::EffectHandle handle{};
        std::string key;
        std::uint32_t age{};
        std::optional<LiveEffect::Contact> contact;
        particles::EmitterFrame frame;
        bool bounds{};
        particles::Vec3 centre;
        bool detached{};
    };
    std::vector<ContactSample> contact_samples_;
    // The last frame of every unit seen, for the explosions of units that left the session.
    // Updated by ID and read only by ID. Combat events determine presentation order.
    core::FlatIdMap<UnitFrame> last_seen_;
    // The target bone a healer's handler resolves on a recipient model: fixed by the authored list and the loaded
    // models, so it is chosen once per (healer type, handler, recipient type) and not per heal pulse.
    std::map<std::tuple<sim::tactical::TypeId, std::uint32_t, sim::tactical::TypeId>, std::uint32_t> heal_target_bones_;
    // WSD-11: the tick each unit the local player saw die was destroyed. A self-destructing unit has left the
    // world when its blast detonates, so its blast shows when the unit was seen at its death.
    std::map<sim::EntityId, std::uint64_t> seen_deaths_;
    // WNO-29: visible death payloads survive pruning of their destroyed source pose.
    // The type of every unit the session has held (shooters of hits and projectiles may have died).
    core::FlatIdMap<sim::tactical::TypeId> entity_types_;
    // The shooter type of each projectile in flight (its shooter may die before it lands).
    std::map<std::uint64_t, sim::tactical::TypeId> projectile_shooters_;
    // #862 (AB-66): the projectiles in flight that a weapon fired as its ability shot, found by
    // the weapon_fired events that say so; they draw and hit with the ability shot's look.
    // Kept with the tick they launched and forgotten ability_projectile_memory ticks later.
    std::map<std::uint64_t, std::uint64_t> ability_projectiles_;
    std::map<std::uint64_t, std::uint64_t> barrage_projectiles_;
    std::optional<std::uint64_t> ability_noted_through_;  // the last tick note_ability_shots read
    // Ability shots fired (weapon_fired events) and drawn (kite or beam frames), by projectile type.
    std::map<std::string, std::uint64_t> ability_shots_fired_;
    std::map<std::string, std::uint64_t> ability_shots_drawn_;
    std::map<std::string, std::uint64_t> reflected_shots_drawn_;
    // #456 BP-62: one slot pool per model projectile type, its placed ships, and which pool and
    // slot each of those ships is; the projectiles drawn as models this frame.
    struct ModelPool final {
        live::ProjectileModelSlots slots{1};
        std::vector<std::size_t> ships;
        std::uint64_t unique_denied_flights{};
        std::uint64_t budget_refusals{}, allocation_failures{}, recipe_refusals{}, reserved_bytes{};
        std::size_t peak_requested{};
        std::size_t ordinal{}; // creation order of the pool at plan time (fixed), for the slots' entity ids
        std::string_view last_refusal;
        std::uint64_t last_refusal_bytes{};
        bool budget_probe_available{};
    };
    std::map<std::string, ModelPool> model_pools_;
    // Pools are never removed. std::map keeps their addresses stable as new types are
    // admitted, so each emitter sample can use the binding without a second name lookup.
    struct ModelSlot final {
        const ModelPool* pool;
        std::size_t index;
    };
    std::map<std::size_t, ModelSlot> model_ship_slot_;
    std::map<std::uint64_t, double> model_births_;
    // Current poses only. Read by the particle workers (opacity) and the
    // owner (birth) until the next observation. Historical poses use bound_before.
    struct EmitterSample final {
        std::uint64_t projectile;
        float opacity;
        std::optional<double> birth;
    };
    core::FlatIdMap<EmitterSample> model_emitter_samples_;
    std::vector<std::uint64_t> modelled_now_;  // ascending
    std::vector<PosedModel> posed_ships_;
    std::uint64_t models_drawn_{};
    Batch kites_;
    Batch beams_;
    std::optional<double> clock_start_;
    std::uint64_t samples_{};
    std::uint64_t particles_{};  // summed over the effects the last clock sample advanced
    // The clock sample an event of the tick being fired is born at, the sample this frame
    // presents, and the frame's camera.
    std::uint64_t birth_{};
    std::uint64_t due_{};
    bool fold_catchup_{};
    particles::CameraFrame camera_frame_{};
    std::uint32_t seed_{1};
    // Report counters.
    std::uint64_t frames_{};
    std::array<float, 2> effect_clips_{};
    // First drawn laser: view depth, normalized depth, width factor, world half width.
    std::optional<std::array<float, 4>> first_kite_depth_;
    std::optional<std::array<float, 4>> first_beam_depth_;
    std::uint64_t projectiles_drawn_{};
    std::uint64_t projectiles_hidden_{};
    std::uint64_t max_kites_{};
    std::uint64_t kites_head_leading_{};   // kite frames whose head vertex is furthest along the flight
    std::uint64_t kites_head_trailing_{};  // kite frames drawn back to front (BP-02)
    std::uint64_t kite_axis_samples_{};
    double kite_axis_max_sine_{};  // independent perspective projection of drawn axis vs motion
    std::uint64_t kite_axis_reversed_{};
    bool collect_axis_diagnostics_{};
    std::uint64_t max_beams_{};
    std::map<std::string, std::uint64_t> not_drawn_;     // projectile type -> frames it was in flight undrawn
    std::map<std::string, std::uint64_t> terminal_culls_; // WPJ-40 admission reason -> terminal events
    std::map<std::string, std::uint64_t> spawned_;       // reason:particle -> count
    std::map<std::string, std::uint64_t> detail_suppressed_; // PS-45 creation gate, not resource failure.
    std::map<std::string, std::uint64_t> spawn_failed_;  // reason:particle -> count
    std::map<std::string, std::uint64_t> expired_;       // reason:particle -> skipped, lifetime over
    std::map<std::uint64_t, std::uint64_t> hit_events_;   // tick -> projectile hits the local player saw
    // BP-64: hit particle draws keyed by the hit's projectile ID, and by the event (no match).
    std::uint64_t hit_picks_by_projectile_{};
    std::uint64_t hit_picks_by_event_{};
    // Shield hits by the rule that faced them (BP-17): the normal of the collision triangle met,
    // back along the flight because the model has no SHIELD sub-object, or back along the flight
    // because the line met none of the model's collision triangles. Of the casts that met one,
    // those that met it within the projectile's frame step and those that went on past it
    // (BP-19); and what the casts cost.
    std::uint64_t shield_on_mesh_{};
    std::uint64_t shield_no_mesh_{};
    std::uint64_t shield_mesh_missed_{};
    std::uint64_t shield_in_step_{};
    std::uint64_t shield_ahead_{};
    space::ShieldCastStats shield_casts_;
    // The first shield hits as placed: tick, target, the event's contact, the particle's position
    // and its facing direction (source units).
    struct ShieldSample final {
        std::uint64_t tick{};
        sim::EntityId target{};
        std::array<double, 3> contact{};
        std::array<double, 3> placed{};
        space::Vec3d direction{};
    };
    std::vector<ShieldSample> shield_samples_;
    // Shielded unit type -> whether its model has a SHIELD sub-object, its collision triangles.
    std::map<std::string, std::pair<bool, std::size_t>> shield_meshes_;
    std::vector<SpawnRow> spawn_log_;
    std::uint64_t effects_dropped_{};
    std::uint64_t max_live_effects_{};
    std::uint64_t move_feedback_at_release_{};
    std::vector<std::string> unresolved_;
    std::string failure_;
    bool released_{};
};

} // namespace eawr::presentation::godot_backend
