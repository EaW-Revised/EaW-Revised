#include "render_test_support.hpp"

#include "eawr/presentation/particles/still_cloud.hpp"

namespace particle_render_contracts {

namespace {

// Forty additive sprites a second on the shell of a sphere, pre-simulated for one second and frozen after one.
particles::EmitterDefinition star_emitter() {
    particles::EmitterDefinition emitter = spray_emitter();
    emitter.name = "stars";
    emitter.blend_mode = 1;
    emitter.particles_per_interval = 40.0F;
    emitter.spawn_interval = 1.0F;
    emitter.start_delay = emitter.stop_time = 0.0F;
    emitter.bursting = false;
    emitter.skip_time = emitter.freeze_time = 1.0F;
    emitter.position = {};
    emitter.position.shape = particles::Shape::sphere;
    emitter.position.radius_max = 1000.0F;
    emitter.hollow_position = true;
    emitter.velocity = {};
    emitter.acceleration = {};
    emitter.gravity = emitter.inward_speed = emitter.inward_acceleration = 0.0F;
    return emitter;
}

particles::Vec3 middle(const eawr::assets::Submesh& surface, const std::size_t quad) {
    particles::Vec3 sum{};
    for (std::size_t corner = 0; corner < 4; ++corner) {
        const auto& p = surface.vertices[quad * 4 + corner].position;
        sum = {sum.x + p.x * 0.25F, sum.y + p.y * 0.25F, sum.z + p.z * 0.25F};
    }
    return sum;
}

} // namespace

void test_still_cloud() {
    particles::SystemDefinition system;
    system.emitters.push_back(star_emitter());
    const auto first = particles::still_clouds(system, 7);
    expect(first.clouds.size() == 1 && first.left_out.empty(), "still cloud: a freezing additive emitter becomes one cloud");
    if (first.clouds.size() != 1) return;
    const auto& cloud = first.clouds.front();
    const auto& surface = cloud.geometry.meshes.front().submeshes.front();
    expect(cloud.particles >= 30 && cloud.particles <= 80, "still cloud: about one lifetime of births is alive at the freeze");
    expect(surface.vertices.size() == cloud.particles * 4 && surface.indices.size() == cloud.particles * 6,
        "still cloud: one quad per particle");
    expect(cloud.texture == system.emitters.front().color_texture, "still cloud: the cloud names the emitter's texture");
    bool on_shell = true;
    bool facing = true;
    for (std::size_t quad = 0; quad < cloud.particles; ++quad) {
        const auto centre = middle(surface, quad);
        const float radius = std::sqrt(centre.x * centre.x + centre.y * centre.y + centre.z * centre.z);
        on_shell = on_shell && close(radius, 1000.0F, 1.0F);
        for (std::size_t corner = 0; corner < 4; ++corner) {
            const auto& p = surface.vertices[quad * 4 + corner].position;
            const float along = ((p.x - centre.x) * centre.x + (p.y - centre.y) * centre.y + (p.z - centre.z) * centre.z) / radius;
            facing = facing && close(along, 0.0F, 0.05F);
        }
    }
    expect(on_shell, "still cloud: the sprites stand where the emitter put them");
    expect(facing, "still cloud: every sprite faces the centre");

    const auto again = particles::still_clouds(system, 7);
    const auto other = particles::still_clouds(system, 8);
    const auto corner = [](const particles::StillClouds& clouds) {
        return clouds.clouds.front().geometry.meshes.front().submeshes.front().vertices.front().position;
    };
    expect(corner(first).x == corner(again).x && corner(first).z == corner(again).z, "still cloud: a seed repeats its cloud");
    expect(corner(first).x != corner(other).x, "still cloud: another seed gives another cloud");

    particles::EmitterFrame moved;
    moved.origin = {5000.0F, 0.0F, 0.0F};
    const auto placed = particles::still_clouds(system, 7, moved);
    expect(placed.clouds.size() == 1 && placed.clouds.front().geometry.meshes.front().bounds_min.x > 3000.0F,
        "still cloud: the frame places the cloud");

    system.emitters.front().freeze_time = 0.0F;
    const auto moving = particles::still_clouds(system, 7);
    expect(moving.clouds.empty() && moving.left_out == std::vector<std::string>{"stars: the emitter never freezes"},
        "still cloud: a moving emitter is left out and named");
    system.emitters.front() = star_emitter();
    system.emitters.front().blend_mode = 2;
    const auto alpha = particles::still_clouds(system, 7);
    expect(alpha.clouds.empty() && alpha.left_out.size() == 1, "still cloud: a sprite that is not additive is left out and named");
}

} // namespace particle_render_contracts
