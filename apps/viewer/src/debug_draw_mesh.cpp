#include "debug_draw_mesh.hpp"

#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/string.hpp>

#include <cstdint>

namespace eawr::presentation::godot_backend {
namespace {

using godot::RenderingServer;

constexpr const char* line_shader = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, depth_test_disabled;
void fragment() {
    ALBEDO = COLOR.rgb;
}
)GODOT";

// Each vertex is tested as if it stood nearer to the camera on its own line of sight, so it covers the same pixels: 10 world
// units (the cells are flatter than the ground they lie on), or 400 for a cell that shows through the object on it.
constexpr const char* triangle_shader = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, depth_draw_never, blend_mix, skip_vertex_transform;
void vertex() {
    VERTEX = (MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz;
    float reach = UV.x > 0.5 ? 400.0 : 10.0;
    if (PROJECTION_MATRIX[3][3] == 0.0) {
        VERTEX *= 1.0 - min(reach / max(length(VERTEX), 0.001), 0.9);
    } else {
        VERTEX.z += reach;
    }
}
void fragment() {
    ALBEDO = COLOR.rgb;
    ALPHA = COLOR.a;
}
)GODOT";

} // namespace

DebugDrawMesh::DebugDrawMesh(godot::Node3D& host, const Kind kind) : kind_(kind) {
    if (host.get_world_3d().is_valid()) scenario_ = host.get_world_3d()->get_scenario();
}

DebugDrawMesh::~DebugDrawMesh() { release(); }

void DebugDrawMesh::upload(const std::vector<godot::Vector3>& positions, const std::vector<godot::Color>& colours,
                           const std::vector<float>& through) {
    auto* rendering = RenderingServer::get_singleton();
    if (rendering == nullptr || !scenario_.is_valid()) return;
    if (!shader_.is_valid()) {
        shader_ = rendering->shader_create();
        rendering->shader_set_code(shader_, godot::String(kind_ == Kind::lines ? line_shader : triangle_shader));
        material_ = rendering->material_create();
        rendering->material_set_shader(material_, shader_);
    }
    for (godot::RID* rid : {&instance_, &mesh_}) {
        if (rid->is_valid()) rendering->free_rid(*rid);
        *rid = godot::RID();
    }
    if (positions.empty() || positions.size() != colours.size()) return;
    godot::PackedVector3Array vertices;
    godot::PackedColorArray tints;
    vertices.resize(static_cast<int64_t>(positions.size()));
    tints.resize(static_cast<int64_t>(colours.size()));
    auto* vertex = vertices.ptrw();
    auto* tint = tints.ptrw();
    for (std::size_t i = 0; i < positions.size(); ++i) {
        vertex[i] = positions[i];
        tint[i] = colours[i];
    }
    godot::Array arrays;
    arrays.resize(godot::Mesh::ARRAY_MAX);
    arrays[godot::Mesh::ARRAY_VERTEX] = vertices;
    arrays[godot::Mesh::ARRAY_COLOR] = tints;
    if (through.size() == positions.size()) {
        godot::PackedVector2Array flags;
        flags.resize(static_cast<int64_t>(through.size()));
        auto* flag = flags.ptrw();
        for (std::size_t i = 0; i < through.size(); ++i) flag[i] = godot::Vector2(through[i], 0.0F);
        arrays[godot::Mesh::ARRAY_TEX_UV] = flags;
    }
    mesh_ = rendering->mesh_create();
    rendering->mesh_add_surface_from_arrays(mesh_,
        kind_ == Kind::lines ? RenderingServer::PRIMITIVE_LINES : RenderingServer::PRIMITIVE_TRIANGLES, arrays);
    rendering->mesh_surface_set_material(mesh_, 0, material_);
    instance_ = rendering->instance_create2(mesh_, scenario_);
}

void DebugDrawMesh::release() {
    auto* rendering = RenderingServer::get_singleton();
    if (rendering == nullptr) return;
    for (godot::RID* rid : {&instance_, &mesh_, &material_, &shader_}) {
        if (rid->is_valid()) rendering->free_rid(*rid);
        *rid = godot::RID();
    }
}

} // namespace eawr::presentation::godot_backend
