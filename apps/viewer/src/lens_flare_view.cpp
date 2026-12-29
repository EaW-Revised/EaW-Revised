#include "lens_flare_view.hpp"

#include "stored_output.hpp"
#include "ui/theme_builder.hpp"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>

namespace eawr::presentation::godot_backend {
namespace {
using godot::RenderingServer;

// After the sky, the sun and the background objects (-128 and -127 in space_environment_surfaces.cpp), before the world.
constexpr int lens_flare_priority = -126;
constexpr std::array<std::pair<int, int>, 6U> corner_signs{{{-1, 1}, {1, 1}, {1, -1}, {-1, 1}, {1, -1}, {-1, -1}}};

// LFL-03..LFL-05, LFL-09. VERTEX.xy is the corner, CUSTOM0 the part's fraction and radius, CUSTOM1 its colour. The depth lies between
// the band of the background objects (at most 1e-12, space_environment_internal.hpp) and the world, so a ship covers the flare and
// a planet does not. The Compatibility renderer keeps depth in steps too coarse for the band: there it lies two steps before the far
// end, so everything solid covers it. The strength is that of the one battle camera; a view that has the sun outside the cone of
// LFL-05 draws nothing. The colour is a stored value (docs/rendering.md, colour policy).
constexpr std::string_view lens_flare_shader = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, cull_disabled, depth_draw_never, blend_add;
uniform sampler2D flare_texture : filter_linear_mipmap, repeat_disable;
uniform vec3 toward_sun;
uniform float strength;
uniform float sun_offset;
uniform float unit;
varying vec3 part_colour;

void vertex() {
    vec3 sun = (VIEW_MATRIX * vec4(toward_sun, 0.0)).xyz;
    bool in_cone = -sun.z > 0.5;
    vec2 at = sun.xy / max(-sun.z, 0.000001) * sun_offset * (1.0 - CUSTOM0.x) + VERTEX.xy * CUSTOM0.y * unit;
    float depth = CLIP_SPACE_FAR < 0.0 ? -0.99999976 : 1.0e-11;
    POSITION = in_cone ? vec4(at.x * PROJECTION_MATRIX[0][0], at.y * PROJECTION_MATRIX[1][1], depth, 1.0) : vec4(0.0, 0.0, depth, 1.0);
    part_colour = clamp(CUSTOM1.rgb * strength, 0.0, 1.0);
}

// ALBEDO under the stored-value output (docs/rendering.md, colour policy);
// the Compatibility fallback compiles compatibility_albedo_writer instead.
vec3 eawr_stored_albedo(vec3 stored_rgb) {
    return stored_rgb;
}

void fragment() {
    ALBEDO = eawr_stored_albedo(part_colour * texture(flare_texture, UV).rgb);
}
)GODOT";
} // namespace

LensFlareView::LensFlareView(godot::Node3D& host, const space::LensFlare& flare, const assets::Texture& texture,
    const assets::Vec3f& toward_sun) {
    auto* rendering = RenderingServer::get_singleton();
    const double length = std::hypot(static_cast<double>(toward_sun.x), static_cast<double>(toward_sun.y), static_cast<double>(toward_sun.z));
    if (rendering == nullptr || host.get_world_3d().is_null()) { failure_ = "no rendering scenario"; return; }
    if (flare.parts.empty()) { failure_ = "the flare has no parts"; return; }
    if (!(length > 0.0) || !std::isfinite(length)) { failure_ = "the sun has no direction"; return; }
    toward_sun_ = {static_cast<float>(toward_sun.x / length), static_cast<float>(toward_sun.y / length), static_cast<float>(toward_sun.z / length)};
    const godot::Ref<godot::Image> image = texture_image(texture, failure_);
    if (image.is_null()) return;
    if (image->is_empty()) { failure_ = "the flare texture is empty"; return; }
    if (image->generate_mipmaps() != godot::OK) { failure_ = "the flare texture takes no mipmaps"; return; }
    texture_ = godot::ImageTexture::create_from_image(image);
    if (texture_.is_null()) { failure_ = "the flare texture was not made"; return; }

    godot::PackedVector3Array corners;
    godot::PackedVector2Array uvs;
    godot::PackedFloat32Array places, colours;
    for (const auto& part : flare.parts) {
        const float cell = 1.0F / static_cast<float>(part.slots);
        for (const auto& [x, y] : corner_signs) {
            corners.push_back(godot::Vector3(static_cast<float>(x), static_cast<float>(y), 0.0F));
            uvs.push_back(godot::Vector2(static_cast<float>(part.slot_x + (x > 0 ? 1 : 0)) * cell,
                static_cast<float>(part.slot_y + (y < 0 ? 1 : 0)) * cell)); // slot rows count from the top
            for (const float value : {part.fraction, part.radius, 0.0F, 0.0F}) places.push_back(value);
            for (const float value : {part.colour[0], part.colour[1], part.colour[2], 0.0F}) colours.push_back(value);
        }
    }
    godot::Array arrays;
    arrays.resize(godot::Mesh::ARRAY_MAX);
    arrays[godot::Mesh::ARRAY_VERTEX] = corners;
    arrays[godot::Mesh::ARRAY_TEX_UV] = uvs;
    arrays[godot::Mesh::ARRAY_CUSTOM0] = places;
    arrays[godot::Mesh::ARRAY_CUSTOM1] = colours;

    shader_ = rendering->shader_create();
    const std::string code = stored_output::backend_source(lens_flare_shader);
    rendering->shader_set_code(shader_, godot::String::utf8(code.data(), static_cast<int64_t>(code.size())));
    material_ = rendering->material_create();
    rendering->material_set_shader(material_, shader_);
    rendering->material_set_render_priority(material_, lens_flare_priority);
    rendering->material_set_param(material_, "flare_texture", texture_->get_rid());
    rendering->material_set_param(material_, "toward_sun", godot::Vector3(toward_sun_.x, toward_sun_.y, toward_sun_.z));
    rendering->material_set_param(material_, "sun_offset", space::lens_flare_sun_offset);
    rendering->material_set_param(material_, "unit", space::lens_flare_unit);
    mesh_ = rendering->mesh_create();
    constexpr auto wide = static_cast<uint64_t>(RenderingServer::ARRAY_CUSTOM_RGBA_FLOAT);
    rendering->mesh_add_surface_from_arrays(mesh_, RenderingServer::PRIMITIVE_TRIANGLES, arrays, godot::Array(), godot::Dictionary(),
        (wide << RenderingServer::ARRAY_FORMAT_CUSTOM0_SHIFT) | (wide << RenderingServer::ARRAY_FORMAT_CUSTOM1_SHIFT));
    rendering->mesh_surface_set_material(mesh_, 0, material_);
    instance_ = rendering->instance_create2(mesh_, host.get_world_3d()->get_scenario());
    rendering->instance_set_ignore_culling(instance_, true); // it has no place in the world
    rendering->instance_geometry_set_cast_shadows_setting(instance_, RenderingServer::SHADOW_CASTING_SETTING_OFF);
    rendering->instance_set_visible(instance_, false);
}

LensFlareView::~LensFlareView() {
    auto* rendering = RenderingServer::get_singleton();
    if (rendering == nullptr) return;
    for (const godot::RID& rid : {instance_, mesh_, material_, shader_}) if (rid.is_valid()) rendering->free_rid(rid);
}

void LensFlareView::frame(const FixedCamera& camera, const double seconds) {
    if (!instance_.is_valid()) return;
    const godot::Vector3 forward = (godot::Vector3(camera.target[0], camera.target[1], camera.target[2])
        - godot::Vector3(camera.eye[0], camera.eye[1], camera.eye[2])).normalized();
    const float target = space::lens_flare_strength(static_cast<double>(forward.dot(godot::Vector3(toward_sun_.x, toward_sun_.y, toward_sun_.z))));
    const float next = space::lens_flare_follow(strength_, target, seconds);
    if (next == strength_) return;
    auto* rendering = RenderingServer::get_singleton();
    if ((next > 0.0F) != (strength_ > 0.0F)) rendering->instance_set_visible(instance_, next > 0.0F);
    strength_ = next;
    rendering->material_set_param(material_, "strength", strength_);
}

} // namespace eawr::presentation::godot_backend
