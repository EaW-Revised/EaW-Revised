#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/animation/idle_playback.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/presentation/particles/attachment_lifecycle.hpp"
#include "eawr/presentation/particles/catchup_screen_space.hpp"
#include "eawr/presentation/particles/particles.hpp"
#include "eawr/presentation/particles/proxy_binding.hpp"
#include "eawr/presentation/particles/render.hpp"
#include "eawr/presentation/particles/slot_marks.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/space_population.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/vfs/vfs_fwd.hpp"
#include "ahead_job.hpp"
#include "emitter_asset_inputs.hpp"
#include "particle_adapter.hpp"
#include "projectile_sample.hpp"
#include "space_populate.hpp"

#include <godot_cpp/classes/node3d.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::presentation::live { struct LiveUnitPose; }

namespace eawr::presentation::godot_backend {

// The particle proxies of the live battle's units (#394, docs/behaviour/battle-presentation.md
// BP-40 to BP-46): what a FoC space unit's model runs on its own bones while it flies.
// - Engine emitters (proxy names starting "pe", as the Nebulon-B's pe_nebulonengines and the
//   Tartan's pe_tartanengine_*) run while the unit's engines are online and stop for good once
//   they are off-line (its last engine hardpoint destroyed). While online they draw at FoC's
//   brightness, 0.2 + 0.8 x speed / maximum speed: dim at rest, full at top speed.
// - Turbo engine ("pte"), power-to-weapons ("pptw") and missile-shield ("prs") emitters are
//   hidden when the object is created. While TURBO or SPOILER_LOCK runs the turbo engines
//   replace the engine emitters, and POWER_TO_WEAPONS shows its effect (#76, AB-31, AB-32); a
//   proxy the model authors hidden is shown by the same emitter-type switch (BP-43).
// - Ion-stun ("pi") emitters run while the unit is ion stunned (space-damage IS-09), authored
//   hidden or not: FoC loads the authored flag into the code flag the stun clears. When the stun
//   ends they stop emitting and their particles drain.
// - A hardpoint's damage emitters (the proxies below its Damage_Particles bone) run from the
//   moment it is destroyed; the emitters below a destroyed hardpoint's Engine_Particles bone
//   stop when it sets Engine_Death_Hide_Engine_Particles.
// - A death clone runs its own model's proxies (#421, BP-46): each rides its bone on the clone's
//   death clip pose, starts when the clip shows that bone and stops emitting when it hides it,
//   its particles draining (BP-48, the debug build, over the clip's per-frame
//   bone visibility); a bone shown again starts a fresh instance. So the corvette's pieces trail
//   p_rebelsmokedeath until each one vanishes, and each vanishing piece fires its
//   p_explosion_big00; a station's fire billows and explosion chains emit from the meshes of
//   its pieces. When the clone leaves, what still runs stops and drains. A clone without a
//   death clip runs them on its model's rest pose: a destroyed station's hull keeps burning.
// Admission is the static space map's attached plan (particles::plan_map_effects over
// scene::hidden_hardpoint_proxies) plus those emitter-type rules, but each emitter moves with
// the ship: its frame is the ship's drawn model transform composed with the proxy bone's bind
// frame, set every drawn frame. A model projectile's own emitters use the bone's frame on
// the projectile's idle clip at its age instead (BP-76), so the Krayt ion shot's rings
// orbit its axis. The emitters advance in 30 Hz samples; a frame drawn between
// two samples draws them again at its own pose and camera (#433): the particles that live in
// their emitter's frame (FoC's linked particles, BP-40, as the engine glows) follow it in rotation
// as well as translation, so the glow stays on the nozzles through a turn.
// A frame that reaches many ticks at once (a presentation stall, #406) runs each sample it
// catches up on at that sample's own presented tick: the ship's pose, visibility, hardpoint
// states and engines come from the snapshots of that tick, so a damage emitter is born at its
// hardpoint's death and aged from there, and a moving ship leaves its trail. A sample whose
// snapshots have left the session's history has no known pose: its ships run nothing (as when
// hidden, BP-44), and their emitters start again at the oldest sample the history holds.
//
// A pure consumer of the population's live ship poses and hardpoint states and of the session's
// snapshots; it never feeds back, so the session's hashes are unchanged.
class UnitEmitters final {
public:
    UnitEmitters(godot::Node3D& host, const vfs::Vfs& filesystem,
                 std::span<const sim::tactical::DurabilityProfile> durability);
    ~UnitEmitters();
    UnitEmitters(const UnitEmitters&) = delete;
    UnitEmitters& operator=(const UnitEmitters&) = delete;

    // CPU asset preparation only, before Begin: no particle instances, random
    // draws or lifecycle updates. Unknown later assets keep the lazy fallback.
    void prepare_assets(const SpacePopulation& population);
    // What that preparation reads of the population's live ships, copied.
    [[nodiscard]] static EmitterAssetInputs asset_inputs(const SpacePopulation& population);
    // The same in two parts. The data stage reads and parses the assets of `inputs` on a thread of its own, which keeps
    // `filesystem` alive; until it is taken or dropped the caller uses no other member that reads prepared assets.
    void start_prepare(EmitterAssetInputs inputs, std::shared_ptr<const vfs::Vfs> filesystem);
    // Whether a data stage was started for exactly these inputs and not yet taken or dropped.
    [[nodiscard]] bool preparing(const EmitterAssetInputs& inputs) const { return ahead_job_ && ahead_inputs_ == inputs; }
    [[nodiscard]] bool prepare_done();
    void take_prepare(); // after prepare_done(); throws what the data stage threw
    // Stops a data stage nobody took and forgets what it prepared. A no-op otherwise.
    void drop_prepare_ahead();
    // The backend stage uses Godot: the calling thread, after take_prepare().
    void finish_prepare_assets();

    // What a unit's snapshot says about its engine and ability emitters: the engines online
    // (BP-42), TURBO or SPOILER_LOCK running, POWER_TO_WEAPONS running (#76, AB-31, AB-32).
    struct Modes final {
        bool engines_online{true};
        bool turbo{};
        bool power_to_weapons{};
        bool ion_stun_effect{}; // IS-09: initialization hides this type's ion emitters
        bool ion_stunned{};  // IS-09: the stun shows the ion-stun ("pi") emitters
        bool invulnerability{}; // WHE-52: the active Falcon mode shows "pem" emitters
        bool gravity_well{}; // BP-73: INTERDICT shows "pgw"
        bool missile_shield{}; // BP-73: MISSILE_SHIELD shows "prs"
        bool blast_charging{}; // BP-74/WHE-35: the buildup mesh's proxies
        bool blast_charged{}; // WHE-36/FD-55: retain until the published cleanup poll
        friend bool operator==(const Modes&, const Modes&) = default;
    };

    using SnapshotAt = std::function<std::shared_ptr<const sim::tactical::TacticalSnapshot>(std::uint64_t)>;
    // R-LIT-01/R-LIT-04: live bump particles use the same scene sun and fill
    // as static map particles, including map hazards admitted to the session.
    void follow_lighting(const GodotRenderer& renderer);
    // N1: with this on, frame() starts the frame's own-sample batch (step, stream build, pack) on the particle workers
    // WITHOUT the calling thread and returns true with final_pending(); the caller then does work that touches
    // neither this owner nor its backend, and calls finish_frame, which joins the batch, commits in the same order,
    // takes the statistics and runs the frame's projectile batch. The output equals the inline frame's. Off by default.
    void set_async_final(bool on) noexcept { async_final_ = on; }
    [[nodiscard]] bool final_pending() const noexcept { return final_pending_; }
    // False (failure() set) when the backend failed. A no-op when nothing is pending.
    [[nodiscard]] bool finish_frame(const SpacePopulation& population);
    // #421: a death clone as it is drawn at a presented tick: its model transform and its death
    // clip's pose (bones in the model's order, with their visibility). No bones for a clone
    // without a death clip: it stands in its model's rest pose.
    struct ClonePose final {
        sim::math::Mat3x4 model_to_world{};
        std::vector<animation::BonePose> bones;
    };
    // Nullopt when live ship `ship` is no death clone shown at that presented tick.
    using ClonePoseAt = std::function<std::optional<ClonePose>(std::size_t ship, double presented_tick)>;
    // #456: the model transform of model projectile slot `ship` at a presented tick; nullopt
    // when its projectile was not in flight then.
    using BirthAt = std::function<std::optional<double>(std::size_t ship)>;
    using ProjectileBirthAt = std::function<std::optional<std::pair<double, std::uint64_t>>(std::size_t ship)>;
    // Only the read-only sample runs on workers. The report, like the registry, commits in slot order.
    using ProjectilePoseAt = std::function<std::optional<ProjectileSample>(std::size_t ship, double presented_tick)>;
    using RecordProjectilePose = std::function<void(ProjectileSample::Stamp)>;
    // #535: a unit's fog fade opacity (space-fog-presentation.md FW-16), 1 when it is not fading.
    using FadeOpacity = std::function<float(sim::EntityId entity)>;
    using ProjectileOpacity = std::function<float(std::size_t ship)>;
    // #4444 (FC-R05): the engine brightness a retreating ship is made to show, nullopt for the ship's own (BP-45).
    using EngineBrightness = std::function<std::optional<float>(sim::EntityId entity)>;
    // One presentation frame, after SpacePopulation::pose_live. The emitter clock follows
    // `presented_tick`: projectile proxies use elapsed pose time (PS-42), while
    // other owners keep one 30 Hz sample per session tick, as battle effects do, and
    // starts like theirs at the first frame or at the birth of the oldest tick in `reached`.
    // False (failure() set) when the particle backend failed.
    // `previous`/`latest` are the snapshots the frame interpolates between: the engines' state
    // and the speed of each unit come from them. The samples the frame catches up on before its
    // own read `snapshot_at` as `viewer` sees them, or every unit's when `reveal`
    // (--eawr-live-reveal) is set. The death clones' poses come from `clone_pose_at` and the
    // model projectiles' from `projectile_pose_at` (#456), at each sample's own presented tick;
    // a revealed model projectile or launch-slot death clone draws the same as an owned one.
    [[nodiscard]] bool frame(const SpacePopulation& population, std::span<const platform::LiveTickEvents> reached,
                             const SnapshotAt& snapshot_at, sim::tactical::PlayerId viewer,
                             const sim::tactical::TacticalSnapshot& previous,
                             const sim::tactical::TacticalSnapshot& latest, const ClonePoseAt& clone_pose_at,
                             const ProjectilePoseAt& projectile_pose_at, const RecordProjectilePose& record_projectile_pose,
                             const FixedCamera& camera,
                             double presented_tick, bool reveal = false, const FadeOpacity& fade_opacity = {},
                             std::span<const sim::EntityId> unfogged_props = {},
                             const ProjectileOpacity& projectile_opacity = {},
                             const BirthAt& clone_birth_at = {}, const ProjectileBirthAt& projectile_birth_at = {},
                             const EngineBrightness& engine_brightness = {});
    // The slots with an active or retiring death clone (LiveSessionView::clone_ships, ascending), set before each
    // frame(). A death clone outside this list that holds no emitter state has nothing to do and is not visited. Unset:
    // every slot is looked at.
    void set_clone_ships(std::vector<std::size_t> ships) noexcept { playing_clone_slots_ = std::move(ships); }
    // #638: the pool the particle systems step on (null: the main thread alone); it must outlive
    // this object's frames.
    // PF particle spread (E): the same pool also runs the pure part of the per-ship loops (ordered_spread.hpp).
    void set_workers(const particles::StepExecutor* workers) noexcept {
        workers_ = workers;
        registry_->set_executor(workers);
        if (backend_) backend_->set_executor(workers);  // the backend packs its instanced rows on it too
    }
    // L1.2: the render backend, for the frame's latches (ParticleLatches); null once released.
    [[nodiscard]] GodotParticleBackend* particle_backend() noexcept { return backend_.get(); }
    void measure_particles(bool on) noexcept {
        registry_->begin_measurement(on);
        measure_owner_ = on;
        owner_timings_ = {};
    }
    // Fine diagnostic only: setup, fading, catch-up, owner update, placement,
    // brightness, registry calls, final bookkeeping, then caller clone retirement.
    [[nodiscard]] const std::array<double, 9>& owner_timings() const noexcept { return owner_timings_; }
    [[nodiscard]] double* clone_retire_timer() noexcept { return measure_owner_ ? &owner_timings_[8] : nullptr; }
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
    void measure_preparation(bool enabled) noexcept {
        measure_preparation_ = enabled;
        emitter_prepare_ms_ = clone_prepare_ms_ = 0.0;
    }
    [[nodiscard]] double emitter_prepare_ms() const noexcept { return emitter_prepare_ms_; }
    [[nodiscard]] double clone_prepare_ms() const noexcept { return clone_prepare_ms_; }
    [[nodiscard]] double* clone_prepare_timer() noexcept { return measure_preparation_ ? &clone_prepare_ms_ : nullptr; }
    // Called after sample catch-up only for a terminal geometry-hidden clone.
    // Visible-bone effects must be exhausted; hidden-bone effects move to the
    // existing orphan/drain path with their last frames.
    [[nodiscard]] bool retire_clone(std::size_t ship, std::span<const animation::BonePose> final_bones);
    void release();
    [[nodiscard]] const std::string& failure() const noexcept { return failure_; }
    // The report's "unit_emitters" member, followed by ",\n".
    void write_report(std::ostream& output) const;
    void owner_census(diagnostics::OwnerCensus& output) const;
    void collect_axis_diagnostics(bool enabled) noexcept { collect_axis_diagnostics_ = enabled; }
    // --eawr-perf-trace (#601): the running emitters' particles after the last clock sample.
    [[nodiscard]] std::uint64_t particles() const noexcept { return particles_; }

private:
    float sample_seconds_{};
    bool measure_owner_{};
    std::array<double, 9> owner_timings_{};
    bool measure_preparation_{};
    double emitter_prepare_ms_{};
    double clone_prepare_ms_{};
    // One admitted proxy of a ship: its effect and its frame in the ship's model space.
    struct Wanted final {
        std::size_t proxy{};
        std::string proxy_name;
        std::string effect;
        sim::math::Mat3x4 local{};
        std::uint32_t seed{};
        std::size_t capacity{};
        // An EnhancedMesh system (the engine emitters) emits from the mesh on the proxy bone's
        // parent: its geometry and that bone's bind frame in the ship's model space.
        std::optional<particles::MeshBinding> mesh;
        std::optional<sim::math::Mat3x4> mesh_local;
        bool failed{};  // could not start; reported once per plan, not retried
        bool engine{};  // an engine emitter (BP-42): drawn at the ship's engine brightness
        bool ion_stun{};  // an ion-stun ("pi") emitter (IS-09)
        bool power_to_weapons{};  // AB-32: drains when the ability hides it (BP-48)
        bool invulnerability{};
        bool gravity_well{};
        bool missile_shield{};
        bool blast_effect{};
        // A model projectile's own proxy: its bone, which the projectile's idle clip moves.
        std::optional<std::uint32_t> idle_bone{};
        std::optional<std::size_t> build_mesh_bone{};
        // systems_ is an insert-only map. Completed definitions remain immutable for this owner's lifetime.
        const particles::SystemDefinition* definition{};
    };
    struct Running final {
        std::size_t proxy{};
        particles::EffectHandle handle{};
        sim::math::Mat3x4 local{};
        std::optional<sim::math::Mat3x4> mesh_local;
        bool engine{};
        bool ion_stun{};  // an ion-stun ("pi") emitter (IS-09)
        bool power_to_weapons{};
        std::uint64_t born{};  // the clock sample it was started for
        bool invulnerability{};
        std::size_t log{};     // its start_log_ row, or start_log_limit
        // An engine emitter an ability swap hid (BP-65): it no longer emits, its residual
        // particles are drawn until they are gone, then it is released.
        bool draining{};
        std::uint64_t drain_from{};  // the clock sample it began draining at
        bool gravity_well{};
        bool missile_shield{};
        bool blast_effect{};
        float catchup_seconds{};
        bool elapsed_clock{}; // PS-42: projectile proxies share the drawn pose's elapsed clock.
        std::optional<std::uint32_t> idle_bone{};  // as Wanted::idle_bone; `local` then follows the clip
        std::optional<std::size_t> build_mesh_bone{};
        bool attack_clip{}; // BP-78: started while an attack clip posed the unit; drains when the clip hides it or ends
        std::optional<float> applied_brightness{};  // last successful write to this handle
    };
    // One started emitter: the unit, the proxy, the session tick whose state started it, the
    // clock sample it was born at, its origin then, its age when a frame first drew it, and how
    // many frames between samples drew it again (#433).
    struct StartRow final {
        sim::EntityId entity{};
        std::string proxy;
        std::uint64_t tick{};
        std::uint64_t born{};
        std::optional<std::array<float, 3>> origin;
        std::optional<std::uint64_t> first_age;
        std::uint64_t presented{};
        std::uint64_t max_visible_quads{};
    };
    static constexpr std::size_t start_log_limit = 256;
    // #421: one proxy of a death clone: the instances its bone's visibility starts and drains.
    struct CloneProxy final {
        std::size_t proxy{};
        std::string name;
        std::size_t bone{};
        std::optional<particles::AttachmentLifecycle> life;
        std::optional<particles::EmitterFrame> last;  // the frame of its last sample
        // An EnhancedMesh system emits from the mesh on the proxy bone's parent, posed by the
        // clip like the proxy: that bone, and the mesh frame of the last sample.
        std::optional<std::size_t> mesh_bone;
        std::optional<particles::MeshFrame> last_mesh;
        // Moves with the proxy until its CPU batch has joined and its owner completes it.
        std::optional<particles::PreparedAttachmentStep> pending{};
    };
    // A clone emitter's start: the unit, the proxy, and the session tick and clock sample of the
    // sample that started it.
    struct CloneStartRow final {
        sim::EntityId entity{};
        std::string proxy;
        std::uint64_t tick{};
        std::uint64_t born{};
    };
    struct Ship final {
        // The two vectors frame() checks for every pooled slot come first, so that check touches
        // the start of each slot only.
        std::vector<Running> running;
        // #421: a death clone's proxies, planned at its first shown sample.
        std::vector<CloneProxy> clone;
        sim::EntityId entity{};
        std::uint64_t projectile_generation{};
        // Current binding from this frame's latest snapshot, including a cached missing result.
        std::uint64_t birth_query_frame{};
        std::optional<std::pair<double, std::uint64_t>> current_birth;
        // A model projectile's idle clip (null: none, or not a projectile) and how it plays.
        const animation::Player* idle_clip{};
        animation::IdlePlayback idle_playback{};
        // The clip's start frame for the flight `idle_start_generation` (retail's random start, hashed).
        std::uint32_t idle_start_frame{};
        std::optional<std::uint64_t> idle_start_generation;
        struct AttachedModel final {
            std::size_t hardpoint{};
            std::size_t proxy_base{};
            scene::Placement placement;
            sim::math::Mat3x4 local{};
        };
        bool attachments_planned{};
        std::vector<AttachedModel> attachments;
        bool planned{};
        std::vector<scene::HardpointState> states;  // the states the plan was made for
        Modes modes;                                // and the engines' and abilities' modes
        // BP-45: FoC's engine emitter brightness from the ship's last step (1 until it has one).
        float engine_brightness{1.0F};
        // The report's engine_brightness_ node for `brightness_entity` (std::map nodes keep their
        // address), so the per-frame write needs no lookup.
        double* brightness_slot{};
        sim::EntityId brightness_entity{};
        std::vector<Wanted> wanted;
        // BP-77: the last plan's sampled visibility and the pad whose
        // visibility governs the residual particles after the child leaves.
        std::vector<std::uint8_t> build_visibility;
        bool attack_clip{}; // BP-78: the plan was made on an attack clip's pose
        std::optional<std::uint32_t> alternate; // WBS-05: the alternate the plan was made for
        sim::EntityId build_parent{};
        // True once update() has made `running` match `wanted`; cleared by every change that can break
        // the match (a replan, stop_all, a released emitter), so a quiet ship skips the walk.
        bool reconciled{};
        // Last ordinary-frame pose successfully applied to these running emitters.
        // Historical placement, a replan or a stop invalidates it.
        std::optional<sim::math::Mat3x4> placed_pose;
        bool clone_planned{};
        // D-ss: the last decision (hysteresis state) and this frame's: skip the historical pass.
        bool per_tick_sampling{};
        bool skip_historical{};
    };
    struct ModelFrames final {
        std::vector<std::optional<bool>> blast_phases; // BP-74: proxy ancestors' charge mesh, false=buildup
        std::vector<std::optional<sim::math::Mat3x4>> bones;
        bool bind_pose{};
    };
    struct EffectSystem final {
        std::optional<particles::SystemDefinition> system;
        std::size_t capacity{};
        std::string cause;
    };

    [[nodiscard]] const assets::Texture* resolve_texture(std::string_view name);
    // Emitter metadata for the model at `path`: a geometry-stripped copy (bones, mesh names and bones,
    // proxies; no submeshes) built once from a transient decode, so no decoded Model stays pinned.
    // Null when the path is no model. It never reaches a renderer upload (assets::geometry_stripped).
    [[nodiscard]] const assets::Model* emitter_model(const std::string& path);
    // The mesh binding of proxy `ordinal` of the model at `path` (EnhancedMesh emitters only):
    // decoded once from a transient reload, then kept for every replan.
    [[nodiscard]] const core::Result<particles::ProxyMeshBinding>& emitter_binding(const std::string& path,
                                                                                    std::size_t ordinal);
    // The prepared binding for the frame path: null (and counted) when preparation missed it; never decodes.
    [[nodiscard]] const core::Result<particles::ProxyMeshBinding>* planned_binding(const std::string& path,
                                                                                    std::size_t ordinal);
    [[nodiscard]] const EffectSystem& effect_system(const std::string& path);
    [[nodiscard]] const ModelFrames* model_frames(const std::string& path, const assets::Model*& model);
    void prepare_assets_data(const EmitterAssetInputs& inputs, const viewer::AheadControl& control);
    // Of everything the data stage prepared, with the prewarm's order: equal digests mean equal emitters at Begin.
    [[nodiscard]] std::uint64_t prepared_digest() const;
    void plan(Ship& ship, const SpacePopulation::LiveShipEmitterView& view,
              std::span<const scene::HardpointState> states, Modes modes);
    void plan_model(Ship& ship, const SpacePopulation::LiveShipEmitterView& view,
                    const scene::Placement& placement, const sim::math::Mat3x4& attachment,
                    std::size_t proxy_base, std::span<const scene::HardpointAttachment> hardpoints,
                    std::span<const scene::HardpointState> states, Modes modes);
    void stop_all(Ship& ship, const char* reason, bool drain_build = false);
    using Emitting = std::map<sim::EntityId, std::map<std::string, std::uint64_t>>;
    [[nodiscard]] Emitting emitting_units() const;
    // Replans a ship whose hardpoint states or engines changed, stops what the plan no longer
    // admits and starts what it newly admits, born at clock sample `born` for session tick `tick`.
    void update(Ship& ship, const SpacePopulation::LiveShipEmitterView& view,
                std::span<const scene::HardpointState> states, Modes modes, std::uint64_t tick,
                std::uint64_t born, std::span<particles::SystemDefinition> starts = {}, bool allow_starts = true);
    // Stands every running emitter of ship `index` at its bone on model transform `pose`.
    void place(std::size_t index, const sim::math::Mat3x4& pose);
    void pose_on_build_clip(Ship& ship, const SpacePopulation::LiveShipEmitterView& view);
    // The idle clip of a model projectile's model, bound once per (model, clip); null when it has none.
    [[nodiscard]] const animation::Player* projectile_idle_clip(const SpacePopulation::LiveShipEmitterView& view);
    [[nodiscard]] const animation::Player* projectile_idle_clip(const std::string& model_path, const std::string& idle_animation);
    // Moves a model projectile's running emitters to their bones on its idle clip, `age_ticks` session
    // ticks after the projectile was created, where retail starts the clip (docs/asset-formats.md
    // #idle-clip-playback). Mutates each such emitter's `local`; place() then stands it there.
    void pose_on_idle_clip(Ship& ship, std::string_view object_id, double age_ticks);
    // PF particle spread (E): place() in two parts. The frames of a ship's running emitters at `pose` are pure
    // (fixed-point composes), so they are computed on the particle workers (compute_placed); the registry calls, the
    // release of an emitter that cannot be placed and the start log stay on the calling thread, in ship order
    // (place_prepared). Together they equal place().
    struct PlacedEmitter final {
        std::optional<particles::EmitterFrame> frame;
        std::optional<particles::MeshFrame> mesh;
    };
    static void compute_placed(const Ship& ship, const sim::math::Mat3x4& pose, PlacedEmitter* out);
    void place_prepared(std::size_t index, const PlacedEmitter* placed);
    // True when update() would change nothing for this ship: it is planned for this unit, its modes and hardpoint
    // states are those of the plan and its running emitters match the plan. Reads only the ship.
    [[nodiscard]] static bool update_is_noop(const Ship& ship, const SpacePopulation::LiveShipEmitterView& view,
                                             std::span<const scene::HardpointState> states, const Modes& modes);
    // What the pure stage of one ship of a per-ship loop leaves for its commit (see frame()).
    struct ShipPrep final {
        std::optional<SpacePopulation::LiveShipEmitterView> view;
        const sim::tactical::TacticalInstance* now{};
        Modes modes;
        std::vector<scene::HardpointState> states;  // historical samples: the states the sample's instance gives
        std::optional<sim::math::Mat3x4> pose;      // historical samples: the sample's model transform
        std::optional<ProjectileSample::Stamp> projectile;
        std::vector<particles::SystemDefinition> starts;  // fresh copies for a returning projectile slot
        float opacity{1.0F};       // that of a projectile, 1 for a unit
        float model_opacity{1.0F}; // what the model of a unit is drawn with (FW-32), 1 for a projectile
        bool normal{};            // an ordinary ship the pure stage handled; false: the commit runs the full serial path
        bool noop{};              // update_is_noop for the (states, modes) above
        bool has_brightness{};
        double brightness{};      // BP-45: the engine brightness the commit stores
        std::size_t placed_first{};  // this ship's PlacedEmitter range in placed_ (its running emitters), filled when noop
        std::size_t placed_count{};
        bool placed{};
        double compute_ms{};      // measure_preparation_ only: CPU time of compute_placed
        // Reset all per-pass values while retaining only the vectors' storage. In particular,
        // destroy copied systems and clear borrowed views before a slot is reused.
        void reset() {
            view.reset(); now = nullptr; modes = {};
            states.clear(); pose.reset(); projectile.reset(); starts.clear();
            opacity = model_opacity = 1.0F; normal = noop = has_brightness = false; brightness = 0;
            placed_count = 0; placed = false; compute_ms = 0;
        }
    };
    static void prepare_starts(const Ship& ship, ShipPrep& prep);
    // Advances nonprojectile emitters and clones by one 30 Hz sample.
    [[nodiscard]] bool advance_sample(bool async_final = false, bool intermediate = false);
    // Stable slot order within each clock. Only the clone passes visit the clone slots.
    void collect_slots(bool historical);
    [[nodiscard]] bool advance_running(float delta_seconds, bool projectiles, bool intermediate = false);
    // advance_running in its parts: the handles and steps of the batch (batch_handles_, batch_deltas_), and
    // the statistics, drain releases and counters the batch's results give (batch_stats_ or projectile_stats_), in running order.
    void collect_running(float delta_seconds, bool projectiles);
    void finish_running(bool projectiles);
    // What frame() does after its last batch: the fighter experiment's count and the births' first ages.
    [[nodiscard]] bool finish_tail(const SpacePopulation& population);
    bool async_final_{};            // N1: kick the frame's own-sample batch without the caller
    bool final_pending_{};          // N1: that batch is running; finish_frame is owed
    double final_presented_tick_{}; // the tick the projectile batch of the same frame runs at
    // D-ss: decides per ship which ones skip the historical pass of this multi-sample frame
    // (Ship::skip_historical) and updates the census. Presentation data only. Returns whether the historical
    // walk still needs the interpolated unit poses (some ordinary ship keeps its pass).
    [[nodiscard]] bool decide_single_pass(const SpacePopulation& population, const sim::tactical::TacticalSnapshot& previous,
                            const sim::tactical::TacticalSnapshot& latest, const FixedCamera& camera, std::uint64_t owed,
                            const FadeOpacity* fade, std::vector<sim::EntityId>& fading_emitters);
    std::vector<std::size_t> skipped_;  // ships flagged skip_historical this frame (cleared at the next frame)
    [[nodiscard]] bool advance_projectiles(double presented_tick, bool intermediate = false);
    // #433: draws every running emitter again at the frame last set, without advancing.
    [[nodiscard]] bool present_running();
    // #421: a death clone's proxies, from the model its placement draws.
    void plan_clone(Ship& ship, const SpacePopulation::LiveShipEmitterView& view, bool rest);
    // One sample of death clone `index` at `pose` (nullopt: not shown, so what runs leaves),
    // for session tick `tick` at clock sample `born`.
    void step_clone(std::size_t index, const SpacePopulation::LiveShipEmitterView& view,
                    const std::optional<ClonePose>& pose, std::uint64_t tick, std::uint64_t born);
    // A clone's proxies that are still live go on draining where they last stood.
    void orphan_clone(Ship& ship);
    void send_brightness(Ship& ship, float opacity, float model_opacity);
    // Prepares a clone sample; advance_sample batches and completes it in owner order.
    bool step_clone_proxy(CloneProxy& proxy, bool visible, const particles::EmitterFrame& frame,
                          const particles::MeshFrame* mesh, sim::EntityId entity, std::uint64_t tick,
                          std::uint64_t born);

    godot::Node3D* host_;
    const vfs::Vfs* filesystem_;
    std::vector<sim::tactical::TypeId> ion_stun_types_;
    scene::VfsAssetCache cache_;
    std::map<std::string, std::unique_ptr<const assets::Model>> emitter_models_;
    std::map<std::pair<std::string, std::size_t>, core::Result<particles::ProxyMeshBinding>> emitter_bindings_;
    std::map<std::string, std::optional<assets::Texture>, std::less<>> textures_;
    // Textures the data thread decoded for the prewarm and nobody asked for yet; resolve_texture takes them.
    std::map<std::string, std::optional<assets::Texture>, std::less<>> ahead_textures_;
    [[nodiscard]] std::optional<assets::Texture> decode_particle_texture(const std::string& lowered_name) const;
    // The backend's warm-emitter allowance (policies, texture bytes); the prewarm read-ahead keeps the same limits.
    static constexpr std::size_t warm_policy_limit = 512;
    static constexpr std::uint64_t warm_texture_limit = 96U * 1024U * 1024U;
    std::unique_ptr<GodotParticleBackend> backend_;
    std::unique_ptr<particles::EffectRegistry> registry_;
    // #638: the handles of one batched advance or present and their statistics, reused.
    std::vector<particles::EffectHandle> batch_handles_;
    std::vector<float> batch_deltas_;
    std::vector<std::uint8_t> batch_unlogged_;
    // Keep each clock's result storage. Resizing the ship batch down to the
    // handful of clone effects used to discard its nested vectors each tick.
    std::vector<particles::EffectFrameStats> batch_stats_, projectile_stats_, clone_stats_;
    std::map<std::string, ModelFrames> frames_;
    // (Model path, idle clip path) -> the clip's player bound to that model; nullopt when it does not load or bind.
    std::map<std::pair<std::string, std::string>, std::optional<animation::Player>> projectile_idle_clips_;
    // The pose pose_on_idle_clip samples into, kept so that a shot on a clip allocates nothing per frame.
    animation::Pose idle_pose_;
    // Clips that did not bind, poses that did not sample, and emitter bones the pose could not place.
    std::uint64_t projectile_idle_failures_{};
    std::uint64_t projectile_idle_poses_{};     // idle clip poses the projectiles' emitters were moved to
    std::map<std::string, EffectSystem> systems_;
    std::vector<const EffectSystem*> prewarm_reachable_systems_;
    std::set<std::string> model_paths_;
    std::map<std::string, std::uint64_t> unprepared_models_, unprepared_systems_, unprepared_frames_, unprepared_bindings_;
    bool assets_prepared_{};
    std::uint64_t prepared_model_requests_{}, prepared_models_{}, prepared_system_requests_{}, prepared_systems_{};
    std::uint64_t prepared_source_bytes_{};
    double asset_prepare_ms_{};
    std::uint64_t backend_warm_requested_{}, backend_warm_admitted_{}, backend_warm_refused_{}, backend_warm_refused_programs_{};
    std::size_t backend_warm_policies_{};
    std::uint64_t backend_warm_texture_bytes_{};
    double backend_warm_ms_{};
    GodotParticleBackend::EmitterPrewarmWork backend_warm_work_;
    std::vector<Ship> ships_;
    std::vector<std::size_t> visit_, sampled_slots_, projectile_slots_, clone_slots_;
    std::optional<std::vector<std::size_t>> playing_clone_slots_;
    particles::SlotMarks visit_marks_;
    // Fills visit_ with the slots the frame's own sample has something to do for, ascending.
    void collect_visits(const SpacePopulation& population, bool land);
    bool first_age_pending_{};
    // PF particle spread (E): the pure stage's results per ship of the running per-ship loop, and the placed frames.
    const particles::StepExecutor* workers_{};
    std::vector<ShipPrep> prepared_;
    // Cleared before each historical snapshot is released; capacity is reused across frames.
    std::vector<live::LiveUnitPose> historical_units_;
    std::vector<sim::EntityId> historical_entities_;
    std::vector<PlacedEmitter> placed_;
    // Fewer ships than this per slice are not worth a dispatch to the workers.
    static constexpr std::size_t min_spread_ships = 16;
    particles::CameraFrame camera_frame_{};
    std::optional<double> clock_start_;
    std::optional<double> projectile_clock_tick_;
    std::uint64_t samples_{};
    std::uint64_t sampled_particles_{};
    // Report counters.
    std::uint64_t frames_count_{};
    std::uint64_t max_running_{};
    std::uint64_t plans_{};
    std::map<std::string, std::uint64_t> started_;        // proxy -> effect starts
    Emitting emitting_at_release_;
    std::map<std::string, std::uint64_t> stopped_;        // reason -> effect stops
    std::map<std::string, std::uint64_t> not_admitted_;   // proxy: cause -> ships
    std::map<std::string, std::uint64_t> start_failed_;   // effect: cause -> count
    std::uint64_t max_particles_{};
    std::uint64_t particles_{};
    std::uint64_t folded_frames_{};    // frames whose catch-up folded (three or more samples due at once)
    std::uint64_t caught_up_{};        // samples run at their own tick before a frame's own
    // D-ss census (ships per multi-sample frame): kept the historical pass, took one pass, culled (one pass),
    // and the predicted error of the ships that were not culled, in bins of
    // <1/16, <1/8, <1/4, <1/2, <1, <2, <4, <8, >= 8 pixels.
    particles::CatchupCensus ss_;
    std::uint64_t idle_visits_skipped_{};
    std::uint64_t unknown_samples_{};  // of those, samples whose snapshots had left the history
    std::uint64_t presented_frames_{};   // frames between samples that drew a running emitter (#433)
    std::uint64_t presented_effects_{};  // running emitters drawn on those frames
    std::vector<StartRow> start_log_;
    // #421: the death clones' emitters.
    std::vector<CloneProxy> clone_orphans_;
    // BP-62: the emitters of finished shots, detached from their slot. They drain where the shot ended.
    std::vector<Running> trails_;
    std::uint64_t trails_started_{}, trails_finished_{}, trails_cut_short_{}, max_trails_{}, max_trail_quads_{}, trails_live_at_release_{};
    // By model path: the rest pose of the clones that have no death clip.
    std::map<std::string, std::vector<animation::BonePose>> clone_rest_bones_;
    std::uint64_t clone_ships_{};
    std::map<std::string, std::uint64_t> clone_started_;  // proxy -> instances started
    std::map<std::string, std::uint64_t> clone_hidden_;   // proxy -> hides (stopped, draining)
    std::map<std::string, std::uint64_t> clone_not_run_;  // proxy: cause -> clones
    std::map<std::string, std::uint64_t> clone_failed_;   // proxy: cause -> count
    std::uint64_t engine_drains_started_{};
    std::uint64_t engine_drains_finished_{};
    std::uint64_t engine_drains_cut_short_{};
    // IS-09: ion-stun emitters the stun's end hid, drained like the engines' (BP-65).
    std::uint64_t ion_stun_drains_started_{};
    std::uint64_t ion_stun_drains_finished_{};
    std::uint64_t ion_stun_drains_cut_short_{};
    std::uint64_t ion_stun_max_particles_{};
    std::uint64_t ion_stun_dropped_at_capacity_{};
    std::uint64_t power_to_weapons_drains_started_{};
    std::uint64_t power_to_weapons_drains_finished_{};
    std::uint64_t power_to_weapons_drains_cut_short_{};
    std::uint64_t invulnerability_drains_started_{};
    std::map<std::string, std::uint64_t> deployment_drains_started_{};
    std::uint64_t invulnerability_drains_finished_{};
    std::uint64_t invulnerability_drains_cut_short_{};
    std::uint64_t clone_drains_released_{};
    std::uint64_t clone_drains_cut_short_{};
    std::uint64_t clone_drains_reset_{};
    std::uint64_t clone_particles_now_{};
    std::uint64_t clone_max_particles_{};
    std::uint64_t clone_dropped_at_capacity_{};
    std::uint64_t clone_max_live_{};
    std::vector<CloneStartRow> clone_log_;
    // BP-45: FoC's engine emitter brightness, 0.2 + 0.8 x speed / maximum speed, per unit (last
    // frame), as the engine emitters draw it.
    std::map<sim::EntityId, double> engine_brightness_;
    std::string failure_;
    bool released_{};
    EmitterAssetInputs ahead_inputs_; // read by the running data stage
    bool collect_axis_diagnostics_{};
    struct AxisStats final {
        std::uint64_t samples{}, reversed{};
        double max_sine_error{};
    };
    std::map<std::string, AxisStats> model_axis_;
    std::unique_ptr<viewer::AheadJob<bool>> ahead_job_; // last: it ends before anything it writes
};

} // namespace eawr::presentation::godot_backend
