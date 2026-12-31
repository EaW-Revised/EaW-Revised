#include "particle_adapter.hpp"
#include "shader_parameter_list.hpp"
#include "eawr/presentation/render_categories.hpp"
#include "particle_program.hpp"
#include "particle_texture.hpp"
#include "particle_merge.hpp"
#include "particle_emitter_store.hpp"
#include "particle_prewarm.hpp"
#include "particle_reuse.hpp"
#include "particle_spawn_trace.hpp"
#include "gpu_memory_ledger.hpp"
#include "texture_census.hpp"
#include "texture_budget.hpp"
#include <godot_cpp/classes/engine.hpp>
#include "particle_upload.hpp"
#include "particle_culling.hpp"
#include "particle_latch.hpp"
#include "distance_band.hpp"
#include "floating_depth.hpp" // include-guard: keep (holds_floating_depth)

#include "eawr/presentation/lighting/lighting.hpp"

#include "eawr/presentation/particles/instance_packer.hpp"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/projection.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/string_name.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace packing = particles::packing;  // the instanced rows' packer (instance_packer.hpp)
namespace {
using UploadClock = std::chrono::steady_clock;
thread_local bool measure_uploads{};
thread_local GodotParticleBackend::FrameWork upload_work;
std::atomic<bool> measure_preparations{};
std::atomic<bool> batch_census{};

[[nodiscard]] bool spawn_trace_requested() {
    OS* const os = OS::get_singleton();
    if (os == nullptr) return false;
    const PackedStringArray arguments = os->get_cmdline_user_args();
    for (int64_t i = 0; i < arguments.size(); ++i) {
        if (String(arguments[i]) == String("--eawr-particle-spawn-trace")) return true;
    }
    return false;
}

[[nodiscard]] bool residency_trace_requested() {
    OS* const os = OS::get_singleton();
    if (os == nullptr) return false;
    const PackedStringArray arguments = os->get_cmdline_user_args();
    for (int64_t i = 0; i < arguments.size(); ++i) {
        if (String(arguments[i]) == String("--eawr-particle-residency-trace")) return true;
    }
    return false;
}

class UploadTimer final {
public:
    explicit UploadTimer(double& target, const bool enabled = measure_uploads) : target_(enabled ? &target : nullptr) {
        if (target_ != nullptr) start_ = UploadClock::now();
    }
    ~UploadTimer() {
        if (target_ != nullptr) *target_ += std::chrono::duration<double, std::milli>(UploadClock::now() - start_).count();
    }
private:
    double* target_;
    UploadClock::time_point start_{};
};

[[nodiscard]] Vector3 axis_convert(const particles::Vec3 value) { return {value.x, value.z, -value.y}; }

// #8471: a stream's kept particle-space bounds in render axes (the conversion only swaps axes and negates one).
[[nodiscard]] AABB render_bounds(const particles::VertexStream& stream) {
    const Vector3 low{stream.bounds_min.x, stream.bounds_min.z, -stream.bounds_max.y};
    const Vector3 high{stream.bounds_max.x, stream.bounds_max.z, -stream.bounds_min.y};
    return AABB(low, high - low);
}

[[nodiscard]] std::optional<Image::Format> image_format(const assets::PixelFormat format) {
    switch (format) {
    case assets::PixelFormat::rgba8: return Image::FORMAT_RGBA8;
    case assets::PixelFormat::bgra8: return Image::FORMAT_RGBA8;
    case assets::PixelFormat::bgr8: return Image::FORMAT_RGB8;
    case assets::PixelFormat::l8: return Image::FORMAT_L8;
    case assets::PixelFormat::a8: return Image::FORMAT_LA8;
    case assets::PixelFormat::bc1: return Image::FORMAT_DXT1;
    case assets::PixelFormat::bc2: return Image::FORMAT_DXT3;
    case assets::PixelFormat::bc3: return Image::FORMAT_DXT5;
    case assets::PixelFormat::bc4: return Image::FORMAT_RGTC_R;
    case assets::PixelFormat::bc5: return Image::FORMAT_RGTC_RG;
    case assets::PixelFormat::bc7: return Image::FORMAT_BPTC_RGBA;
    }
    return std::nullopt;
}

// Instanced particles (set_instanced). The vertex stage that turns one instance row into append_quad's quad. The
// MultiMesh's TRANSFORM_3D rows carry data, not a transform: row 0 = centre (render basis) and size, row 1 = the UV
// cell (u0, v0, du, dv); INSTANCE_CUSTOM.x = rotation (radians), .y = 1 for a world-plane quad. COLOR is the
// instance colour (the 8-bit value the quad's vertices would carry). Corners (-s, s) (-s, -s) (s, s) (s, -s) rotated by
// the angle, along the camera axes the CPU builder used (eawr_instanced_right/up, set per frame) or the particle basis
// X and Y for the world plane, with the texture-coordinate corners (u0, v0) (u0, v0+dv) (u0+du, v0) (u0+du, v0+dv).
constexpr std::string_view instanced_vertex_stage = R"GODOT(
uniform vec3 eawr_instanced_right = vec3(1.0, 0.0, 0.0);
uniform vec3 eawr_instanced_up = vec3(0.0, 1.0, 0.0);
void vertex() {
    vec4 row0 = vec4(MODEL_MATRIX[0][0], MODEL_MATRIX[1][0], MODEL_MATRIX[2][0], MODEL_MATRIX[3][0]);
    vec4 row1 = vec4(MODEL_MATRIX[0][1], MODEL_MATRIX[1][1], MODEL_MATRIX[2][1], MODEL_MATRIX[3][1]);
    vec2 unit = VERTEX.xy;
    vec2 corner = unit * row0.w;
    float c = cos(INSTANCE_CUSTOM.x);
    float s = sin(INSTANCE_CUSTOM.x);
    float x = corner.x * c - corner.y * s;
    float y = corner.x * s + corner.y * c;
    bool world_plane = INSTANCE_CUSTOM.y > 0.5;
    vec3 axis_x = world_plane ? vec3(1.0, 0.0, 0.0) : eawr_instanced_right;
    vec3 axis_y = world_plane ? vec3(0.0, 0.0, -1.0) : eawr_instanced_up;
    VERTEX = (VIEW_MATRIX * vec4(row0.xyz + axis_x * x + axis_y * y, 1.0)).xyz;
    UV = vec2(unit.x < 0.0 ? row1.x : row1.x + row1.z, unit.y > 0.0 ? row1.y : row1.y + row1.w);
}
)GODOT";

// The instanced program of a blend policy's program: the same render state (plus skip_vertex_transform: the vertex
// stage writes view-space positions) and the same fragment stage, so the colour and blend equations are unchanged.
// Empty when the program has no render_mode or fragment stage, or already has a vertex stage (fog programs).
[[nodiscard]] std::string instanced_program(const std::string& program) {
    std::string source = program;
    if (source.find("void vertex()") != std::string::npos) return {};
    const std::size_t mode = source.find("render_mode ");
    if (mode == std::string::npos) return {};
    const std::size_t mode_end = source.find(';', mode);
    if (mode_end == std::string::npos) return {};
    source.insert(mode_end, ", skip_vertex_transform");
    const std::size_t fragment = source.find("void fragment()");
    if (fragment == std::string::npos) return {};
    source.insert(fragment, instanced_vertex_stage);
    return source;
}

// The colour a quad's vertices carry: pack_particle_vertex's 8-bit truncation, read back as the GPU's unorm value.
[[nodiscard]] float instanced_colour_channel(const float value) {
    return static_cast<float>(static_cast<std::uint8_t>(std::clamp(static_cast<double>(value) * 255.0, 0.0, 255.0))) / 255.0F;
}

} // namespace

class GodotParticleBackend::Impl final {
    friend class GodotParticleBackend;
public:
    static constexpr std::size_t inactive_index = ~std::size_t{0};
    struct Shared final {
        RID rid;
        std::size_t references{};
        detail::GpuItem item{};
    };
    struct Group;
    struct IGroup;
    struct Emitter final {
        // Keep the fields shared by instanced prepare, ordered commit and flush together next to the
        // store's resource key. The group owns the draw resources; the worker copies this emitter's rows.
        IGroup* igroup{};
        std::vector<particles::InstanceRow> rows;
        std::size_t quads{};
        bool prepared{};
        bool in_ilive{};
        bool rows_changed{};  // set by prepare when the rows differ from the last build, cleared when staged

        std::uint64_t category_submit_frame{~std::uint64_t{0}};
        particles::EmitterRenderPlan plan;
        std::size_t active_index{inactive_index};
        detail::ParticleQuadState quad_state;
        bool requested_visible{};
        bool band_hidden{};
        bool diagnostic_fighter{};
        bool empty_pending{};
        std::size_t empty_slot{inactive_index};
        std::uint64_t empty_frame{};
        detail::ParticleRestoreRetry retry;
        std::string trace_effect;
        std::uint64_t trace_tick{};
        std::string texture_key;
        std::string normal_key;
        std::string shader_key;
        RID material;
        RID mesh;
        RID instance;
        std::uint64_t fog_handle{};
        std::size_t emitter_index{};
        std::int32_t priority{};
        bool bump{};
        bool owns_textures{true};
        bool reuse_allowed{};
        bool had_draw{};  // false until the first material, mesh and instance (deferred creation)
        // The material has its shader and parameters. An opaque emitter takes only the three ids at spawn: the engine
        // builds a material's buffer and resource set when it gets a shader, and many emitters never draw.
        bool filled{};
        // What the material holds. A pooled draw keeps its binding without a texture reference, so taking it for
        // the same texture sends nothing: the engine rebuilds a material's resource set on every texture change.
        RID bound_texture, bound_normal;
        std::uint64_t lighting_version{};
        std::vector<std::pair<float, float>> source_points;
        detail::ParticleSurfaceShape shape;
        detail::ParticleSurfaceShape prepared_shape;
        std::array<PackedByteArray, 2> vertex_bytes;
        std::array<PackedByteArray, 2> attribute_bytes;
        std::array<PackedByteArray, 2> index_bytes;
        detail::ParticleRegionCache regions;
        bool changed_vertices{}, changed_attributes{};
        bool prepacked_reuse{};
        std::vector<std::uint32_t> topology;
        bool topology_pure_quads{};
        std::size_t topology_size{};
        std::uint32_t vertex_stride{};
        std::uint32_t attribute_stride{};
        std::uint32_t colour_offset{};
        std::uint32_t uv_offset{};
        std::uint32_t index_stride{};
        bool replace_surface{};
        bool changed_indices{};
        double preparation_ms{};
        // BatchCensus only: written by the preparing worker, read after the barrier.
        std::uint64_t census_hash{};
        bool census_identical{};
        // Merged emitters (set_merge_additive) own no draw resources; see Group.
        Group* group{};
        detail::MergedEmitterStream merged;
        AABB bounds;
        detail::ParticleSubmissionCache<AABB> submission;
        Array arrays;
    };

    Impl(Node3D& host, TextureResolver resolver, GodotParticleBackend::FogCallbacks fog,
         const std::size_t warm_policy_limit, const std::uint64_t warm_texture_limit)
        : resolver_(std::move(resolver)), fog_(std::move(fog)),
          warm_budget_(warm_policy_limit, warm_texture_limit), spawn_journal_(spawn_trace_requested()) {
        trace_residency_ = residency_trace_requested();
        if (trace_residency_) census_backends_.push_back(this);
        if (host.get_world_3d().is_valid()) scenario_ = host.get_world_3d()->get_scenario();
        if (render_categories::enabled && host.get_viewport()) category_viewport_ = host.get_viewport()->get_viewport_rid();
    }

    ~Impl() {
        if (trace_residency_) {
            std::erase(census_backends_, this);
            if (census_backends_.empty()) {
                for (const auto& row : census_rows_) {
                    std::printf("EAWR_PARTICLE_RESIDENCY %llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                        static_cast<unsigned long long>(row[0]), static_cast<unsigned long long>(row[1]),
                        static_cast<unsigned long long>(row[2]), static_cast<unsigned long long>(row[3]),
                        static_cast<unsigned long long>(row[4]), static_cast<unsigned long long>(row[5]),
                        static_cast<unsigned long long>(row[6]), static_cast<unsigned long long>(row[7]),
                        static_cast<unsigned long long>(row[8]),
                        static_cast<unsigned long long>(row[9]),
                        static_cast<unsigned long long>(row[10]));
                }
                census_rows_.clear();
            }
        }
        set_reuse(false);
        release_warm();
        while (!emitters_.empty()) destroy(emitters_.begin()->first);
        std::erase(merge_backends_, this);
        std::erase(instanced_backends_, this);
        if (quad_mesh_.is_valid()) {
            if (RenderingServer* rendering = RenderingServer::get_singleton()) free_rid(*rendering, quad_mesh_);
        }
    }

    render_churn::Owner churn_owner_{render_churn::Owner::particle};
    void free_rid(RenderingServer& rendering, const RID& rid) {
        render_churn::free_rid(rendering, rid, churn_owner_);
    }

    ParticleProgramCache programs_;

    ParticleProgramCache::Entry* validated_program(const particles::EmitterRenderPlan& plan, const bool fog,
                                                    std::string* const error = nullptr) {
        return programs_.get(plan, fog, [&] {
            auto material = GodotParticleBackend::material_for(plan, fog);
            if (const auto valid = validate_material(material); !valid) {
                if (error != nullptr) *error = valid.error().message;
                return std::string{};
            }
            return std::move(material.program);
        });
    }

    std::optional<Emitter> allocate(const particles::EmitterRenderPlan& plan, const std::uint64_t resource,
        const Emitter* const shared = nullptr, const particles::VertexStream* const stream = nullptr,
        const bool resources_only = false) {
        detail::ParticleSpawnTrace trace(spawn_journal_.enabled() ? &spawn_journal_ : nullptr,
            shared != nullptr ? shared->trace_effect : spawn_effect_,
            shared != nullptr ? shared->trace_tick : spawn_tick_, plan.texture, plan.emitter_index);
        trace.resource = resource;
        failure_.clear();
        failure_resource_ = false;
        RenderingServer* rendering = RenderingServer::get_singleton();
        if (rendering == nullptr || !scenario_.is_valid()) {
            failure_resource_ = true;
            failure_ = "RenderingServer or scenario is unavailable";
            return std::nullopt;
        }
        if (!plan.drawable) {
            failure_ = "plan is not drawable: " + plan.cause;
            return std::nullopt;
        }
        if (static_cast<bool>(fog_.register_material) != static_cast<bool>(fog_.unregister_material)) {
            failure_resource_ = true;
            failure_ = "fog registration callbacks must include both register and unregister";
            return std::nullopt;
        }
        if (fog_.register_material && (plan.blend == particles::Blend::heat_distortion
            || !plan.depth_test)) {
            failure_ = "emitter " + std::to_string(plan.emitter_index)
                + ": fog-stub-v1 does not support heat/screen distortion or disabled depth test";
            return std::nullopt;
        }
        const auto* const policy = validated_program(plan, static_cast<bool>(fog_.register_material), &failure_);
        if (!policy) return std::nullopt;
        trace.lap(detail::ParticleSpawnTrace::validation);
        std::optional<RID> texture_rid;
        if (shared != nullptr) {
            texture_rid = textures_.at(shared->texture_key).rid;
        } else {
            const assets::Texture* texture = resolver_ ? resolver_(plan.texture) : nullptr;
            trace.lap(detail::ParticleSpawnTrace::texture_resolve);
            if (texture == nullptr) {
                failure_ = "colour texture '" + plan.texture + "' did not resolve";
                return std::nullopt;
            }
            if (trace.enabled()) trace.texture_cold = !textures_.contains(plan.texture);
            texture_rid = acquire_texture(*rendering, plan.texture, *texture);
            if (!texture_rid) {
                failure_ = "colour texture '" + plan.texture + "': " + failure_;
                return std::nullopt;
            }
        }
        trace.lap(detail::ParticleSpawnTrace::texture_setup_upload);
        // Shared references survive dormancy. Restore borrows their existing RIDs
        // and transfers ownership only after all per-emitter creation succeeds.
        std::optional<RID> normal_rid;
        const bool bump = plan.blend == particles::Blend::bump_alpha;
        if (shared != nullptr) {
            if (!shared->normal_key.empty()) normal_rid = textures_.at(shared->normal_key).rid;
        } else if (bump && !plan.normal_texture.empty()) {
            const assets::Texture* normal = resolver_ ? resolver_(plan.normal_texture) : nullptr;
            trace.lap(detail::ParticleSpawnTrace::normal_resolve);
            if (trace.enabled()) trace.normal_cold = !textures_.contains(plan.normal_texture);
            if (normal != nullptr) normal_rid = acquire_texture(*rendering, plan.normal_texture, *normal);
            if (!normal_rid) {
                failure_ = "normal texture '" + plan.normal_texture + "' did not resolve"
                    + (normal != nullptr ? ": " + failure_ : std::string{});
                release_texture(*rendering, plan.texture);
                return std::nullopt;
            }
        }
        trace.lap(detail::ParticleSpawnTrace::normal_setup_upload);
        const std::string normal_key = normal_rid ? plan.normal_texture : std::string{};
        const auto release_textures = [&] {
            if (shared != nullptr) return;
            release_texture(*rendering, plan.texture);
            if (!normal_key.empty()) release_texture(*rendering, normal_key);
        };
        const std::string& shader_key = policy->program;
        assert(shared == nullptr || shared->shader_key == shader_key);
        if (trace.enabled()) trace.shader_cold = !shaders_.contains(shader_key);
        const std::optional<RID> shader = shared != nullptr
            ? std::optional<RID>{shaders_.at(shared->shader_key).rid}
            : acquire_shader(*rendering, shader_key);
        const auto release_new_shader = [&] {
            if (shared == nullptr) release_shader(*rendering, shader_key);
        };
        trace.lap(detail::ParticleSpawnTrace::shader_compile);
        if (!shader) {
            release_textures();
            failure_resource_ = true;
            failure_ = "Godot rejected the particle program (EAWR-RENDER-0007)";
            return std::nullopt;
        }
        if (reject_resource_for_test_) {
            release_new_shader();
            release_textures();
            failure_resource_ = true;
            failure_ = "injected particle resource refusal (test)";
            return std::nullopt;
        }
        const auto priority = render_pass_priority(GodotParticleBackend::pass_for(plan.phase))
            + static_cast<std::int32_t>(std::min<std::uint32_t>(plan.order_in_phase, 7U));
        // Opaque draws may sort by resource identity. Keep their ordinary fresh
        // resources; transparent draws use the same priority and current depth.
        const bool reuse_allowed = plan.blend != particles::Blend::opaque;
        if (resources_only || (shared == nullptr && detail::ParticleResidencyPolicy::defer_draw(
                plan.blend == particles::Blend::opaque, static_cast<bool>(fog_.register_material)))) {
            // Everything that can refuse the plan has run and the shared references are held.
            Emitter emitter;
            emitter.diagnostic_fighter = spawn_fighter_;
            emitter.texture_key = plan.texture;
            emitter.normal_key = normal_key;
            emitter.shader_key = shader_key;
            emitter.emitter_index = plan.emitter_index;
            emitter.priority = priority;
            emitter.bump = bump;
            emitter.plan = plan;
            if (spawn_journal_.enabled()) {
                emitter.trace_effect = spawn_effect_;
                emitter.trace_tick = spawn_tick_;
            }
            return emitter;
        }
        if (reuse_enabled_ && reuse_allowed && shared != nullptr) {
            if (auto retained = reuse_.take({plan.texture, normal_key, shader_key, priority},
                    [&](const Emitter& entry) { return stream != nullptr && entry.shape.reusable_for(*stream); })) {
                // The retained draw holds its own program reference, but no texture
                // reference: those are transferred from the dormant owner.
                release_shader(*rendering, shader_key);
                Emitter emitter = std::move(*retained);
                emitter.diagnostic_fighter = shared ? shared->diagnostic_fighter : spawn_fighter_;
                render_churn::record(churn_owner_, render_churn::Event::restored, 3);
                if (measure_uploads) ++upload_work.draws_reused;
                emitter.submission.reset(); // new owner/scenario attachment
                emitter.band_hidden = false;
                emitter.owns_textures = true;
                bind_textures(*rendering, emitter, *texture_rid, normal_rid.value_or(RID{}));
                emitter.emitter_index = plan.emitter_index;
                emitter.quads = 0;
                emitter.prepared = emitter.replace_surface = emitter.changed_indices = false;
                emitter.prepared_shape = {};
                emitter.preparation_ms = 0.0;
                emitter.source_points.clear();
                emitter.arrays.clear();
                emitter.bounds = AABB{};
                rendering->instance_set_scenario(emitter.instance, scenario_);
                // Cached bump materials missed intervening lighting updates.
                refresh_lighting(*rendering, emitter);
                emitter.plan = plan;
                if (spawn_journal_.enabled()) {
                    emitter.trace_effect = shared != nullptr ? shared->trace_effect : spawn_effect_;
                    emitter.trace_tick = shared != nullptr ? shared->trace_tick : spawn_tick_;
                }
                return emitter;
            }
        }
        Emitter emitter;
        emitter.diagnostic_fighter = shared ? shared->diagnostic_fighter : spawn_fighter_;
        emitter.texture_key = plan.texture;
        emitter.normal_key = normal_key;
        emitter.shader_key = shader_key;
        emitter.emitter_index = plan.emitter_index;
        emitter.priority = priority;
        emitter.reuse_allowed = reuse_allowed;
        emitter.material = rendering->material_create();
        if (!emitter.material.is_valid()) {
            release_new_shader();
            release_textures();
            failure_resource_ = true;
            failure_ = "Godot rejected the particle material RID";
            return std::nullopt;
        }
        emitter.bump = bump;
        // Fog registration reads the finished material; any other spawn waits for the first surface.
        if (stream != nullptr || fog_.register_material)
            fill_material(*rendering, emitter, *shader, *texture_rid, normal_rid.value_or(RID{}));
        trace.lap(detail::ParticleSpawnTrace::material_setup);
        emitter.mesh = rendering->mesh_create();
        emitter.instance = rendering->instance_create();
        if (!emitter.mesh.is_valid() || !emitter.instance.is_valid()) {
            if (emitter.instance.is_valid()) free_rid(*rendering, emitter.instance);
            if (emitter.mesh.is_valid()) free_rid(*rendering, emitter.mesh);
            free_rid(*rendering, emitter.material);
            release_new_shader();
            release_textures();
            failure_resource_ = true;
            failure_ = "Godot rejected a particle mesh or instance RID";
            return std::nullopt;
        }
        ++draw_creations_;
        if (measure_uploads) ++upload_work.draws_created;
        rendering->instance_set_base(emitter.instance, emitter.mesh);
        rendering->instance_set_scenario(emitter.instance, scenario_);
        rendering->instance_geometry_set_cast_shadows_setting(
            emitter.instance, RenderingServer::SHADOW_CASTING_SETTING_OFF);
        trace.lap(detail::ParticleSpawnTrace::mesh_instance_create);
        if (fog_.register_material) {
            const auto registered = fog_.register_material(emitter.material, *shader);
            if (!registered || registered.value() == 0) {
                failure_resource_ = true;
                failure_ = "emitter " + std::to_string(plan.emitter_index) + ": "
                    + (registered ? "fog callback returned an empty consumer handle"
                        : core::format_diagnostic(registered.error()));
                free_rid(*rendering, emitter.instance);
                free_rid(*rendering, emitter.mesh);
                free_rid(*rendering, emitter.material);
                release_new_shader();
                release_textures();
                return std::nullopt;
            }
            emitter.fog_handle = registered.value();
        }
        trace.lap(detail::ParticleSpawnTrace::fog_registration);
        emitter.plan = plan;
        if (spawn_journal_.enabled()) {
            emitter.trace_effect = shared != nullptr ? shared->trace_effect : spawn_effect_;
            emitter.trace_tick = shared != nullptr ? shared->trace_tick : spawn_tick_;
        }
        return emitter;
    }


    // ---- Opt-in additive merge (set_merge_additive) -------------------------------------------
    // Additive streams that share shader, colour texture and render priority are drawn as ONE
    // mesh surface per backend: the emitter keeps its identity, texture/shader references and
    // packed bytes, but owns no mesh, material or instance. Additive blending is order
    // independent, so only the draw's depth-sort position (one union AABB) differs from the
    // per-emitter draws. A culled or empty emitter leaves the group's live set, so the merged
    // draw never contains a stream the registry did not submit.
    struct Group final {
        std::string key;
        RID material, mesh, instance;
        std::int32_t priority{};
        std::size_t refs{};
        bool dirty{};
        detail::ParticleSurfaceShape shape;
        std::uint32_t vertex_stride{}, attribute_stride{}, colour_offset{}, uv_offset{}, index_stride{};
        PackedByteArray vertex_bytes, attribute_bytes, index_bytes;
        std::vector<std::uint32_t> topology, scratch;
        detail::ParticleSubmissionCache<AABB> submission;
        std::map<std::uint64_t, Emitter*> live;
    };

    static BitField<RenderingServer::ArrayFormat> merged_format() {
        return BitField<RenderingServer::ArrayFormat>(
            RenderingServer::ARRAY_FORMAT_VERTEX | RenderingServer::ARRAY_FORMAT_COLOR
            | RenderingServer::ARRAY_FORMAT_TEX_UV | RenderingServer::ARRAY_FORMAT_INDEX
            | RenderingServer::ARRAY_FLAG_USE_DYNAMIC_UPDATE | RenderingServer::ARRAY_FLAG_FORMAT_CURRENT_VERSION);
    }

    void query_layout(RenderingServer& rendering, Group& group, const std::size_t vertices) {
        const auto format = merged_format();
        const auto count = static_cast<int32_t>(vertices);
        group.vertex_stride = rendering.mesh_surface_get_format_vertex_stride(format, count);
        group.attribute_stride = rendering.mesh_surface_get_format_attribute_stride(format, count);
        group.colour_offset = rendering.mesh_surface_get_format_offset(format, count, RenderingServer::ARRAY_COLOR);
        group.uv_offset = rendering.mesh_surface_get_format_offset(format, count, RenderingServer::ARRAY_TEX_UV);
        group.index_stride = rendering.mesh_surface_get_format_index_stride(format, count);
    }

    [[nodiscard]] bool mergeable(const particles::EmitterRenderPlan& plan) const {
        return merge_additive_ && plan.drawable && plan.blend == particles::Blend::additive && !plan.triangles
            && !fog_.register_material && !render_categories::enabled && render_categories::ablation == "off";
    }

    // 0 when the plan cannot join a group (the caller then creates an ordinary emitter).
    std::uint64_t create_merged(const particles::EmitterRenderPlan& plan) {
        RenderingServer* rendering = RenderingServer::get_singleton();
        if (rendering == nullptr || !scenario_.is_valid() || !resolver_) return 0;
        const auto* const policy = validated_program(plan, false);
        if (!policy) return 0;
        const assets::Texture* texture = resolver_(plan.texture);
        if (texture == nullptr) return 0;
        const auto texture_rid = acquire_texture(*rendering, plan.texture, *texture);
        if (!texture_rid) return 0;
        const std::string& shader_key = policy->program;
        const auto shader = acquire_shader(*rendering, shader_key);
        if (!shader) {
            release_texture(*rendering, plan.texture);
            return 0;
        }
        const auto priority = render_pass_priority(GodotParticleBackend::pass_for(plan.phase))
            + static_cast<std::int32_t>(std::min<std::uint32_t>(plan.order_in_phase, 7U));
        const std::string key = shader_key + '\n' + plan.texture + '\n' + std::to_string(priority);
        auto found = groups_.find(key);
        if (found == groups_.end()) {
            auto group = std::make_unique<Group>();
            group->key = key;
            group->priority = priority;
            group->material = rendering->material_create();
            group->mesh = rendering->mesh_create();
            group->instance = rendering->instance_create();
            if (!group->material.is_valid() || !group->mesh.is_valid() || !group->instance.is_valid()) {
                if (group->instance.is_valid()) free_rid(*rendering, group->instance);
                if (group->mesh.is_valid()) free_rid(*rendering, group->mesh);
                if (group->material.is_valid()) free_rid(*rendering, group->material);
                release_shader(*rendering, shader_key);
                release_texture(*rendering, plan.texture);
                return 0;
            }
            rendering->material_set_shader(group->material, *shader);
            rendering->material_set_render_priority(group->material, priority);
            rendering->material_set_param(group->material, StringName("eawr_particle_texture"), *texture_rid);
            if (measure_uploads) ++upload_work.group_draws_created;
            rendering->instance_set_base(group->instance, group->mesh);
            rendering->instance_set_scenario(group->instance, scenario_);
            rendering->instance_geometry_set_cast_shadows_setting(
                group->instance, RenderingServer::SHADOW_CASTING_SETTING_OFF);
            rendering->instance_set_visible(group->instance, false);
            query_layout(*rendering, *group, 4);
            group_order_.push_back(group.get());
            found = groups_.emplace(key, std::move(group)).first;
        }
        Group& group = *found->second;
        Emitter emitter;
        emitter.texture_key = plan.texture;
        emitter.shader_key = shader_key;
        emitter.emitter_index = plan.emitter_index;
        emitter.priority = priority;
        emitter.plan = plan;
        emitter.group = &group;
        ++group.refs;
        const auto id = next_id_++;
        emitters_.insert(id, std::move(emitter));
        return id;
    }

    void leave_group(const std::uint64_t id, Emitter& emitter) {
        if (emitter.group == nullptr || !emitter.merged.leave()) return;
        emitter.group->live.erase(id);
        emitter.group->dirty = true;
    }

    // Takes away what a group draws with. This comes before the last member lets go of the texture: a freed texture makes
    // every material that names it wait for an update, and freeing an instance brings the waiting materials up to date. In
    // the other order the engine looks for the texture that is already gone.
    void free_group_draw(RenderingServer* rendering, const RID& instance, const RID& geometry, const RID& material) {
        if (rendering == nullptr) return;
        for (const RID& rid : {instance, geometry, material}) if (rid.is_valid()) free_rid(*rendering, rid);
    }

    void erase_group(Group& group) {
        std::erase(group_order_, &group);
        const std::string key = group.key;
        groups_.erase(key);
    }

    // Worker: pack one merged emitter's stream; the group strides are read-only here.
    void pack_merged(Emitter& emitter, const particles::VertexStream& stream) {
        const Group& group = *emitter.group;
        emitter.merged.begin_pack(stream.vertices.size(), group.vertex_stride, group.attribute_stride);
        auto* const vertex_out = emitter.merged.vertices();
        auto* const attribute_out = emitter.merged.attributes();
        // prepare() set the bounds already when the stream carries them.
        const bool known_bounds = stream.bounds_valid;
        const auto* const vertices_data = stream.vertices.data();
        const std::size_t vertex_count = stream.vertices.size();
        particles::Color cached_color{};
        std::array<std::uint8_t, 4> cached_rgba{};
        bool has_cached_color = false;
        for (std::size_t index = 0; index < vertex_count; ++index) {
            const auto& vertex = vertices_data[index];
            std::uint8_t* const pos_out = vertex_out + index * group.vertex_stride;
            const std::array<float, 3> converted{vertex.position.x, vertex.position.z, -vertex.position.y};
            std::memcpy(pos_out, converted.data(), sizeof(converted));
            std::uint8_t* const col_out = attribute_out + index * group.attribute_stride + group.colour_offset;
            if (!has_cached_color || vertex.color.x != cached_color.x || vertex.color.y != cached_color.y
                || vertex.color.z != cached_color.z || vertex.color.w != cached_color.w) {
                cached_color = vertex.color;
                cached_rgba[0] = static_cast<std::uint8_t>(std::clamp(static_cast<double>(cached_color.x) * 255.0, 0.0, 255.0));
                cached_rgba[1] = static_cast<std::uint8_t>(std::clamp(static_cast<double>(cached_color.y) * 255.0, 0.0, 255.0));
                cached_rgba[2] = static_cast<std::uint8_t>(std::clamp(static_cast<double>(cached_color.z) * 255.0, 0.0, 255.0));
                cached_rgba[3] = static_cast<std::uint8_t>(std::clamp(static_cast<double>(cached_color.w) * 255.0, 0.0, 255.0));
                has_cached_color = true;
            }
            std::memcpy(col_out, cached_rgba.data(), sizeof(cached_rgba));
            const std::array<float, 2> uv_coords{vertex.u, vertex.v};
            std::memcpy(attribute_out + index * group.attribute_stride + group.uv_offset, uv_coords.data(), sizeof(uv_coords));
            if (!known_bounds) emitter.bounds.expand_to(axis_convert(vertex.position));
        }
        emitter.merged.end_pack(stream.indices);
    }

    // Caller thread, once per nonempty upload of a merged emitter.
    void stage_merged(const std::uint64_t id, Emitter& emitter, const particles::VertexStream& stream) {
        Group& group = *emitter.group;
        if (stream.vertices.empty()) {
            emitter.merged.commit_empty();
            leave_group(id, emitter);
            return;
        }
        emitter.quads = stream.quads + stream.triangles;
        if (!emitter.merged.in_group()) group.live.emplace(id, &emitter);
        if (emitter.merged.commit()) group.dirty = true;
        if (measure_uploads && batch_census.load(std::memory_order_relaxed)) record_census(emitter, stream);
    }

    void flush_groups() {
        RenderingServer* rendering = RenderingServer::get_singleton();
        if (rendering == nullptr) return;
        for (Group* group : group_order_) {
            if (!group->dirty) continue;
            group->dirty = false;
            flush_group(*rendering, *group);
        }
    }

    void flush_group(RenderingServer& rendering, Group& group) {
        std::size_t vertices = 0, indices = 0;
        for (const auto& [id, emitter] : group.live) {
            static_cast<void>(id);
            vertices += emitter->merged.live_vertices();
            indices += emitter->merged.indices().size();
        }
        const auto set_visible = [&](const bool value) {
            group.submission.visibility.apply(value, [&](const bool shown) {
                rendering.instance_set_visible(group.instance, shown);
            });
        };
        if (vertices == 0) {
            set_visible(false);
            return;
        }
        const auto grow = [](const std::size_t demand) { return demand + demand / 2; };
        const bool replace = group.shape.vertices < vertices || group.shape.indices < indices;
        if (replace) {
            const std::size_t capacity_vertices = grow(vertices);
            std::size_t capacity_indices = grow(indices);
            capacity_indices -= capacity_indices % 3;
            PackedVector3Array positions;
            PackedColorArray colours;
            PackedVector2Array uv;
            PackedInt32Array index_array;
            positions.resize(static_cast<int64_t>(capacity_vertices));
            colours.resize(static_cast<int64_t>(capacity_vertices));
            uv.resize(static_cast<int64_t>(capacity_vertices));
            index_array.resize(static_cast<int64_t>(capacity_indices));
            Array arrays;
            arrays.resize(RenderingServer::ARRAY_MAX);
            arrays[RenderingServer::ARRAY_VERTEX] = positions;
            arrays[RenderingServer::ARRAY_COLOR] = colours;
            arrays[RenderingServer::ARRAY_TEX_UV] = uv;
            arrays[RenderingServer::ARRAY_INDEX] = index_array;
            rendering.mesh_clear(group.mesh);
            rendering.mesh_add_surface_from_arrays(group.mesh, RenderingServer::PRIMITIVE_TRIANGLES, arrays,
                Array(), Dictionary(), RenderingServer::ARRAY_FLAG_USE_DYNAMIC_UPDATE);
            rendering.mesh_surface_set_material(group.mesh, 0, group.material);
            group.shape.vertices = capacity_vertices;
            group.shape.indices = capacity_indices;
            const auto vertex_stride = group.vertex_stride, attribute_stride = group.attribute_stride;
            query_layout(rendering, group, capacity_vertices);
            if (vertex_stride != group.vertex_stride || attribute_stride != group.attribute_stride)
                std::fprintf(stderr, "EAWR-PARTICLE-0008: merged particle surface changed its vertex layout\n");
            group.topology.clear();
            if (measure_uploads) ++upload_work.merged_replacements;
        }
        group.vertex_bytes.resize(static_cast<int64_t>(vertices * group.vertex_stride));
        group.attribute_bytes.resize(static_cast<int64_t>(vertices * group.attribute_stride));
        auto* const vertex_out = group.vertex_bytes.ptrw();
        auto* const attribute_out = group.attribute_bytes.ptrw();
        group.scratch.clear();
        group.scratch.reserve(indices);
        std::size_t offset = 0;
        AABB bounds;
        bool first = true;
        for (const auto& [id, emitter] : group.live) {
            static_cast<void>(id);
            const std::size_t count = emitter->merged.live_vertices();
            std::memcpy(vertex_out + offset * group.vertex_stride, emitter->merged.vertices(),
                count * group.vertex_stride);
            std::memcpy(attribute_out + offset * group.attribute_stride, emitter->merged.attributes(),
                count * group.attribute_stride);
            detail::append_rebased_indices(emitter->merged.indices(), static_cast<std::uint32_t>(offset), group.scratch);
            if (first) {
                bounds = emitter->bounds;
                first = false;
            } else {
                bounds = bounds.merge(emitter->bounds);
            }
            offset += count;
        }
        const bool changed_indices = replace || group.scratch != group.topology;
        if (changed_indices) {
            const std::size_t stride = group.index_stride;
            group.index_bytes.resize(static_cast<int64_t>(group.shape.indices * stride));
            detail::write_index_bytes(group.scratch, stride, group.shape.indices, group.index_bytes.ptrw());
            group.topology.swap(group.scratch);
        }
        bounds.size = bounds.size.max(Vector3(0.00001F, 0.00001F, 0.00001F));
        rendering.mesh_surface_update_vertex_region(group.mesh, 0, 0, group.vertex_bytes);
        rendering.mesh_surface_update_attribute_region(group.mesh, 0, 0, group.attribute_bytes);
        if (changed_indices) rendering.mesh_surface_update_index_region(group.mesh, 0, 0, group.index_bytes);
        group.submission.bounds.apply(bounds, [&](const AABB& value) { rendering.mesh_set_custom_aabb(group.mesh, value); });
        set_visible(true);
        if (measure_uploads) {
            ++upload_work.uploads;
            ++upload_work.merged_groups;
            upload_work.merged_streams += group.live.size();
            upload_work.merged_vertices += vertices;
        }
    }

    bool merge_additive_{};
    std::map<std::string, std::unique_ptr<Group>> groups_;
    std::vector<Group*> group_order_;
    static inline std::vector<Impl*> merge_backends_;

    // ---- Instanced particles (set_instanced) --------------------------------------------------
    // Registry emitters with an instanceable plan (additive quads) share ONE MultiMesh per (program, colour texture,
    // render priority), the key the additive merge uses, so no draw crosses a priority the per-emitter draws respect.
    // Additive blending is order independent, so no draw order inside or between groups has to be kept; every other
    // blend keeps its own per-emitter or merged draw. Each particle is one instance row; the unit quad is expanded in
    // the vertex stage (instanced_program). The worker-side prepare keeps a copy of the stream's rows in the emitter;
    // flush_instanced packs and sends only the groups whose membership or rows changed since their last upload.
    struct IGroup final {
        IGroup(const std::string& program, const std::string& texture, const std::int32_t priority)
            : keys{program, texture, priority} {}
        detail::InstancedEmitterKeys keys;
        RID material, multimesh, instance;
        std::size_t refs{};
        bool dirty{};
        std::size_t capacity{};  // rows the MultiMesh is allocated for
        std::size_t drawn{};     // rows of the last upload
        PackedFloat32Array buffer;
        detail::ParticleSubmissionCache<AABB> submission;
        Vector3 right, up;
        bool axes_sent{};
        detail::InstancedEmitterList<Emitter> live;
    };

    [[nodiscard]] bool instanceable(const particles::EmitterRenderPlan& plan) const {
        return instanced_ && particles::instanceable_plan(plan) && !fog_.register_material
            && !render_categories::enabled && render_categories::ablation == "off";
    }

    RID ensure_quad_mesh(RenderingServer& rendering) {
        if (quad_mesh_.is_valid()) return quad_mesh_;
        // The unit quad, corners in append_quad's order (-1, 1) (-1, -1) (1, 1) (1, -1), indices 0-1-2 2-1-3.
        PackedVector3Array positions;
        positions.push_back(Vector3(-1, 1, 0));
        positions.push_back(Vector3(-1, -1, 0));
        positions.push_back(Vector3(1, 1, 0));
        positions.push_back(Vector3(1, -1, 0));
        PackedInt32Array indices;
        for (const int index : {0, 1, 2, 2, 1, 3}) indices.push_back(index);
        Array arrays;
        arrays.resize(RenderingServer::ARRAY_MAX);
        arrays[RenderingServer::ARRAY_VERTEX] = positions;
        arrays[RenderingServer::ARRAY_INDEX] = indices;
        quad_mesh_ = rendering.mesh_create();
        if (quad_mesh_.is_valid())
            rendering.mesh_add_surface_from_arrays(quad_mesh_, RenderingServer::PRIMITIVE_TRIANGLES, arrays);
        return quad_mesh_;
    }

    // 0 when the plan cannot join an instanced group (the caller then creates an ordinary emitter).
    std::uint64_t create_instanced(const particles::EmitterRenderPlan& plan) {
        RenderingServer* rendering = RenderingServer::get_singleton();
        if (rendering == nullptr || !scenario_.is_valid() || !resolver_) return 0;
        auto* const policy = validated_program(plan, false);
        if (!policy) return 0;
        if (!policy->instanced) policy->instanced = instanced_program(policy->program);
        const auto& program = *policy->instanced;
        if (program.empty()) return 0;
        const RID quad = ensure_quad_mesh(*rendering);
        if (!quad.is_valid()) return 0;
        const assets::Texture* texture = resolver_(plan.texture);
        if (texture == nullptr) return 0;
        const auto texture_rid = acquire_texture(*rendering, plan.texture, *texture);
        if (!texture_rid) return 0;
        const auto shader = acquire_shader(*rendering, program);
        if (!shader) {
            release_texture(*rendering, plan.texture);
            return 0;
        }
        const auto priority = render_pass_priority(GodotParticleBackend::pass_for(plan.phase))
            + static_cast<std::int32_t>(std::min<std::uint32_t>(plan.order_in_phase, 7U));
        auto found = igroups_.find(detail::InstancedEmitterKeys::compose(igroup_lookup_, program, plan.texture, priority));
        if (found == igroups_.end()) {
            std::string key = igroup_lookup_;
            auto group = std::make_unique<IGroup>(program, plan.texture, priority);
            group->material = rendering->material_create();
            group->multimesh = rendering->multimesh_create();
            group->instance = rendering->instance_create();
            if (!group->material.is_valid() || !group->multimesh.is_valid() || !group->instance.is_valid()) {
                if (group->instance.is_valid()) free_rid(*rendering, group->instance);
                if (group->multimesh.is_valid()) free_rid(*rendering, group->multimesh);
                if (group->material.is_valid()) free_rid(*rendering, group->material);
                release_shader(*rendering, program);
                release_texture(*rendering, plan.texture);
                return 0;
            }
            rendering->material_set_shader(group->material, *shader);
            rendering->material_set_render_priority(group->material, priority);
            rendering->material_set_param(group->material, StringName("eawr_particle_texture"), *texture_rid);
            rendering->multimesh_set_mesh(group->multimesh, quad);
            if (measure_uploads) ++upload_work.group_draws_created;
            rendering->instance_set_base(group->instance, group->multimesh);
            rendering->instance_set_scenario(group->instance, scenario_);
            rendering->instance_geometry_set_material_override(group->instance, group->material);
            rendering->instance_geometry_set_cast_shadows_setting(
                group->instance, RenderingServer::SHADOW_CASTING_SETTING_OFF);
            rendering->instance_set_visible(group->instance, false);
            igroup_order_.push_back(group.get());
            found = igroups_.emplace(std::move(key), std::move(group)).first;
        }
        IGroup& group = *found->second;
        // The group owns the draw. Row-only emitters never restore a surface
        // from a plan, but each still owns one shader and one texture reference.
        const auto id = next_id_++;
        auto& emitter = [&]() -> Emitter& {
            if (group.keys.same_split(program)) return emitters_.emplace_default(id);
            // Preserve the original per-emitter release names even if two
            // different pairs of names produced the same grouping bytes.
            Emitter distinct;
            distinct.shader_key = program;
            distinct.texture_key = plan.texture;
            return emitters_.insert(id, std::move(distinct));
        }();
        emitter.emitter_index = plan.emitter_index;
        emitter.priority = priority;
        emitter.igroup = &group;
        ++group.refs;
        return id;
    }

    std::uint64_t create_row(const particles::EmitterRenderPlan& plan) {
        if (instanceable(plan)) {
            if (const auto id = create_instanced(plan); id != 0) return id;
        }
        return create(plan);
    }

    void leave_igroup(const std::uint64_t id, Emitter& emitter) {
        if (emitter.igroup == nullptr || !emitter.in_ilive) return;
        emitter.igroup->live.erase(id);
        emitter.igroup->dirty = true;
        emitter.in_ilive = false;
    }

    void join_igroup(const std::uint64_t id, Emitter& emitter) {
        if (emitter.igroup == nullptr || emitter.in_ilive || emitter.rows.empty()) return;
        emitter.igroup->live.join(id, emitter);
        emitter.igroup->dirty = true;
        emitter.in_ilive = true;
    }

    void erase_igroup(IGroup& group) {
        std::erase(igroup_order_, &group);
        igroups_.erase(group.keys.compose(igroup_lookup_));
    }

    // Caller thread, once per upload of an instanced emitter.
    void stage_instanced(const std::uint64_t id, Emitter& emitter, const particles::VertexStream& stream) {
        frame_camera_ = stream.row_camera;
        const bool changed = std::exchange(emitter.rows_changed, false);
        if (emitter.rows.empty()) {
            leave_igroup(id, emitter);
            return;
        }
        emitter.quads = emitter.rows.size();
        if (!emitter.in_ilive) join_igroup(id, emitter);
        else if (changed) emitter.igroup->dirty = true;
    }

    // The emitters own these rows. Capture the spans after all prepares have
    // joined, only for the synchronous pack, so neither the counts nor the
    // writers need to chase another pointer into every emitter.
    struct FlushEmitter final {
        std::span<const particles::InstanceRow> rows;
        std::uint32_t batch;
    };

    // Once per frame (flush_merged), after every particle update. A group whose emitters and rows are unchanged is not
    // packed or sent again. A changed group's rows are packed into its buffer (particle-packer, in parallel) and sent
    // once: a MultiMesh takes one whole buffer, and the per-row setters would cost one server call per particle.
    // The camera axes are material parameters, so a turning camera alone sends no rows.
    void flush_instanced() {
        RenderingServer* rendering = RenderingServer::get_singleton();
        if (rendering == nullptr || igroup_order_.empty()) return;
        flush_groups_.clear();
        flush_emitters_.clear();
        for (IGroup* const group : igroup_order_) {
            if (!group->dirty) continue;
            const auto members = group->live.ordered();
            const auto batch = static_cast<std::uint32_t>(flush_groups_.size());
            flush_groups_.push_back(group);
            for (const auto& [id, emitter] : members) {
                static_cast<void>(id);
                flush_emitters_.push_back({emitter->rows, batch});
            }
        }
        // Leave every group dirty if compacting or growing a later list throws.
        for (IGroup* const group : flush_groups_) group->dirty = false;
        if (!flush_groups_.empty()) upload_instanced(*rendering);
        const Vector3 right = axis_convert(frame_camera_.right), up = axis_convert(frame_camera_.up);
        std::uint64_t groups = 0, rows = 0, emitters = 0;
        for (IGroup* const group : igroup_order_) {
            if (group->drawn == 0) continue;
            if (!group->axes_sent || group->right != right || group->up != up) {
                rendering->material_set_param(group->material, StringName("eawr_instanced_right"), right);
                rendering->material_set_param(group->material, StringName("eawr_instanced_up"), up);
                group->right = right;
                group->up = up;
                group->axes_sent = true;
            }
            ++groups;
            rows += group->drawn;
            emitters += group->live.size();
        }
        if (measure_uploads) {
            upload_work.instanced_groups += groups;
            upload_work.instanced_emitters += emitters;
            upload_work.instanced_rows += rows;
        }
    }

    void upload_instanced(RenderingServer& rendering) {
        struct Source final {
            const std::vector<FlushEmitter>& emitters;
            [[nodiscard]] std::size_t emitter_count() const { return emitters.size(); }
            [[nodiscard]] std::uint32_t batch_of(const std::size_t e) const { return emitters[e].batch; }
            [[nodiscard]] std::size_t count(const std::size_t e) const { return emitters[e].rows.size(); }
            void write(const std::size_t e, packing::Row* out, packing::Bounds& bounds) const {
                for (const particles::InstanceRow& in : emitters[e].rows) {
                    packing::Row& row = *out++;
                    // the documented asset-to-render conversion (x, y, z) -> (x, z, -y)
                    row.r0[0] = in.position.x; row.r0[1] = in.position.z; row.r0[2] = -in.position.y; row.r0[3] = in.size;
                    row.r1[0] = in.texcoords.x; row.r1[1] = in.texcoords.y; row.r1[2] = in.texcoords.z; row.r1[3] = in.texcoords.w;
                    row.r2[0] = row.r2[1] = row.r2[2] = row.r2[3] = 0.0F;
                    row.color[0] = instanced_colour_channel(in.color.x);
                    row.color[1] = instanced_colour_channel(in.color.y);
                    row.color[2] = instanced_colour_channel(in.color.z);
                    row.color[3] = instanced_colour_channel(in.color.w);
                    row.custom[0] = in.rotation;
                    row.custom[1] = in.world_plane != 0 ? 1.0F : 0.0F;
                    row.custom[2] = row.custom[3] = 0.0F;
                    packing::include_row(bounds, row);
                }
            }
        } source{flush_emitters_};
        // Rows go straight into each group's PackedFloat32Array (ptrw() makes it unique first, so a buffer the render
        // thread still holds is never written). The capacity grows by half, and shrinks once under a quarter is used,
        // so an upload never carries much more than the live rows.
        struct Target final : packing::RowTarget {
            Impl& impl;
            RenderingServer& rendering;
            Target(Impl& i, RenderingServer& r) : impl(i), rendering(r) {}
            packing::Row* rows(const std::size_t batch, const std::size_t count) override {
                constexpr std::size_t smallest = 64;
                IGroup& group = *impl.flush_groups_[batch];
                const bool grow = count > group.capacity;
                const bool shrink = group.capacity > smallest && count < group.capacity / 4;
                if (grow || shrink) {
                    group.capacity = std::max({smallest, count + count / 2, grow ? group.capacity + group.capacity / 2 : 0});
                    rendering.multimesh_allocate_data(group.multimesh, static_cast<int32_t>(group.capacity),
                        RenderingServer::MULTIMESH_TRANSFORM_3D, true, true);
                    group.buffer.resize(static_cast<int64_t>(group.capacity * (sizeof(packing::Row) / sizeof(float))));
                    group.submission.reset();
                }
                return reinterpret_cast<packing::Row*>(group.buffer.ptrw());
            }
        } target{*this, rendering};
        packer_.pack(source, flush_groups_.size(), executor_, &target);
        flush_emitters_.clear();
        for (std::size_t g = 0; g < flush_groups_.size(); ++g) {
            IGroup& group = *flush_groups_[g];
            const packing::Batch& batch = packer_.batches()[g];
            const auto set_visible = [&](const bool value) {
                group.submission.visibility.apply(value, [&](const bool shown) {
                    rendering.instance_set_visible(group.instance, shown);
                });
            };
            group.drawn = batch.count;
            if (batch.count == 0) {
                set_visible(false);
                continue;
            }
            rendering.multimesh_set_buffer(group.multimesh, group.buffer);
            rendering.multimesh_set_visible_instances(group.multimesh, static_cast<int32_t>(batch.count));
            const Vector3 low(batch.bounds.min[0], batch.bounds.min[1], batch.bounds.min[2]);
            const Vector3 high(batch.bounds.max[0], batch.bounds.max[1], batch.bounds.max[2]);
            const AABB bounds(low, (high - low).max(Vector3(0.00001F, 0.00001F, 0.00001F)));
            group.submission.bounds.apply(bounds, [&](const AABB& value) {
                rendering.multimesh_set_custom_aabb(group.multimesh, value);
            });
            set_visible(true);
            if (measure_uploads) {
                ++upload_work.instanced_uploads;
                upload_work.instanced_upload_rows += group.capacity;
            }
        }
    }

    bool instanced_{};
    const particles::StepExecutor* executor_{};
    std::map<std::string, std::unique_ptr<IGroup>> igroups_;
    std::string igroup_lookup_;
    std::vector<IGroup*> igroup_order_;
    std::vector<FlushEmitter> flush_emitters_;
    std::vector<IGroup*> flush_groups_;
    packing::Packer packer_;
    particles::CameraFrame frame_camera_{};
    RID quad_mesh_;
    static inline std::vector<Impl*> instanced_backends_;

    std::uint64_t create(const particles::EmitterRenderPlan& plan, const bool allow_merge = true) {
        if (allow_merge && mergeable(plan)) {
            if (const auto merged = create_merged(plan); merged != 0) return merged;
        }
        auto emitter = allocate(plan, next_id_);
        if (!emitter) return 0;
        const auto id = next_id_++;
        auto& stored = emitters_.insert(id, std::move(*emitter));
        if (stored.material.is_valid()) activate(stored);
        return id;
    }

    void submit_visible(RenderingServer& rendering, Emitter& emitter, const bool visible) {
        if (render_categories::ablation.starts_with("particle-band-"))
            emitter.band_hidden = render_categories::band_hidden(
                distance_band::coverage(emitter.bounds, Transform3D(), scenario_.get_id()), emitter.band_hidden);
        emitter.submission.visibility.apply(render_categories::engine_visible(render_categories::Role::particle,
            emitter.quad_state.visible(visible))
            && !emitter.band_hidden && !(emitter.diagnostic_fighter && render_categories::ablation == "fighter-all"), [&](const bool value) {
            rendering.instance_set_visible(emitter.instance, value);
        }, measure_uploads ? &upload_work.visibility_calls : nullptr);
    }

    static void submit_bounds(RenderingServer& rendering, Emitter& emitter) {
        emitter.submission.bounds.apply(emitter.bounds, [&](const AABB& value) {
            rendering.mesh_set_custom_aabb(emitter.mesh, value);
        }, measure_uploads ? &upload_work.bounds_calls : nullptr);
    }

    void activate(Emitter& emitter) {
        assert(emitter.active_index == inactive_index);
        emitter.had_draw = true;
        // Activation is on the owner thread. A packing worker must not read
        // active_index while a different emitter's retirement swaps active slots.
        emitter.quad_state.activate(emitter.plan, emitter.shader_key,
            fog_.register_material || fog_.unregister_material || fog_.attenuation_at_source_xy,
            trace_residency_ || render_categories::enabled || render_categories::ablation != "off");
        emitter.active_index = active_.size();
        active_.push_back(&emitter);
    }

    void deactivate(Emitter& emitter) {
        if (emitter.active_index == inactive_index) return;
        const auto index = emitter.active_index;
        active_[index] = active_.back();
        active_[index]->active_index = index;
        active_.pop_back();
        emitter.active_index = inactive_index;
    }

    // Moves a retired emitter's draw into the bounded cache: hidden, out of the scenario, with its own program
    // reference and no texture reference (the texture budget follows live demand only). False leaves the emitter
    // as it is: a full cache uses ordinary destruction instead of adding an eviction to a successful admission.
    // Refusals are reported, so persistent policy starvation is visible.
    bool park(Emitter& emitter, RenderingServer& rendering) {
        if (!reuse_enabled_ || !emitter.reuse_allowed || !emitter.filled) return false;
        Emitter draw;
        draw.material = emitter.material;
        draw.mesh = emitter.mesh;
        draw.instance = emitter.instance;
        draw.texture_key = emitter.texture_key;
        draw.normal_key = emitter.normal_key;
        draw.shader_key = emitter.shader_key;
        draw.priority = emitter.priority;
        draw.bump = emitter.bump;
        draw.reuse_allowed = true;
        draw.owns_textures = false;
        draw.filled = emitter.filled;
        draw.bound_texture = emitter.bound_texture;
        draw.bound_normal = emitter.bound_normal;
        draw.lighting_version = emitter.lighting_version;
        // The GPU surface and its layout survive. The CPU packing shadows do not: the empty topology forces an
        // index upload (including zeroing its unused tail) before the next owner is visible.
        draw.shape = emitter.shape;
        draw.vertex_stride = emitter.vertex_stride;
        draw.attribute_stride = emitter.attribute_stride;
        draw.colour_offset = emitter.colour_offset;
        draw.uv_offset = emitter.uv_offset;
        draw.index_stride = emitter.index_stride;
        const auto bytes = detail::particle_reuse_charge(emitter.shape.vertices, emitter.vertex_stride,
            emitter.attribute_stride, emitter.shape.indices, emitter.index_stride, 0, 0);
        // Most recent caller-thread frame; cache age never affects CPU clocks.
        if (!reuse_.retain({emitter.texture_key, emitter.normal_key, emitter.shader_key, emitter.priority},
                bytes, draw, reuse_frame_)) return false;
        ++shaders_.at(emitter.shader_key).references;
        submit_visible(rendering, emitter, false);
        rendering.instance_set_scenario(emitter.instance, RID{});
        render_churn::record(churn_owner_, render_churn::Event::retained, 3);
        return true;
    }

    // Empty geometry is independent of camera/fog admission. Keep the public
    // handle and authored plan; CPU age, RNG and future births stay in the registry.
    void suspend(Emitter& emitter, RenderingServer* rendering, const bool terminal = false) {
        if (!emitter.material.is_valid()) return;
        const bool retained = emitter.active_index == inactive_index;
        if (retained && !terminal) return;
        UploadTimer timer(upload_work.retirement_ms);
        if (measure_uploads) {
            ++upload_work.retire_suspends;
            if (terminal) ++upload_work.retire_suspends_terminal;
        }
        if (retained) {
            assert(retained_identities_ != 0);
            --retained_identities_;
        }
        deactivate(emitter);
        ++suspensions_;
        Emitter dormant;
        // Opaque equal-depth draws can sort by resource identity. Fog-backed
        // resumable owners also keep their material registration until terminal
        // retirement. Both relinquish every surface and packing buffer.
        if (detail::ParticleResidencyPolicy::keep_identity(terminal,
            emitter.plan.blend == particles::Blend::opaque, emitter.fog_handle != 0)) {
            if (rendering != nullptr) rendering->mesh_clear(emitter.mesh);
            dormant.fog_handle = emitter.fog_handle;
            dormant.material = emitter.material;
            dormant.mesh = emitter.mesh;
            dormant.instance = emitter.instance;
            dormant.bound_texture = emitter.bound_texture;
            dormant.bound_normal = emitter.bound_normal;
            dormant.lighting_version = emitter.lighting_version;
            dormant.filled = emitter.filled;
            ++retained_identities_;
            render_churn::record(churn_owner_, render_churn::Event::retained, 3);
        } else if (rendering == nullptr || !park(emitter, *rendering)) {
            release_draw(emitter, rendering);
        }
        dormant.had_draw = true;
        dormant.plan = std::move(emitter.plan);
        dormant.texture_key = std::move(emitter.texture_key);
        dormant.normal_key = std::move(emitter.normal_key);
        dormant.shader_key = std::move(emitter.shader_key);
        dormant.priority = emitter.priority;
        dormant.bump = emitter.bump;
        // Only live owners enter this map; pooled owners alone drop texture refs.
        dormant.owns_textures = emitter.owns_textures;
        dormant.emitter_index = emitter.emitter_index;
        dormant.trace_effect = std::move(emitter.trace_effect);
        dormant.trace_tick = emitter.trace_tick;
        emitter = std::move(dormant);
    }

    // The frame number all residency logic keys on. A lane thread must not read the engine's
    // process-frame counter (it moves while the lane runs), so main latches the value at the kick.
    [[nodiscard]] std::uint64_t current_frame() const {
        return latched_frame_.read([] {
            const auto* engine = Engine::get_singleton();
            return engine != nullptr ? static_cast<std::uint64_t>(engine->get_process_frames()) : std::uint64_t{0};
        });
    }

    void restore_failed(const std::uint64_t id, Emitter& emitter, const std::uint64_t frame) {
        if (!emitter.retry.failed(frame)) return;
        constexpr auto code = particles::diagnostic_codes::backend_resource;
        std::fprintf(stderr,
            "%.*s: resource %llu restore failed: %s; retrying with bounded backoff\n",
            static_cast<int>(code.size()), code.data(),
            static_cast<unsigned long long>(id), failure_.c_str());
    }

    void cancel_empty(const std::uint64_t id, Emitter& emitter) {
        static_cast<void>(id);
        if (!emitter.empty_pending) return;
        const std::size_t slot = emitter.empty_slot;
        if (slot < pending_empty_.size() && pending_empty_[slot].second == &emitter) {
            if (slot + 1U < pending_empty_.size()) {
                pending_empty_[slot] = pending_empty_.back();
                pending_empty_[slot].second->empty_slot = slot;
            }
            pending_empty_.pop_back();
        }
        emitter.empty_slot = inactive_index;
        emitter.empty_pending = false;
    }

    void empty(const std::uint64_t id, const bool terminal) {
        auto* const found = emitters_.lookup(id);
        if (found == nullptr) return;
        auto& emitter = *found;
        if (emitter.igroup != nullptr) {
            leave_igroup(id, emitter);
            emitter.rows.clear();
            return;
        }
        if (emitter.group != nullptr) {
            emitter.merged.commit_empty();
            leave_group(id, emitter);
            return;
        }
        if (!emitter.material.is_valid()) return;
        auto* rendering = RenderingServer::get_singleton();
        // A finished emitter never draws again: its draw goes to the reuse cache, or is freed, at once.
        if (terminal) {
            cancel_empty(id, emitter);
            suspend(emitter, rendering, true);
            return;
        }
        if (rendering != nullptr) submit_visible(*rendering, emitter, false);
        emitter.quads = 0;
        emitter.requested_visible = false;
        if (emitter.empty_pending) return;
        emitter.empty_pending = true;
        emitter.empty_frame = current_frame();
        emitter.empty_slot = pending_empty_.size();
        pending_empty_.emplace_back(id, &emitter);
    }

    void retire_empty(const std::uint64_t frame, RenderingServer* rendering) {
        // Short empty spans keep their existing surface and skip recreation.
        // Only render residency uses this dwell, never CPU emission or RNG.
        constexpr std::uint64_t dwell_frames = 4;
        constexpr std::size_t retirement_budget = 8;
        std::size_t retired{};
        for (std::size_t index = 0; index < pending_empty_.size() && retired < retirement_budget;) {
            auto& emitter = *pending_empty_[index].second;
            if (frame < emitter.empty_frame || frame - emitter.empty_frame < dwell_frames) { ++index; continue; }
            if (index + 1U < pending_empty_.size()) {
                pending_empty_[index] = pending_empty_.back();
                pending_empty_[index].second->empty_slot = index;
            }
            pending_empty_.pop_back();
            emitter.empty_slot = inactive_index;
            emitter.empty_pending = false;
            suspend(emitter, rendering);
            ++retired;
        }
    }

    detail::ParticleWarmPolicy warm_policy(const particles::EmitterRenderPlan& plan) const {
        const auto material=GodotParticleBackend::material_for(plan,static_cast<bool>(fog_.register_material));
        return {plan.texture,
            plan.blend==particles::Blend::bump_alpha?plan.normal_texture:std::string{},material.program,
            render_pass_priority(material.pass)+static_cast<std::int32_t>(std::min<std::uint32_t>(plan.order_in_phase,7U))};
    }
    bool warm_charges(const detail::ParticleWarmPolicy& policy,
                      std::vector<detail::ParticleWarmBudget::TextureCharge>& charges) {
        bool resolved = true;
        for (const auto& name : {policy.texture, policy.normal}) {
            if (name.empty()) continue;
            auto [entry, inserted] = warm_texture_charges_.try_emplace(name);
            if (inserted) {
                if (const auto* source = resolver_ ? resolver_(name) : nullptr)
                    entry->second = detail::texture_item(*source).bytes;
            }
            if (entry->second) charges.emplace_back(name, *entry->second);
            else resolved = false;
        }
        return resolved;
    }
    void inventory_prewarm(const particles::EmitterRenderPlan& plan) {
        if (!plan.drawable) return;
        const auto policy = warm_policy(plan);
        std::vector<detail::ParticleWarmBudget::TextureCharge> charges;
        const bool resolved = warm_charges(policy, charges);
        warm_demand_.observe(policy, charges, resolved);
    }
    bool hold_plan(const particles::EmitterRenderPlan& plan, const bool resources_only) {
        if (resources_only) {
            // Even opaque plans stop before draw creation. The first real spawn
            // still owns its ordinary resource identity and draw order.
            auto refs = allocate(plan, 0, nullptr, nullptr, true);
            if (!refs) return false;
            if (refs->owns_textures)
                optional_textures_.hold(std::move(refs->texture_key), std::move(refs->normal_key));
            pinned_resources_.push_back({{}, {}, std::move(refs->shader_key), false});
            return true;
        }
        const auto id = create(plan, false);
        if (id == 0) return false;
        auto& emitter = emitters_.at(id);
        // A deferred emitter has no draw yet.
        if (emitter.material.is_valid()) {
            submit_visible(*RenderingServer::get_singleton(), emitter, false);
            RenderingServer::get_singleton()->instance_set_scenario(emitter.instance, RID{});
            emitter.submission.reset();
            suspend(emitter, RenderingServer::get_singleton(), true);
        }
        warm_ids_.push_back(id);
        return true;
    }
    bool prewarm(const particles::EmitterRenderPlan& plan, const bool resources_only = false){
        if (resources_only && optional_textures_.evicted()) return false;
        const auto policy = warm_policy(plan);
        if(warm_budget_.contains(policy))return true;
        if(warm_budget_.emitters()>=warm_budget_.policy_limit()) {
            ++warm_emitter_work_.refused_policy_limit;
            return false;
        }
        std::vector<detail::ParticleWarmBudget::TextureCharge> charges;
        if (!warm_charges(policy, charges)) {
            ++warm_emitter_work_.refused_missing_texture;
            return false;
        }
        const auto fits = [resources_only](const std::uint64_t extra) {
            if (!resources_only) return true;
            auto* rendering = RenderingServer::get_singleton();
            if (!rendering) return false;
            const auto used = static_cast<std::uint64_t>(
                rendering->get_rendering_info(RenderingServer::RENDERING_INFO_VIDEO_MEM_USED));
            std::uint64_t ledger{};
            for (const auto& category : detail::gpu_memory_ledger().totals()) ledger += category.live_bytes;
            auto* const engine = Engine::get_singleton();
            const auto frame = engine ? static_cast<std::uint64_t>(engine->get_frames_drawn()) : 0U;
            return detail::texture_budget().fits_optional(extra, std::max(used, ledger), frame);
        };
        if (!warm_budget_.admits(policy, charges, fits)) {
            ++warm_emitter_work_.refused_texture_limit;
            return false;
        }
        if (!hold_plan(plan, resources_only)) {
            ++warm_emitter_work_.refused_backend;
            return false;
        }
        warm_budget_.commit(policy,charges);
        // A registry spawn of an instanceable plan draws with the instanced program and the shared quad.
        if (instanceable(plan)) {
            auto* const rendering = RenderingServer::get_singleton();
            static_cast<void>(ensure_quad_mesh(*rendering));
            const std::string program = instanced_program(policy.program);
            if (!program.empty() && acquire_shader(*rendering, program))
                pinned_resources_.push_back({std::string{}, std::string{}, program, false});
        }
        return true;
    }
    void retain_warm_cache_only() {
        pinned_resources_.reserve(pinned_resources_.size() + warm_ids_.size());
        for (const auto id : warm_ids_) {
            const auto found = emitters_.find(id);
            if (found == emitters_.end()) continue;
            const auto& emitter = found->second;
            assert(!emitter.material.is_valid() && emitter.active_index == inactive_index);
            // Copy before erasing: an allocation failure leaves either the
            // original owner or the cache ledger responsible for each ref.
            pinned_resources_.push_back({emitter.texture_key, emitter.normal_key,
                emitter.shader_key, emitter.owns_textures});
            emitters_.erase(found);
        }
        warm_ids_.clear();
    }
    bool prewarm_program(const particles::EmitterRenderPlan& plan) {
        ++warm_program_work_.requested;
        const auto refuse = [this] { ++warm_program_work_.refused; return false; };
        if (!plan.drawable) return refuse();
        if (static_cast<bool>(fog_.register_material) != static_cast<bool>(fog_.unregister_material)) return refuse();
        if (fog_.register_material && (plan.blend == particles::Blend::heat_distortion || !plan.depth_test)) return refuse();
        const auto material = GodotParticleBackend::material_for(plan, static_cast<bool>(fog_.register_material));
        if (!validate_material(material)) return refuse();
        // Program identity is independent of texture bindings and render priority.
        const auto warm = [&](const std::string& program) {
            if (warm_program_budget_.contains(program)) {
                ++warm_program_work_.duplicate_requests;
                return true;
            }
            if (!warm_program_budget_.admits(program)) return refuse();
            RenderingServer* const rendering = RenderingServer::get_singleton();
            if (rendering == nullptr || !acquire_shader(*rendering, program)) return refuse();
            warm_program_budget_.commit(program);
            warm_program_work_.programs = std::max(warm_program_work_.programs, warm_program_budget_.size());
            return true;
        };
        // An instanceable plan needs both: registry spawns draw with the instanced program, while callers that build
        // their own quads (projectiles, beams) draw the same plan with the ordinary one.
        if (!warm(material.program)) return false;
        if (!instanceable(plan)) return true;
        const std::string instanced = instanced_program(material.program);
        return instanced.empty() || warm(instanced);
    }
    void release_warm() {
        optional_textures_.clear();
        for (const auto id : warm_ids_) destroy(id);
        warm_ids_.clear();
        if (RenderingServer* const rendering = RenderingServer::get_singleton()) {
            for (const auto& refs : pinned_resources_) {
                release_shader(*rendering, refs.shader);
                if (refs.owns_textures) {
                    release_texture(*rendering, refs.texture);
                    if (!refs.normal.empty()) release_texture(*rendering, refs.normal);
                }
            }
        }
        pinned_resources_.clear();
        warm_budget_.clear();
        warm_demand_.clear();
        warm_texture_charges_.clear();
        warm_emitter_work_ = {};
        if (RenderingServer* const rendering = RenderingServer::get_singleton()) {
            for (const auto& program : warm_program_budget_.programs()) release_shader(*rendering, program);
        }
        warm_program_budget_.clear();
    }

    struct CachedSurfaceLayout final {
        bool valid{};
        std::uint32_t vertex_stride{};
        std::uint32_t attribute_stride{};
        std::uint32_t colour_offset{};
        std::uint32_t uv_offset{};
        std::uint32_t index_stride{};
    };
    std::array<CachedSurfaceLayout, 2> cached_surface_layouts_{};
    std::atomic<bool> layout0_ready_{false};

    const CachedSurfaceLayout& surface_layout_for(RenderingServer& rendering, const std::size_t vertices) {
        // Godot's uncompressed particle surface layout depends only on whether vertex count uses 16-bit or 32-bit indices.
        const std::size_t bucket = vertices > 65536U ? 1U : 0U;
        CachedSurfaceLayout& layout = cached_surface_layouts_[bucket];
        if (!layout.valid) {
            const auto format = merged_format();
            const auto count = static_cast<int32_t>(vertices);
            layout.vertex_stride = rendering.mesh_surface_get_format_vertex_stride(format, count);
            layout.attribute_stride = rendering.mesh_surface_get_format_attribute_stride(format, count);
            layout.colour_offset = rendering.mesh_surface_get_format_offset(format, count, RenderingServer::ARRAY_COLOR);
            layout.uv_offset = rendering.mesh_surface_get_format_offset(format, count, RenderingServer::ARRAY_TEX_UV);
            layout.index_stride = rendering.mesh_surface_get_format_index_stride(format, count);
            layout.valid = true;
            if (bucket == 0U) layout0_ready_.store(true, std::memory_order_release);
        }
        return layout;
    }

    static void pack_vertex_attributes(const particles::VertexStream& stream,
                                       const std::uint32_t vertex_stride, const std::uint32_t attribute_stride,
                                       const std::uint32_t colour_offset, const std::uint32_t uv_offset,
                                       PackedByteArray& vb, PackedByteArray& ab) {
        const std::size_t count = stream.vertices.size();
        vb.resize(static_cast<int64_t>(count * vertex_stride));
        ab.resize(static_cast<int64_t>(count * attribute_stride));
        auto* const vertex_out = vb.ptrw();
        auto* const attribute_out = ab.ptrw();
        const auto* const vertices_data = stream.vertices.data();
        particles::Color cached_color{};
        std::array<std::uint8_t, 4> cached_rgba{};
        bool has_cached_color = false;
        for (std::size_t index = 0; index < count; ++index) {
            const auto& vertex = vertices_data[index];
            const std::array<float, 3> converted{vertex.position.x, vertex.position.z, -vertex.position.y};
            std::memcpy(vertex_out + index * vertex_stride, converted.data(), sizeof(converted));
            if (!has_cached_color || vertex.color.x != cached_color.x || vertex.color.y != cached_color.y
                || vertex.color.z != cached_color.z || vertex.color.w != cached_color.w) {
                cached_color = vertex.color;
                cached_rgba[0] = static_cast<std::uint8_t>(std::clamp(static_cast<double>(cached_color.x) * 255.0, 0.0, 255.0));
                cached_rgba[1] = static_cast<std::uint8_t>(std::clamp(static_cast<double>(cached_color.y) * 255.0, 0.0, 255.0));
                cached_rgba[2] = static_cast<std::uint8_t>(std::clamp(static_cast<double>(cached_color.z) * 255.0, 0.0, 255.0));
                cached_rgba[3] = static_cast<std::uint8_t>(std::clamp(static_cast<double>(cached_color.w) * 255.0, 0.0, 255.0));
                has_cached_color = true;
            }
            std::memcpy(attribute_out + index * attribute_stride + colour_offset, cached_rgba.data(), sizeof(cached_rgba));
            const std::array<float, 2> uv_coords{vertex.u, vertex.v};
            std::memcpy(attribute_out + index * attribute_stride + uv_offset, uv_coords.data(), sizeof(uv_coords));
        }
    }

    static void pack_indices_only(Emitter& emitter, const particles::VertexStream& stream) {
        const auto slot = emitter.regions.pending();
        const auto stride = emitter.index_stride;
        auto& ib = emitter.index_bytes[slot];
        ib.resize(static_cast<int64_t>(emitter.shape.indices * stride));
        auto* const output = ib.ptrw();
        const std::size_t live_count = stream.indices.size();
        if (stride == sizeof(std::uint16_t)) {
            auto* const out16 = reinterpret_cast<std::uint16_t*>(output);
            for (std::size_t index = 0; index < live_count; ++index) {
                out16[index] = static_cast<std::uint16_t>(stream.indices[index]);
            }
        } else {
            if (live_count != 0) std::memcpy(output, stream.indices.data(), live_count * sizeof(std::uint32_t));
        }
        // Clear only the unused retained tail when the live stream shrinks.
        if (live_count < emitter.shape.indices) {
            std::memset(output + live_count * stride, 0, (emitter.shape.indices - live_count) * stride);
        }
    }

    static void build_surface_arrays(const particles::VertexStream& stream,
                                     const detail::ParticleSurfaceShape& shape,
                                     Array& arrays) {
        PackedVector3Array vertices;
        PackedColorArray colors;
        PackedVector2Array uv;
        PackedInt32Array indices;
        vertices.resize(static_cast<int64_t>(shape.vertices));
        colors.resize(static_cast<int64_t>(shape.vertices));
        uv.resize(static_cast<int64_t>(shape.vertices));
        Vector3* const vertex_out = vertices.ptrw();
        Color* const color_out = colors.ptrw();
        Vector2* const uv_out = uv.ptrw();
        for (std::size_t index = 0; index < stream.vertices.size(); ++index) {
            const auto& vertex = stream.vertices[index];
            vertex_out[index] = axis_convert(vertex.position);
            color_out[index] = Color(vertex.color.x, vertex.color.y, vertex.color.z, vertex.color.w);
            uv_out[index] = Vector2(vertex.u, vertex.v);
        }
        indices.resize(static_cast<int64_t>(shape.indices));
        std::int32_t* const index_out = indices.ptrw();
        for (std::size_t index = 0; index < shape.indices; ++index)
            index_out[index] = index < stream.indices.size() ? static_cast<std::int32_t>(stream.indices[index]) : 0;
        arrays.resize(RenderingServer::ARRAY_MAX);
        arrays[RenderingServer::ARRAY_VERTEX] = vertices;
        arrays[RenderingServer::ARRAY_COLOR] = colors;
        arrays[RenderingServer::ARRAY_TEX_UV] = uv;
        arrays[RenderingServer::ARRAY_INDEX] = indices;
    }

    // The bytes of a stream for the emitter's existing surface: its vertices, and its indices when they changed.
    static void pack_regions(Emitter& emitter, const particles::VertexStream& stream) {
        const auto vertex_stride = emitter.vertex_stride;
        const auto attribute_stride = emitter.attribute_stride;
        const auto slot = emitter.regions.pending();
        auto& vb = emitter.vertex_bytes[slot];
        auto& ab = emitter.attribute_bytes[slot];
        pack_vertex_attributes(stream, vertex_stride, attribute_stride, emitter.colour_offset, emitter.uv_offset, vb, ab);
        // A translating sprite can keep all its packed colours and UVs. Compare
        // the actual server format, independently for each region, before commit.
        emitter.changed_vertices = emitter.regions.changed(emitter.vertex_bytes, vb.ptr(),
            stream.vertices.size(), vertex_stride);
        emitter.changed_attributes = emitter.regions.changed(emitter.attribute_bytes, ab.ptr(),
            stream.vertices.size(), attribute_stride);
        if (!emitter.changed_indices) return;
        pack_indices_only(emitter, stream);
    }

    void prepare(const std::uint64_t id, const particles::VertexStream& stream) {
        // The map topology is immutable throughout an EffectRegistry worker batch.
        // Each task owns a different emitter and touches only that emitter's buffers.
        auto* const found = emitters_.lookup(id);
        if (found == nullptr) return;
        Emitter& emitter = *found;
        if (emitter.igroup != nullptr) {
            // Instanced: this emitter's own copy of the rows (its capacity is reused); the flush packs them. An
            // unchanged build leaves its group's buffer alone. InstanceRow has no padding, so bytes compare rows.
            emitter.prepared = true;
            const bool same = emitter.rows.size() == stream.rows.size() && (stream.rows.empty()
                || std::memcmp(emitter.rows.data(), stream.rows.data(),
                    stream.rows.size() * sizeof(particles::InstanceRow)) == 0);
            if (!same) {
                emitter.rows.assign(stream.rows.begin(), stream.rows.end());
                emitter.rows_changed = true;
            }
            return;
        }
        // Tasks own their timing slots; update() folds an emitter's slot into the frame's totals when it
        // commits that emitter (which may be before the other tasks have finished).
        emitter.preparation_ms = 0.0;
        UploadTimer timer(emitter.preparation_ms, measure_preparations.load(std::memory_order_relaxed));
        emitter.prepared = true;
        emitter.prepacked_reuse = false;
        emitter.source_points.clear();
        emitter.census_identical = false;
        if (stream.vertices.empty()) {
            emitter.census_hash = 0;
            emitter.merged.pack_empty();
            return;
        }
        const bool census = batch_census.load(std::memory_order_relaxed);
        if (census) {
            const auto hash = particles::stream_hash(stream);
            emitter.census_identical = hash == emitter.census_hash;
            emitter.census_hash = hash;
        }
        // Leave dormant restoration, fog consumers and diagnostic runs on their
        // ordinary paths. No packed arrays or retained bounds change on a skip.
        if (emitter.quad_state.prepare(emitter.plan, stream, census)) return;
        // #8471: the quad builder already kept its vertices' bounds; other producers get the per-vertex expansion.
        const bool known_bounds = stream.bounds_valid;
        emitter.bounds = known_bounds ? render_bounds(stream)
            : AABB(axis_convert(stream.vertices.front().position), Vector3());
        if (emitter.group != nullptr) {
            pack_merged(emitter, stream);
            return;
        }
        if (fog_.attenuation_at_source_xy) emitter.source_points.reserve(stream.vertices.size());
        emitter.replace_surface = !emitter.shape.matches(stream);
        const bool stream_pure_quads = stream.triangles == 0U && stream.quads != 0U
            && stream.indices.size() == stream.quads * 6U && stream.vertices.size() == stream.quads * 4U;
        if (stream_pure_quads && emitter.topology_pure_quads && emitter.topology_size == stream.indices.size()) {
            emitter.changed_indices = false;
        } else {
            emitter.changed_indices = emitter.topology != stream.indices;
        }
        if (!emitter.replace_surface) {
            pack_regions(emitter, stream);
            if (!known_bounds)
                for (const auto& vertex : stream.vertices) emitter.bounds.expand_to(axis_convert(vertex.position));
            if (fog_.attenuation_at_source_xy)
                for (const auto& vertex : stream.vertices)
                    emitter.source_points.emplace_back(vertex.position.x, vertex.position.y);
        } else if (!emitter.material.is_valid() && reuse_enabled_ && emitter.plan.blend != particles::Blend::opaque
                   && !fog_.register_material && layout0_ready_.load(std::memory_order_acquire)
                   && stream.vertices.size() <= 65536U) {
            // Deferred spawn likely to hit the reuse cache: pre-pack vertex/attribute bytes in parallel on the
            // worker using the cached 16-bit surface layout instead of building four throwaway Packed*Arrays.
            emitter.prepared_shape.assign(stream);
            const auto& layout = cached_surface_layouts_[0];
            pack_vertex_attributes(stream, layout.vertex_stride, layout.attribute_stride,
                layout.colour_offset, layout.uv_offset, emitter.vertex_bytes[0], emitter.attribute_bytes[0]);
            emitter.prepacked_reuse = true;
            if (!known_bounds)
                for (const auto& vertex : stream.vertices) emitter.bounds.expand_to(axis_convert(vertex.position));
            if (fog_.attenuation_at_source_xy)
                for (const auto& vertex : stream.vertices)
                    emitter.source_points.emplace_back(vertex.position.x, vertex.position.y);
        } else {
            emitter.prepared_shape.assign(stream);
            build_surface_arrays(stream, emitter.prepared_shape, emitter.arrays);
            if (!known_bounds)
                for (const auto& vertex : stream.vertices) emitter.bounds.expand_to(axis_convert(vertex.position));
            if (fog_.attenuation_at_source_xy)
                for (const auto& vertex : stream.vertices)
                    emitter.source_points.emplace_back(vertex.position.x, vertex.position.y);
        }
        emitter.bounds.size = emitter.bounds.size.max(Vector3(0.00001F, 0.00001F, 0.00001F));
    }

    // Caller thread, once per nonempty upload.
    void record_census(const Emitter& emitter, const particles::VertexStream& stream) {
        const std::hash<std::string> hasher{};
        using Kind = detail::BlendGroup;
        Kind kind = Kind::other;
        if (emitter.plan.blend == particles::Blend::additive) kind = Kind::additive;
        else if (emitter.plan.blend == particles::Blend::alpha || emitter.plan.blend == particles::Blend::bump_alpha)
            kind = Kind::alpha;
        census_.record(current_frame(), detail::ParticleBatchCensus::key(hasher(emitter.shader_key),
            hasher(emitter.texture_key), hasher(emitter.normal_key), emitter.priority), kind,
            stream.vertices.size(), emitter.census_identical, upload_work.census);
    }

    void update(const std::uint64_t id, const particles::VertexStream& stream) {
        RenderingServer* rendering = RenderingServer::get_singleton();
        auto* const found = emitters_.lookup(id);
        if (rendering == nullptr || found == nullptr) return;
        Emitter& emitter = *found;
        if (measure_uploads) ++upload_work.streams;
        if (render_categories::enabled) emitter.category_submit_frame = current_frame();
        if (!emitter.prepared) {
            // Direct projectile/beam streams also use this backend, outside a registry batch.
            prepare(id, stream);
        }
        emitter.prepared = false;
        if (emitter.igroup != nullptr) {
            stage_instanced(id, emitter, stream);
            return;
        }
        // Only non-instanced prepare starts the conversion timer. Row packing is timed at flush.
        if (measure_uploads) upload_work.conversion_ms += emitter.preparation_ms;
        if (emitter.group != nullptr) {
            stage_merged(id, emitter, stream);
            return;
        }
        if (stream.vertices.empty()) {
            empty(id, false);
            return;
        }
        cancel_empty(id, emitter);
        if (!emitter.material.is_valid()) {
            const auto frame = current_frame();
            if (!emitter.retry.admits(frame)) {
                ++deferred_;
                return;
            }
            auto restored = [&] {
                [[maybe_unused]] const auto scope = asset_work_.restoring();
                return allocate(emitter.plan, id, &emitter, &stream);
            }();
            if (!restored) {
                ++incomplete_;
                restore_failed(id, emitter, frame);
                return;
            }
            restored->retry.succeeded();
            // The worker saw no surface and either pre-packed for a reuse hit or prepared full arrays.
            const bool fits = restored->shape.reusable_for(stream);
            const bool had_draw = emitter.had_draw;
            const bool prepacked = emitter.prepacked_reuse;
            restored->topology.clear();
            restored->topology_pure_quads = false;
            restored->topology_size = 0;
            if (!fits) {
                restored->shape = {};
                restored->prepared_shape = emitter.prepared_shape;
                if (prepacked) {
                    build_surface_arrays(stream, restored->prepared_shape, restored->arrays);
                } else {
                    restored->arrays = std::move(emitter.arrays);
                }
            }
            restored->bounds = emitter.bounds;
            restored->source_points = std::move(emitter.source_points);
            if (fits && prepacked) {
                const auto& layout0 = cached_surface_layouts_[0];
                const bool layout_matches = restored->vertex_stride == layout0.vertex_stride
                    && restored->attribute_stride == layout0.attribute_stride
                    && restored->colour_offset == layout0.colour_offset
                    && restored->uv_offset == layout0.uv_offset;
                if (layout_matches) {
                    PackedByteArray pre_vb = std::move(emitter.vertex_bytes[0]);
                    PackedByteArray pre_ab = std::move(emitter.attribute_bytes[0]);
                    emitter = std::move(*restored);
                    emitter.regions.reset();
                    emitter.submission.reset();
                    emitter.replace_surface = false;
                    emitter.changed_vertices = true;
                    emitter.changed_attributes = true;
                    emitter.changed_indices = true;
                    const auto slot = emitter.regions.pending();
                    emitter.vertex_bytes[slot] = std::move(pre_vb);
                    emitter.attribute_bytes[slot] = std::move(pre_ab);
                    pack_indices_only(emitter, stream);
                    activate(emitter);
                    if (had_draw) ++recreations_;
                } else {
                    emitter = std::move(*restored);
                    emitter.regions.reset();
                    emitter.submission.reset();
                    emitter.replace_surface = false;
                    emitter.changed_indices = true;
                    pack_regions(emitter, stream);
                    activate(emitter);
                    if (had_draw) ++recreations_;
                }
            } else {
                emitter = std::move(*restored);
                emitter.regions.reset();
                emitter.submission.reset(); // restored resource identity
                emitter.replace_surface = !fits;
                emitter.changed_indices = true;
                if (fits) pack_regions(emitter, stream);
                activate(emitter);
                if (had_draw) ++recreations_; // the first draw of a deferred emitter is its creation
            }
        }
        if (emitter.active_index == inactive_index) {
            assert(emitter.plan.blend == particles::Blend::opaque || emitter.fog_handle != 0);
            assert(emitter.shape.vertices == 0 && emitter.shape.indices == 0);
            const auto frame = current_frame();
            if (!emitter.retry.admits(frame)) {
                ++deferred_;
                return;
            }
            [[maybe_unused]] const auto scope = asset_work_.restoring();
            if (fog_.register_material && emitter.fog_handle == 0) {
                const auto registered = fog_.register_material(emitter.material, shaders_.at(emitter.shader_key).rid);
                if (!registered || registered.value() == 0) {
                    failure_ = registered ? "fog callback returned an empty consumer handle"
                        : core::format_diagnostic(registered.error());
                    ++incomplete_;
                    restore_failed(id, emitter, frame);
                    return;
                }
                emitter.fog_handle = registered.value();
            }
            // Dormant bump materials missed any intervening lighting updates.
            refresh_lighting(*rendering, emitter);
            emitter.retry.succeeded();
            assert(retained_identities_ != 0);
            --retained_identities_;
            emitter.submission.reset(); // restored dormant identity
            render_churn::record(churn_owner_, render_churn::Event::restored, 3);
            activate(emitter);
            ++recreations_;
        }
        const bool was_empty = emitter.quads == 0;
        emitter.quads = stream.quads + stream.triangles;
        const bool resumed = emitter.quad_state.commit_and_check_resume();
        if (emitter.quad_state.collapsed()) {
            // Still a live, nonempty stream for admission and retirement. Hide
            // any old surface without replacing its topology or packed bytes.
            if (was_empty) emitter.requested_visible = true;
            submit_visible(*rendering, emitter, false);
            return;
        }
        if (measure_uploads) {
            ++upload_work.uploads;
            if (batch_census.load(std::memory_order_relaxed)) record_census(emitter, stream);
        }
        UploadTimer timer(upload_work.submission_ms);
        if (!emitter.replace_surface) {
            const auto slot = emitter.regions.pending();
            if (emitter.changed_vertices)
                rendering->mesh_surface_update_vertex_region(emitter.mesh, 0, 0, emitter.vertex_bytes[slot]);
            if (emitter.changed_attributes)
                rendering->mesh_surface_update_attribute_region(emitter.mesh, 0, 0, emitter.attribute_bytes[slot]);
            if (emitter.changed_indices)
                rendering->mesh_surface_update_index_region(emitter.mesh, 0, 0, emitter.index_bytes[slot]);
            emitter.regions.commit(stream.vertices.size());
        } else {
            emitter.regions.reset();
            emitter.submission.reset(); // replacement surface
            if (!emitter.filled)
                fill_material(*rendering, emitter, shaders_.at(emitter.shader_key).rid, textures_.at(emitter.texture_key).rid,
                    emitter.normal_key.empty() ? RID{} : textures_.at(emitter.normal_key).rid);
            rendering->mesh_clear(emitter.mesh);
            rendering->mesh_add_surface_from_arrays(emitter.mesh, RenderingServer::PRIMITIVE_TRIANGLES, emitter.arrays,
                Array(), Dictionary(), RenderingServer::ARRAY_FLAG_USE_DYNAMIC_UPDATE);
            rendering->mesh_surface_set_material(emitter.mesh, 0, emitter.material);
            emitter.arrays.clear();
            emitter.shape = emitter.prepared_shape;
            const auto& layout = surface_layout_for(*rendering, emitter.shape.vertices);
            emitter.vertex_stride = layout.vertex_stride;
            emitter.attribute_stride = layout.attribute_stride;
            emitter.colour_offset = layout.colour_offset;
            emitter.uv_offset = layout.uv_offset;
            emitter.index_stride = layout.index_stride;
            if (measure_uploads) ++upload_work.replacements;
        }
        if (emitter.replace_surface || emitter.changed_indices) {
            emitter.topology = stream.indices;
            emitter.topology_pure_quads = stream.triangles == 0U && stream.quads != 0U
                && stream.indices.size() == stream.quads * 6U && stream.vertices.size() == stream.quads * 4U;
            emitter.topology_size = stream.indices.size();
        }
        // Bounds reflect live vertices only, never the retained surface's unused storage.
        submit_bounds(*rendering, emitter);
        if (render_categories::ablation.starts_with("particle-band-"))
            submit_visible(*rendering, emitter, emitter.requested_visible || was_empty);
        if (was_empty || resumed) {
            if (was_empty) emitter.requested_visible = true;
            submit_visible(*rendering, emitter, emitter.requested_visible);
        }
    }

    void destroy(const std::uint64_t id) {
        UploadTimer timer(upload_work.retirement_ms);
        const auto found = emitters_.find(id);
        if (found == emitters_.end()) return;
        if (measure_uploads) ++upload_work.retire_destroys;
        RenderingServer* rendering = RenderingServer::get_singleton();
        if (IGroup* const group = found->second.igroup) {
            leave_igroup(id, found->second);
            const bool last = --group->refs == 0;
            if (last) free_group_draw(rendering, group->instance, group->multimesh, group->material);
            release_emitter(found->second, rendering);
            emitters_.erase(found);
            if (last) erase_igroup(*group);
            return;
        }
        if (Group* const group = found->second.group) {
            leave_group(id, found->second);
            const bool last = --group->refs == 0;
            if (last) free_group_draw(rendering, group->instance, group->mesh, group->material);
            release_emitter(found->second, rendering);
            emitters_.erase(found);
            if (last) erase_group(*group);
            return;
        }
        cancel_empty(id, found->second);
        if (!found->second.material.is_valid()) {
            release_emitter(found->second, rendering);
            emitters_.erase(found);
            return;
        }
        if (found->second.active_index == inactive_index) {
            assert(retained_identities_ != 0);
            --retained_identities_;
        }
        deactivate(found->second);
        if (rendering != nullptr && park(found->second, *rendering)) {
            if (measure_uploads) ++upload_work.retire_destroys_reused;
            // The cache holds the draw; only the shared references are left to release.
            found->second.material = found->second.mesh = found->second.instance = RID{};
        }
        release_emitter(found->second, rendering);
        emitters_.erase(found);
    }

    void set_reuse(const bool enabled) {
        // Fog consumer ownership remains on the immediate-destruction path.
        reuse_enabled_ = enabled && !fog_.register_material;
        if (!reuse_enabled_) {
            RenderingServer* const rendering = RenderingServer::get_singleton();
            reuse_.drain([&](Emitter& emitter) { release_emitter(emitter, rendering); });
        }
    }

    void expire_reuse() {
        if (!latched_frame_.latched() && Engine::get_singleton() == nullptr) return;
        const auto frame = current_frame();
        if (frame == reuse_frame_) return;
        reuse_frame_ = frame;
        RenderingServer* const rendering = RenderingServer::get_singleton();
        retire_empty(frame, rendering);
        reuse_.expire(frame, [&](Emitter& emitter) { release_emitter(emitter, rendering); });
    }

    void sample_residency() const {
        if (!trace_residency_) return;
        if (!latched_frame_.latched() && Engine::get_singleton() == nullptr) return;
        const auto frame = current_frame();
        if (frame / 30 == census_frame_ / 30 || census_rows_.size() >= 32768) return;
        census_frame_ = frame;
        std::array<std::uint64_t, 11> row{frame, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        for (const auto* backend : census_backends_) {
            row[1] += backend->active_.size() + backend->retained_identities_ + backend->reuse_.size();
            row[3] += backend->emitters_.size();
            row[4] += backend->reuse_.size();
            row[5] += backend->suspensions_;
            row[6] += backend->recreations_;
            row[7] += backend->asset_work_.restores();
            row[8] += backend->textures_.size() + backend->shaders_.size();
            row[9] += backend->retained_identities_ * 3;
            row[10] += backend->live_rids();
            for (const auto* emitter : backend->active_)
                row[2] += emitter->requested_visible && emitter->quads != 0 ? 1U : 0U;
        }
        census_rows_.push_back(row);
    }

    void release_draw(const Emitter& emitter, RenderingServer* rendering) {
        if (emitter.fog_handle && fog_.unregister_material)
            fog_.unregister_material(emitter.fog_handle);
        if (rendering != nullptr) {
            if (emitter.instance.is_valid()) free_rid(*rendering, emitter.instance);
            if (emitter.mesh.is_valid()) free_rid(*rendering, emitter.mesh);
            if (emitter.material.is_valid()) free_rid(*rendering, emitter.material);
        }
    }

    void release_emitter(const Emitter& emitter, RenderingServer* rendering) {
        release_draw(emitter, rendering);
        if (rendering != nullptr) {
            // The group's CPU keys outlive its draw. Instanced programs are always nonempty.
            if (emitter.igroup != nullptr && emitter.shader_key.empty()) {
                release_shader(*rendering, emitter.igroup->keys.shader);
                release_texture(*rendering, emitter.igroup->keys.texture);
                return;
            }
            release_shader(*rendering, emitter.shader_key);
            if (emitter.owns_textures) {
                release_texture(*rendering, emitter.texture_key);
                if (!emitter.normal_key.empty()) release_texture(*rendering, emitter.normal_key);
            }
        }
    }

    void set_lighting(const GodotParticleBackend::BumpLighting& lighting) {
        if (lighting == lighting_) return;
        lighting_ = lighting;
        ++lighting_version_;
        RenderingServer* rendering = RenderingServer::get_singleton();
        if (rendering == nullptr) return;
        for (auto* const emitter : active_) refresh_lighting(*rendering, *emitter);
    }

    [[nodiscard]] std::size_t live_rids() const noexcept {
        return detail::ParticleResidencyPolicy::live_rids(active_.size(), reuse_.size(), retained_identities_,
            textures_.size() + shaders_.size()) + groups_.size() * 3;
    }
    [[nodiscard]] std::size_t live_emitters() const noexcept { return active_.size(); }
    [[nodiscard]] std::vector<GodotParticleBackend::FogEmitterEvidence> fog_emitter_evidence() const {
        std::vector<GodotParticleBackend::FogEmitterEvidence> result;
        for (const auto& [resource, emitter] : emitters_) {
            // An emitter that has not drawn yet is listed: map mode learns an effect's emitter ids at its spawn.
            const bool undrawn = !emitter.had_draw && emitter.group == nullptr && emitter.igroup == nullptr;
            if (!emitter.material.is_valid() && !undrawn) continue;
            std::uint8_t minimum = fog_.attenuation_at_source_xy ? 0 : 255;
            std::uint8_t maximum = minimum;
            if (fog_.attenuation_at_source_xy && !emitter.source_points.empty()) {
                minimum = 255;
                maximum = 0;
                for (const auto [x, y] : emitter.source_points) {
                    const std::uint8_t byte = fog_.attenuation_at_source_xy(x, y);
                    minimum = std::min(minimum, byte);
                    maximum = std::max(maximum, byte);
                }
            }
            result.push_back({resource, emitter.fog_handle, emitter.emitter_index, emitter.quads,
                minimum, maximum});
        }
        return result;
    }
    [[nodiscard]] const std::string& failure() const noexcept { return failure_; }
    [[nodiscard]] bool failure_resource() const noexcept { return failure_resource_; }

private:
    std::optional<RID> acquire_texture(RenderingServer& rendering, const std::string& key,
                                       const assets::Texture& source) {
        asset_work_.acquired();
        if (auto found = textures_.find(key); found != textures_.end()) {
            ++found->second.references;
            detail::gpu_memory_ledger().reuse(found->second.item);
            return found->second.rid;
        }
        const std::optional<Image::Format> format = image_format(source.format);
        if (!format) {
            failure_ = "unsupported pixel format";
            return std::nullopt;
        }
        const detail::ParticleTexturePreparation prepared = detail::prepare_particle_texture(source);
        if (!prepared) {
            failure_ = prepared.failure;
            return std::nullopt;
        }
        if (!prepared.note.empty()) {
            UtilityFunctions::print(String::utf8(("LoadNote: particle texture " + key + ": " + prepared.note).c_str()));
        }
        PackedByteArray bytes;
        bytes.resize(static_cast<int64_t>(prepared.bytes.size()));
        if (!prepared.bytes.empty()) std::memcpy(bytes.ptrw(), prepared.bytes.data(), prepared.bytes.size());
        const Ref<Image> image = Image::create_from_data(static_cast<int32_t>(source.width),
            static_cast<int32_t>(source.height), source.mips.size() > 1, *format, bytes);
        if (image.is_null() || image->is_empty()) {
            failure_resource_ = true;
            failure_ = "Godot rejected prepared image data";
            return std::nullopt;
        }
        const RID rid = rendering.texture_2d_create(image);
        if (!rid.is_valid()) {
            failure_resource_ = true;
            failure_ = "Godot rejected prepared texture RID";
            return std::nullopt;
        }
        const auto item=detail::texture_item(source);
        textures_.emplace(key, Shared{rid, 1, item});
        detail::gpu_memory_ledger().add(item);
        detail::TextureCensusRegistry::instance().add(nullptr, detail::TextureOwnerKind::particle, key, item, &source.source);
        detail::texture_budget().add(item.bytes);
        return rid;
    }

    void release_texture(RenderingServer& rendering, const std::string& key) {
        const auto found = textures_.find(key);
        if (found == textures_.end() || --found->second.references != 0) return;
        const RID freed = found->second.rid;
        reuse_.for_each([&](Emitter& pooled) {
            bind_textures(rendering, pooled, pooled.bound_texture == freed ? RID{} : pooled.bound_texture,
                pooled.bound_normal == freed ? RID{} : pooled.bound_normal);
        });
        free_rid(rendering, freed);
        detail::gpu_memory_ledger().remove(found->second.item);
        detail::TextureCensusRegistry::instance().remove(nullptr, detail::TextureOwnerKind::particle, key, found->second.item);
        Engine* const engine=Engine::get_singleton();
        detail::texture_budget().remove(found->second.item.bytes,
            engine?static_cast<std::uint64_t>(engine->get_frames_drawn()):0U);
        textures_.erase(found);
    }

    std::optional<RID> acquire_shader(RenderingServer& rendering, const std::string& program) {
        asset_work_.acquired();
        if (auto found = shaders_.find(program); found != shaders_.end()) {
            ++found->second.references;
            return found->second.rid;
        }
        // The same compiler observation as the renderer's modern route: a probe
        // uniform must survive compilation, so a valid RID alone is not success.
        std::string probed = program;
        const std::size_t declaration_end = probed.find(';');
        probed.insert(declaration_end + 1, "\nuniform float eawr_compile_probe;\n");
        const RID shader = rendering.shader_create();
        rendering.shader_set_code(shader, String::utf8(probed.data(), static_cast<int64_t>(probed.size())));
        const TypedArray<Dictionary> parameters = shader_parameter_list(rendering, shader);
        const StringName marker("eawr_compile_probe");
        bool compiled = false;
        for (int64_t index = 0; index < parameters.size(); ++index) {
            const Dictionary parameter = parameters[index];
            if (static_cast<StringName>(parameter.get("name", StringName())) == marker) compiled = true;
        }
        if (!compiled) {
            forget_shader_parameter_list(shader);
            free_rid(rendering, shader);
            return std::nullopt;
        }
        shaders_.emplace(program, Shared{shader, 1});
        return shader;
    }

    void release_shader(RenderingServer& rendering, const std::string& program) {
        const auto found = shaders_.find(program);
        if (found == shaders_.end() || --found->second.references != 0) return;
        forget_shader_parameter_list(found->second.rid);
        free_rid(rendering, found->second.rid);
        shaders_.erase(found);
    }

    void fill_material(RenderingServer& rendering, Emitter& emitter, const RID& shader, const RID& texture,
                       const RID& normal) {
        ++material_fills_;
        if (measure_uploads) ++upload_work.draws_filled;
        rendering.material_set_shader(emitter.material, shader);
        // Emitters are ordered inside the public pass range; the spacing of
        // eight between pass priorities keeps them from crossing a boundary.
        rendering.material_set_render_priority(emitter.material, emitter.priority);
        bind_textures(rendering, emitter, texture, normal);
        if (emitter.bump) {
            if (normal.is_valid()) rendering.material_set_param(emitter.material, StringName("eawr_particle_has_normal"), true);
            refresh_lighting(rendering, emitter);
        }
        emitter.filled = true;
    }

    // Sends only what the material does not already hold.
    static void bind_textures(RenderingServer& rendering, Emitter& emitter, const RID& texture, const RID& normal) {
        if (emitter.bound_texture != texture) {
            rendering.material_set_param(emitter.material, StringName("eawr_particle_texture"),
                texture.is_valid() ? Variant(texture) : Variant{});
            emitter.bound_texture = texture;
        }
        if (emitter.bound_normal != normal) {
            rendering.material_set_param(emitter.material, StringName("eawr_particle_normal"),
                normal.is_valid() ? Variant(normal) : Variant{});
            emitter.bound_normal = normal;
        }
    }

    void refresh_lighting(RenderingServer& rendering, Emitter& emitter) const {
        if (!emitter.bump || emitter.lighting_version == lighting_version_) return;
        apply_lighting(rendering, emitter.material);
        emitter.lighting_version = lighting_version_;
    }

    void apply_lighting(RenderingServer& rendering, const RID& material) const {
        const auto vector = [](const std::array<float, 3>& value) { return Vector3(value[0], value[1], value[2]); };
        const auto matrix = [](const std::array<float, 16>& m) {
            return Projection(Vector4(m[0], m[1], m[2], m[3]), Vector4(m[4], m[5], m[6], m[7]),
                Vector4(m[8], m[9], m[10], m[11]), Vector4(m[12], m[13], m[14], m[15]));
        };
        rendering.material_set_param(material, StringName("eawr_particle_light"), vector(lighting_.toward_light));
        rendering.material_set_param(material, StringName("eawr_particle_light_diffuse"), vector(lighting_.diffuse));
        rendering.material_set_param(material, StringName("eawr_particle_light_specular"), vector(lighting_.specular));
        rendering.material_set_param(material, StringName("eawr_particle_fill_r"), matrix(lighting_.fill[0]));
        rendering.material_set_param(material, StringName("eawr_particle_fill_g"), matrix(lighting_.fill[1]));
        rendering.material_set_param(material, StringName("eawr_particle_fill_b"), matrix(lighting_.fill[2]));
    }

    GodotParticleBackend::BumpLighting lighting_{GodotParticleBackend::default_bump_lighting()};
    std::uint64_t lighting_version_{1};  // of lighting_; an emitter's material starts at 0
    detail::ParticleBatchCensus census_;
    // Uploads that failed to restore a resource: the registry resubmits after the count moves.
    std::uint64_t incomplete_{};
    // Uploads held back by a retry backoff: the registry resubmits that instance alone.
    std::uint64_t deferred_{};
    TextureResolver resolver_;
    GodotParticleBackend::FogCallbacks fog_;
    RID scenario_;
    detail::ParticleEmitterStore<Emitter> emitters_;
    RID category_viewport_;
    render_categories::Source category_source_{this, [](const void* owner, render_categories::Sample& sample) {
        const auto& self = *static_cast<const Impl*>(owner);
        for (const auto& [id, emitter] : self.emitters_) {
            static_cast<void>(id);
            if (render_categories::ablation != "off") sample.band_hidden_instances += emitter.band_hidden ? 1U : 0U;
            if (emitter.instance.is_valid() && emitter.diagnostic_fighter) ++sample.fighter_particle_emitters;
            if (emitter.instance.is_valid()) sample.record(render_categories::Role::particle,
                emitter.category_submit_frame == sample.frame, false, emitter.shape.vertices != 0 ? 1U : 0U,
                emitter.shape.indices / 3, emitter.shape.vertices != 0 ? 1U : 0U);
        }
    }, [](const void* owner) { return static_cast<std::uint64_t>(static_cast<const Impl*>(owner)->category_viewport_.get_id()); }};
    std::vector<Emitter*> active_;
    // Stable map-node pointers. destroy() cancels an entry before erasing its node.
    std::vector<std::pair<std::uint64_t, Emitter*>> pending_empty_;
    detail::ParticleReuseCache<Emitter> reuse_;
    std::uint64_t reuse_frame_{};
    // Lane latches (L1.2): set by main before a frame's particle work, read by whichever thread runs it.
    detail::ParticleLatch<std::uint64_t> latched_frame_;
    detail::ParticleLatch<particles::CullingFrame> latched_culling_;
    bool reuse_enabled_{};
    std::vector<std::uint64_t> warm_ids_;
    struct WarmCacheRefs final {
        std::string texture, normal, shader;
        bool owns_textures{};
    };
    std::vector<WarmCacheRefs> pinned_resources_;
    detail::ParticleWarmBudget warm_budget_;
    detail::ParticleWarmDemand warm_demand_;
    std::map<std::string, std::optional<std::uint64_t>> warm_texture_charges_;
    EmitterPrewarmWork warm_emitter_work_;
    detail::ParticleProgramWarmBudget warm_program_budget_;
    ProgramPrewarmWork warm_program_work_;
    std::unordered_map<std::string, Shared> textures_;
    detail::ParticleTextureHolds optional_textures_{detail::texture_budget(), [this](const std::string& name) {
        if (auto* rendering = RenderingServer::get_singleton()) release_texture(*rendering, name);
    }};
    bool spawn_fighter_{};
    // The last refusal was a resource the engine would not give (not the emitter's data); test hook
    // makes every create refuse that way.
    bool failure_resource_{};
    bool reject_resource_for_test_{};
    std::string spawn_effect_;
    std::uint64_t spawn_tick_{};
    detail::ParticleSpawnJournal spawn_journal_;
    std::unordered_map<std::string, Shared> shaders_;
    std::uint64_t next_id_{1};
    std::uint64_t suspensions_{}, recreations_{}, draw_creations_{}, material_fills_{};
    std::size_t retained_identities_{};
    detail::ParticleAssetWork asset_work_;
    bool trace_residency_{};
    // Opt-in, bounded and flushed only at teardown: no measured-frame I/O.
    static inline std::vector<Impl*> census_backends_;
    static inline std::vector<std::array<std::uint64_t, 11>> census_rows_;
    static inline std::uint64_t census_frame_{};
    std::string failure_;
};

GodotParticleBackend::GodotParticleBackend(Node3D& host, TextureResolver resolver, FogCallbacks fog,
                                         const std::size_t warm_policy_limit, const std::uint64_t warm_texture_limit)
    : impl_(std::make_unique<Impl>(host, std::move(resolver), std::move(fog), warm_policy_limit, warm_texture_limit)) {}

GodotParticleBackend::~GodotParticleBackend() = default;

void GodotParticleBackend::set_batch_census(const bool enabled) noexcept {
    batch_census.store(enabled, std::memory_order_relaxed);
}

void GodotParticleBackend::begin_frame_measurement(const bool enabled) {
    measure_uploads = enabled;
    measure_preparations.store(enabled, std::memory_order_relaxed);
    upload_work = {};
}

GodotParticleBackend::FrameWork GodotParticleBackend::frame_work() { return upload_work; }

std::uint64_t GodotParticleBackend::create_emitter(const particles::EmitterRenderPlan& plan) {
    return impl_->create(plan);
}
std::uint64_t GodotParticleBackend::create_row_emitter(const particles::EmitterRenderPlan& plan) {
    return impl_->create_row(plan);
}
// Read by registry workers: the map topology is immutable during a worker batch (as for prepare_emitter).
bool GodotParticleBackend::instanced(const std::uint64_t resource) const noexcept {
    const auto* const found = impl_->emitters_.lookup(resource);
    return found != nullptr && found->igroup != nullptr;
}
void GodotParticleBackend::set_churn_owner(const render_churn::Owner owner) noexcept {
    impl_->churn_owner_ = owner;
}

void GodotParticleBackend::set_spawn_context(const std::string_view effect, const std::uint64_t tick, const bool diagnostic_fighter) noexcept {
    impl_->spawn_fighter_ = render_categories::fighter_experiment() && diagnostic_fighter;
    if (!impl_->spawn_journal_.enabled()) return;
    impl_->spawn_effect_ = effect;
    impl_->spawn_tick_ = tick;
}
bool GodotParticleBackend::prewarm_emitter(const particles::EmitterRenderPlan& plan){return impl_->prewarm(plan);}
bool GodotParticleBackend::prewarm_resources(const particles::EmitterRenderPlan& plan) { return impl_->prewarm(plan, true); }
void GodotParticleBackend::retain_prewarm_cache_only() { impl_->retain_warm_cache_only(); }
void GodotParticleBackend::inventory_prewarm_emitter(const particles::EmitterRenderPlan& plan) {
    impl_->inventory_prewarm(plan);
}
GodotParticleBackend::EmitterPrewarmWork GodotParticleBackend::emitter_prewarm_work() const noexcept {
    auto work = impl_->warm_emitter_work_;
    work.demand_references = impl_->warm_demand_.references();
    work.demand_policies = impl_->warm_demand_.policies();
    work.demand_textures = impl_->warm_demand_.textures();
    work.unresolved_policies = impl_->warm_demand_.unresolved();
    work.demand_texture_bytes = impl_->warm_demand_.texture_bytes();
    work.demand_complete = impl_->warm_demand_.complete();
    work.policy_limit = impl_->warm_budget_.policy_limit();
    work.texture_limit = impl_->warm_budget_.texture_limit();
    work.retained_holders = impl_->warm_ids_.size();
    work.cache_only_policies = impl_->pinned_resources_.size();
    return work;
}
bool GodotParticleBackend::prewarm_program(const particles::EmitterRenderPlan& plan) { return impl_->prewarm_program(plan); }
void GodotParticleBackend::release_prewarm(){impl_->release_warm();}
std::size_t GodotParticleBackend::prewarm_program_limit() noexcept { return detail::ParticleProgramWarmBudget::max_programs; }
bool GodotParticleBackend::begin_prewarm_reference() {
    ++impl_->warm_program_work_.references;
    if (!impl_->warm_program_budget_.full()) return true;
    ++impl_->warm_program_work_.skipped_references;
    return false;
}
void GodotParticleBackend::record_prewarm_lookup(const double milliseconds, const bool decoded) {
    impl_->warm_program_work_.lookup_ms += milliseconds;
    if (decoded) ++impl_->warm_program_work_.decoded_systems;
}
void GodotParticleBackend::finish_program_prewarm(const double milliseconds) {
    impl_->warm_program_work_.prepare_ms = milliseconds;
    impl_->warm_program_work_.prepared_shaders = impl_->shaders_.size();
}
GodotParticleBackend::ProgramPrewarmWork GodotParticleBackend::program_prewarm_work() const noexcept {
    auto work = impl_->warm_program_work_;
    work.live_shaders = impl_->shaders_.size();
    return work;
}
std::size_t GodotParticleBackend::prewarmed_emitters() const noexcept {return impl_->warm_budget_.emitters();}
std::uint64_t GodotParticleBackend::prewarmed_texture_bytes() const noexcept {return impl_->warm_budget_.texture_bytes();}
void GodotParticleBackend::prepare_emitter(const std::uint64_t resource, const particles::VertexStream& stream) {
    impl_->prepare(resource, stream);
}
void GodotParticleBackend::update_emitter(const std::uint64_t resource, const particles::VertexStream& stream) {
    impl_->update(resource, stream);
}
void GodotParticleBackend::empty_emitter(const std::uint64_t resource, const bool terminal) { impl_->empty(resource, terminal); }
void GodotParticleBackend::destroy_emitter(const std::uint64_t resource) { impl_->destroy(resource); }
void GodotParticleBackend::set_emitter_reuse(const bool enabled) { impl_->set_reuse(enabled); }
GodotParticleBackend::ReuseWork GodotParticleBackend::reuse_work() const noexcept {
    const auto& cache = impl_->reuse_;
    return {cache.size(), cache.bytes(), cache.peak_emitters(), cache.peak_bytes(),
        cache.hits(), cache.misses(), cache.refusals(), impl_->live_rids()};
}
void GodotParticleBackend::write_reuse(std::ostream& output) const {
    const auto reuse = reuse_work();
    output << "{\"retained_emitters\": " << reuse.retained_emitters
           << ", \"retained_bytes\": " << reuse.retained_bytes << ", \"peak_emitters\": " << reuse.peak_emitters
           << ", \"peak_bytes\": " << reuse.peak_bytes << ", \"hits\": " << reuse.hits
           << ", \"misses\": " << reuse.misses << ", \"refusals\": " << reuse.refusals
           << ", \"live_rids\": " << reuse.live_rids << '}';
}
std::string GodotParticleBackend::failure_cause() const { return impl_->failure(); }
bool GodotParticleBackend::failure_is_resource() const { return impl_->failure_resource(); }
void GodotParticleBackend::set_reject_resource_for_test(const bool reject) noexcept { impl_->reject_resource_for_test_ = reject; }
particles::CullingFrame GodotParticleBackend::culling_frame() const {
    impl_->expire_reuse();
    impl_->sample_residency();
    // Without the latch a lane thread would read its own empty thread_local camera map and fail open.
    return impl_->latched_culling_.read([this] { return particle_culling::frame(impl_->scenario_); });
}
particles::CullingFrame GodotParticleBackend::current_culling() const {
    return particle_culling::frame(impl_->scenario_);
}
std::uint64_t GodotParticleBackend::current_process_frame() {
    const auto* engine = Engine::get_singleton();
    return engine != nullptr ? static_cast<std::uint64_t>(engine->get_process_frames()) : 0;
}
void GodotParticleBackend::latch_culling(std::optional<particles::CullingFrame> frame) noexcept {
    impl_->latched_culling_.set(std::move(frame));
}
void GodotParticleBackend::latch_frame_number(const std::optional<std::uint64_t> frame) noexcept {
    impl_->latched_frame_.set(frame);
}
bool GodotParticleBackend::uses_fog_callbacks() const noexcept {
    return static_cast<bool>(impl_->fog_.register_material) || static_cast<bool>(impl_->fog_.unregister_material)
        || static_cast<bool>(impl_->fog_.attenuation_at_source_xy);
}
void GodotParticleBackend::add_frame_work(const FrameWork& work) { upload_work.merge(work, measure_uploads); }
void GodotParticleBackend::set_emitter_visible(const std::uint64_t resource, const bool visible) {
    auto* const found = impl_->emitters_.lookup(resource);
    if (found == nullptr) return;
    auto& emitter = *found;
    if (emitter.igroup != nullptr) {
        if (!visible) {
            impl_->leave_igroup(resource, emitter);
        } else {
            impl_->join_igroup(resource, emitter);
        }
        return;
    }
    if (emitter.group != nullptr) {
        if (!visible) {
            impl_->leave_group(resource, emitter);
        } else if (emitter.merged.can_rejoin()) {
            emitter.group->live.emplace(resource, &emitter);
            if (emitter.merged.rejoin()) emitter.group->dirty = true;
        }
        return;
    }
    if (emitter.instance.is_valid()) {
        emitter.requested_visible = visible && emitter.quads != 0;
        impl_->submit_visible(*RenderingServer::get_singleton(), emitter, emitter.requested_visible);
    }
}
void GodotParticleBackend::record_group_work(const bool visible, const bool prepared, const bool stepped) {
    if (!measure_uploads) return;
    ++upload_work.groups;
    upload_work.visible_groups += visible ? 1U : 0U;
    upload_work.prepared_groups += prepared ? 1U : 0U;
    upload_work.stepped_groups += stepped ? 1U : 0U;
}
std::uint64_t GodotParticleBackend::incomplete_updates() const noexcept { return impl_->incomplete_; }
std::uint64_t GodotParticleBackend::deferred_updates() const noexcept { return impl_->deferred_; }
// update() of one emitter writes that emitter and main-thread state only. A merged emitter's
// update stages its stream into its group (group.live, group.dirty), which no worker reads: the
// packing writes the emitter's own buffers and reads only the group's strides, and the group's
// buffers are written by flush_merged after every batch has joined. So the commit may overlap
// the packing of other emitters, merged or not.
bool GodotParticleBackend::overlapped_commit_safe() const noexcept { return true; }
void GodotParticleBackend::observe_camera(const particles::CameraFrame& camera) { impl_->frame_camera_ = camera; }

namespace {
std::atomic<bool> merge_additive_default_value{true};
}
void GodotParticleBackend::set_merge_additive_default(const bool enabled) noexcept {
    merge_additive_default_value.store(enabled, std::memory_order_relaxed);
}
bool GodotParticleBackend::merge_additive_default() noexcept {
    return merge_additive_default_value.load(std::memory_order_relaxed);
}
void GodotParticleBackend::set_merge_additive(const bool enabled) {
    if (enabled == impl_->merge_additive_) return;
    impl_->merge_additive_ = enabled;
    if (enabled) Impl::merge_backends_.push_back(impl_.get());
    else std::erase(Impl::merge_backends_, impl_.get());
}
void GodotParticleBackend::flush_merged() {
    if (!Impl::merge_backends_.empty()) {
        UploadTimer timer(upload_work.merge_flush_ms);
        for (Impl* const backend : Impl::merge_backends_) backend->flush_groups();
    }
    if (!Impl::instanced_backends_.empty()) {
        UploadTimer timer(upload_work.instanced_flush_ms);
        for (Impl* const backend : Impl::instanced_backends_) backend->flush_instanced();
    }
}

namespace {
std::atomic<bool> instanced_default_value{true};
}
void GodotParticleBackend::set_instanced_default(const bool enabled) noexcept {
    instanced_default_value.store(enabled, std::memory_order_relaxed);
}
bool GodotParticleBackend::instanced_default() noexcept {
    return instanced_default_value.load(std::memory_order_relaxed);
}
void GodotParticleBackend::set_instanced(const bool enabled) {
    if (enabled == impl_->instanced_) return;
    impl_->instanced_ = enabled;
    if (enabled) Impl::instanced_backends_.push_back(impl_.get());
    else std::erase(Impl::instanced_backends_, impl_.get());
}
void GodotParticleBackend::set_executor(const particles::StepExecutor* const executor) noexcept {
    impl_->executor_ = executor;
}
GodotParticleBackend::BumpLighting GodotParticleBackend::default_bump_lighting() noexcept {
    // The renderer's hemisphere fallback split for a per-pixel sun, as the
    // legacy bump adapters receive it without a scene environment.
    const auto& raw = lighting::hemisphere_light_direction;
    const float length = std::sqrt(raw[0] * raw[0] + raw[1] * raw[1] + raw[2] * raw[2]);
    const lighting::IrradianceMatrices fill = lighting::hemisphere_fill_matrices();
    return {.toward_light = {raw[0] / length, raw[1] / length, raw[2] / length},
        .diffuse = lighting::hemisphere_directional,
        .specular = lighting::hemisphere_directional,
        .fill = fill.rgb};
}
void GodotParticleBackend::set_lighting(const BumpLighting& lighting) { impl_->set_lighting(lighting); }
std::size_t GodotParticleBackend::live_rids() const noexcept { return impl_->live_rids(); }
std::size_t GodotParticleBackend::live_emitters() const noexcept { return impl_->live_emitters(); }
std::uint64_t GodotParticleBackend::suspensions() const noexcept { return impl_->suspensions_; }
std::uint64_t GodotParticleBackend::recreations() const noexcept { return impl_->recreations_; }
std::uint64_t GodotParticleBackend::draw_creations() const noexcept { return impl_->draw_creations_; }
std::uint64_t GodotParticleBackend::material_fills() const noexcept { return impl_->material_fills_; }
std::uint64_t GodotParticleBackend::restore_asset_acquisitions() const noexcept { return impl_->asset_work_.restores(); }
std::uint64_t GodotParticleBackend::asset_acquisitions() const noexcept { return impl_->asset_work_.total(); }
std::vector<GodotParticleBackend::FogEmitterEvidence> GodotParticleBackend::fog_emitter_evidence() const {
    return impl_->fog_emitter_evidence();
}

RenderPass GodotParticleBackend::pass_for(const particles::DrawPhase phase) noexcept {
    switch (phase) {
    case particles::DrawPhase::opaque: return RenderPass::opaque;
    case particles::DrawPhase::transparent: return RenderPass::transparent;
    // Heat samples the finished scene, so it is post work that consumes the
    // preceding passes through the screen texture, as the renderer's post
    // pass does.
    case particles::DrawPhase::heat: return RenderPass::post;
    }
    return RenderPass::transparent;
}

MaterialDescription GodotParticleBackend::material_for(const particles::EmitterRenderPlan& plan,
    const bool fog) {
    // As the surfaces do: a depth buffer that cannot hold the bands keeps the real depth, of the object and of its effect.
    if (plan.depth_scale != 1.0F) {
        auto* const rendering = RenderingServer::get_singleton();
        if (rendering == nullptr || !holds_floating_depth(*rendering)) {
            particles::EmitterRenderPlan real = plan;
            real.depth_scale = 1.0F;
            return material_for(real, fog);
        }
    }
    MaterialDescription material{
        .schema_version = MaterialDescription::current_schema_version,
        .route = MaterialRoute::modern_spatial,
        .pass = pass_for(plan.phase),
        .program = particle_program_source(plan, fog, heat_distortion_amount),
        .technique = {},
        .pass_name = {},
        .bindings = {{"eawr_particle_texture", plan.texture}},
    };
    if (plan.blend == particles::Blend::bump_alpha && !plan.normal_texture.empty()) {
        material.bindings.push_back({"eawr_particle_normal", plan.normal_texture});
    }
    return material;
}

std::string_view GodotParticleBackend::adapter_name(const particles::RenderFamily family) noexcept {
    switch (family) {
    case particles::RenderFamily::billboard: return "eawr-particle-billboard-v1";
    case particles::RenderFamily::xy_aligned: return "eawr-particle-xy-aligned-v1";
    case particles::RenderFamily::heat_saturation: return "eawr-particle-heat-v1";
    case particles::RenderFamily::kites: return "eawr-particle-kite-v1";
    case particles::RenderFamily::unsupported: return "";
    }
    return "";
}

std::string_view GodotParticleBackend::material_adapter_name(const particles::Blend blend) noexcept {
    switch (blend) {
    case particles::Blend::opaque: return "eawr-particle-opaque-v1";
    case particles::Blend::additive: return "eawr-particle-additive-v1";
    case particles::Blend::alpha: return "eawr-particle-alpha-v1";
    case particles::Blend::modulate: return "eawr-particle-modulate-v1";
    case particles::Blend::heat_distortion: return "eawr-particle-heat-distortion-v1";
    case particles::Blend::bump_alpha: return "eawr-particle-bump-alpha-v1";
    }
    return "";
}

} // namespace eawr::presentation::godot_backend
