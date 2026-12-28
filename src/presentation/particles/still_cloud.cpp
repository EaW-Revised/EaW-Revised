#include "eawr/presentation/particles/still_cloud.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <utility>

namespace eawr::presentation::particles {
namespace {

// Bounds on one cloud: a sky point is a few hundred sprites frozen within seconds. The mesh index is 16 bits wide.
constexpr std::size_t max_particles = 4096;
constexpr float max_freeze_seconds = 60.0F;
constexpr float step_seconds = 1.0F / 30.0F;

// Why the emitter is not a still cloud; empty when it is one.
std::string moving_cause(const EmitterDefinition& emitter, const EmitterRenderPlan& plan) {
    if (!emitter.cpu_ready) return emitter.unsupported_reason;
    if (!plan.drawable) return plan.cause;
    if (!(emitter.freeze_time > 0.0F)) return "the emitter never freezes";
    if (emitter.freeze_time > max_freeze_seconds) return "the emitter freezes too late";
    if (emitter.parent_emitter != EmitterDefinition::no_parent) return "the emitter depends on another one";
    if (plan.blend != Blend::additive || plan.family != RenderFamily::billboard || plan.triangles || plan.kite_geometry
        || plan.world_plane) return "not an additive camera-facing sprite";
    return {};
}

// The view axes of an eye at the origin that looks at `position`.
CameraFrame facing(const Vec3& position) {
    CameraFrame camera;
    const float length = std::sqrt(position.x * position.x + position.y * position.y + position.z * position.z);
    if (!(length > 0.0F)) return camera;
    const Vec3 ahead{position.x / length, position.y / length, position.z / length};
    // Any upright axis will do: the sprite's own rotation is random. Straight up or down, +Y replaces +Z.
    const Vec3 hint = std::abs(ahead.z) > 0.999F ? Vec3{0.0F, 1.0F, 0.0F} : Vec3{0.0F, 0.0F, 1.0F};
    const Vec3 right{ahead.y * hint.z - ahead.z * hint.y, ahead.z * hint.x - ahead.x * hint.z, ahead.x * hint.y - ahead.y * hint.x};
    const float side = std::sqrt(right.x * right.x + right.y * right.y + right.z * right.z);
    camera.right = {right.x / side, right.y / side, right.z / side};
    camera.up = {camera.right.y * ahead.z - camera.right.z * ahead.y, camera.right.z * ahead.x - camera.right.x * ahead.z,
        camera.right.x * ahead.y - camera.right.y * ahead.x};
    return camera;
}

StillCloud cloud_of(const EmitterRenderPlan& plan, const std::string& name, const std::span<const Particle> particles) {
    VertexStream stream;
    for (const Particle& particle : particles)
        if (particle.emitter_index == plan.emitter_index) build_stream(plan, {&particle, 1}, facing(particle.position), stream);
    StillCloud cloud;
    cloud.emitter = name;
    cloud.texture = plan.texture;
    cloud.particles = stream.quads;
    assets::Mesh mesh;
    mesh.name = name;
    mesh.bounds_min = {stream.bounds_min.x, stream.bounds_min.y, stream.bounds_min.z};
    mesh.bounds_max = {stream.bounds_max.x, stream.bounds_max.y, stream.bounds_max.z};
    assets::Submesh& submesh = mesh.submeshes.emplace_back();
    submesh.vertices.reserve(stream.vertices.size());
    for (const ParticleVertex& source : stream.vertices) {
        assets::Vertex vertex;
        vertex.position = {source.position.x, source.position.y, source.position.z};
        // Unread by the unlit sky route, but every uploaded vertex carries a frame.
        vertex.normal = {0.0F, 0.0F, 1.0F};
        vertex.tangent = {1.0F, 0.0F, 0.0F};
        vertex.binormal = {0.0F, 1.0F, 0.0F};
        vertex.texcoord[0] = {source.u, source.v};
        vertex.color = {source.color.x, source.color.y, source.color.z, source.color.w};
        submesh.vertices.push_back(vertex);
    }
    submesh.indices.reserve(stream.indices.size());
    for (const std::uint32_t index : stream.indices) submesh.indices.push_back(static_cast<std::uint16_t>(index));
    cloud.geometry.meshes.push_back(std::move(mesh));
    return cloud;
}

} // namespace

StillClouds still_clouds(const SystemDefinition& system, const std::uint32_t seed, const EmitterFrame& frame) {
    StillClouds result;
    const std::vector<EmitterRenderPlan> plans = plan_system(system);
    std::vector<const EmitterRenderPlan*> still;
    float freeze = 0.0F;
    for (const EmitterRenderPlan& plan : plans) {
        const EmitterDefinition& emitter = system.emitters[plan.emitter_index];
        if (std::string cause = moving_cause(emitter, plan); !cause.empty()) {
            result.left_out.push_back(emitter.name + ": " + cause);
            continue;
        }
        still.push_back(&plan);
        freeze = std::max(freeze, emitter.start_delay + emitter.freeze_time);
    }
    if (still.empty()) return result;
    CpuSystem cpu(system, seed, max_particles);
    cpu.set_origin(frame.origin);
    cpu.set_basis(frame.basis);
    // One step past the freeze: the update that would cross the time latches the emitter.
    const auto steps = static_cast<std::size_t>(std::ceil(std::min(freeze, 2.0F * max_freeze_seconds) / step_seconds)) + 2U;
    for (std::size_t step = 0; step < steps; ++step) static_cast<void>(cpu.advance(step == 0 ? 0.0F : step_seconds));
    for (const EmitterRenderPlan* plan : still) {
        StillCloud cloud = cloud_of(*plan, system.emitters[plan->emitter_index].name, cpu.particles());
        if (cloud.particles == 0) result.left_out.push_back(cloud.emitter + ": no particle lives when the emitter freezes");
        else result.clouds.push_back(std::move(cloud));
    }
    return result;
}

} // namespace eawr::presentation::particles
