#pragma once

#include "eawr/core/result.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::presentation::particles {

// Portable presentation-only values. These deliberately do not depend on sim math.
struct Vec3 final { float x{}, y{}, z{}; };
struct Vec4 final { float x{}, y{}, z{}, w{}; };
using Color = Vec4;
struct Basis3 final {
    Vec3 x{1.0F, 0.0F, 0.0F};
    Vec3 y{0.0F, 1.0F, 0.0F};
    Vec3 z{0.0F, 0.0F, 1.0F};
};

enum class PluginFamily : std::uint8_t { creator, translater, killer, renderer, modifier };
enum class Support : std::uint8_t { cpu, metadata_only, unsupported };

struct PluginInfo final {
    std::uint32_t id{};
    std::string_view name;
    PluginFamily family{};
    Support support{};
    std::string_view reason;
};

[[nodiscard]] std::span<const PluginInfo> plugin_catalog();
[[nodiscard]] const PluginInfo* find_plugin(std::uint32_t id);

enum class Interpolation : std::uint8_t { step, linear, smooth };
struct ScalarKey final { float time{}, value{}; };
struct ScalarTrack final {
    Interpolation interpolation{Interpolation::linear};
    std::vector<ScalarKey> keys;
    // PS-55: copies of a loaded V1 curve share its samples. Keep the keys for inspection.
    using Samples = std::array<float, 32>;
    std::shared_ptr<const Samples> samples{};
};

enum class Shape : std::uint8_t { point, direction, sphere, range, spherical_range, cylinder, torus, pinched_cylinder };
// PS-48: what a particle does where its next step meets the ground. The "die" mode is still killer 21.
enum class GroundMode : std::uint8_t { none, bounce, stop };
struct GroundContact final { Vec3 point{}; Vec3 normal{0.0F, 0.0F, 1.0F}; };
class GroundTrace {
public:
    virtual ~GroundTrace() = default;
    // The first contact of a segment with the scene's ground. Called from every thread that steps particles.
    [[nodiscard]] virtual std::optional<GroundContact> contact(const Vec3& from, const Vec3& to) const = 0;
};
enum class MeshSpawnMode : std::uint8_t { disabled, random_vertex, random_surface, every_vertex };
struct MeshVertex final { Vec3 position{}, normal{}; };
struct MeshSubmesh final {
    std::vector<MeshVertex> vertices;
    std::vector<std::uint32_t> triangle_indices;
};
struct MeshGeometry final { std::vector<MeshSubmesh> submeshes; };
// Source Z-up affine mesh-bone frame. Independent of the emitter frame.
struct MeshFrame final { Vec3 origin{}; Basis3 basis{}; };
// Passed by value at the boundary; no caller storage or Pose callback is retained.
struct MeshBinding final { MeshGeometry geometry; MeshFrame frame; };
[[nodiscard]] core::Result<void> validate_mesh_binding(
    const MeshBinding& binding, MeshSpawnMode required_mode);
struct PropertyGroup final {
    Shape shape{Shape::point};
    Vec3 point{};
    Vec3 direction{};
    float magnitude_min{}, magnitude_max{};
    float radius_min{}, radius_max{};
    Vec3 range_min{}, range_max{};
    float angle_min{}, angle_max{};
    float spherical_radius_min{}, spherical_radius_max{};
    float cylinder_radius{}, cylinder_height_min{}, cylinder_height_max{};
    float pinch_fraction{1.0F}; // PS-12: V1 loading retains the sampler's constructor default.
    float torus_radius{}, tube_radius{};
};

struct EmitterDefinition final {
    std::string name;
    std::uint32_t creator_id{34};
    std::uint32_t mesh_mode_raw{};
    MeshSpawnMode mesh_mode{MeshSpawnMode::disabled};
    float mesh_surface_offset{0.5F};
    std::uint32_t translater_id{27};
    std::uint32_t killer_id{19};
    std::uint32_t renderer_id{22};
    std::vector<std::uint32_t> modifier_ids;

    // Shape creator / legacy-emitter conversion parameters.
    float particles_per_interval{1.0F};
    float spawn_interval{1.0F};
    bool bursting{};
    float start_delay{};
    float stop_time{}; // zero means no stop time
    // V1 skip time (0x33): seconds this emitter is pre-simulated before its
    // first presented frame. V1 freeze time (0x32): emitter-local seconds
    // after which the emitter stops updating (particles keep their last state
    // and no longer age, move or spawn). Zero disables either. The MIT
    // reference decodes both but applies neither; see docs/rendering.md.
    float skip_time{};
    float freeze_time{};
    PropertyGroup position;
    bool hollow_position{};
    PropertyGroup velocity;
    bool hollow_velocity{};
    bool local_velocity{true};
    bool inherit_parent_velocity{};
    float inherited_velocity_scale{};
    float max_inherited_velocity{3.402823466e38F};

    // Killer and modifier parameters used by the CPU port.
    float lifetime{1.0F};
    float lifetime_variation{};
    // PL-01: raw V1 sampler values; post-load replaces nonconstant bounds.
    struct LifetimeRange { float minimum{}, maximum{}; bool constant_mode{}; };
    std::optional<LifetimeRange> lifetime_range;
    float inward_speed{};  // positive points away from the emitter; seen on a film of the original, not read (PS-24)
    Vec3 acceleration{};
    float gravity{}; // PS-25: world negative Z, independent of local acceleration.
    bool acceleration_local{};
    float inward_acceleration{};
    float wind_response{};
    bool wind_disturbances{};
    GroundMode ground{GroundMode::none};
    float terrain_elasticity{};
    ScalarTrack red, green, blue, alpha;
    ScalarTrack size;
    float size_variation{};
    ScalarTrack uv_index;
    std::uint32_t texture_size{64};
    ScalarTrack rotation_rate;
    float rotation_variation{};
    bool initial_rotation_only{};
    bool random_rotation{};
    bool random_rotation_direction{};
    float random_rotation_average{};
    float random_rotation_variation{};
    Color color_variance{};
    bool grayscale_variance{};

    // Renderer data retained for the presentation adapters in render.hpp. The
    // legacy blend selector is kept exactly as stored: it is never wrapped or
    // clamped, so an out-of-table value fails closed at the adapter.
    std::uint32_t blend_mode{1};
    std::string color_texture;
    std::string normal_texture;
    bool disable_depth_test{};
    bool depth_sort{};
    bool legacy_slot_order{}; // V1 unsorted primitives retain emitter-local slot order.
    // PS-31: serialized V1 primitive selector, preserved for fail-closed planning.
    std::uint32_t primitive_mode{1}; // 0 triangle, 1 quad
    bool world_oriented{}; // V1 0x2e: ordinary quads lie in the world XY plane (PS-54).
    bool kite_sprite{};    // V1 0x41: kite geometry, also under the heat renderer (PS-54).
    float tail_size{50.0F};
    bool legacy_kite_motion{}; // MD-07: V1 motion-based kite geometry.
    bool inherit_emitter_motion{};
    // V1 parent relation. Continuous trail scheduling is shared per dependent emitter.
    static constexpr std::uint32_t no_parent = 0xffffffffU;
    std::uint32_t parent_emitter{no_parent};
    bool spawn_on_parent_death{};
    // PS-35: the every-vertex draw-mask exemption excludes weather emitters.
    bool weather{};

    bool cpu_ready{true};
    std::string unsupported_reason;
};

// PL-01, PS-47: allocation replaces and sorts age bounds, preserving a true
// constant sampler's mode and saved default. Raw decoded definitions stay intact.
[[nodiscard]] inline EmitterDefinition::LifetimeRange postload_lifetime_range(
    const EmitterDefinition& emitter) {
    if (emitter.lifetime_range && emitter.lifetime_range->constant_mode)
        return {emitter.lifetime_range->minimum, emitter.lifetime_range->minimum, true};
    const float low = std::max(0.0F, emitter.lifetime - emitter.lifetime * emitter.lifetime_variation);
    return {std::min(low, emitter.lifetime), std::max(low, emitter.lifetime), false};
}

enum class AloParticleVersion : std::uint8_t { legacy_v1, plugin_v2 };
struct SystemDefinition final {
    AloParticleVersion version{AloParticleVersion::legacy_v1};
    bool leave_particles{true};
    // Presentation role, not authored data: the system is a galaxy backdrop model's particle effect (set by the galactic layer
    // that loads it). Its kite plans sample the particle texture's base level (docs/rendering.md "Kite sprite sampling").
    bool base_level_sampling{};
    // Presentation role as well: the depth band of the object the effect belongs to (BP-75), a factor on its depth. 1 keeps the real depth.
    float depth_scale{1.0F};
    std::vector<EmitterDefinition> emitters;
};

namespace diagnostic_codes {
inline constexpr std::string_view truncated = "EAWR-PARTICLE-0001";
inline constexpr std::string_view structure = "EAWR-PARTICLE-0002";
inline constexpr std::string_view limit = "EAWR-PARTICLE-0003";
inline constexpr std::string_view unsupported = "EAWR-PARTICLE-0004";
inline constexpr std::string_view invalid_value = "EAWR-PARTICLE-0005";
} // namespace diagnostic_codes

[[nodiscard]] core::Result<SystemDefinition> load_alo(
    std::span<const std::byte> bytes, std::string logical_path = {}
);

// PS-34..PS-37: global draw quality and group-local emission LOD are independent.
// Heat is a separate graphics setting; changing a draw mask never scales births.
struct ParticleDetail final {
    float global{1.0F};
    float local{1.0F};
    bool heat{true};
    friend bool operator==(const ParticleDetail&, const ParticleDetail&) = default;
};

struct Particle final {
    std::uint64_t id{}; // stable across packed storage moves
    std::size_t draw_slot{}; // emitter-local, stable while this particle lives
    bool draw_eligible{true};
    bool stopped{}; // PS-48: lies on the ground until it dies
    std::size_t emitter_index{};
    Vec3 position{};
    Vec3 previous_position{}; // PS-16: segment start for dependent trail sampling.
    Vec3 velocity{};
    Vec3 radial_velocity{}; // PS-24: retained birth-direction motion is independent of velocity.
    Vec3 motion_velocity{}; // MD-07: movement including inherited emitter motion.
    Vec3 acceleration{};
    Vec4 texcoords{0.0F, 0.0F, 1.0F, 1.0F};
    Color color{0.1F, 1.0F, 0.5F, 1.0F};
    float size{1.0F};
    float rotation{};
    float rotation_angle{}; // PS-29: accumulated radians before bin selection.
    float spawn_time{};
    float death_time{};
    // Per-particle plug-in state, public for snapshot/upload adapters only.
    float elapsed{}; // PS-55: V1 accumulates residual birth age and subsequent steps.
    float inverse_lifetime{};
    float size_scale{1.0F};
    float rotation_direction{1.0F};
    Color color_offset{};
};

struct AdvanceStats final {
    std::size_t requested{};
    std::size_t spawned{};
    std::size_t killed{};
    std::size_t dropped_at_capacity{};
    std::size_t child_instances_started{};
    std::size_t child_instances_detached{};
    std::size_t death_bursts{};
    std::size_t instances_dropped_at_capacity{};
};

struct EmitterCapacity final {
    std::size_t native_requested{};
    std::size_t requested{}; // includes the documented presentation scheduling allowance
    std::size_t reserved{};  // independent share of the caller's host safety budget
    // Of `reserved`, what can live at once when a limited number of bursts is counted. Admission and the PS-35 mask use
    // `reserved`; this only sizes storage (ParticleStorage::needed).
    std::size_t stored{};
};

// PS-26: caller-owned scene samples copied at the presentation boundary.
struct WindDisturbance final {
    Vec3 position{}, velocity{};
    float radius{}, factor{}, angular_limit{};
};

// How much memory a system takes when it is made: room for its full reserve, or only for the particles that can live at
// once (EmitterCapacity::stored). The particles are the same: a birth past the storage grows it, up to the reserve.
enum class ParticleStorage : std::uint8_t { full, needed };

// WLEN-44: the authored inputs of a WIND_DISTURBANCE object (Wind_Disturbance_Strength, _Radius, _Sphere_Alpha), with the
// debug build's type defaults.
struct WindDisturbanceSource final {
    float strength{10.0F}, radius{50.0F}, sphere_alpha{0.5F};
};

// WLEN-44: the disturbance a WIND_DISTURBANCE object adds to the scene for one game frame: at its current position, along
// its facing scaled by how far it moved from the frame before last to the last frame, with the authored strength and
// radius and the sphere alpha limited to [-1, 1]. None when it did not move, for a non-finite input or a radius that is not
// positive (the particle input needs a positive radius). `forward` is the object's facing axis; only its ground part counts.
[[nodiscard]] std::optional<WindDisturbance> object_wind_disturbance(Vec3 position, Vec3 forward, Vec3 previous,
    Vec3 before_previous, const WindDisturbanceSource& source);

class CpuSystem final {
public:
    explicit CpuSystem(SystemDefinition definition, std::uint32_t seed = 0x00c0ffeeU,
                       std::size_t max_particles = 65536U,
                       std::optional<MeshBinding> mesh_binding = std::nullopt,
                       ParticleStorage storage = ParticleStorage::full);

    void set_origin(Vec3 origin);
    void set_basis(Basis3 basis);
    void set_wind(Vec3 acceleration);
    // PS-48: the ground that bouncing and stopping particles meet. Without one they move as if nothing were there.
    // It belongs to the scene, so reset() keeps it.
    void set_ground(std::shared_ptr<const GroundTrace> ground) noexcept { ground_ = std::move(ground); }
    // WGP-47, PS-17/28: opt-in dynamic settings; unchanged consumers retain
    // their existing scheduling/random stream. Size does not scale positions.
    [[nodiscard]] core::Result<void> set_dynamic(float size, float energy);
    // WGP-49: replace the local position volume without rebuilding live particles.
    [[nodiscard]] core::Result<void> set_pinched_cylinder(float radius, float height, float fraction);
    // At most max_wind_disturbances samples (a bounded-work project limit).
    [[nodiscard]] core::Result<void> set_wind_disturbances(std::span<const WindDisturbance> disturbances);
    static constexpr std::size_t max_wind_disturbances = 64;
    // PS-26: whether an emitter of this system feels the wind and reads the scene's wind disturbances.
    [[nodiscard]] bool collects_wind_disturbances() const noexcept {
        return std::any_of(definition_.emitters.begin(), definition_.emitters.end(),
            [](const EmitterDefinition& emitter) { return emitter.wind_response != 0 && emitter.wind_disturbances; });
    }
    [[nodiscard]] core::Result<void> set_detail(ParticleDetail detail);
    [[nodiscard]] ParticleDetail detail() const noexcept { return detail_; }
    [[nodiscard]] bool emitter_enabled(std::size_t index) const noexcept;
    [[nodiscard]] core::Result<void> set_mesh_frame(const MeshFrame& frame);
    // PS-07, PS-08: the first valid advance checks freeze before pre-simulating
    // admitted emitters in preroll_step increments while elapsed <= skip time.
    // Pre-roll uses the origin, basis and wind set before it and bypasses the
    // ordinary freeze check, then rebases presentation time to zero. Counts
    // are included in the first advance; a strict freeze crossing latches frozen.
    [[nodiscard]] AdvanceStats advance(float delta_seconds);
    // Developer profiling only; reset before an advance, never part of state.
    void measure_phases(bool on) noexcept { measure_phases_ = on; phase_ms_ = {}; }
    // Emission (including dependent events) and live-particle update CPU time.
    [[nodiscard]] const std::array<double, 2>& phase_ms() const noexcept { return phase_ms_; }
    // BP-40: a linked particle (the Emitter translater, 26) keeps its position in its
    // emitter's frame, and FoC's renderer places it with the emitter's transform as it is
    // drawn; its velocity stays a world vector. Moves every such particle's position now by the emitter's rigid
    // motion since the last advance or follow (its rotation as well as its translation), so a
    // frame drawn between advances shows them where the emitter stands. The next advance then
    // moves them only by what the frame changes after this call.
    // Returns how many particles it moved (zero when none lives in the emitter's frame).
    std::size_t follow_emitter();
    // A box that held every particle with its radius before the next follow_emitter, moved or not: grown so that it holds
    // them after it too, rounding included. Never smaller than their real box, usually a little larger. False when no
    // such finite box can be given (the caller measures the particles then). Changes nothing here.
    [[nodiscard]] bool grow_for_follow(Vec3& minimum, Vec3& maximum) const noexcept;
    // True when the last advance or follow already carried the particles to the emitter frame
    // as it stands now, so another follow_emitter would move nothing.
    [[nodiscard]] bool emitter_followed() const noexcept;
    static constexpr float preroll_step = 0.1F;
    // Bounded-work project policy, separate from the native prewarm loop.
    static constexpr float max_skip_seconds = 300.0F;

    [[nodiscard]] float presentation_time() const { return time_; }
    [[nodiscard]] std::span<const Particle> particles() const { return particles_; }
    [[nodiscard]] std::size_t capacity() const { return max_particles_; }
    [[nodiscard]] std::span<const EmitterCapacity> emitter_capacities() const { return capacities_; }
    // Reserved vector payload, excluding immutable definitions/mesh and allocator overhead.
    [[nodiscard]] std::size_t reserved_memory_bytes() const;
    [[nodiscard]] static core::Result<std::size_t> planned_memory_bytes(
        const SystemDefinition& definition, std::span<const EmitterCapacity> capacities);
    // Reuse an identical immutable layout without releasing its vector storage.
    void reset(std::uint32_t seed);
    [[nodiscard]] std::size_t total_dropped() const { return total_dropped_; }
    [[nodiscard]] std::size_t emitter_dropped(std::size_t index) const { return emitters_[index].dropped; }
    [[nodiscard]] std::size_t emitter_live(std::size_t index) const { return emitters_[index].live; }
    [[nodiscard]] std::size_t live_child_instances() const;

    // Source ParticleSystemInstance::Detach with leave-particles set: every
    // root emitter stops scheduling future emission (ParticleEmitterInstance::
    // Detach). Live particles keep aging and moving, attached child emitters
    // keep spawning while their parents live, and parent death still detaches
    // children and fires death bursts. No particle is killed and no event is
    // synthesized; IDs and the random stream are untouched. Idempotent.
    void detach() noexcept { detached_ = true; }
    [[nodiscard]] bool detached() const noexcept { return detached_; }
    // True only once detached with no live particle and no child emission
    // left. An undetached system is never finished, even while it is empty
    // between scheduled root emissions.
    [[nodiscard]] bool finished() const noexcept {
        return detached_ && particles_.empty() && child_instances_.empty();
    }
    // Natural exhaustion includes finite undetached systems. Detail/visibility
    // gates are transient and cannot prove that a root will never emit again.
    [[nodiscard]] bool exhausted() const noexcept;

private:
    struct EmitterState final {
        float next_spawn{};
        bool active{true};
        bool started{};
        // The whole-number index of the burst at next_spawn, carried across updates so the burst count
        // stops at exactly N however small or large the steps are (#13215). next_spawn alone drifts.
        long schedule_index{};
        std::size_t submesh{}, vertex{};
        float elapsed{};
        bool frozen{};
        std::size_t next_slot{};
        std::size_t live{};
        std::size_t dropped{};
        // Immutable authored values used by every particle update.
        int texture_grid{1};
        std::uint8_t motion_modifiers{};
        bool color_modifier{}, animated_size{}, animated_uv{};
        std::vector<std::size_t> free_slots{};
        // PS-53: neighboring RGBA samples are read together in the update loop.
        std::array<std::array<std::uint8_t, 4>, 32> color_cache{};
    };
    struct ChildInstance final {
        std::uint64_t id{};
        std::size_t emitter_index{};
        std::uint64_t parent_id{};
        Particle parent_snapshot{};
        bool active{true};
        bool segment_scheduled{};
    };
    struct ParentEvent final { Particle parent; bool death{}; };

    [[nodiscard]] float random(float minimum, float maximum);
    [[nodiscard]] std::uint32_t random_index(std::uint32_t upper);
    [[nodiscard]] Vec3 sample(const PropertyGroup& group, bool hollow);
    void initialize_particle(Particle& particle, const EmitterDefinition& emitter,
                             std::size_t emitter_index, float spawn_time,
                             const Particle* parent = nullptr);
    void update_particle(Particle& particle, const EmitterDefinition& emitter, float delta);
    void move_particle(Particle& particle, const EmitterDefinition& emitter, float delta, bool birth = false);
    void spawn_batch(std::size_t emitter_index, float spawn_time, const Particle* parent,
                     AdvanceStats& stats, std::vector<ParentEvent>& events,
                     const MeshFrame* current_frame = nullptr);
    // Storage for `count` births of one emitter, in steps of half as much again up to the reserve. False when there is no memory:
    // those births are then turned away as at the full reserve. With ParticleStorage::full there is always room.
    [[nodiscard]] bool make_room(std::size_t index, std::size_t count, std::vector<ParentEvent>& events) noexcept;
    void process_events(std::vector<ParentEvent>& events, AdvanceStats& stats);
    void schedule_emitter(std::size_t index, const Particle* parent, float segment_delta,
                          float before, AdvanceStats& stats, std::vector<ParentEvent>& events);
    void step(float delta_seconds, AdvanceStats& stats);
    void step_segment(float delta_seconds, AdvanceStats& stats, bool prewarming = false);
    void freeze_crossing(float delta_seconds);
    // The emitter's rigid motion since previous_origin_/previous_basis_, applied to a particle
    // of the Emitter translater (26).
    struct EmitterMotion final {
        Vec3 translation{};
        std::optional<Basis3> rotation;  // absent while the basis is unchanged
    };
    [[nodiscard]] EmitterMotion emitter_motion() const;
    [[nodiscard]] EmitterMotion emitter_motion(const MeshFrame& from, const MeshFrame& to) const;
    void follow(Particle& particle, const EmitterMotion& motion) const;
    void preroll(AdvanceStats& stats);
    [[nodiscard]] bool frozen(std::size_t emitter_index) const;
    [[nodiscard]] bool draw_eligible(const Particle& particle) const noexcept;

    SystemDefinition definition_;
    bool links_particles_{};  // some emitter keeps its particles in its own frame (translater 26)
    ParticleDetail detail_;
    float dynamic_size_{1.0F}, dynamic_energy_{1.0F};
    bool dynamic_settings_{};
    std::vector<std::uint8_t> enabled_;
    std::vector<EmitterState> emitters_;
    std::vector<std::uint8_t> initial_active_;
    std::vector<std::vector<std::size_t>> children_;
    std::vector<Particle> particles_;
    std::vector<EmitterCapacity> capacities_;
    std::vector<ParentEvent> events_;
    std::vector<ChildInstance> child_instances_;
    struct ScheduleState final { float next_spawn{}; bool started{}; long schedule_index{}; };
    std::vector<ScheduleState> schedules_before_;
    std::uint64_t next_particle_id_{1};
    std::uint64_t next_instance_id_{1};
    std::uint32_t random_state_{};
    std::size_t max_particles_{};
    std::size_t max_child_instances_{};
    std::size_t particle_limit_{}, event_limit_{}; // the full reserve, where growing storage stops
    bool grows_{}; // ParticleStorage::needed
    std::size_t total_dropped_{};
    float time_{};
    bool detached_{};
    bool prerolled_{};
    bool measure_phases_{};
    std::array<double, 2> phase_ms_{};
    // Presentation time at which each emitter's instance started; negative
    // after a pre-roll by that emitter's skip time.
    std::vector<float> emitter_start_;
    Vec3 origin_{};
    Vec3 previous_origin_{};
    Vec3 sampled_origin_{};
    Basis3 sampled_basis_{};
    Vec3 update_origin_start_{};
    Basis3 update_basis_start_{};
    float update_before_{};
    float update_delta_{};
    Vec3 emitter_velocity_{};
    bool origin_set_{};
    Basis3 basis_{};
    Basis3 previous_basis_{};
    Vec3 wind_{};
    std::shared_ptr<const GroundTrace> ground_;
    std::vector<WindDisturbance> disturbances_;
    std::optional<MeshBinding> mesh_binding_;
    std::size_t mesh_vertex_count_{};
    struct MeshVertexLocation final { std::size_t submesh{}, vertex{}; };
    std::vector<MeshVertexLocation> mesh_vertices_;
    std::vector<std::uint32_t> vertex_order_;
};

} // namespace eawr::presentation::particles
