#pragma once

// Private to land_look.cpp: the embedded terrain, sky, sun and water shader sources.
#include <string_view>

namespace eawr::presentation::godot_backend::land_look {

// ---- shaders (clean-room modern_spatial adapters) -------------------------------

// The layer blend: each fragment reads its cell's layers and their corner bits
// (terrain::cell_layers) and lays the layers over each other in order, so the
// result is the BlendMap reference arithmetic (terrain::blend_weights) and a
// texture that fills its cells ends on the cell line. The cell table has one texel
// per cell with up to four layers, lowest first, and below that block one with
// the corner bits, two layers to a byte; a layer without bits is not there.
// Each layer's texture coordinates are the retail TexU/TexV of its mapping
// (tile size, rotation, tilt; terrain::retail_texgen) dotted with the source
// position, on flat and steep ground alike; explicit gradients keep the mip
// level continuous across cell edges where a corner's layer changes.
constexpr std::string_view blend_inputs = R"GODOT(
uniform sampler2DArray eawr_layers : filter_linear_mipmap_anisotropic, repeat_enable;
uniform sampler2D eawr_cell_layers : filter_nearest, repeat_disable;
uniform vec4 eawr_grid = vec4(2.0, 2.0, 20.0, 0.0);
varying vec3 eawr_source_position;
float eawr_u16(vec2 bytes) {
    vec2 value = floor(bytes * 255.0 + 0.5);
    return value.x * 256.0 + value.y;
}
)GODOT";

// The rows of one layer's values: a texture of their own, or for the relief below the grid's rows in the table of corner normals.
// The live fog of war is one more texture, and a material may have five (portable_material_samplers).
constexpr std::string_view layer_table = R"GODOT(
uniform sampler2D eawr_layer_params : filter_nearest, repeat_disable;
vec4 eawr_layer_value(int layer, int row) {
    return texelFetch(eawr_layer_params, ivec2(layer, row), 0);
}
)GODOT";
constexpr std::string_view relief_layer_table = R"GODOT(
uniform sampler2D eawr_corner_normals : filter_nearest, repeat_disable;
vec4 eawr_layer_value(int layer, int row) {
    return texelFetch(eawr_corner_normals, ivec2(layer, int(eawr_grid.y) + row), 0);
}
)GODOT";

constexpr std::string_view blend_functions = R"GODOT(
// `picture`: the layer's texture in eawr_layers; layers with the same file share one.
void eawr_layer_axes(int layer, out vec3 u_axis, out vec3 v_axis, out float picture) {
    vec4 packed = eawr_layer_value(layer, 0);
    vec4 extra = eawr_layer_value(layer, 1);
    float tile = max(eawr_u16(packed.rg) / 16.0, 1.0);
    float angle = eawr_u16(packed.ba) / 65535.0 * 6.28318530718;
    float tilt = eawr_u16(extra.rg) / 65535.0 * 6.28318530718;
    picture = floor(extra.b * 255.0 + 0.5);
    u_axis = vec3(cos(angle), -sin(angle), 0.0) / tile;
    v_axis = vec3(sin(angle) * cos(tilt), cos(angle) * cos(tilt), -sin(tilt)) / tile;
}
vec3 eawr_layer_texel(int layer, vec3 dx, vec3 dy) {
    vec3 u_axis, v_axis;
    float picture;
    eawr_layer_axes(layer, u_axis, v_axis, picture);
    vec3 tint = eawr_layer_value(layer, 2).rgb;
    vec2 uv = vec2(dot(u_axis, eawr_source_position), dot(v_axis, eawr_source_position));
    vec2 gradient_x = vec2(dot(u_axis, dx), dot(v_axis, dx));
    vec2 gradient_y = vec2(dot(u_axis, dy), dot(v_axis, dy));
    return textureGrad(eawr_layers, vec3(uv, picture), gradient_x, gradient_y).rgb * tint;
}
float eawr_layer_cover(int bits, vec4 corner_weights) {
    return dot(corner_weights, vec4(float(bits & 1), float((bits >> 1) & 1), float((bits >> 2) & 1), float((bits >> 3) & 1)));
}
// The cell of this pixel and the place in it, 0..1 along both sides.
ivec2 eawr_cell(out vec2 f) {
    vec2 grid = eawr_source_position.xy / eawr_grid.z;
    vec2 cell = clamp(floor(grid), vec2(0.0), eawr_grid.xy - vec2(2.0));
    f = clamp(grid - cell, vec2(0.0), vec2(1.0));
    return ivec2(cell);
}
// The cell's layers, lowest first, and what each one shows of this pixel.
vec4 eawr_layer_weights(out ivec4 layers) {
    vec2 f;
    ivec2 base = eawr_cell(f);
    layers = ivec4(texelFetch(eawr_cell_layers, base, 0) * 255.0 + 0.5);
    ivec2 bits = ivec2(texelFetch(eawr_cell_layers, base + ivec2(0, int(eawr_grid.y) - 1), 0).rg * 255.0 + 0.5);
    vec4 corner_weights = vec4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
    // From the top layer down: each one takes its cover of what the ones above leave open.
    float w3 = eawr_layer_cover(bits.y >> 4, corner_weights);
    float w2 = eawr_layer_cover(bits.y, corner_weights) * (1.0 - w3);
    float w1 = eawr_layer_cover(bits.x >> 4, corner_weights) * (1.0 - w3 - w2);
    return vec4(max(1.0 - w3 - w2 - w1, 0.0), w1, w2, w3);
}
vec3 eawr_terrain_albedo() {
    vec3 dx = dFdx(eawr_source_position);
    vec3 dy = dFdy(eawr_source_position);
    ivec4 layers;
    vec4 weights = eawr_layer_weights(layers);
    vec3 color = eawr_layer_texel(layers.x, dx, dy) * weights.x;
    if (weights.y > 0.0) color += eawr_layer_texel(layers.y, dx, dy) * weights.y;
    if (weights.z > 0.0) color += eawr_layer_texel(layers.z, dx, dy) * weights.z;
    if (weights.w > 0.0) color += eawr_layer_texel(layers.w, dx, dy) * weights.w;
    return color;
}
)GODOT";

// The ground with its relief textures and the sun's highlight (GRL-01..GRL-07 of docs/behaviour/land-ground-relief.md),
// after blend_functions. Every layer is lit on its own, darkened by the clouds and held to 0..1, then blended. The cloud
// shadow's function comes from cloud_layer_source::clouded. The relief leans the sun
// and the mirror direction in the frame of the layer's own U and V directions laid on the ground; the fill light
// takes the ground's normal alone. The two directions are made at the three corners of the triangle and blended without
// making them unit length again (GRL-06): at a sharp rim that is what keeps the highlight away. eawr_corner_normals has
// one texel per grid sample: x and y of the normal over the sum of its parts, 16 bits each, so a steep wall keeps its slope.
constexpr std::string_view relief_functions = R"GODOT(
uniform sampler2DArray eawr_reliefs : filter_linear_mipmap_anisotropic, repeat_enable;
uniform mat4 eawr_sph_fill_r;
uniform mat4 eawr_sph_fill_g;
uniform mat4 eawr_sph_fill_b;
uniform vec3 eawr_light_direction = vec3(0.0, 1.0, 0.0);
uniform vec3 eawr_light_diffuse = vec3(0.0);
uniform vec3 eawr_light_specular = vec3(0.0);
varying vec3 eawr_fill;
vec3 eawr_corner_normal(ivec2 corner) {
    vec4 packed = texelFetch(eawr_corner_normals, corner, 0);
    vec2 part = (vec2(eawr_u16(packed.rg), eawr_u16(packed.ba)) - 32768.0) / 32767.0;
    return normalize(vec3(part, max(1.0 - abs(part.x) - abs(part.y), 0.00005)));
}
// The triangle's corners, one per component: how much each counts here, its normal's height, and the ground's fall along
// source x and y there.
struct EawrCorners {
    vec3 share;
    vec3 up;
    vec3 fall_x;
    vec3 fall_y;
};
EawrCorners eawr_corners() {
    vec2 f;
    ivec2 base = eawr_cell(f);
    bool upper = f.y > f.x; // the cell is split from its first corner to the opposite one
    vec3 first = eawr_corner_normal(base);
    vec3 middle = eawr_corner_normal(base + (upper ? ivec2(0, 1) : ivec2(1, 0)));
    vec3 last = eawr_corner_normal(base + ivec2(1, 1));
    EawrCorners corners;
    corners.share = upper ? vec3(1.0 - f.y, f.y - f.x, f.x) : vec3(1.0 - f.x, f.x - f.y, f.y);
    corners.up = vec3(first.z, middle.z, last.z);
    corners.fall_x = vec3(first.x, middle.x, last.x) / corners.up;
    corners.fall_y = vec3(first.y, middle.y, last.y) / corners.up;
    return corners;
}
// `toward` along the ground under U, along the ground under V and along the normal: unit length at each corner, then blended.
vec3 eawr_leaned(vec3 toward, vec2 u_direction, vec2 v_direction, EawrCorners corners) {
    vec3 u_fall = corners.fall_x * u_direction.x + corners.fall_y * u_direction.y;
    vec3 v_fall = corners.fall_x * v_direction.x + corners.fall_y * v_direction.y;
    vec3 along_u = (dot(toward.xy, u_direction) - toward.z * u_fall) * inversesqrt(1.0 + u_fall * u_fall);
    vec3 along_v = (dot(toward.xy, v_direction) - toward.z * v_fall) * inversesqrt(1.0 + v_fall * v_fall);
    vec3 along_normal = corners.up * (corners.fall_x * toward.x + corners.fall_y * toward.y + toward.z);
    vec3 share = corners.share * inversesqrt(max(along_u * along_u + along_v * along_v + along_normal * along_normal, 1e-8));
    return vec3(dot(share, along_u), dot(share, along_v), dot(share, along_normal));
}
vec3 eawr_lit_layer(int layer, vec3 dx, vec3 dy, EawrCorners corners, vec3 light, vec3 half_vector, vec3 cloud) {
    vec3 u_axis, v_axis;
    float picture;
    eawr_layer_axes(layer, u_axis, v_axis, picture);
    vec3 tint = eawr_layer_value(layer, 2).rgb;
    vec4 relief_row = eawr_layer_value(layer, 3);
    vec3 highlight = eawr_layer_value(layer, 4).rgb;
    vec2 uv = vec2(dot(u_axis, eawr_source_position), dot(v_axis, eawr_source_position));
    vec2 gradient_x = vec2(dot(u_axis, dx), dot(v_axis, dx));
    vec2 gradient_y = vec2(dot(u_axis, dy), dot(v_axis, dy));
    vec4 texel = textureGrad(eawr_layers, vec3(uv, picture), gradient_x, gradient_y);
    float relief_index = floor(relief_row.r * 255.0 + 0.5);
    vec3 relief = textureGrad(eawr_reliefs, vec3(uv, relief_index), gradient_x, gradient_y).rgb * 2.0 - 1.0;
    // V's direction on the map: across U, to the side the layer's tilt leaves it on (a wall's tilt is a quarter turn, too
    // close to call from the stored angle).
    vec2 u_direction = normalize(u_axis.xy);
    vec2 v_direction = vec2(-u_direction.y, u_direction.x) * (relief_row.g > 0.5 ? -1.0 : 1.0);
    vec3 leaned_light = eawr_leaned(light, u_direction, v_direction, corners);
    vec3 leaned_half = eawr_leaned(half_vector, u_direction, v_direction, corners);
    float sun = clamp(dot(relief, leaned_light), 0.0, 1.0);
    float shine = pow(clamp(dot(relief, leaned_half), 0.0, 1.0), 16.0);
    return clamp((2.0 * texel.rgb * (sun * tint * min(eawr_light_diffuse, vec3(1.0)) + clamp(eawr_fill * tint, 0.0, 1.0))
        + texel.a * shine * min(eawr_light_specular, vec3(1.0)) * highlight) * cloud, 0.0, 1.0);
}
vec3 eawr_lit_ground(vec3 eye) {
    vec3 dx = dFdx(eawr_source_position);
    vec3 dy = dFdy(eawr_source_position);
    EawrCorners corners = eawr_corners();
    vec3 light = vec3(eawr_light_direction.x, -eawr_light_direction.z, eawr_light_direction.y);
    vec3 half_vector = normalize(normalize(vec3(eye.x, -eye.z, eye.y) - eawr_source_position) + light);
    vec3 cloud = eawr_cloud_shadow();
    ivec4 layers;
    vec4 weights = eawr_layer_weights(layers);
    vec3 color = eawr_lit_layer(layers.x, dx, dy, corners, light, half_vector, cloud) * weights.x;
    if (weights.y > 0.0) color += eawr_lit_layer(layers.y, dx, dy, corners, light, half_vector, cloud) * weights.y;
    if (weights.z > 0.0) color += eawr_lit_layer(layers.z, dx, dy, corners, light, half_vector, cloud) * weights.z;
    if (weights.w > 0.0) color += eawr_lit_layer(layers.w, dx, dy, corners, light, half_vector, cloud) * weights.w;
    return color;
}
)GODOT";

// A dome drawn around the eye just inside the far plane: the uploaded vertices
// are unit directions scaled far out (so the instance is never culled), and
// the vertex stage keeps only their direction, rotated into view space, at
// eawr_sky.x of the far distance (read back from the projection, so any
// camera works). A Skydome.fx surface draws LSD-01..04 of
// docs/behaviour/land-sky-dome.md: the cloud weight is cloud alpha times vertex
// alpha, the cloud layer scrolls on the scene's effect clock (which a fixed
// capture holds), and both layers take the vertex light. The renderer sets the
// irradiance and light direction on every material of a lit scene; without them
// (an unlit preview) the layers are drawn as stored. The transparent pass
// samples reverse-Z scene depth and fills only pixels with no opaque geometry.
constexpr std::string_view dome_shader = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, depth_draw_never, blend_mix, skip_vertex_transform;
uniform sampler2D eawr_diffuse : filter_linear_mipmap, repeat_enable;
uniform sampler2D eawr_clouds : filter_linear_mipmap, repeat_enable;
uniform sampler2D eawr_scene_depth : hint_depth_texture, filter_nearest;
// Far fraction, CloudScale, CloudScrollRate, and 1 when the surface has a cloud layer.
uniform vec4 eawr_sky = vec4(0.9, 1.0, 0.0, 0.0);
// The factor on the stored colour: 2 * Emissive for a MeshGloss-family dome
// (the space route's unlit policy, MGL-07), 1 for Skydome.fx.
uniform vec3 eawr_sky_tint = vec3(1.0);
// rgb: Skydome.fx Emissive; w is 1 for a surface that takes the vertex light.
uniform vec4 eawr_sky_emissive = vec4(0.0);
uniform float eawr_effect_time = 0.0;
uniform mat4 eawr_sph_r;
uniform mat4 eawr_sph_g;
uniform mat4 eawr_sph_b;
uniform vec3 eawr_light_direction = vec3(0.0);
varying vec3 eawr_dome_light;
varying float eawr_cloud_weight;
varying vec2 eawr_cloud_uv;
void vertex() {
    vec4 far_a = INV_PROJECTION_MATRIX * vec4(0.0, 0.0, 1.0, 1.0);
    vec4 far_b = INV_PROJECTION_MATRIX * vec4(0.0, 0.0, 0.0, 1.0);
    float far_distance = max(abs(far_a.z / far_a.w), abs(far_b.z / far_b.w));
    // LWD-25: the original's sky cube holds a copy of the dome as its model stands, without the quarter turn (LSD-07) that these
    // vertices carry. Only the cube's cameras see nothing but the sky layer (GodotRenderer::Impl::capture_sky_cube).
    if (CAMERA_VISIBLE_LAYERS == 524288u) {
        VERTEX = vec3(-VERTEX.z, VERTEX.y, VERTEX.x);
        NORMAL = vec3(-NORMAL.z, NORMAL.y, NORMAL.x);
    }
    VERTEX = mat3(VIEW_MATRIX) * (normalize(VERTEX) * far_distance * eawr_sky.x);
    // The effect reads the irradiance on the reversed vertex normal.
    vec4 facing = vec4(-normalize(NORMAL), 1.0);
    vec3 irradiance = vec3(dot(facing, eawr_sph_r * facing), dot(facing, eawr_sph_g * facing), dot(facing, eawr_sph_b * facing));
    bool lit = eawr_sky_emissive.w > 0.5 && dot(eawr_light_direction, eawr_light_direction) > 0.0;
    eawr_dome_light = lit ? clamp(irradiance * COLOR.rgb + eawr_sky_emissive.rgb, 0.0, 1.0) : vec3(0.5);
    eawr_cloud_weight = COLOR.a * eawr_sky.w;
    eawr_cloud_uv = vec2(UV.x + eawr_effect_time * eawr_sky.z, UV.y) * eawr_sky.y;
}
void fragment() {
    if (texture(eawr_scene_depth, SCREEN_UV).r > 0.00001) discard;
    vec3 base = texture(eawr_diffuse, UV).rgb;
    vec4 cloud = texture(eawr_clouds, eawr_cloud_uv);
    vec3 color = clamp(2.0 * mix(base, cloud.rgb, cloud.a * eawr_cloud_weight) * eawr_dome_light, 0.0, 1.0);
    ALBEDO = clamp(eawr_sky_tint * color, 0.0, 1.0);
}
)GODOT";

// Mode-7 sun (docs/behaviour/meshadditive-sun-mode7-retail.md, approximated):
// the quad sits at the eye plus the bone's distance along the direction toward
// light 0 and faces the camera; MeshAdditive's texel x Color, added. A sun
// farther than the dome is pulled in with its size scaled alike, so its
// angular size is kept.
constexpr std::string_view sun_shader = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, depth_draw_never, blend_add, skip_vertex_transform;
uniform sampler2D eawr_diffuse : filter_linear_mipmap, repeat_disable;
uniform vec4 eawr_sun_color = vec4(1.0);
uniform vec4 eawr_sun = vec4(0.0, 1.0, 0.0, 1000.0);
uniform float eawr_sun_limit = 0.85;
void vertex() {
    vec4 far_a = INV_PROJECTION_MATRIX * vec4(0.0, 0.0, 1.0, 1.0);
    vec4 far_b = INV_PROJECTION_MATRIX * vec4(0.0, 0.0, 0.0, 1.0);
    float far_distance = max(abs(far_a.z / far_a.w), abs(far_b.z / far_b.w));
    float scale = min(1.0, far_distance * eawr_sun_limit / eawr_sun.w);
    vec3 centre = mat3(VIEW_MATRIX) * (normalize(eawr_sun.xyz) * eawr_sun.w * scale);
    VERTEX = centre + vec3(VERTEX.x, VERTEX.y, 0.0) * scale;
}
void fragment() {
    ALBEDO = texture(eawr_diffuse, UV).rgb * eawr_sun_color.rgb;
}
)GODOT";

// Approximate water plane: a textured, tinted, alpha-blended surface.
constexpr std::string_view water_shader = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, depth_draw_always, blend_mix;
uniform sampler2D eawr_diffuse : filter_linear_mipmap, repeat_enable;
uniform vec4 eawr_water_color = vec4(1.0, 1.0, 1.0, 0.5);
void fragment() {
    vec4 texel = texture(eawr_diffuse, UV);
    ALBEDO = texel.rgb * eawr_water_color.rgb;
    ALPHA = eawr_water_color.a;
}
)GODOT";

// The plane's own steps (docs/behaviour/land-water-draw.md). Texture coordinates come from the source position (LWD-05); the
// opacity of the soft shore is in COLOR.a (LWD-02).
constexpr std::string_view water_scroll = R"GODOT(
uniform vec4 eawr_scroll_a_rows = vec4(0.0); // u row xy, v row zw
uniform vec4 eawr_scroll_b_rows = vec4(0.0);
uniform vec4 eawr_scroll_speeds = vec4(0.0); // tiles per second: first record xy, second zw
global uniform float eawr_water_time;
varying vec3 eawr_water_position; // source basis
vec2 eawr_scrolled(vec4 rows, vec2 speed) {
    return vec2(dot(rows.xy, eawr_water_position.xy), dot(rows.zw, eawr_water_position.xy)) + fract(eawr_water_time * speed);
}
// A source direction in the basis of a texture that is only turned about the up axis.
vec3 eawr_in_texture(vec4 rows, vec3 direction) {
    return normalize(vec3(dot(normalize(rows.xy), direction.xy), dot(normalize(rows.zw), direction.xy), direction.z));
}
void vertex() {
    vec3 eawr_water_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    eawr_water_position = vec3(eawr_water_world.x, -eawr_water_world.z, eawr_water_world.y);
}
)GODOT";

// Step 0 (LWD-20): the moving base texture under the soft shore. It writes depth like the better steps, so that the order with
// tracks, grass and units in the water is the same at every step.
constexpr std::string_view soft_shore_water = R"GODOT(
void fragment() {
    vec4 texel = texture(eawr_diffuse, eawr_scrolled(eawr_scroll_b_rows, eawr_scroll_speeds.zw));
    ALBEDO = texel.rgb * eawr_water_color.rgb;
    ALPHA = eawr_water_color.a * COLOR.a;
}
)GODOT";

constexpr std::string_view source_direction = R"GODOT(
vec3 eawr_source_direction(vec3 render) { return vec3(render.x, -render.z, render.y); }
)GODOT";
constexpr std::string_view water_light_uniforms = R"GODOT(
uniform vec3 eawr_light_direction = vec3(0.0, 1.0, 0.0);
uniform vec3 eawr_light_diffuse = vec3(0.5);
uniform vec3 eawr_light_specular = vec3(0.0);
uniform mat4 eawr_sph_fill_r = mat4(vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
uniform mat4 eawr_sph_fill_g = mat4(vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
uniform mat4 eawr_sph_fill_b = mat4(vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
)GODOT";

// LWD-22: glow (eawr_diffuse) below a lit crust that covers it by its own alpha. Only the fill light is cut at 1 here, as a vertex
// colour is; the whole colour is cut after the fog of war (water_with_fogs).
constexpr std::string_view lava_water = R"GODOT(
uniform sampler2D eawr_crust : filter_linear_mipmap, repeat_enable;
uniform sampler2D eawr_crust_bump : filter_linear_mipmap, repeat_enable;
void fragment() {
    vec2 crust_uv = eawr_scrolled(eawr_scroll_b_rows, eawr_scroll_speeds.zw);
    vec4 crust = texture(eawr_crust, crust_uv);
    vec3 bump = 2.0 * texture(eawr_crust_bump, crust_uv).rgb - 1.0;
    vec3 glow = texture(eawr_diffuse, eawr_scrolled(eawr_scroll_a_rows, eawr_scroll_speeds.xy)).rgb;
    vec3 toward_light = eawr_source_direction(eawr_light_direction);
    vec3 toward_eye = normalize(eawr_source_direction(CAMERA_POSITION_WORLD) - eawr_water_position);
    vec3 half_vector = eawr_in_texture(eawr_scroll_b_rows, normalize(toward_eye + toward_light));
    vec4 up = vec4(0.0, 1.0, 0.0, 1.0);
    vec3 fill = clamp(vec3(dot(up, eawr_sph_fill_r * up), dot(up, eawr_sph_fill_g * up), dot(up, eawr_sph_fill_b * up)), 0.0, 1.0);
    float sun = clamp(dot(bump, eawr_in_texture(eawr_scroll_b_rows, toward_light)), 0.0, 1.0);
    float shine = clamp(dot(bump, half_vector), 0.0, 1.0);
    vec3 lit = 2.0 * crust.rgb * (sun * eawr_light_diffuse + fill)
        + eawr_water_color.rgb * eawr_light_specular * shine * shine * shine * shine * shine;
    ALBEDO = mix(glow, lit, crust.a);
    ALPHA = 1.0;
}
)GODOT";

// The scene's sky cube along a source direction. Before the cube is drawn its placeholder has one texel per face. The light's sky
// background colour stands in then: the original's cube has only that where no dome is drawn, on a map without a sky everywhere.
constexpr std::string_view water_sky = R"GODOT(
uniform sampler2D eawr_sky_cube : filter_linear, repeat_disable;
uniform vec3 eawr_sky_background = vec3(0.3, 0.3, 1.0);
@SKY_CUBE_UV@
vec3 eawr_mirrored_sky(vec3 source) {
    if (textureSize(eawr_sky_cube, 0).x <= 3) return eawr_sky_background;
    return textureLod(eawr_sky_cube, eawr_sky_cube_uv(vec3(source.x, source.z, -source.y)), 0.0).rgb;
}
)GODOT";

// The mirror picture at a place of the screen, moved by the waves: the water there is looked up in it by its world place
// (GodotRenderer::MirrorPicture). White where nothing is mirrored, always without the picture. Only ice reads the alpha, which is 0
// there: it has a picture with empty places.
constexpr std::string_view mirror_picture = R"GODOT(
uniform sampler2D eawr_mirror : filter_linear, repeat_disable;
global uniform vec3 eawr_mirror_u;
global uniform vec3 eawr_mirror_v;
vec4 eawr_mirrored(vec2 screen, mat4 from_clip, mat4 from_view, vec3 eye, float height) {
    vec4 point = from_clip * vec4(clamp(screen, vec2(0.0), vec2(1.0)) * 2.0 - 1.0, 0.5, 1.0);
    vec3 ray = mat3(from_view) * (point.xyz / point.w);
    if (ray.y > -0.0001) return vec4(1.0, 1.0, 1.0, 0.0);
    vec3 place = eye + ray * ((height - eye.y) / ray.y);
    vec2 uv = vec2(dot(eawr_mirror_u, vec3(place.xz, 1.0)), dot(eawr_mirror_v, vec3(place.xz, 1.0)));
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return vec4(1.0, 1.0, 1.0, 0.0);
    return textureLod(eawr_mirror, uv, 0.0);
}
)GODOT";
constexpr std::string_view no_mirror_picture = R"GODOT(
vec4 eawr_mirrored(vec2 screen, mat4 from_clip, mat4 from_view, vec3 eye, float height) { return vec4(1.0, 1.0, 1.0, 0.0); }
)GODOT";

// Step 1: the original's best step for water (LWD-06, 07, 09 to 11) with the picture already drawn as the view through the water
// and white as the mirror picture, which is what the original has where nothing is mirrored (LWD-18); step 2 has the picture. The drawn ground already
// holds the fog of war, so EAWR_GROUND_SIGHT takes it out of that part before the whole colour is multiplied by it.
constexpr std::string_view waves_water = R"GODOT(
uniform sampler2D eawr_scene : hint_screen_texture, filter_linear, repeat_disable;
uniform sampler2D eawr_scene_depth : hint_depth_texture, filter_nearest, repeat_disable;
uniform vec4 eawr_wave_speeds = vec4(0.0);
uniform float eawr_mirror_share = 0.5;
uniform float eawr_mirror_distortion = 0.0;
uniform float eawr_below_distortion = 0.0;
void fragment() {
    vec2 first_uv = eawr_scrolled(eawr_scroll_a_rows, eawr_wave_speeds.xy);
    vec2 second_uv = eawr_scrolled(eawr_scroll_a_rows, eawr_wave_speeds.zw);
    vec3 wave = 2.0 * (texture(eawr_diffuse, first_uv).rgb + texture(eawr_diffuse, second_uv.yx).rgb - 1.0);
    vec3 surface = normalize(vec3(wave.xy, 15.0 * wave.z));
    vec3 toward_eye = eawr_in_texture(eawr_scroll_a_rows, eawr_source_direction(CAMERA_POSITION_WORLD) - eawr_water_position);
    vec3 sky = eawr_mirrored_sky(2.0 * dot(toward_eye, surface) * surface - toward_eye);
    vec2 below_uv = clamp(SCREEN_UV + 4.0 * eawr_below_distortion * wave.xy / max(-VERTEX.z, 1.0), vec2(0.0), vec2(1.0));
    // A place above the water in front of the moved pixel (a wall, a unit) is not below it: keep the pixel's own place.
    float scene_depth = texture(eawr_scene_depth, below_uv).r;
    vec4 scene_point = INV_PROJECTION_MATRIX * vec4(below_uv * 2.0 - 1.0, scene_depth, 1.0);
    if ((INV_VIEW_MATRIX * vec4(scene_point.xyz / scene_point.w, 1.0)).y > eawr_water_position.z + 0.5) {
        below_uv = SCREEN_UV;
        scene_depth = texture(eawr_scene_depth, below_uv).r;
    }
    vec3 below = textureLod(eawr_scene, below_uv, 0.0).rgb / EAWR_GROUND_SIGHT;
    // LWD-18, LWD-24: nothing solid below (a hole in the ground) shows the sky; it is not in the picture yet and has no fog of war.
    if (scene_depth <= 0.00001) below = eawr_mirrored_sky(normalize(eawr_water_position - eawr_source_direction(CAMERA_POSITION_WORLD)));
    vec3 mirrored = eawr_mirrored(SCREEN_UV + 4.0 * eawr_mirror_distortion * wave.xy / max(-VERTEX.z, 1.0),
        INV_PROJECTION_MATRIX, INV_VIEW_MATRIX, CAMERA_POSITION_WORLD, eawr_water_position.z).rgb;
    vec3 seen = eawr_water_color.rgb * mix(below, mirrored, eawr_mirror_share);
    ALBEDO = sky * seen;
    ALPHA = COLOR.a;
}
)GODOT";

// LWD-21: the sky cube along the mirrored view stands where the mirror picture holds nothing, everywhere without the picture.
constexpr std::string_view ice_water = R"GODOT(
uniform sampler2D eawr_ice_bump : filter_linear_mipmap, repeat_enable;
uniform float eawr_mirror_distortion = 0.0;
void fragment() {
    vec4 ice = texture(eawr_diffuse, eawr_scrolled(eawr_scroll_a_rows, eawr_scroll_speeds.xy));
    vec3 bump = 2.0 * texture(eawr_ice_bump, eawr_scrolled(eawr_scroll_b_rows, eawr_scroll_speeds.zw)).rgb - 1.0;
    vec3 toward_light = eawr_in_texture(eawr_scroll_a_rows, eawr_source_direction(eawr_light_direction));
    vec3 lit = 2.0 * clamp(dot(bump, toward_light), 0.0, 1.0) * eawr_light_diffuse * eawr_water_color.rgb * ice.rgb;
    vec3 surface = normalize(vec3(bump.xy * eawr_mirror_distortion, 1.0));
    vec3 toward_eye = normalize(eawr_source_direction(CAMERA_POSITION_WORLD) - eawr_water_position);
    vec3 away = 2.0 * dot(toward_eye, surface) * surface - toward_eye;
    vec4 mirrored = eawr_mirrored(SCREEN_UV + eawr_mirror_distortion * bump.xy, INV_PROJECTION_MATRIX, INV_VIEW_MATRIX,
        CAMERA_POSITION_WORLD, eawr_water_position.z);
    ALBEDO = mix(lit, mix(eawr_mirrored_sky(away), mirrored.rgb, mirrored.a), ice.a);
    ALPHA = 1.0;
}
)GODOT";

// Terrain tracks: rivers, roads and shoreline waves (TT-05..TT-09 of
// docs/behaviour/foc-river-group-selection.md). UV.x runs along the track.
constexpr std::string_view track_uniforms = R"GODOT(uniform sampler2D eawr_diffuse : filter_linear_mipmap, repeat_enable;
uniform vec4 eawr_track_flow = vec4(0.0); // xy: texture turns per second along and across; zw: 1 clamps that axis
uniform float eawr_track_time = 0.0; // TT-10: the ground's clock, never the engine's own
uniform float eawr_track_near_shift = 0.0;
uniform float eawr_track_cover_scale = 64.0;
)GODOT";
// The strip lies in the ground. The original takes its depth from a view whose
// near plane sits eawr_track_near_shift farther out and draws it before any
// object. Here it is drawn after them, so the point only moves toward the eye
// until it clears the ground around it (COLOR.r), at most as far as in the
// original. Scaling the view-space point leaves the pixel where it was.
constexpr std::string_view track_position = R"GODOT(    vec4 near_point = INV_PROJECTION_MATRIX * vec4(0.0, 0.0, 1.0, 1.0);
    vec4 far_point = INV_PROJECTION_MATRIX * vec4(0.0, 0.0, 0.0, 1.0);
    float near_plane = min(abs(near_point.z / near_point.w), abs(far_point.z / far_point.w));
    vec3 view_position = (MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz;
    float eye_height = max(CAMERA_POSITION_WORLD.y - (MODEL_MATRIX * vec4(VERTEX, 1.0)).y, 1.0);
    float clear_ground = 1.0 - (COLOR.r * eawr_track_cover_scale + 1.5) / eye_height;
    POSITION = PROJECTION_MATRIX * vec4(view_position * max(clear_ground, near_plane / (near_plane + eawr_track_near_shift)), 1.0);
)GODOT";
constexpr std::string_view track_texel = R"GODOT(    vec2 track_uv = UV + fract(eawr_track_time * eawr_track_flow.xy);
    vec2 half_texel = 0.5 / vec2(textureSize(eawr_diffuse, 0));
    track_uv = mix(track_uv, clamp(track_uv, half_texel, 1.0 - half_texel), eawr_track_flow.zw);
    vec4 texel = texture(eawr_diffuse, track_uv);
)GODOT";

} // namespace eawr::presentation::godot_backend::land_look
