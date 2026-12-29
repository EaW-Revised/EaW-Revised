#pragma once

// WU-02a: how every ring on a land map is drawn: selection rings, the ability area under the pointer, healing ranges and the
// deploy zones. The mesh is a piece of the ground itself (ui::ground_overlay_sheet), so uneven ground cannot cut the ring.

#include "eawr/presentation/ui/world_ui.hpp"
#include "eawr/sim/tactical/land_terrain.hpp"

#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector4.hpp>

#include <array>
#include <optional>

namespace eawr::presentation::godot_backend {

// Replaces what `mesh` holds with the ground under a square of `side` around the source point `centre`, `lift` above it. Its uv
// spans that square. Returns the height difference across the ground vertices under the square; nothing off the ground (the mesh
// is then empty).
std::optional<float> set_ground_sheet(godot::RenderingServer& rendering, godot::RID mesh, const sim::tactical::LandTerrain& terrain,
    std::array<float, 2> centre, float side, float lift);

// One moving ring. Its sheet is ground, not ring: it stays where it is until the ring reaches other ground cells, and the ring's
// picture moves over it through the material's `ring_square`. Moving the sheet would carry its heights onto other ground (#7191).
// The owner calls release().
struct GroundRing final {
    godot::RID mesh;
    std::optional<ui::GroundCells> cells; // the ground the mesh was built for
    godot::Vector4 square;                // centre x, centre z (render basis) and side, as the instance last got them
    godot::RID material;                  // the surface material the mesh last got
    float height_span{};
    bool on_instance{}; // the instance shows this mesh; an owner that gives it another base clears this

    // Poses `instance` with a material of ground_ring_material(). False off the ground: there is nothing to lie on.
    [[nodiscard]] bool place(godot::RenderingServer& rendering, godot::RID instance, godot::RID ring_material,
        const sim::tactical::LandTerrain& terrain, std::array<float, 2> centre, float side);
    void release(godot::RenderingServer& rendering);
};

struct GroundRingLook final {
    godot::Ref<godot::Texture2D> art;
    godot::Color tint{1.0F, 1.0F, 1.0F, 1.0F};
    const char* blend = "blend_mix";
    const char* stencil = "";
    const char* sampling = "source_color, repeat_disable, filter_linear_mipmap";
    const char* body = "ALBEDO = texel.rgb * tint.rgb; ALPHA = texel.a * tint.a;"; // from `texel` and `tint`
    int priority{};
};
// An unshaded material that lays `art` over the instance's `ring_square`, projected straight down; ground outside it stays bare.
[[nodiscard]] godot::Ref<godot::ShaderMaterial> ground_ring_material(const GroundRingLook& look);
// The same look as a flat quad's material: its picture, colour and blend.
[[nodiscard]] godot::Ref<godot::ShaderMaterial> ground_ring_material(const godot::Ref<godot::StandardMaterial3D>& flat);

} // namespace eawr::presentation::godot_backend
