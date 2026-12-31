#pragma once

#include "eawr/diagnostics/memory_capacity.hpp"
#include "eawr/core/flat_id_map.hpp"

#include "battle_effects_data.hpp"
#include "wreck_end.hpp"
#include "laser_point.hpp"
#include "projectile_sample.hpp"

#include "eawr/data/xml_fwd.hpp"
#include "eawr/platform/live_session.hpp"
#include "particle_adapter.hpp"
#include "space_populate.hpp"

#include "eawr/presentation/particles/render.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/presentation/audio/land_ability_cues.hpp"
#include "eawr/presentation/live/jamming_effects.hpp"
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

class ParticleWorkers;

// The live battle's presentation (#80, docs/behaviour/battle-presentation.md): what FoC draws for
// the authoritative tactical session's shots, hits, shield hits and deaths. It only reads the
// published snapshots (TacticalSnapshot projectiles, combat events and destruction events) and
// never feeds anything back: the session's hashes are the same with or without it.
//
// - Projectiles in flight are drawn by their type's Projectile_Custom_Render (BP-01): laser kites
//   (p_particle_master.tga, Projectile_Laser_Color) and laser beams (W_Laser_Pill.tga), batched
//   per texture as additive quads/triangles through the particle backend (PrimAdditive), with
//   FoC's camera-facing geometry (BP-02 to BP-09).
// - Projectiles whose type draws its model (BP-01; the concussion missile) are drawn
//   as that model (BP-60 to BP-62): each flies on a reusable placed ship grown from visible
//   demand, posed along the projectile's
//   facing every frame, and its model's particle proxies run through UnitEmitters like a unit's.
// - A projectile hit spawns Projectile_Absorbed_By_Shields_Particle when the shield took all of
//   it, else the armor-reduced or the plain detonation particle (BP-10, BP-11), at the contact
//   point the hit event carries, also for the lethal hit whose target left the session that tick.
//   A shield hit moves to where the projectile's flight, cast from its frame-step start, first
//   meets the target's collision meshes (the SHIELD mesh among them) and faces back along the
//   flight (BP-18, BP-19, DEV-58).
// - A hit also spawns one entry of the target type's Damage_Hit_Particles (a shield hit: of its
//   Shield_Hit_Particles), drawn by the presentation from the projectile's ID (BP-63, BP-64).
// - A destroyed unit spawns its wreck's Death_Explosions particle, a destroyed hardpoint its
//   Death_Explosion_Particles.
// Particle effects run on the presentation clock (30 Hz samples) and detach after their
// Particle_Lifetime_Frames, draining their particles. An event of tick t is born at presented
// tick t - 1 (the frame starts moving towards t), so when a frame reaches several ticks each
// effect is aged only by the samples after its own tick. The clock starts at the first frame,
// or at the oldest event that frame reaches when the session ran ahead of it (#370 re-review 2);
// an effect whose lifetime is already over by the frame that reaches its tick is not spawned.
class BattleEffects final : private BattleEffectsData {
public:
    using BattleEffectsData::UnitFrame;
    using BattleEffectsData::model_looks_line;
    using UnitLookup = std::function<std::optional<UnitFrame>(sim::EntityId)>;
    struct ContactBoneFrame final { particles::EmitterFrame frame; bool visible{}; };
    using BoneLookup = std::function<std::optional<ContactBoneFrame>(sim::EntityId, std::uint32_t)>;
    // The named bone of the death clone drawn for a dead unit, or the clone's own frame (`named` false) without it.
    struct CloneBone final { ContactBoneFrame bone; bool named{}; };
    using CloneLookup = std::function<std::optional<CloneBone>(sim::EntityId, const std::string&)>;
    void set_clones(CloneLookup clones) { clone_bones_ = std::move(clones); }
    struct TerminalSound final {
        std::string projectile;
        std::array<double, 3> position{};
        bool death_payload{};
        // BA-85: the blast of a land unit's bomb. It sounds as the bomb object's own death.
        std::optional<sim::tactical::TypeId> bomb{};
    };
    // WPJ-35/37: consumed once by audio, only after the lifetime effect was created.
    [[nodiscard]] std::vector<TerminalSound> take_terminal_sounds() {
        return std::exchange(terminal_sounds_, {});
    }
    // UA-17: the wrecks that left since the last call; the next frame() shows their end explosions.
    void note_wreck_ends(const std::span<const WreckEnd> ends) {
        for (const WreckEnd& end : ends) if (end.sequence > wreck_ends_noted_) {
            wreck_ends_noted_ = end.sequence;
            wreck_ends_.push_back(end);
        }
    }
    [[nodiscard]] std::uint64_t wreck_ends_noted() const noexcept { return wreck_ends_noted_; }
    using MuzzleLookup = std::function<std::optional<particles::Vec3>(sim::EntityId, std::uint32_t,
        const sim::tactical::TacticalSnapshot& prefire)>;
    // BP-01: set before prepare; a land battle's projectiles and effects name Land_Model_Name.
    void set_land_battle() { land_ = true; }
    void set_land_muzzle_lookup(MuzzleLookup lookup) {
        land_muzzle_lookup_ = std::move(lookup);
        land_muzzles_ = static_cast<bool>(land_muzzle_lookup_);
    }
    // UA-07: the session view's draw among a type's Death_Clone alternatives, so the explosion is the shown wreck's.
    using DeathCloneDraw = std::function<std::uint64_t(sim::EntityId unit, std::uint64_t death_tick)>;
    void set_death_clone_draw(DeathCloneDraw draw) { death_clone_draw_ = std::move(draw); }
    // WLAB-86: the light scale a unit is drawn with; a model that hangs on the unit takes it too. Unset: one.
    using UnitLight = std::function<std::array<float, 3>(sim::EntityId unit)>;
    void set_unit_light(UnitLight light) { unit_light_ = std::move(light); }
    using ProjectileObserver = std::function<bool(sim::tactical::PlayerId, const sim::math::Vec3&, std::uint64_t, bool)>;
    void observe_projectiles(const sim::tactical::TacticalSnapshot& previous,
                             const sim::tactical::TacticalSnapshot& latest, double presented_tick,
                             ProjectileObserver observer);
    [[nodiscard]] bool projectile_terminal_admitted(const sim::tactical::CombatEvent& event) const;
    [[nodiscard]] float projectile_model_opacity(std::size_t ship) const;
    [[nodiscard]] bool is_projectile_model(std::size_t ship) const { return model_ship_slot_.contains(ship); }
    // The successful poses of this frame whose slot shows another opacity than the last time it was named here, in pose
    // order. Nothing but these shots sets the opacity of a projectile slot.
    struct PosedModel final { std::size_t ship; float opacity; };
    [[nodiscard]] std::span<const PosedModel> posed_model_ships() const noexcept { return posed_ships_; }

    BattleEffects(godot::Node3D& host, const vfs::Vfs& filesystem, const data::Catalog& catalog);
    ~BattleEffects();
    BattleEffects(const BattleEffects&) = delete;
    BattleEffects& operator=(const BattleEffects&) = delete;

    // Resolves each unit type's weapon slots to a projectile look and its death explosion from
    // the tables and the XML catalog. Never fails the view: what does not resolve is reported.
    void prepare(const units::UnitTables& tables, const sim::tactical::CombatTable& combat);
    [[nodiscard]] bool prepare_death_effects(const std::set<sim::tactical::TypeId>& types, const ParticleWorkers& workers);
    // The same in two halves: the data (BattleEffectsData::prepare_data: any thread, no engine call), made here or taken from
    // the preparation ahead of Start, then the engine's prewarm on the main thread.
    using BattleEffectsData::prepare_data;
    void adopt(BattleEffectsData&& prepared);
    void finish_prepare();
    // True when the local scene effect was created (OF-07 radar admission).
    bool move_feedback(const sim::math::Vec3& point, ui::OrderMode mode, bool double_click, std::uint64_t tick);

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
    // Match the first model segment to the fully posed land shooter.
    void place_land_launches(SpacePopulation& population, const sim::tactical::TacticalSnapshot& previous,
        const sim::tactical::TacticalSnapshot& latest, double alpha, std::span<sim::RenderInstance> instances);
    // A shot whose model's surfaces need a place and nothing else (SpacePopulation::plain_surfaces) can wait for the
    // frame's final camera: with this on, pose_projectile_models binds and records it like any other shot but leaves it
    // out of `live`, or only its surfaces when effects follow it, and place_late_shots adds the instances of those in the
    // camera's view. The view that turns it on calls place_late_shots in every frame that posed projectiles, on the main
    // thread, before the frame's snapshots go.
    void set_late_shots(const SpacePopulation* population) noexcept { late_population_ = population; }
    void place_late_shots(const GodotRenderer& renderer, std::vector<sim::RenderInstance>& instances);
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
    // WLEN-44: the scene's wind disturbances of the latest game frame (particle owners read them as they step).
    [[nodiscard]] core::Result<void> set_wind_disturbances(const std::span<const particles::WindDisturbance> disturbances) {
        return registry_->set_wind_disturbances(disturbances);
    }
    [[nodiscard]] core::Result<void> set_particle_detail(const particles::ParticleDetail detail) {
        return registry_->set_detail(detail);
    }
    void set_ground(std::shared_ptr<const particles::GroundTrace> ground) { registry_->set_ground(std::move(ground)); }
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
    void prewarm_effect_programs();
    template <typename SampleOf>
    bool update_corrupt_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const double presented_tick, SampleOf& sample_of);
    bool update_concentrate_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units);
    template <typename SampleOf>
    bool update_lure_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const double presented_tick, SampleOf& sample_of);
    template <typename SampleOf>
    bool update_charged_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const double presented_tick, SampleOf& sample_of);
    template <typename SampleOf>
    bool update_jamming_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const double presented_tick, SampleOf& sample_of);
    void remember_effect_units(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units);
    template <typename SnapshotFor>
    bool present_combat_effects(const platform::LiveTickEvents& record, const BoneLookup& bones, const FixedCamera& camera, SnapshotFor& snapshot_for);
    template <typename SampleOf, typename SnapshotFor>
    bool present_reached_effects(const std::span<const platform::LiveTickEvents> reached, const UnitLookup& units, const BoneLookup& bones, const FixedCamera& camera, const std::uint64_t due, SampleOf& sample_of, SnapshotFor& snapshot_for);
    template <typename ViewFrame>
    bool draw_flying_projectiles(const sim::tactical::TacticalSnapshot& previous, const sim::tactical::TacticalSnapshot& latest, const double alpha, const ViewFrame& view);
    // The status particles of weaken, invulnerability and heal deliveries.
    bool update_weaken_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units);
    template <typename ViewFrame>
    bool draw_defence_beams(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const ViewFrame& view);
    template <typename ViewFrame, typename Random>
    bool draw_lightning(HeroBeamLook::Lightning& lightning, sim::EntityId source, sim::EntityId target,
        const particles::Vec3& start, const particles::Vec3& end, const ViewFrame& view, Random& random);
    template <typename ViewFrame, typename Random>
    bool draw_land_beams(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const ViewFrame& view, Random& random);
    template <typename ViewFrame, typename Random>
    bool draw_ability_beams(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const ViewFrame& view, Random& random);
    bool measure_owner_{};
    std::array<double, 9> owner_timings_{};
    std::array<std::uint64_t, 3> owner_counts_{};
    bool measure_preparation_{};
    double projectile_prepare_ms_{};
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
        [[nodiscard]] std::optional<particles::Vec3> launch_offset(const sim::tactical::Projectile& launch,
            std::uint64_t tick, double weight) const;
        // Per projectile, never per reusable ship. The report map above is
        // insert-only and its nodes outlive all visibility rows.
        std::uint64_t* last_model_tick{};
    };
    live::PresentedFlights presented_flights_;
    live::FlightTable<ProjectileVisibility> projectile_visibility_;
    ProjectileObserver projectile_observer_;
    // A pair of snapshots by identity only: every frame between two ticks brings the same pair, with the same rows.
    struct SnapshotPair final {
        const void* previous{};
        const void* latest{};
        std::uint64_t previous_tick{}, latest_tick{};
        bool operator==(const SnapshotPair&) const = default;
        [[nodiscard]] static SnapshotPair of(const sim::tactical::TacticalSnapshot& previous,
                                             const sim::tactical::TacticalSnapshot& latest) {
            return {&previous, &latest, previous.completed_tick(), latest.completed_tick()};
        }
    };
    std::optional<SnapshotPair> observed_pair_;  // the last observe_projectiles
    std::optional<SnapshotPair> noted_pair_;     // the last note_types, until something else touches what it notes
    std::optional<std::pair<const void*, std::uint64_t>> noted_latest_; // last snapshot whose instances were inserted into entity_types_
    MuzzleLookup land_muzzle_lookup_;
    DeathCloneDraw death_clone_draw_;
    [[nodiscard]] std::optional<particles::Vec3> posed_land_launch(const sim::tactical::Projectile& projectile,
        sim::tactical::TypeId shooter_type, const sim::tactical::TacticalSnapshot& birth,
        const sim::tactical::TacticalSnapshot& prefire) const;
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
            std::string clone_bone{}; // set: the owner is dead and this bone of its death clone carries the effect
        };
        std::optional<Contact> contact;
        std::uint32_t drain_from{};
        particles::EmitterFrame frame;
        sim::EntityId corrupt_target{};
        sim::EntityId concentrate_owner{}, concentrate_target{};
        sim::EntityId lure_team{}; // WLU-09: the luring team it follows
        sim::EntityId blast_owner{};
        bool blast_charged{};
        // WLAB-86: a child of a mesh model effect. It keeps its place in the model, which grows with the steps.
        std::shared_ptr<const std::vector<live::EffectStep>> steps{};
        particles::EmitterFrame in_model{};
        std::optional<particles::EmitterFrame> surface_offset{}; // set: its particles are born on a mesh of the model
        std::optional<sim::tactical::JammingEffect> jamming{}; // WJM-02: the activated jammer handler it belongs to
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
    std::uint64_t land_beams_drawn_{}, land_beams_on_clones_{};
    live::LandCastStarts land_cast_starts_;
    // WLAB-87: the bolts of every cast that still shows some, by caster and victim, with the ends they had last.
    struct LandBolts final {
        std::string effect;
        sim::EntityId victim{};
        particles::Vec3 start{}, end{};
        bool drain{};
    };
    std::map<sim::EntityId, LandBolts> land_bolts_;
    [[nodiscard]] bool start_land_cast(sim::EntityId entity, const std::string& particle, const std::vector<std::string>& bones,
        const UnitLookup& units, std::uint64_t tick);
    // WLAB-86: the mesh model effects that hang on units, and their triangles by texture.
    struct ModelEffect final {
        sim::EntityId owner{};
        std::uint32_t bone{}, lifetime{};
        std::uint64_t born{};
        std::shared_ptr<const live::EffectModel> model;
        std::shared_ptr<const std::vector<live::EffectStep>> steps;
    };
    std::vector<ModelEffect> model_effects_;
    std::map<std::string, Batch> effect_mesh_batches_;
    std::uint64_t model_effects_started_{}, model_effect_frames_{}, model_effect_triangles_{};
    float model_effect_radius_{}; // the farthest drawn corner from its unit
    UnitLight unit_light_;
    std::optional<std::array<float, 3>> model_effect_first_light_; // of the first drawn frame
    audio::LandAbilityCues land_ability_starts_;
    [[nodiscard]] static std::uint32_t carrier_bone(const TypeLooks& looks, const std::vector<std::string>& bones);
    [[nodiscard]] bool start_land_abilities(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units);
    [[nodiscard]] bool start_model_effect(sim::EntityId entity, const std::string& particle, const ParticleType& type,
        std::uint32_t bone, std::uint64_t tick);
    [[nodiscard]] bool draw_model_effects(const UnitLookup& units);
    std::uint64_t laser_beam_tiles_{}, laser_particles_{};
    std::map<sim::EntityId, particles::EffectHandle> energy_owner_effects_;
    std::map<std::uint64_t, sim::tactical::TypeId> spawned_projectile_types_;
    std::map<live::StatusParticle::Key, particles::EffectHandle> status_effects_;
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
    std::uint64_t healing_pulses_{}, healing_particles_{};
    double healing_presented_tick_{};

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
    std::vector<WreckEnd> wreck_ends_;
    std::uint64_t wreck_ends_noted_{};
    // UA-17: the wreck a unit leaves, picked as the session view picks it; null when the type is unknown.
    [[nodiscard]] const WreckLook* wreck_of(const TypeLooks& looks, const sim::tactical::Event& event,
                                            std::uint64_t death_tick) const;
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
    float max_kite_width_{}, max_beam_width_{};
    std::unique_ptr<GodotParticleBackend> backend_;
    std::unique_ptr<particles::EffectRegistry> registry_;
    // #638: the handles of one batched advance or present and their statistics, reused.
    std::vector<particles::EffectHandle> batch_handles_;
    std::vector<particles::EffectFrameStats> batch_stats_;
    std::vector<LiveEffect> effects_;
    bool had_jammers_{};
    BoneLookup contact_bones_;
    CloneLookup clone_bones_;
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
    // One model projectile in flight this frame. The rows point into the frame's flights and projectile_visibility_ and
    // are read within pose_projectile_models only.
    struct ModelFlight final {
        const sim::tactical::Projectile* current;
        const sim::tactical::Projectile* before;
        ProjectileVisibility* visibility;
        std::optional<double> birth;
    };
    // What a late shot's slot last placed: a straight shot keeps its facing, so the next frame only moves it.
    struct LatePlace final {
        SpacePopulation::PlainModel model;
        sim::math::Vec3 course{};   // the step the facing came from, when `straight`
        bool straight{};
        bool placed{};
    };
    // #456 BP-62: one slot pool per model projectile type, its placed ships, and which pool and
    // slot each of those ships is; the projectiles drawn as models this frame.
    struct ModelPool final : ModelPoolBase {
        std::vector<ModelFlight> flights;
        std::optional<SpacePopulation::PlainSurfaces> plain;  // of the type's model, read at the first demand
        bool plain_read{};
        std::vector<LatePlace> late;       // by slot, for a plain model
        std::vector<std::optional<float>> opacities;  // by slot, as last named to posed_model_ships()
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
    // The frame holds the snapshots and selected flights immutable through late placement
    // (the particle lane may run while they are placed).
    struct LateShot final {
        const sim::tactical::Projectile* current;
        const sim::tactical::Projectile* before;
        ModelPool* pool;
        std::size_t slot;
    };
    std::vector<LateShot> late_shots_;
    double late_alpha_{};
    const SpacePopulation* late_population_{};
    std::uint64_t late_placed_{}, late_out_of_view_{};
    live::FlightTable<double> model_births_;
    // Current poses only. Read by the particle workers (opacity) and the
    // owner (birth) until the next observation. Historical poses use bound_before.
    struct EmitterSample final {
        std::uint64_t projectile;
        float opacity;
        std::optional<double> birth;
    };
    core::FlatIdMap<EmitterSample> model_emitter_samples_;
    std::vector<std::uint64_t> model_flight_ids_;
    std::vector<std::uint64_t> modelled_now_;  // ascending
    live::SettledFlights settled_flights_;     // the last pass that found nothing but models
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
    // Shield hits by what the flight met (BP-17, BP-19): a collision triangle of a model with a SHIELD
    // sub-object, a model without that sub-object, or none of such a model's collision triangles. Of the casts that met one,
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
    std::vector<SpawnRow> spawn_log_;
    std::uint64_t effects_dropped_{};
    std::uint64_t max_live_effects_{};
    std::uint64_t move_feedback_at_release_{};
    std::string failure_;
    bool released_{};
};

} // namespace eawr::presentation::godot_backend
