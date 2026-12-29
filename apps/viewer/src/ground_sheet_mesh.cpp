#include "ground_sheet_mesh.hpp"

#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/string_name.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace eawr::presentation::godot_backend {
namespace {

using godot::Ref;
using godot::RenderingServer;
using godot::RID;
using godot::ShaderMaterial;
using sim::math::Fixed;

constexpr float ring_lift = 0.4F; // WU-02a: world units a ring lies above the ground it follows

float real(const Fixed value) {
    return static_cast<float>(static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale));
}

ui::GroundGrid grid_of(const sim::tactical::LandTerrain& terrain) {
    return {terrain.width(), terrain.height(), real(terrain.spacing())};
}

} // namespace

std::optional<float> set_ground_sheet(RenderingServer& rendering, const RID mesh, const sim::tactical::LandTerrain& terrain,
    const std::array<float, 2> centre, const float side, const float lift) {
    rendering.mesh_clear(mesh);
    const auto spacing = terrain.spacing().raw();
    const auto vertex_height = [&](const std::uint32_t column, const std::uint32_t row) {
        const auto height = terrain.height_at(Fixed::from_raw(spacing * column), Fixed::from_raw(spacing * row));
        return height ? real(*height) : 0.0F;
    };
    const auto sheet = ui::ground_overlay_sheet(centre, side, grid_of(terrain), vertex_height, lift);
    if (sheet.indices.empty()) return std::nullopt;
    godot::PackedVector3Array positions;
    godot::PackedVector2Array uvs;
    godot::PackedInt32Array indices;
    positions.resize(static_cast<int64_t>(sheet.positions.size()));
    uvs.resize(static_cast<int64_t>(sheet.uvs.size()));
    indices.resize(static_cast<int64_t>(sheet.indices.size()));
    float lowest = std::numeric_limits<float>::max();
    float highest = std::numeric_limits<float>::lowest();
    const auto under = [](const float t) { return t >= 0.0F && t <= 1.0F; };
    for (std::size_t n = 0; n < sheet.positions.size(); ++n) {
        const auto& at = sheet.positions[n];
        const auto& uv = sheet.uvs[n];
        if (under(uv[0]) && under(uv[1])) {
            lowest = std::min(lowest, at[1]);
            highest = std::max(highest, at[1]);
        }
        positions.set(static_cast<int64_t>(n), godot::Vector3(at[0], at[1], at[2]));
        uvs.set(static_cast<int64_t>(n), godot::Vector2(uv[0], uv[1]));
    }
    for (std::size_t n = 0; n < sheet.indices.size(); ++n)
        indices.set(static_cast<int64_t>(n), static_cast<int32_t>(sheet.indices[n]));
    godot::Array arrays;
    arrays.resize(godot::Mesh::ARRAY_MAX);
    arrays[godot::Mesh::ARRAY_VERTEX] = positions;
    arrays[godot::Mesh::ARRAY_TEX_UV] = uvs;
    arrays[godot::Mesh::ARRAY_INDEX] = indices;
    rendering.mesh_add_surface_from_arrays(mesh, RenderingServer::PRIMITIVE_TRIANGLES, arrays);
    return highest < lowest ? 0.0F : highest - lowest;
}

bool GroundRing::place(RenderingServer& rendering, const RID instance, const RID ring_material,
    const sim::tactical::LandTerrain& terrain, const std::array<float, 2> centre, const float side) {
    const auto next = ui::ground_overlay_cells(centre, side, grid_of(terrain));
    if (!next) {
        height_span = 0.0F;
        return false;
    }
    if (!mesh.is_valid()) mesh = rendering.mesh_create();
    if (cells != next) {
        cells = next;
        height_span = set_ground_sheet(rendering, mesh, terrain, centre, side, ring_lift).value_or(0.0F);
        material = RID();
    }
    if (material != ring_material) {
        rendering.mesh_surface_set_material(mesh, 0, ring_material);
        material = ring_material;
    }
    if (!on_instance) {
        rendering.instance_set_base(instance, mesh);
        rendering.instance_set_transform(instance, godot::Transform3D()); // the mesh carries world positions
        on_instance = true;
    }
    const godot::Vector4 now(centre[0], -centre[1], side, 0.0F);
    if (square != now) {
        rendering.instance_geometry_set_shader_parameter(instance, godot::StringName("ring_square"), now);
        square = now;
    }
    return true;
}

void GroundRing::release(RenderingServer& rendering) {
    if (mesh.is_valid()) rendering.free_rid(mesh);
    *this = {};
}

Ref<ShaderMaterial> ground_ring_material(const GroundRingLook& look) {
    const godot::String code = godot::String("shader_type spatial; render_mode unshaded, depth_draw_never, cull_disabled, fog_disabled, ")
        + look.blend + "; " + look.stencil + " uniform sampler2D art : " + look.sampling + "; uniform vec4 tint : source_color; "
        // Passes of one material share the value by its index.
        "instance uniform vec4 ring_square : instance_index(0) = vec4(0.0, 0.0, 1.0, 0.0); "
        "void vertex() { UV = (VERTEX.xz - ring_square.xy) / ring_square.z + 0.5; } "
        "void fragment() { vec4 texel = texture(art, UV); "
        "if (any(lessThan(UV, vec2(0.0))) || any(greaterThan(UV, vec2(1.0)))) { discard; } " + look.body + " }";
    Ref<godot::Shader> shader;
    shader.instantiate();
    shader->set_code(code);
    Ref<ShaderMaterial> material;
    material.instantiate();
    material->set_shader(shader);
    material->set_render_priority(look.priority);
    material->set_shader_parameter("art", look.art);
    material->set_shader_parameter("tint", look.tint);
    return material;
}

Ref<ShaderMaterial> ground_ring_material(const Ref<godot::StandardMaterial3D>& flat) {
    if (flat.is_null()) return {};
    GroundRingLook look;
    look.art = flat->get_texture(godot::BaseMaterial3D::TEXTURE_ALBEDO);
    look.tint = flat->get_albedo();
    if (flat->get_blend_mode() == godot::BaseMaterial3D::BLEND_MODE_MUL) look.blend = "blend_mul";
    look.priority = flat->get_render_priority();
    return ground_ring_material(look);
}

} // namespace eawr::presentation::godot_backend
