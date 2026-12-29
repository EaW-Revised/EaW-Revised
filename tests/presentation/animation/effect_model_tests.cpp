// WLAB-86: effect objects whose model is a mesh model, and the DYNAMIC_TRANSFORM behaviour that grows and fades them.
#include "eawr/presentation/live/effect_model.hpp"

#include <cmath>
#include <iostream>
#include <string_view>

namespace {
int failures{};
void expect(const bool condition, const std::string_view message) {
    if (!condition) { std::cerr << message << '\n'; ++failures; }
}
bool near(const float value, const float wanted, const float slack = 0.002F) { return std::abs(value - wanted) <= slack; }
} // namespace

int main() {
    using namespace eawr;
    using namespace eawr::presentation;

    // Half a second of delay, scale 1 to 2, green and blue 1 to 0, 30 services of life.
    live::DynamicTransform transform;
    transform.delay_frames = 15;
    transform.end_scale = 2.0F;
    transform.start_colour = {6.0F, 1.0F, 1.0F, 1.0F};
    transform.end_colour = {1.0F, 0.0F, 0.0F, 1.0F};
    const auto steps = live::effect_steps(transform, 9.0F, 30);
    expect(steps.size() == 31, "one step for each age");
    for (std::size_t age = 0; age <= 15 && age < steps.size(); ++age)
        expect(steps[age].scale == 1.0F && steps[age].light[2] == 1.0F, "the effect keeps its start through the delay");
    if (steps.size() == 31) {
        expect(near(steps[16].scale, 1.002F) && steps[17].scale > steps[16].scale, "the growth starts slowly in the first service after the delay");
        // The scale multiplies in at each service: end scale 2 alone would give 1.24 here.
        expect(near(steps[29].scale, 3.735F, 0.02F), "the scale compounds on a carrier");
        expect(near(steps[29].light[1], 0.761F) && steps[29].light[0] > 4.0F, "the colour runs to its own target");
    }
    expect(live::effect_step(steps, 500).scale == steps.back().scale, "a late age keeps the last step");
    transform.end_colour[3] = 0.0F;
    const auto faded = live::effect_steps(transform, 1.0F, 30);
    expect(faded.back().light[1] < steps.back().light[1], "the alpha of the light scale dims the colour");
    const auto still = live::effect_steps(std::nullopt, 1.5F, 30);
    expect(still.size() == 1 && still.front().scale == 1.5F, "without the behaviour the object has its own scale");
    transform.seconds = 0.0F;
    expect(live::effect_steps(transform, 1.0F, 20).back().light[1] == 0.0F, "no smooth time goes straight to the target");

    assets::Model model;
    const std::array<float, 12> identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    model.bones.push_back({"Root", -1, true, 0, identity});
    auto raised = identity;
    raised[11] = 10.0F;
    model.bones.push_back({"Shell", 0, true, 0, raised});
    assets::Submesh surface;
    surface.shader = "meshadditive.fxo";
    surface.parameters = {{"BaseTexture", assets::ParameterKind::texture, std::string("Glow.tga")},
        {"Color", assets::ParameterKind::vector4, assets::Vec4f{0.5F, 0.25F, 1.0F, 0.0F}},
        {"UVScrollRate", assets::ParameterKind::vector4, assets::Vec4f{0.5F, 0.25F, 0.0F, 0.0F}}};
    surface.vertices.resize(3);
    surface.vertices[1].position = {4.0F, 0.0F, 0.0F};
    surface.vertices[2].position = {0.0F, 3.0F, 0.0F};
    surface.vertices[1].texcoord[0] = {0.75F, 0.5F};
    surface.indices = {0, 1, 2};
    assets::Mesh shell;
    shell.name = "Shell";
    shell.bone = 1;
    shell.submeshes = {surface};
    model.meshes.push_back(shell);
    shell.visible = false;
    model.meshes.push_back(shell);
    shell.visible = true;
    shell.submeshes.front().shader = "MeshGloss.fx";
    model.meshes.push_back(shell);
    // A third bone below the shell: its child's particles are born on the shell's mesh, five units under the child.
    auto above = identity;
    above[11] = 5.0F;
    model.bones.push_back({"Trail", 1, true, 0, above});
    model.proxies = {{"p_sparks", 1, true, false}, {"p_hidden", 1, false, false}, {"p_trail", 2, true, false}};
    const auto effect = live::effect_model(model);
    expect(effect && effect->meshes.size() == 1 && effect->undrawn.size() == 1, "visible additive surfaces draw, another effect is named");
    expect(effect && effect->children.size() == 2 && effect->children.front().name == "p_sparks"
        && near(effect->children.front().frame.origin.z, 10.0F), "a visible child stands on its bone");
    if (effect && effect->children.size() == 2) {
        expect(!effect->children[0].surface, "a child of a bone without a mesh has no surface");
        const auto& trail = effect->children[1];
        expect(near(trail.frame.origin.z, 15.0F) && trail.surface && trail.surface->geometry.submeshes.size() == 1
            && trail.surface->geometry.submeshes.front().vertices.size() == 3, "a child takes the first mesh of its bone's parent");
        expect(near(trail.surface_offset.origin.z, -5.0F) && near(trail.surface_offset.basis.x.x, 1.0F), "the mesh keeps its place beside the child");
        // The registry drops the binding of a system without a mesh emitter, so such a child must not follow the mesh.
        particles::SystemDefinition sparks;
        sparks.emitters.resize(2);
        expect(!live::child_surface(trail, &sparks), "a child without a mesh emitter has no surface under a bone with a mesh");
        sparks.emitters.back().creator_id = 35;
        expect(live::child_surface(trail, &sparks) == trail.surface, "one mesh emitter keeps the child's surface");
        expect(!live::child_surface(effect->children[0], &sparks), "a mesh emitter finds no surface where the model has none");
        expect(!live::child_surface(trail, nullptr), "a child whose system did not load has no surface");
    }
    // The stock flash light (0, 0.2, 0.2) of the caster over the stock start colour.
    const auto dimmed = live::carried_light({6.0F, 1.0F, 1.0F}, {0.0F, 0.2F, 0.2F});
    expect(dimmed[0] == 0.0F && near(dimmed[1], 0.2F) && near(dimmed[2], 0.2F), "the carrier's light dims what hangs on it");
    if (effect && effect->meshes.size() == 1) {
        const auto& mesh = effect->meshes.front();
        expect(mesh.texture == "Glow.tga" && mesh.corners.size() == 3 && near(mesh.corners[1].position.z, 10.0F), "corners are in the model's space");
        // The carrier is twice its size and turned a quarter: the turn counts, the size does not.
        particles::EmitterFrame bone;
        bone.origin = {100.0F, 0.0F, 0.0F};
        bone.basis = {{0.0F, 2.0F, 0.0F}, {-2.0F, 0.0F, 0.0F}, {0.0F, 0.0F, 2.0F}};
        particles::VertexStream stream;
        stream.vertices.resize(1); // another effect of the same texture
        live::append_effect_mesh(stream, mesh, live::effect_frame(bone, 3.0F), {6.0F, 1.0F, 0.5F}, 1.0, {100.0F, 0.0F, 90.0F});
        expect(stream.vertices.size() == 4 && stream.indices.size() == 3 && stream.indices.front() == 1 && stream.triangles == 1,
            "the triangles follow what the batch holds");
        particles::VertexStream behind;
        live::append_effect_mesh(behind, mesh, live::effect_frame(bone, 3.0F), {1.0F, 1.0F, 1.0F}, 0.0, {100.0F, 0.0F, -90.0F});
        expect(behind.indices.empty() && behind.vertices.empty() && behind.triangles == 0, "a face turned away from the camera is not drawn");
        const auto& corner = stream.vertices[2];
        expect(near(corner.position.x, 100.0F) && near(corner.position.y, 12.0F) && near(corner.position.z, 30.0F), "the corner is turned and scaled");
        expect(corner.color.x == 1.0F && near(corner.color.y, 0.25F) && near(corner.color.z, 0.5F) && corner.color.w == 1.0F,
            "each channel saturates at the vertex");
        expect(near(corner.u, 1.25F) && near(corner.v, 0.75F), "the texture scrolls with the scene time");
    }
    return failures == 0 ? 0 : 1;
}
