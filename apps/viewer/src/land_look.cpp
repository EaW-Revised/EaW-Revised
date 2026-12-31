#include "land_look.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/assets/effect_name.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"
#include "cloud_layer_source.hpp"
#include "distance_fog_source.hpp"
#include "land_fog_shader.hpp"
#include "land_layer_files.hpp"
#include "land_look_shaders.hpp"
#include "sky_additive.hpp"
#include "legacy/sky_cube.hpp"

#include "eawr/presentation/camera/constants_source.hpp"
#include "eawr/presentation/camera/controller.hpp"
#include "eawr/presentation/space/environment_scene.hpp"
#include "eawr/presentation/ui/battle_messages.hpp"
#include "eawr/sim/replay.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <variant>

namespace eawr::presentation::godot_backend::land_look {
namespace {

[[nodiscard]] core::Result<void> fail(const std::string_view code, std::string message) {
    return core::Result<void>::failure(core::Diagnostic{
        .code = std::string(code), .severity = core::Severity::error, .message = std::move(message),
        .logical_path = std::nullopt, .line = std::nullopt, .column = std::nullopt, .source_id = std::nullopt});
}

[[nodiscard]] bool ieq(const std::string_view left, const std::string_view right) {
    return core::iequals(left, right);
}

[[nodiscard]] sim::math::Mat3x4 identity() {
    using Fixed = sim::math::Fixed;
    const Fixed zero = Fixed::from_raw(0);
    const Fixed one = Fixed::from_raw(Fixed::scale);
    sim::math::Mat3x4 result{};
    result.rows[0] = {one, zero, zero, zero};
    result.rows[1] = {zero, one, zero, zero};
    result.rows[2] = {zero, zero, one, zero};
    return result;
}

[[nodiscard]] assets::Texture flat_texture(const std::uint8_t r, const std::uint8_t g, const std::uint8_t b) {
    assets::MipLevel mip;
    mip.width = 1;
    mip.height = 1;
    mip.row_pitch = 4;
    mip.bytes = {std::byte{r}, std::byte{g}, std::byte{b}, std::byte{255}};
    assets::Texture texture;
    texture.width = 1;
    texture.height = 1;
    texture.format = assets::PixelFormat::rgba8;
    texture.mips.push_back(std::move(mip));
    return texture;
}

[[nodiscard]] std::uint32_t power_of_two_at_least(const std::uint32_t value) {
    std::uint32_t result = 1;
    while (result < value && result < (1U << 30U)) result <<= 1U;
    return result;
}

void put_u16(std::vector<std::byte>& bytes, const std::size_t offset, const double value) {
    const auto clamped = static_cast<std::uint32_t>(std::clamp(std::lround(value), 0L, 65535L));
    bytes[offset] = std::byte{static_cast<std::uint8_t>(clamped >> 8U)};
    bytes[offset + 1] = std::byte{static_cast<std::uint8_t>(clamped & 0xffU)};
}

[[nodiscard]] const assets::MaterialParameter* parameter(const assets::Submesh& submesh, const std::string_view name) {
    for (const assets::MaterialParameter& entry : submesh.parameters) {
        if (ieq(entry.name, name)) return &entry;
    }
    return nullptr;
}

[[nodiscard]] std::optional<std::string> texture_parameter(const assets::Submesh& submesh, const std::string_view name) {
    const auto* found = parameter(submesh, name);
    if (found == nullptr) return std::nullopt;
    const auto* value = std::get_if<std::string>(&found->value);
    if (value == nullptr || value->empty()) return std::nullopt;
    return *value;
}

// Bone transforms are three float4 columns for vector-left multiplication:
// element 3, 7 and 11 are the translation (assets::Bone).
using Rigid = std::array<float, 12>;
constexpr Rigid identity_rigid{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

[[nodiscard]] assets::Vec3f rigid_point(const Rigid& m, const assets::Vec3f v) {
    return {m[0] * v.x + m[1] * v.y + m[2] * v.z + m[3],
            m[4] * v.x + m[5] * v.y + m[6] * v.z + m[7],
            m[8] * v.x + m[9] * v.y + m[10] * v.z + m[11]};
}

[[nodiscard]] Rigid compose(const Rigid& parent, const Rigid& child) {
    Rigid result{};
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 4; ++column) {
            float value = 0.0F;
            for (int k = 0; k < 3; ++k) value += parent[row * 4 + k] * child[k * 4 + column];
            if (column == 3) value += parent[row * 4 + 3];
            result[row * 4 + column] = value;
        }
    }
    return result;
}

// Composes the bind chain from `bone` to the root; nullopt for a malformed
// chain.
[[nodiscard]] std::optional<Rigid> chain(const assets::Model& model, const std::int32_t bone) {
    Rigid result = identity_rigid;
    std::int32_t current = bone;
    for (std::size_t steps = 0; current >= 0; ++steps) {
        if (steps > model.bones.size() || static_cast<std::size_t>(current) >= model.bones.size()) {
            return std::nullopt;
        }
        const assets::Bone& record = model.bones[static_cast<std::size_t>(current)];
        result = compose(record.relative_transform, result);
        current = record.parent;
    }
    return result;
}

[[nodiscard]] assets::Vec3f normalized(const assets::Vec3f v) {
    const float length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (!(length > 0.0F) || !std::isfinite(length)) return {0.0F, 0.0F, 1.0F};
    return {v.x / length, v.y / length, v.z / length};
}

} // namespace

std::optional<assets::Vec3f> land_fog_colour(const vfs::Vfs& filesystem) {
    const auto document = data::load_document(filesystem, "data/xml/gameconstants.xml");
    if (!document) return std::nullopt;
    const auto& children = document.value().root.children;
    for (auto it = children.rbegin(); it != children.rend(); ++it) {
        if (!ieq(it->name, "LandFOWColor")) continue;
        data::tag_trace::used(*it);
        // Same comma-separated RGBA bytes as the other GameConstants colours.
        // Map fog modulates stored RGB. Water retains its own coverage.
        const auto colour = ui::parse_countdown_colour(it->raw_text);
        if (!colour) return std::nullopt;
        return assets::Vec3f{colour->r / 255.0F, colour->g / 255.0F, colour->b / 255.0F};
    }
    return std::nullopt;
}

namespace {

// The fog-of-war declarations and position; the multiply itself follows the ALBEDO statement or is left to the caller.
[[nodiscard]] std::string with_map_fog_inputs(std::string shader, const bool live) {
    const bool has_vertex = shader.find("void vertex() {") != std::string::npos;
    constexpr std::string_view diagnostic = R"GODOT(
uniform sampler2D eawr_fog_texture : filter_nearest, repeat_disable;

uniform vec2 eawr_fog_origin = vec2(0.0);
uniform vec2 eawr_fog_extent = vec2(1.0);
uniform vec2 eawr_fog_size = vec2(1.0);
uniform bool eawr_fog_bound = false;
varying vec3 eawr_fog_world_position;
vec3 eawr_fog_attenuation() {
    vec2 source = vec2(eawr_fog_world_position.x, -eawr_fog_world_position.z);
    vec2 uv = (source - eawr_fog_origin) / eawr_fog_extent;
    if (!eawr_fog_bound || uv.x < 0.0 || uv.y < 0.0 || uv.x >= 1.0 || uv.y >= 1.0) return vec3(0.0);

    vec2 texel = min(floor(uv * eawr_fog_size), eawr_fog_size - vec2(1.0));
    return vec3(texture(eawr_fog_texture, (texel + vec2(0.5)) / eawr_fog_size).r);
}
)GODOT";
    const std::size_t declaration_point = shader.find(has_vertex ? "void vertex() {" : "void fragment() {");
    shader.insert(declaration_point, live ? land_fog_declarations : diagnostic);
    if (has_vertex) {
        const std::size_t vertex = shader.find("void vertex() {") + std::string_view("void vertex() {\n").size();
        shader.insert(vertex, "    eawr_fog_world_position = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;\n");
    } else {
        const std::size_t vertex = shader.find("void fragment() {");
        shader.insert(vertex, "void vertex() {\n    eawr_fog_world_position = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;\n}\n");
    }
    return shader;
}

} // namespace

std::string with_map_fog(std::string shader, const bool live) {
    shader = with_map_fog_inputs(std::move(shader), live);
    const std::size_t albedo = shader.find("    ALBEDO = ");
    const std::size_t statement_end = shader.find(';', albedo);
    shader.insert(statement_end, " * eawr_fog_attenuation()");
    return shader;
}

std::string ground_with_fogs(const GodotRenderer& renderer, std::string shader, const bool map_fog, const bool live) {
    auto faded = distance_fog_source::fogged(shader, renderer.fog_curve("TerrainRenderBump.fx"));
    if (!faded) return map_fog ? with_map_fog(std::move(shader), live) : shader;
    const auto sight_curve = renderer.fog_curve("TerrainFogOfWar.fx");
    if (!map_fog) {
        // A picture without a fog-of-war grid is ground in full sight: the pass multiplies by white there and still fades.
        auto seen = distance_fog_source::with_fogged_multiply(*faded, "vec3(1.0)", sight_curve);
        return seen ? std::move(*seen) : std::move(*faded);
    }
    auto both = distance_fog_source::with_fogged_multiply(with_map_fog_inputs(*faded, live), "eawr_fog_attenuation()", sight_curve);
    return both ? std::move(*both) : with_map_fog(std::move(shader), live);
}

std::string ground_in_mirror(std::string shader) {
    constexpr std::string_view sight = "eawr_fog_attenuation()";
    const std::string choice = "(CAMERA_VISIBLE_LAYERS == " + std::to_string(GodotRenderer::mirror_layer) + "u ? vec3(1.0) : " + std::string(sight) + ")";
    // Only in the fragment stage; the text before it holds the function itself.
    for (std::size_t at = shader.find(sight, shader.find("void fragment()")); at != std::string::npos;
         at = shader.find(sight, at + choice.size())) shader.replace(at, sight.size(), choice);
    return shader;
}

std::string water_with_fogs(const GodotRenderer& renderer, std::string shader, const std::string_view effect,
    const bool map_fog, const bool live) {
    // The picture of the ground that the water shows already holds the fog of war.
    constexpr std::string_view sight = "EAWR_GROUND_SIGHT";
    if (const std::size_t at = shader.find(sight); at != std::string::npos) {
        shader.replace(at, sight.size(), map_fog ? "max(eawr_fog_attenuation(), vec3(0.02))" : "vec3(1.0)");
    }
    if (map_fog) shader = with_map_fog(std::move(shader), live);
    if (effect.empty()) return shader;
    // LWD-26: the plane's own programs are cut at 1 when the finished colour is written: after the clouds and the fog of war,
    // before the distance fog.
    if (shader.find("uniform float eawr_water_time") != std::string::npos) {
        constexpr std::string_view written = "    ALBEDO = ";
        if (const std::size_t at = shader.find(written); at != std::string::npos) {
            shader.insert(shader.find(';', at), ", vec3(0.0), vec3(1.0))");
            shader.insert(at + written.size(), "clamp(");
        }
    }
    auto faded = distance_fog_source::fogged(shader, renderer.fog_curve(effect));
    return faded ? std::move(*faded) : shader;
}

std::string terrain_shader(const bool lit, const bool relief) {
    std::string shader;
    if (lit && relief) {
        shader = "shader_type spatial;\nrender_mode ambient_light_disabled, cull_disabled;\n";
        shader += blend_inputs;
        shader += relief_layer_table;
        shader += blend_functions;
        shader += relief_functions;
        shader += R"GODOT(uniform vec3 eawr_shadow_floor = vec3(0.5);
void vertex() {
    vec3 world_position = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    eawr_source_position = vec3(world_position.x, -world_position.z, world_position.y);
    vec3 normal = eawr_corner_normal(ivec2(clamp(round(eawr_source_position.xy / eawr_grid.z), vec2(0.0), eawr_grid.xy - 1.0)));
    vec4 normal_h = vec4(normal.x, normal.z, -normal.y, 1.0);
    eawr_fill = vec3(
        dot(normal_h, eawr_sph_fill_r * normal_h),
        dot(normal_h, eawr_sph_fill_g * normal_h),
        dot(normal_h, eawr_sph_fill_b * normal_h));
}
void fragment() {
    ALBEDO = eawr_lit_ground(CAMERA_POSITION_WORLD);
}
void light() {
    DIFFUSE_LIGHT += mix(eawr_shadow_floor, vec3(1.0), ATTENUATION);
}
)GODOT";
    } else if (lit) {
        shader = "shader_type spatial;\nrender_mode ambient_light_disabled, cull_disabled;\n";
        shader += blend_inputs;
        shader += layer_table;
        shader += blend_functions;
        shader += R"GODOT(uniform mat4 eawr_sph_r;
uniform mat4 eawr_sph_g;
uniform mat4 eawr_sph_b;
uniform vec3 eawr_shadow_floor = vec3(0.5);
varying vec3 eawr_irradiance;
void vertex() {
    vec3 world_position = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    eawr_source_position = vec3(world_position.x, -world_position.z, world_position.y);
    vec3 normal_world = normalize(mat3(MODEL_MATRIX) * NORMAL);
    vec4 normal_h = vec4(normal_world, 1.0);
    eawr_irradiance = vec3(
        dot(normal_h, eawr_sph_r * normal_h),
        dot(normal_h, eawr_sph_g * normal_h),
        dot(normal_h, eawr_sph_b * normal_h));
}
void fragment() {
    ALBEDO = 2.0 * eawr_irradiance * eawr_terrain_albedo();
}
void light() {
    DIFFUSE_LIGHT += mix(eawr_shadow_floor, vec3(1.0), ATTENUATION);
}
)GODOT";
    } else {
        shader = "shader_type spatial;\nrender_mode unshaded, cull_disabled;\n";
        shader += blend_inputs;
        shader += layer_table;
        shader += blend_functions;
        shader += R"GODOT(void vertex() {
    vec3 world_position = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    eawr_source_position = vec3(world_position.x, -world_position.z, world_position.y);
}
void fragment() {
    ALBEDO = eawr_terrain_albedo();
}
)GODOT";
    }
    // MCL-01/03: the terrain's cloud shadows, off until its material sets the switch.
    const auto terms = lit && relief ? cloud_layer_source::Terms::own : cloud_layer_source::Terms::lit_colour;
    return cloud_layer_source::clouded(shader, terms, true).value_or(shader);
}

std::string track_shader(const bool lit) {
    std::string shader = "shader_type spatial;\nrender_mode ";
    shader += lit ? "ambient_light_disabled" : "unshaded";
    shader += ", cull_disabled, depth_draw_never, blend_mix;\n";
    shader += track_uniforms;
    if (!lit) {
        shader += "void vertex() {\n";
        shader += track_position;
        shader += "}\nvoid fragment() {\n";
        shader += track_texel;
        shader += "    ALBEDO = texel.rgb;\n    ALPHA = texel.a * COLOR.a;\n}\n";
        return shader;
    }
    // TT-07: both terms are made per vertex and held to 0..1; the texel times the light is doubled, the sun's highlight
    // added. The highlight strength 0.15 is the effect file's own parameter default, which the engine leaves alone.
    shader += R"GODOT(uniform mat4 eawr_sph_r;
uniform mat4 eawr_sph_g;
uniform mat4 eawr_sph_b;
uniform vec3 eawr_light_direction = vec3(0.0, 1.0, 0.0);
uniform vec3 eawr_light_specular = vec3(0.0);
uniform vec3 eawr_shadow_floor = vec3(0.5);
varying vec3 eawr_track_light;
varying vec3 eawr_track_highlight;
void vertex() {
    vec3 normal_world = normalize(mat3(MODEL_MATRIX) * NORMAL);
    vec4 normal_h = vec4(normal_world, 1.0);
    eawr_track_light = clamp(vec3(
        dot(normal_h, eawr_sph_r * normal_h),
        dot(normal_h, eawr_sph_g * normal_h),
        dot(normal_h, eawr_sph_b * normal_h)), vec3(0.0), vec3(1.0));
    vec3 toward_eye = normalize(CAMERA_POSITION_WORLD - (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz);
    float facing = max(dot(normal_world, normalize(toward_eye + eawr_light_direction)), 0.0);
    eawr_track_highlight = clamp(pow(facing, 16.0) * 0.15 * eawr_light_specular, vec3(0.0), vec3(1.0));
)GODOT";
    shader += track_position;
    shader += "}\nvoid fragment() {\n";
    shader += track_texel;
    shader += R"GODOT(    ALBEDO = min(2.0 * texel.rgb * eawr_track_light + eawr_track_highlight, vec3(1.0));
    ALPHA = texel.a * COLOR.a;
}
void light() {
    DIFFUSE_LIGHT += mix(eawr_shadow_floor, vec3(1.0), ATTENUATION);
}
)GODOT";
    return shader;
}

namespace {

// The relief textures the layers name, each file once, and the index each layer uses. A layer without one, or whose file is
// missing, takes the flat one (GRL-03).
std::vector<std::uint8_t> prepare_reliefs(PreparedTerrainBlend& prepared, const terrain::BlendMap& blend,
    const std::vector<assets::TerrainMaterial>& materials, const TextureLookup& lookup, const unsigned image_threads,
    const GodotRenderer::TextureArrayStorage storage) {
    LayerFiles files = layer_files(blend.layers, materials, &assets::TerrainMaterial::secondary_texture, lookup, image_threads, [&] {
        auto texture = lookup("Generic_Flat_B.tga");
        return texture ? std::move(*texture) : flat_texture(128, 128, 255);
    }, Sharing::names);
    prepared.flat_reliefs = files.missing;
    std::uint32_t largest = 4;
    for (const assets::Texture& texture : files.textures) largest = std::max({largest, texture.width, texture.height});
    prepared.reliefs = files.textures.size();
    prepared.relief_edge = std::min(power_of_two_at_least(largest), 1024U);
    prepared.relief_images = GodotRenderer::prepare_texture_array(std::move(files.textures), prepared.relief_edge, image_threads, storage);
    return std::move(files.index_of);
}

// One texel per grid sample for eawr_corner_normal: x and y of the normal over the sum of its parts, -1..1 as 16 bits each.
// Below the grid's rows stand those of `layers`, one texel per layer (relief_layer_table).
assets::Texture corner_normal_texture(const std::vector<assets::Vec3f>& normals, const std::uint32_t grid_width,
    const std::uint32_t grid_height, const assets::Texture& layers) {
    assets::Texture texture;
    const std::uint32_t width = std::max(grid_width, layers.width);
    texture.width = width;
    texture.height = grid_height + layers.height;
    texture.format = assets::PixelFormat::rgba8;
    assets::MipLevel mip;
    mip.width = width;
    mip.height = texture.height;
    mip.row_pitch = width * 4;
    mip.bytes.assign(static_cast<std::size_t>(width) * texture.height * 4, std::byte{0});
    for (std::size_t index = 0; index < normals.size(); ++index) {
        const assets::Vec3f& normal = normals[index];
        const double sum = std::abs(static_cast<double>(normal.x)) + std::abs(static_cast<double>(normal.y)) + normal.z;
        const std::size_t texel = (index / grid_width * width + index % grid_width) * 4;
        put_u16(mip.bytes, texel, normal.x / sum * 32767.0 + 32768.0);
        put_u16(mip.bytes, texel + 2, normal.y / sum * 32767.0 + 32768.0);
    }
    const std::vector<std::byte>& rows = layers.mips.front().bytes;
    for (std::size_t row = 0; row < layers.height; ++row) {
        std::copy_n(rows.begin() + static_cast<std::ptrdiff_t>(row * layers.width * 4), static_cast<std::ptrdiff_t>(layers.width) * 4,
            mip.bytes.begin() + static_cast<std::ptrdiff_t>((grid_height + row) * width * 4));
    }
    texture.mips.push_back(std::move(mip));
    return texture;
}

} // namespace

core::Result<PreparedTerrainBlend> prepare_terrain_blend(
    const terrain::BlendMap& blend, const std::vector<assets::TerrainMaterial>& materials, const TextureLookup& lookup,
    const unsigned image_threads, const std::vector<assets::Vec3f>& corner_normals, const GodotRenderer::TextureArrayStorage relief_storage,
    const GodotRenderer::TextureArrayStorage colour_storage) {
    using Result = core::Result<PreparedTerrainBlend>;
    const bool relief = !corner_normals.empty();
    const std::size_t samples = static_cast<std::size_t>(blend.width) * blend.height;
    if (blend.layers.empty() || blend.width < 2 || blend.height < 2 || blend.sample_layers.size() != samples
        || (!corner_normals.empty() && corner_normals.size() != samples)) {
        return Result::failure(fail("EAWR-TERRAIN-0004", "terrain blend map is empty or inconsistent").error());
    }
    PreparedTerrainBlend prepared;
    LayerFiles files = layer_files(blend.layers, materials, &assets::TerrainMaterial::primary_texture, lookup, image_threads, [] {
        auto grey = flat_texture(190, 190, 190);
        grey.mips.front().bytes[3] = std::byte{0}; // the alpha is the highlight's strength
        return grey;
    }, Sharing::pictures);
    prepared.unresolved_layers = files.missing;
    std::uint32_t largest = 64;
    for (const assets::Texture& texture : files.textures) largest = std::max({largest, texture.width, texture.height});
    const std::uint32_t edge = std::min(power_of_two_at_least(largest), 1024U);
    prepared.edge = edge;
    prepared.layer_count = blend.layers.size();
    prepared.layer_textures = files.textures.size();
    // The layer images (decompress, resize, mip chain) are the seconds of a large terrain: made here, off the renderer's thread,
    // and before the relief files are read, so the files of both are never in memory together.
    // Compressed they may cost what one unpacked picture per layer would cost, which is what this load took before they were shared.
    prepared.images = GodotRenderer::prepare_texture_array(std::move(files.textures), edge, image_threads, colour_storage, blend.layers.size());
    prepared.grid = assets::Vec4f{static_cast<float>(blend.width), static_cast<float>(blend.height), blend.cell_spacing, 0.0F};

    // One texel per cell: its layers, lowest first; and in a second block below, the corner bits of layers 0 and 1 in
    // the first byte and of 2 and 3 in the second (eawr_terrain_albedo).
    const std::uint32_t cells_x = blend.width - 1, cells_y = blend.height - 1;
    const std::size_t cell_count = static_cast<std::size_t>(cells_x) * cells_y;
    assets::Texture& cells = prepared.cells;
    cells.width = cells_x;
    cells.height = cells_y * 2;
    cells.format = assets::PixelFormat::rgba8;
    assets::MipLevel cells_mip;
    cells_mip.width = cells.width;
    cells_mip.height = cells.height;
    cells_mip.row_pitch = cells.width * 4;
    cells_mip.bytes.assign(cell_count * 2 * 4, std::byte{0});
    for (std::uint32_t row = 0; row < cells_y; ++row) {
        for (std::uint32_t column = 0; column < cells_x; ++column) {
            const terrain::CellLayers cell = terrain::table_layers(blend, column, row);
            const std::size_t texel = (static_cast<std::size_t>(row) * cells_x + column) * 4;
            for (std::size_t layer = 0; layer < cell.count; ++layer) {
                cells_mip.bytes[texel + layer] = std::byte{cell.layer[layer]};
                cells_mip.bytes[cell_count * 4 + texel + layer / 2] |= std::byte{cell.corners[layer]} << (layer % 2 * 4);
            }
        }
    }
    cells.mips.push_back(std::move(cells_mip));

    const std::vector<std::uint8_t> relief_of = relief
        ? prepare_reliefs(prepared, blend, materials, lookup, image_threads, relief_storage) : std::vector<std::uint8_t>{};
    // Row 0: tile size x16 and rotation as two 16-bit values; row 1: tilt as
    // a 16-bit value, and which texture the layer shows; row 2: tint. Both angles are wrapped into [0, 2pi). The
    // adapter decodes them with texelFetch (eawr_u16) and rebuilds
    // terrain::retail_texgen from them.
    assets::Texture& params = prepared.params;
    params.width = static_cast<std::uint32_t>(blend.layers.size());
    params.height = relief ? 5 : 3;
    params.format = assets::PixelFormat::rgba8;
    assets::MipLevel params_mip;
    params_mip.width = params.width;
    params_mip.height = params.height;
    params_mip.row_pitch = params.width * 4;
    params_mip.bytes.assign(static_cast<std::size_t>(params.width) * params.height * 4, std::byte{0});
    constexpr double two_pi = 6.283185307179586;
    const auto wrapped = [](const float angle) {
        const double turn = std::isfinite(angle) ? std::fmod(static_cast<double>(angle), two_pi) : 0.0;
        return turn < 0.0 ? turn + two_pi : turn;
    };
    for (std::size_t layer = 0; layer < blend.layers.size(); ++layer) {
        const terrain::LayerMapping& mapping = blend.layers[layer].mapping;
        const std::size_t row0 = layer * 4;
        const std::size_t row1 = (params.width + layer) * 4;
        const std::size_t row2 = (static_cast<std::size_t>(params.width) * 2 + layer) * 4;
        put_u16(params_mip.bytes, row0, static_cast<double>(mapping.tile_size) * 16.0);
        put_u16(params_mip.bytes, row0 + 2, wrapped(mapping.rotation) / two_pi * 65535.0);
        put_u16(params_mip.bytes, row1, wrapped(mapping.tilt) / two_pi * 65535.0);
        params_mip.bytes[row1 + 2] = std::byte{files.index_of[layer]};
        params_mip.bytes[row1 + 3] = std::byte{255};
        const auto channel = [](const float value) {
            return std::byte{static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0F, 1.0F) * 255.0F))};
        };
        params_mip.bytes[row2] = channel(mapping.tint.x);
        params_mip.bytes[row2 + 1] = channel(mapping.tint.y);
        params_mip.bytes[row2 + 2] = channel(mapping.tint.z);
        params_mip.bytes[row2 + 3] = std::byte{255};
        if (!relief) continue;
        // Row 3: which relief texture, and the side V lies on; row 4: the highlight's colour.
        const std::size_t row3 = (static_cast<std::size_t>(params.width) * 3 + layer) * 4;
        const std::size_t row4 = (static_cast<std::size_t>(params.width) * 4 + layer) * 4;
        params_mip.bytes[row3] = std::byte{relief_of[layer]};
        params_mip.bytes[row3 + 1] = std::cos(mapping.tilt) < 0.0F ? std::byte{255} : std::byte{0};
        const assets::Vec3f& highlight = blend.layers[layer].highlight;
        params_mip.bytes[row4] = channel(highlight.x);
        params_mip.bytes[row4 + 1] = channel(highlight.y);
        params_mip.bytes[row4 + 2] = channel(highlight.z);
    }
    params.mips.push_back(std::move(params_mip));
    if (relief) {
        prepared.corner_normals = corner_normal_texture(corner_normals, blend.width, blend.height, params);
        params.height = params.mips.front().height = 3; // all the ground needs when the card refuses the relief
        params.mips.front().bytes.resize(static_cast<std::size_t>(params.width) * params.height * 4);
    }
    return Result::success(std::move(prepared));
}

core::Result<std::vector<MaterialBinding>> register_prepared_terrain_blend(
    GodotRenderer& renderer, PreparedTerrainBlend& prepared, TerrainBlendReport& report, const GodotRenderer::PairRefusal refusal) {
    using Result = core::Result<std::vector<MaterialBinding>>;
    report.unresolved_layers += prepared.unresolved_layers;
    if (auto registered = renderer.register_prepared_texture_array("terrain-layers", prepared.images); !registered) {
        return Result::failure(registered.error());
    }
    report.layers_compressed = GodotRenderer::texture_array_storage(*prepared.images) == GodotRenderer::TextureArrayStorage::blocks;
    prepared.images.reset(); // the engine has its own copy
    if (auto registered = renderer.register_shared_texture("terrain-cell-layers", prepared.cells); !registered) {
        return Result::failure(registered.error());
    }
    if (auto registered = renderer.register_shared_texture("terrain-layer-params", prepared.params); !registered) {
        return Result::failure(registered.error());
    }
    report.layers = prepared.layer_count;
    report.layer_textures = prepared.layer_textures;
    report.layer_edge = prepared.edge;
    std::vector<MaterialBinding> bindings{
        {"eawr_layers", std::string{"shared:terrain-layers"}},
        {"eawr_cell_layers", std::string{"shared:terrain-cell-layers"}},
        {"eawr_layer_params", std::string{"shared:terrain-layer-params"}},
        {"eawr_grid", prepared.grid},
    };
    if (prepared.reliefs != 0) {
        const bool blocks = GodotRenderer::texture_array_storage(*prepared.relief_images) == GodotRenderer::TextureArrayStorage::blocks;
        const auto registered = renderer.register_shared_pair("terrain-reliefs", prepared.relief_images,
            "terrain-corner-normals", prepared.corner_normals, refusal);
        prepared.relief_images.reset();
        if (!registered) {
            report.relief_refused = registered.error().message;
            return Result::success(std::move(bindings));
        }
        // The relief ground reads the layers' values from the table of normals (relief_layer_table).
        std::erase_if(bindings, [](const MaterialBinding& binding) { return binding.name == "eawr_layer_params"; });
        bindings.push_back({"eawr_reliefs", std::string{"shared:terrain-reliefs"}});
        bindings.push_back({"eawr_corner_normals", std::string{"shared:terrain-corner-normals"}});
        report.reliefs = prepared.reliefs;
        report.relief_edge = prepared.relief_edge;
        report.flat_reliefs = prepared.flat_reliefs;
        report.relief_blocks = blocks;
    }
    return Result::success(std::move(bindings));
}

core::Result<std::vector<MaterialBinding>> register_terrain_blend(
    GodotRenderer& renderer, const terrain::BlendMap& blend,
    const std::vector<assets::TerrainMaterial>& materials, const TextureLookup& lookup, const unsigned image_threads,
    TerrainBlendReport& report, const std::vector<assets::Vec3f>& corner_normals,
    const GodotRenderer::TextureArrayStorage relief_storage, const GodotRenderer::PairRefusal refusal,
    const GodotRenderer::TextureArrayStorage colour_storage) {
    auto prepared = prepare_terrain_blend(blend, materials, lookup, image_threads, corner_normals, relief_storage, colour_storage);
    if (!prepared) return core::Result<std::vector<MaterialBinding>>::failure(prepared.error());
    return register_prepared_terrain_blend(renderer, prepared.value(), report, refusal);
}

std::optional<assets::Vec3f> toward_sun(const assets::EnvironmentDescriptor& environment) {
    std::optional<float> heading;
    std::optional<float> elevation;
    for (const assets::RawField& field : environment.fields) {
        if (field.bytes.size() != 4 || (field.id != 0x08 && field.id != 0x0b)) continue;
        float value{};
        std::uint32_t raw{};
        for (std::size_t index = 0; index < 4; ++index) {
            raw |= static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(field.bytes[index])) << (8U * index);
        }
        std::memcpy(&value, &raw, sizeof(value));
        if (!std::isfinite(value)) continue;
        if (field.id == 0x08) heading = value;
        else elevation = value;
    }
    if (!heading || !elevation) return std::nullopt;
    return assets::Vec3f{std::sin(*heading) * std::cos(*elevation),
                         -std::cos(*heading) * std::cos(*elevation), std::sin(*elevation)};
}

assets::Vec3f sky_background(const assets::EnvironmentDescriptor& environment) {
    assets::Vec3f result{0.3F, 0.3F, 1.0F};
    for (const assets::RawField& field : environment.fields) {
        if (field.id != 0x15 || field.bytes.size() != 12) continue;
        std::array<float, 3> value{};
        for (std::size_t part = 0; part < 3; ++part) {
            std::uint32_t raw{};
            for (std::size_t index = 0; index < 4; ++index) {
                raw |= static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(field.bytes[part * 4 + index])) << (8U * index);
            }
            std::memcpy(&value[part], &raw, sizeof(raw));
        }
        if (std::isfinite(value[0]) && std::isfinite(value[1]) && std::isfinite(value[2])) result = {value[0], value[1], value[2]};
    }
    return result;
}

namespace {

// The land dome form of the shared MeshAdditive sky program (sky_additive.hpp):
// the same fragment and vertex-colour arithmetic, placed like the Skydome.fx
// dome (the vertex stage keeps only the direction at eawr_sky.x of the far
// distance) and drawn only where no opaque geometry is (the dome shader's scene
// depth test). Empty when the program text does not have the expected shape.
[[nodiscard]] std::string additive_dome_program(std::string program) {
    const auto replace_once = [&](const std::string_view from, const std::string& to) {
        const std::size_t at = program.find(from);
        if (at == std::string::npos || program.find(from, at + 1) != std::string::npos) return false;
        program.replace(at, from.size(), to);
        return true;
    };
    const bool shaped =
        replace_once("render_mode unshaded, fog_disabled, cull_disabled, depth_draw_never, blend_add;",
                     "render_mode unshaded, fog_disabled, cull_disabled, depth_draw_never, blend_add, "
                     "skip_vertex_transform;")
        && replace_once("uniform vec4 eawr_sky_light_scale;\n",
                        "uniform vec4 eawr_sky_light_scale;\n"
                        "uniform sampler2D eawr_scene_depth : hint_depth_texture, filter_nearest;\n"
                        "uniform vec4 eawr_sky = vec4(0.9, 1.0, 0.0, 0.0);\n")
        && replace_once("void vertex() {\n",
                        "void vertex() {\n"
                        "    vec4 far_a = INV_PROJECTION_MATRIX * vec4(0.0, 0.0, 1.0, 1.0);\n"
                        "    vec4 far_b = INV_PROJECTION_MATRIX * vec4(0.0, 0.0, 0.0, 1.0);\n"
                        "    float far_distance = max(abs(far_a.z / far_a.w), abs(far_b.z / far_b.w));\n"
                        // LWD-25, as in dome_shader: the cameras of the sky cube see the dome without the quarter turn.
                        "    if (CAMERA_VISIBLE_LAYERS == 524288u) VERTEX = vec3(-VERTEX.z, VERTEX.y, VERTEX.x);\n"
                        "    VERTEX = mat3(VIEW_MATRIX) * (normalize(VERTEX) * far_distance * eawr_sky.x);\n")
        && replace_once("void fragment() {\n",
                        "void fragment() {\n"
                        "    if (texture(eawr_scene_depth, SCREEN_UV).r > 0.00001) discard;\n");
    return shaped ? program : std::string{};
}

} // namespace

core::Result<SkyComposition> compose_sky(
    GodotRenderer& renderer, const assets::Model& model, const TextureLookup& lookup,
    const SkyInputs& inputs, sim::AssetId& next_asset, sim::EntityId& next_entity,
    std::vector<sim::RenderInstance>& instances) {
    using Result = core::Result<SkyComposition>;
    SkyComposition result;
    // Far enough that the instance's bounds always meet the view frustum; the
    // vertex stage keeps only the direction.
    constexpr float far_out = 100000.0F;
    std::map<std::string, std::string> cloud_names;
    bool no_cloud_registered = false;
    // The space route's own classification of each surface: a MeshGloss-family
    // surface (the star-tile skies) is admitted by it with its authored values.
    const std::vector<space::SceneSurface> classified = space::scene_surfaces(model);
    const auto gloss_material = [&](const std::size_t mesh, const std::size_t submesh)
        -> const space::MeshGlossMaterial* {
        for (const space::SceneSurface& surface : classified) {
            if (surface.mesh_index == mesh && surface.submesh_index == submesh
                && surface.route == space::SceneRoute::meshgloss && surface.meshgloss) {
                return &*surface.meshgloss;
            }
        }
        return nullptr;
    };
    // A non-billboard MeshAdditive-family surface (MeshAdditive.fx/.fxo, 2x, VColor) the space
    // route admits with its authored values: the shared additive sky policy draws it.
    const auto additive_surface = [&](const std::size_t mesh, const std::size_t submesh)
        -> const space::SceneSurface* {
        for (const space::SceneSurface& surface : classified) {
            if (surface.mesh_index == mesh && surface.submesh_index == submesh
                && sky_additive::is_additive_sky_route(surface.route) && surface.meshadditive
                && surface.problem.empty() && surface.billboard == 0) {
                return &surface;
            }
        }
        return nullptr;
    };
    for (std::size_t mesh_index = 0; mesh_index < model.meshes.size(); ++mesh_index) {
        const assets::Mesh& mesh = model.meshes[mesh_index];
        for (std::size_t submesh_index = 0; submesh_index < mesh.submeshes.size(); ++submesh_index) {
            const assets::Submesh& submesh = mesh.submeshes[submesh_index];
            const std::string label = mesh.name + "/" + std::to_string(submesh_index) + " (" + submesh.shader + ")";
            const auto skip = [&](const std::string& why) {
                ++result.skipped_surfaces;
                result.skipped.push_back(label + ": " + why);
            };
            if (!mesh.visible) {
                skip("mesh is stored hidden");
                continue;
            }
            const auto placed = chain(model, mesh.bone);
            if (!placed) {
                skip("bone chain is malformed");
                continue;
            }
            const bool sun_bone = mesh.bone >= 0
                && model.bones[static_cast<std::size_t>(mesh.bone)].billboard == 7U;
            assets::Model upload;
            upload.source = model.source;
            assets::Mesh out;
            out.name = mesh.name;
            out.visible = true;
            assets::Submesh surface;
            surface.shader = submesh.shader;
            surface.indices = submesh.indices;
            assets::Texture own = flat_texture(0, 0, 0);
            std::vector<MaterialBinding> bindings{{"eawr_diffuse", std::string{"asset"}}};
            std::string program;
            RenderPass pass = RenderPass::opaque;
            std::int32_t priority = sky_dome_priority;
            const space::MeshGlossMaterial* gloss = sun_bone ? nullptr : gloss_material(mesh_index, submesh_index);
            const space::SceneSurface* additive = sun_bone ? nullptr : additive_surface(mesh_index, submesh_index);
            if ((assets::same_effect(submesh.shader, "Skydome.fx") || gloss != nullptr || additive != nullptr) && !sun_bone) {
                const assets::Vec3f centre = rigid_point(*placed, {0.0F, 0.0F, 0.0F});
                const bool skydome_effect = assets::same_effect(submesh.shader, "Skydome.fx");
                // LSD-07: a sky is an ordinary map object, so its model gets the fixed quarter turn of R-ROT-01.
                const auto turned = [&](const assets::Vec3f vector, const assets::Vec3f origin) {
                    const assets::Vec3f world = rigid_point(*placed, vector);
                    return assets::Vec3f{origin.y - world.y, world.x - origin.x, world.z - origin.z};
                };
                // The cloud weight (vertex alpha) of the lowest authored vertex.
                float lowest = std::numeric_limits<float>::max();
                float lowest_alpha = 1.0F;
                for (const assets::Vertex& vertex : submesh.vertices) {
                    assets::Vertex baked = vertex;
                    // LSD-08: the eye stands at the model's origin. The stock domes hang on a raised bone, and that height
                    // puts their cloud fade above the horizon.
                    const assets::Vec3f direction = normalized(turned(vertex.position, {0.0F, 0.0F, 0.0F}));
                    baked.position = {direction.x * far_out, direction.y * far_out, direction.z * far_out};
                    baked.normal = {-direction.x, -direction.y, -direction.z};
                    if (skydome_effect) {
                        // LSD-03: the light reads the authored normal, turned like the dome.
                        const assets::Vec3f normal = turned(vertex.normal, centre);
                        if (normal.x * normal.x + normal.y * normal.y + normal.z * normal.z > 1.0e-6F) {
                            baked.normal = normalized(normal);
                        }
                    }
                    if (direction.z < lowest) {
                        lowest = direction.z;
                        lowest_alpha = vertex.color.w;
                    }
                    surface.vertices.push_back(baked);
                }
                // Authored ground skies are open below. An overview eye
                // looks down through their open underside; mirror the mesh so
                // the terrain's surroundings use the same sky instead of the
                // viewport clear colour. Keep the source UVs at the join.
                // LSD-05: the stock domes have a skirt that reaches about 21
                // degrees below the horizon, so the mirrored fill is drawn
                // first and the authored surface covers it wherever it exists.
                // The fill carries the clouds of the dome's lower edge.
                if (surface.vertices.size() * 2 <= std::numeric_limits<std::uint16_t>::max()) {
                    const auto count = static_cast<std::uint16_t>(surface.vertices.size());
                    for (std::uint16_t index = 0; index < count; ++index) {
                        assets::Vertex lower = surface.vertices[index];
                        lower.position.z = -lower.position.z;
                        lower.normal.z = -lower.normal.z;
                        if (skydome_effect) lower.color.w *= lowest_alpha;
                        surface.vertices.push_back(lower);
                    }
                    const std::vector<std::uint16_t> authored = std::move(surface.indices);
                    surface.indices.clear();
                    surface.indices.reserve(authored.size() * 2);
                    for (std::size_t index = 0; index + 2 < authored.size(); index += 3) {
                        surface.indices.push_back(static_cast<std::uint16_t>(authored[index] + count));
                        surface.indices.push_back(static_cast<std::uint16_t>(authored[index + 2] + count));
                        surface.indices.push_back(static_cast<std::uint16_t>(authored[index + 1] + count));
                    }
                    surface.indices.insert(surface.indices.end(), authored.begin(), authored.end());
                }
                if (additive != nullptr) {
                    // The space route's additive policy (sky_additive.hpp): the authored Color and
                    // UVScrollRate with the declared TIME and LIGHT_SCALE inputs, ONE/ONE rgb, no depth
                    // write. It draws after the opaque domes (LSD-09).
                    const auto name = texture_parameter(submesh, "BaseTexture");
                    std::optional<assets::Texture> texture;
                    if (name) texture = lookup(*name);
                    if (!texture) {
                        skip("MeshAdditive BaseTexture " + name.value_or(std::string{"(none)"}) + " did not resolve");
                        continue;
                    }
                    own = std::move(*texture);
                    program = additive_dome_program(sky_additive::additive_sky_program(additive->route));
                    if (program.empty()) {
                        skip("MeshAdditive sky program has no land dome form");
                        continue;
                    }
                    bindings = sky_additive::meshadditive_bindings(*additive->meshadditive,
                                                                   space::meshadditive_default_inputs());
                    bindings.push_back({"eawr_sky", assets::Vec4f{inputs.dome_fraction, 1.0F, 0.0F, 0.0F}});
                    pass = RenderPass::transparent;
                    priority = sky_additive_priority;
                    ++result.dome_surfaces;
                } else {
                    if (const auto name = texture_parameter(submesh, "BaseTexture")) {
                        if (auto texture = lookup(*name)) own = std::move(*texture);
                    }
                    // Unauthored values take the effect's own defaults (LSD-01).
                    const auto scalar = [&submesh](const std::string_view name, const float unset) {
                        const auto* found = parameter(submesh, name);
                        const auto* value = found == nullptr ? nullptr : std::get_if<float>(&found->value);
                        return value != nullptr && std::isfinite(*value) ? *value : unset;
                    };
                    const float cloud_scale = scalar("CloudScale", 0.0025F);
                    const float cloud_scroll = scalar("CloudScrollRate", 0.0025F);
                    float has_cloud = 0.0F;
                    const auto cloud_name = texture_parameter(submesh, "CloudTexture");
                    if (const auto& name = cloud_name) {
                        auto found = cloud_names.find(*name);
                        if (found == cloud_names.end()) {
                            if (auto texture = lookup(*name)) {
                                const std::string key = "sky-cloud-" + std::to_string(cloud_names.size());
                                if (auto registered = renderer.register_shared_texture(key, *texture); !registered) {
                                    return Result::failure(registered.error());
                                }
                                found = cloud_names.emplace(*name, key).first;
                            }
                        }
                        if (found != cloud_names.end()) {
                            bindings.push_back({"eawr_clouds", "shared:" + found->second});
                            has_cloud = 1.0F;
                        } else {
                            result.skipped.push_back(label + ": cloud layer " + *name + " did not resolve; base layer only");
                        }
                    }
                    if (has_cloud == 0.0F) {
                        // The shader declares the cloud sampler whether or not the
                        // sky has a cloud layer (a star tile has none); an unbound
                        // sampler is refused, so it gets a one-texel placeholder
                        // that eawr_sky.w keeps out of the mix.
                        if (!no_cloud_registered) {
                            assets::Texture none = flat_texture(0, 0, 0);
                            none.mips.front().bytes[3] = std::byte{0};
                            if (auto registered = renderer.register_shared_texture("sky-cloud-none", none); !registered) {
                                return Result::failure(registered.error());
                            }
                            no_cloud_registered = true;
                        }
                        bindings.push_back({"eawr_clouds", std::string{"shared:sky-cloud-none"}});
                    }
                    bindings.push_back({"eawr_sky", assets::Vec4f{inputs.dome_fraction, cloud_scale, cloud_scroll, has_cloud}});
                    // A Skydome.fx surface that names a CloudTexture takes the vertex light;
                    // one that names none draws its base texture as stored (LSD-06).
                    assets::Vec4f emissive{0.0F, 0.0F, 0.0F, skydome_effect && cloud_name ? 1.0F : 0.0F};
                    if (const auto* value = parameter(submesh, "Emissive"); value != nullptr && skydome_effect) {
                        if (const auto* v4 = std::get_if<assets::Vec4f>(&value->value)) emissive = {v4->x, v4->y, v4->z, emissive.w};
                        else if (const auto* v3 = std::get_if<assets::Vec3f>(&value->value)) emissive = {v3->x, v3->y, v3->z, emissive.w};
                    }
                    bindings.push_back({"eawr_sky_emissive", emissive});
                    bindings.push_back({"eawr_effect_time", 0.0F});
                    // The clouds move only when both values are set; a still sky needs no clock.
                    if (has_cloud != 0.0F && cloud_scale != 0.0F && cloud_scroll != 0.0F) {
                        result.scrolling_assets.push_back(next_asset);
                    }
                    // A MeshGloss-family dome (the star tiles) is tinted by the space route's unlit
                    // policy, 2 * Emissive.rgb on the stored texel (MGL-07).
                    const assets::Vec3f tint
                        = gloss != nullptr ? space::unlit_meshgloss_gain(*gloss) : assets::Vec3f{1.0F, 1.0F, 1.0F};
                    bindings.push_back({"eawr_sky_tint", tint});
                    program = std::string(dome_shader);
                    pass = RenderPass::transparent;
                    ++result.dome_surfaces;
                }
            } else if (assets::same_effect(submesh.shader, "MeshAdditive.fx") && sun_bone) {
                if (!inputs.toward_sun) {
                    skip("no environment light 0 direction for the sun");
                    continue;
                }
                const auto& own_record = model.bones[static_cast<std::size_t>(mesh.bone)].relative_transform;
                const float distance = std::sqrt(own_record[3] * own_record[3] + own_record[7] * own_record[7]
                    + own_record[11] * own_record[11]);
                if (!(distance > 1.0e-3F) || !std::isfinite(distance)) {
                    skip("sun bone has no distance");
                    continue;
                }
                // The quad's two widest local axes become screen right and up.
                assets::Vec3f low{1e30F, 1e30F, 1e30F};
                assets::Vec3f high{-1e30F, -1e30F, -1e30F};
                for (const assets::Vertex& vertex : submesh.vertices) {
                    low = {std::min(low.x, vertex.position.x), std::min(low.y, vertex.position.y),
                           std::min(low.z, vertex.position.z)};
                    high = {std::max(high.x, vertex.position.x), std::max(high.y, vertex.position.y),
                            std::max(high.z, vertex.position.z)};
                }
                const std::array<float, 3> extent{high.x - low.x, high.y - low.y, high.z - low.z};
                std::array<int, 3> order{0, 2, 1};
                std::stable_sort(order.begin(), order.end(),
                    [&](const int left, const int right) { return extent[static_cast<std::size_t>(left)]
                        > extent[static_cast<std::size_t>(right)]; });
                const int first = std::min(order[0], order[1]);
                const int second = std::max(order[0], order[1]);
                const auto axis = [](const assets::Vec3f& v, const int which) {
                    return which == 0 ? v.x : (which == 1 ? v.y : v.z);
                };
                for (const assets::Vertex& vertex : submesh.vertices) {
                    assets::Vertex local = vertex;
                    // Source (a, 0, b) uploads as render (a, b, 0).
                    local.position = {axis(vertex.position, first), 0.0F, axis(vertex.position, second)};
                    surface.vertices.push_back(local);
                }
                // Two unreferenced far vertices keep the instance's bounds in view.
                for (const float sign : {-1.0F, 1.0F}) {
                    assets::Vertex bound;
                    bound.position = {sign * far_out, sign * far_out, sign * far_out};
                    surface.vertices.push_back(bound);
                }
                if (const auto name = texture_parameter(submesh, "BaseTexture")) {
                    if (auto texture = lookup(*name)) own = std::move(*texture);
                }
                assets::Vec4f color{1.0F, 1.0F, 1.0F, 1.0F};
                if (const auto* value = parameter(submesh, "Color")) {
                    if (const auto* v4 = std::get_if<assets::Vec4f>(&value->value)) color = *v4;
                    else if (const auto* v3 = std::get_if<assets::Vec3f>(&value->value)) color = {v3->x, v3->y, v3->z, 1.0F};
                }
                const assets::Vec3f toward = normalized(*inputs.toward_sun);
                bindings.push_back({"eawr_sun_color", color});
                bindings.push_back({"eawr_sun", assets::Vec4f{toward.x, toward.z, -toward.y, distance}});
                bindings.push_back({"eawr_sun_limit", inputs.dome_fraction * 0.95F});
                program = std::string(sun_shader);
                pass = RenderPass::transparent;
                priority = sky_additive_priority; // added onto the dome (LSD-09)
                ++result.sun_surfaces;
            } else {
                std::string why = sun_bone ? "mode-7 bone without a MeshAdditive surface" : "shader has no sky adapter";
                for (const space::SceneSurface& surface : classified) {
                    if (surface.mesh_index == mesh_index && surface.submesh_index == submesh_index
                        && surface.route == space::SceneRoute::meshgloss && !surface.problem.empty()) {
                        why = "MeshGloss-family surface refused: " + surface.problem;
                    }
                }
                skip(why);
                continue;
            }
            out.submeshes.push_back(std::move(surface));
            upload.meshes.push_back(std::move(out));
            const MaterialDescription material{
                .schema_version = MaterialDescription::current_schema_version,
                .route = MaterialRoute::modern_spatial,
                .pass = pass,
                .program = std::move(program),
                .technique = {},
                .pass_name = {},
                .bindings = std::move(bindings),
                .own_program_only = true, // the dome's vertices are made for dome_shader: directions, turned and mirrored
            };
            if (auto uploaded = renderer.upload(next_asset, upload, own, material); !uploaded) {
                return Result::failure(uploaded.error());
            }
            // A dome that encloses the scene must not shadow it.
            renderer.set_casts_shadows(next_asset, false);
            if (auto ordered = renderer.set_material_priority(next_asset, priority); !ordered) return Result::failure(ordered.error());
            instances.push_back({next_entity++, next_asset++, identity()});
        }
    }
    return Result::success(std::move(result));
}

std::optional<WaterLook> parse_water_look(const std::string_view text) noexcept {
    for (const WaterLook look : {WaterLook::standard, WaterLook::stand_in, WaterLook::none, WaterLook::soft_shore, WaterLook::waves,
             WaterLook::mirror}) {
        if (text == water_look_name(look)) return look;
    }
    return std::nullopt;
}

std::string_view water_look_name(const WaterLook look) noexcept {
    switch (look) {
    case WaterLook::standard: return "standard";
    case WaterLook::none: return "none";
    case WaterLook::soft_shore: return "0";
    case WaterLook::waves: return "1";
    case WaterLook::mirror: return "2";
    case WaterLook::stand_in: break;
    }
    return "stand-in";
}

WaterRefusal parse_water_refusal(const std::string_view text) noexcept {
    return text == "refused" ? WaterRefusal::picture : text == "refused-tile" ? WaterRefusal::tile
        : text == "refused-setup" ? WaterRefusal::setup : WaterRefusal::none;
}

WaterLook drawn_water_look(const WaterLook wanted, const std::optional<terrain::WaterPlane>& plane) noexcept {
    if (wanted != WaterLook::standard) return wanted;
    return plane && plane->family != 2 && plane->family != 3 ? WaterLook::mirror : WaterLook::soft_shore;
}

WaterLook cheaper_water_look(const WaterLook look, const std::uint32_t family) noexcept {
    // Lava has one program at every step, and ice one without the mirror picture.
    if (family == 2) return WaterLook::stand_in;
    if (look == WaterLook::mirror) return family == 3 ? WaterLook::soft_shore : WaterLook::waves;
    return look == WaterLook::waves && family != 3 ? WaterLook::soft_shore : WaterLook::stand_in;
}

namespace {

struct WaterMaterial final {
    std::string program;
    assets::Texture texture;
    std::vector<MaterialBinding> bindings;
    std::vector<GodotRenderer::BindingTexture> textures;
};

[[nodiscard]] assets::Vec4f rows_of(const terrain::ScrollRows& rows) {
    return {rows.u[0], rows.u[1], rows.v[0], rows.v[1]};
}

// The material of the plane at its own steps: LWD-20 for water, LWD-21 for ice, LWD-22 for lava.
[[nodiscard]] WaterMaterial water_material(const terrain::WaterPlane& plane, const TextureLookup& lookup,
    const WaterLook look, const assets::Vec3f sky_colour) {
    // R-18: a texture without a name is white.
    const auto texture = [&lookup](const std::string& name) {
        auto found = name.empty() ? std::optional<assets::Texture>{} : lookup(name);
        return found ? std::move(*found) : flat_texture(255, 255, 255);
    };
    const bool lava = plane.family == 2;
    const bool ice = plane.family == 3;
    const bool mirror = !lava && look == WaterLook::mirror;
    const bool waves = !lava && !ice && (look == WaterLook::waves || mirror);
    const terrain::ScrollRows first = terrain::scroll_rows(plane.scrolls[0]);
    const terrain::ScrollRows second = terrain::scroll_rows(plane.scrolls[1]);
    WaterMaterial result;
    result.program = "shader_type spatial;\nrender_mode unshaded, cull_disabled, depth_draw_always, blend_mix;\n";
    result.program += "uniform sampler2D eawr_diffuse : filter_linear_mipmap, repeat_enable;\nuniform vec4 eawr_water_color = vec4(1.0);";
    result.program += water_scroll;
    result.program += source_direction;
    if (lava || ice) result.program += water_light_uniforms;
    if (ice || waves) {
        constexpr std::string_view marker = "@SKY_CUBE_UV@";
        std::string sky(water_sky);
        result.program += sky.replace(sky.find(marker), marker.size(), legacy::sky_cube::glsl_lookup);
    }
    if (ice || waves) result.program += mirror ? mirror_picture : no_mirror_picture;
    result.program += lava ? lava_water : ice ? ice_water : waves ? waves_water : soft_shore_water;
    result.bindings = {{"eawr_water_color", assets::Vec4f{plane.color.x, plane.color.y, plane.color.z, plane.alpha}},
        {"eawr_scroll_a_rows", rows_of(first)}, {"eawr_scroll_b_rows", rows_of(second)},
        {"eawr_scroll_speeds", assets::Vec4f{first.per_second[0], first.per_second[1], second.per_second[0], second.per_second[1]}}};
    if (ice || waves) result.bindings.push_back({"eawr_sky_background", sky_colour});
    const auto extra = [&result, &texture](const char* name, const std::string& file) {
        result.bindings.push_back({name, std::string{"asset"}});
        result.textures.push_back({name, texture(file)});
    };
    if (lava) {
        result.texture = texture(plane.bump_texture);
        extra("eawr_crust", plane.base_texture);
        extra("eawr_crust_bump", plane.third_texture);
    } else if (ice) {
        result.texture = texture(plane.bump_texture);
        extra("eawr_ice_bump", plane.base_texture);
        result.bindings.push_back({"eawr_mirror_distortion", plane.mirror_distortion});
    } else if (waves) {
        // LWD-06: the first record twice, its direction turned by an eighth of a circle to either side.
        constexpr float eighth = 0.785398163F;
        terrain::TextureScroll scroll = plane.scrolls[0];
        scroll.direction = plane.scrolls[0].direction + eighth;
        const terrain::ScrollRows left = terrain::scroll_rows(scroll);
        scroll.direction = plane.scrolls[0].direction - eighth;
        const terrain::ScrollRows right = terrain::scroll_rows(scroll);
        result.texture = texture(plane.bump_texture);
        result.bindings.push_back({"eawr_wave_speeds",
            assets::Vec4f{left.per_second[0], left.per_second[1], right.per_second[0], right.per_second[1]}});
        result.bindings.push_back({"eawr_mirror_share", plane.mirror_share});
        result.bindings.push_back({"eawr_mirror_distortion", plane.mirror_distortion});
        result.bindings.push_back({"eawr_below_distortion", plane.below_distortion});
    } else {
        result.texture = texture(plane.base_texture);
    }
    return result;
}

} // namespace

std::optional<GodotRenderer::MirrorPicture> mirror_for(const vfs::Vfs& filesystem, const assets::Map& map,
    const assets::ObjectTypeCatalog& types, const std::uint32_t edge) {
    const auto plane = terrain::water_plane(map);
    if (!plane || plane->family == 2 || !map.terrain || map.terrain->width < 2 || map.terrain->height < 2) return std::nullopt;
    GodotRenderer::MirrorPicture result;
    result.height = plane->height;
    result.empty_places = plane->family == 3;
    // Source (x, y) is render (x, -z).
    for (const assets::Mesh& tile : terrain::water_model(*plane, map, false, terrain::water_tile).meshes) {
        result.pieces.push_back({tile.bounds_min.x, -tile.bounds_max.y, tile.bounds_max.x, -tile.bounds_min.y});
    }
    if (result.pieces.empty()) return std::nullopt;
    if (edge != 0) {
        result.edge = edge;
    } else if (const auto document = data::load_document(filesystem, "data/xml/gameconstants.xml")) {
        const auto& children = document.value().root.children;
        for (auto it = children.rbegin(); it != children.rend(); ++it) {
            if (!ieq(it->name, "Water_Render_Target_Resolution")) continue;
            data::tag_trace::used(*it);
            const std::size_t first = it->raw_text.find_first_of("0123456789");
            std::uint32_t value{};
            if (first != std::string::npos && std::from_chars(it->raw_text.data() + first, it->raw_text.data() + it->raw_text.size(), value).ec
                    == std::errc{}) result.edge = value;
            break;
        }
    }
    // The best detail level, as everywhere in our picture.
    constexpr std::uint32_t best_detail = 4;
    for (const assets::ObjectTypeRef& type : types.entries)
        if (type.mirrored_from_detail && *type.mirrored_from_detail <= best_detail) result.types.insert(core::to_lower(type.logical_name));
    return result;
}

core::Result<WaterComposition> compose_water(
    GodotRenderer& renderer, const assets::Map& map, const terrain::Mesh& mesh,
    const TextureLookup& lookup, sim::AssetId& next_asset, sim::EntityId& next_entity,
    std::vector<sim::RenderInstance>& instances, const bool lit, const float time,
    const bool diagnostic_fog, const std::optional<assets::Vec3f> live_fog, const lighting::EffectCloudReaders* clouds,
    const WaterLook wanted, const assets::Vec3f sky_colour, const WaterRefusal check) {
    using Result = core::Result<WaterComposition>;
    const bool fog = diagnostic_fog || live_fog.has_value();
    WaterComposition result;
    result.plane = terrain::water_plane(map);
    WaterLook look = drawn_water_look(wanted, result.plane);
    // What the renderer holds of the plane's step that is tried: all of it goes back when a later part of the step is refused.
    std::vector<sim::AssetId> tried;
    bool refuse_setup = false;
    // R-FOG-09: `effect` picks the distance fog's curve; empty (a track) keeps the program out of that fog.
    const auto upload = [&](const assets::Model& model, const assets::Texture& texture, std::string program,
                            const std::string_view effect, std::vector<MaterialBinding> bindings,
                            const std::int32_t priority,
                            const std::span<const GodotRenderer::BindingTexture> textures = {}) -> core::Result<void> {
        MaterialDescription material{
            .schema_version = MaterialDescription::current_schema_version,
            .route = MaterialRoute::modern_spatial,
            .pass = RenderPass::transparent,
            .program = water_with_fogs(renderer, std::move(program), effect, fog, live_fog.has_value()),
            .technique = {},
            .pass_name = {},
            .bindings = std::move(bindings),
        };
        if (std::none_of(material.bindings.begin(), material.bindings.end(),
                [](const MaterialBinding& binding) { return binding.name == "eawr_diffuse"; })) {
            material.bindings.push_back({"eawr_diffuse", std::string{"asset"}});
        }
        if (live_fog) material.bindings.push_back({"eawr_land_fog_rgb", *live_fog});
        if (auto uploaded = renderer.upload(next_asset, model, texture, material, textures); !uploaded) return uploaded;
        tried.push_back(next_asset);
        if (refuse_setup) return fail("water_check", "refused after the upload, for a check");
        if (fog) {
            if (auto declared = renderer.declare_fog_consumer(next_asset); !declared) return declared;
        }
        if (auto ordered = renderer.set_material_priority(next_asset, priority); !ordered) return ordered;
        renderer.set_casts_shadows(next_asset, false);
        instances.push_back({next_entity++, next_asset++, identity()});
        return core::Result<void>::success();
    };
    // R-12: the family picks the effect; the mounted file of that effect decides (MCL-08). The original's own does not read them.
    const auto shaded_by_clouds = [&](std::string& program) {
        if (clouds == nullptr || result.plane->family == 2 || !clouds->reads(water_effect(result.plane->family))) return;
        // MCL-08: before the fog, reflections and tint included.
        if (auto darkened = cloud_layer_source::clouded(program, cloud_layer_source::Terms::lit_colour)) program = std::move(*darkened);
    };
    // A refused program (a mod's texture, cloud or fog step) must not end the load: the next cheaper step takes its place, and
    // the even sheet below comes last.
    bool waves_shared = false;
    while (result.plane && look != WaterLook::stand_in && look != WaterLook::none) {
        // In the blended pass like the stand-in, ice and lava too (opacity 1): the order with silhouettes, tracks and units stays.
        // Waves read the picture already drawn. The engine copies it once in a frame that draws such a material and not at all in
        // another, so the waves are cut into tiles with bounds of their own; the other looks stay one object.
        const bool tiled = (look == WaterLook::waves || look == WaterLook::mirror) && result.plane->family != 2 && result.plane->family != 3;
        assets::Model model = terrain::water_model(*result.plane, map, false, tiled ? terrain::water_tile : terrain::water_block);
        if (model.meshes.empty()) break;
        WaterMaterial water = water_material(*result.plane, lookup, look, sky_colour);
        shaded_by_clouds(water.program);
        renderer.set_water_time(time);
        std::vector<assets::Model> pieces;
        core::Result<void> uploaded = core::Result<void>::success();
        if (tiled) {
            // One texture for all tiles, and for both steps with waves.
            if (!waves_shared) uploaded = renderer.register_shared_texture("water-waves", water.texture);
            waves_shared = static_cast<bool>(uploaded);
            water.texture = flat_texture(255, 255, 255);
            water.bindings.push_back({"eawr_diffuse", std::string{"shared:water-waves"}});
            for (assets::Mesh& tile : model.meshes) {
                pieces.push_back({});
                pieces.back().source = model.source;
                pieces.back().meshes.push_back(std::move(tile));
            }
        } else {
            pieces.push_back(std::move(model));
        }
        const std::size_t before = instances.size();
        tried.clear();
        for (std::size_t index = 0; uploaded && index < pieces.size(); ++index) {
            const bool checked = look == WaterLook::mirror && index == 1;
            refuse_setup = checked && check == WaterRefusal::setup;
            const sim::AssetId asset = next_asset;
            uploaded = checked && check == WaterRefusal::tile ? fail("water_check", "refused before the upload, for a check")
                : upload(pieces[index], water.texture, water.program, water_effect(result.plane->family),
                    water.bindings, water_priority, water.textures);
            next_asset = asset + 1;
        }
        refuse_setup = false;
        if (!uploaded) {
            // No submission shows these any more, and at step 2 their materials read a mirror picture that is about to go.
            for (const sim::AssetId asset : tried) static_cast<void>(renderer.release(asset));
            if (result.refused.empty()) result.refused = "step " + std::string(water_look_name(look)) + ": " + core::format_diagnostic(uploaded.error());
            look = cheaper_water_look(look, result.plane->family);
            instances.resize(before);
            continue;
        }
        result.moving = true;
        result.plane_pieces = pieces.size();
        result.plane_drawn = true;
        break;
    }
    result.look = look;
    if (result.plane && look == WaterLook::stand_in) {
        const terrain::WaterPlane& plane = *result.plane;
        // One quad over the terrain extent plus a margin, at the authored
        // height; the base texture repeats every 256 units.
        const float margin = 0.25F * std::max(mesh.bounds_max.x - mesh.bounds_min.x,
                                              mesh.bounds_max.y - mesh.bounds_min.y);
        const std::array<assets::Vec2f, 4> corners{{
            {mesh.bounds_min.x - margin, mesh.bounds_min.y - margin},
            {mesh.bounds_max.x + margin, mesh.bounds_min.y - margin},
            {mesh.bounds_max.x + margin, mesh.bounds_max.y + margin},
            {mesh.bounds_min.x - margin, mesh.bounds_max.y + margin}}};
        assets::Submesh surface;
        surface.shader = "eawr-water-plane";
        for (const assets::Vec2f& corner : corners) {
            assets::Vertex vertex;
            vertex.position = {corner.x, corner.y, plane.height};
            vertex.normal = {0.0F, 0.0F, 1.0F};
            vertex.texcoord[0] = {corner.x / 256.0F, corner.y / 256.0F};
            surface.vertices.push_back(vertex);
        }
        surface.indices = {0, 1, 2, 0, 2, 3};
        assets::Model model;
        model.source = map.source;
        assets::Mesh water_mesh;
        water_mesh.name = "water-plane";
        water_mesh.visible = true;
        water_mesh.submeshes.push_back(std::move(surface));
        model.meshes.push_back(std::move(water_mesh));
        // LWD-24: ground does not hide the sheet where it has holes, so there it lies only where the original's water is seen.
        if (map.terrain && terrain::has_holes(*map.terrain)) model = terrain::water_model(plane, map, true);
        std::optional<assets::Texture> base;
        if (!plane.base_texture.empty()) base = lookup(plane.base_texture);
        // Lava's authored colour is black; its texture carries the look.
        const bool lava = plane.family == 2;
        const assets::Vec4f color = lava ? assets::Vec4f{1.0F, 1.0F, 1.0F, 1.0F}
            : assets::Vec4f{plane.color.x, plane.color.y, plane.color.z, plane.alpha};
        std::string program(water_shader);
        shaded_by_clouds(program);
        if (!model.meshes.empty()) {
            if (auto uploaded = upload(model, base ? std::move(*base) : flat_texture(40, 60, 80), std::move(program),
                    water_effect(plane.family),
                    {{"eawr_water_color", color}}, water_priority); !uploaded) {
                return Result::failure(uploaded.error());
            }
            result.plane_pieces = 1;
            result.plane_drawn = true;
        }
    }
    const terrain::Rivers authored = terrain::visible_rivers(map);
    // TT-06, TT-09: no water tint, no cloud shadows and no distance fog on a track.
    const std::string track_program = track_shader(lit);
    result.rivers_skipped = authored.skipped;
    for (const terrain::TrackPass pass : {terrain::TrackPass::track, terrain::TrackPass::water_decoration}) {
        for (const terrain::River& river : authored.rivers) {
            if (terrain::track_pass(river) != pass) continue;
            assets::Model model = terrain::river_model(river, map);
            if (pass == terrain::TrackPass::track) model = terrain::cover_ground(model, river.strip.size(), map);
            if (model.meshes.empty()) {
                ++result.rivers_skipped;
                continue;
            }
            const sim::AssetId asset = next_asset;
            std::optional<assets::Texture> texture;
            if (!river.texture.empty()) texture = lookup(river.texture);
            if (auto uploaded = upload(model, texture ? std::move(*texture) : flat_texture(70, 90, 100), track_program, {},
                    {{"eawr_track_flow", assets::Vec4f{river.flow, river.cross_flow,
                         river.clamp_along ? 1.0F : 0.0F, river.clamp_across ? 1.0F : 0.0F}},
                     {"eawr_track_time", time},
                     // TT-08: only the track pass moves its near plane.
                     {"eawr_track_near_shift", pass == terrain::TrackPass::track ? 0.3F : 0.0F},
                     {"eawr_track_cover_scale", terrain::track_cover_scale}},
                    pass == terrain::TrackPass::track ? ground_track_priority : water_track_priority); !uploaded) {
                return Result::failure(uploaded.error());
            }
            if (river.flow != 0.0F || river.cross_flow != 0.0F) result.track_clock_assets.push_back(asset);
            ++result.rivers_drawn;
            if (pass == terrain::TrackPass::water_decoration) ++result.water_decoration_tracks_drawn;
            else ++result.terrain_tracks_drawn;
        }
    }
    if (result.plane_drawn || result.rivers_drawn != 0) {
        result.status = "approximate";
        result.cause = (result.refused.empty() ? std::string{} : "a program of the plane was refused (" + result.refused + "); ")
            + std::string(result.moving
            ? look == WaterLook::mirror && result.plane->family != 2 ? "the plane draws the original's rules with a mirror picture; "
            : "the plane draws a cheaper step of the original's rules, without a mirror picture; "
            : "no TerrainWater technique is translated: the plane uses the header colour and alpha; ")
            + "terrain tracks use their authored strip, opacity and flow under the map's lights";
    } else {
        result.status = "absent";
        result.cause = result.rivers_skipped != 0
            ? "the active river records could not be built"
            : "the map declares no water plane or terrain tracks";
    }
    return Result::success(std::move(result));
}

core::Result<TacticalDefault> tactical_default(
    const vfs::Vfs& filesystem, const assets::Map& map, const terrain::Mesh& mesh,
    const std::uint32_t width, const std::uint32_t height, const TacticalRequest& request) {
    using Result = core::Result<TacticalDefault>;
    constexpr std::string_view tactical_path = "data/xml/tacticalcameras.xml";
    constexpr std::string_view constants_path = "data/xml/gameconstants.xml";
    auto tactical_bytes = filesystem.open(tactical_path);
    if (!tactical_bytes) return Result::failure(tactical_bytes.error());
    auto constants_bytes = filesystem.open(constants_path);
    if (!constants_bytes) return Result::failure(constants_bytes.error());
    const auto hash = [](const std::vector<std::byte>& bytes) {
        return sim::sha256_hex(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
    };
    TacticalDefault result;
    result.tactical_xml_sha256 = hash(tactical_bytes.value());
    const std::string constants_hash = hash(constants_bytes.value());
    auto loaded = camera::load_constants(
        {tactical_bytes.value(), tactical_path, result.tactical_xml_sha256},
        {constants_bytes.value(), constants_path, constants_hash}, camera::Mode::land);
    if (!loaded) return Result::failure(loaded.error());
    const camera::Constants& constants = loaded.value().constants;

    // The zoom whose solved distance is Distance_Default (distance grows with
    // zoom), unless one is requested.
    float zoom = 1.0F;
    if (request.zoom) {
        zoom = std::clamp(*request.zoom, camera::min_zoom, camera::max_zoom);
    } else {
        float low = camera::min_zoom;
        float high = camera::max_zoom;
        for (int step = 0; step < 40; ++step) {
            const float middle = 0.5F * (low + high);
            auto solved = camera::solve(constants, middle);
            if (!solved) return Result::failure(solved.error());
            if (solved.value().distance < constants.distance_default) low = middle;
            else high = middle;
        }
        zoom = high;
    }
    const float yaw = request.yaw_degrees.value_or(constants.yaw_default);

    // Target: the requested point, else the first Player_0 spawn marker, else
    // the terrain centre.
    std::array<float, 2> target{(mesh.bounds_min.x + mesh.bounds_max.x) * 0.5F,
                                (mesh.bounds_min.y + mesh.bounds_max.y) * 0.5F};
    result.target_origin = "terrain_centre";
    if (request.target) {
        target = *request.target;
        result.target_origin = "requested";
    } else {
        const std::uint32_t marker = assets::object_type_crc("Player_0_Spawn_Point_Marker");
        for (const assets::Placement& placement : map.placements) {
            if (placement.type_crc && *placement.type_crc == marker && placement.position) {
                target = {placement.position->x, placement.position->y};
                result.target_origin = "player_0_spawn_marker";
                break;
            }
        }
    }
    // Terrain height under the target (Location_Follows_Terrain).
    float ground = 0.0F;
    if (map.terrain && map.terrain->width >= 2 && map.terrain->height >= 2
        && map.terrain->samples.size() == static_cast<std::size_t>(map.terrain->width) * map.terrain->height) {
        const assets::Terrain& source = *map.terrain;
        const float gx = std::clamp(target[0] / source.cell_spacing, 0.0F, static_cast<float>(source.width - 1));
        const float gy = std::clamp(target[1] / source.cell_spacing, 0.0F, static_cast<float>(source.height - 1));
        const auto x0 = std::min(static_cast<std::uint32_t>(gx), source.width - 2);
        const auto y0 = std::min(static_cast<std::uint32_t>(gy), source.height - 2);
        const float fx = gx - static_cast<float>(x0);
        const float fy = gy - static_cast<float>(y0);
        const auto at = [&](const std::uint32_t x, const std::uint32_t y) {
            return static_cast<float>(source.samples[static_cast<std::size_t>(y) * source.width + x].height_sample)
                * source.height_scale;
        };
        ground = (at(x0, y0) * (1.0F - fx) + at(x0 + 1, y0) * fx) * (1.0F - fy)
            + (at(x0, y0 + 1) * (1.0F - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
    }
    result.target_source = {target[0], target[1], ground};
    camera::SourceTargetBounds bounds;
    bounds.min_x = mesh.bounds_min.x;
    bounds.max_x = mesh.bounds_max.x;
    bounds.min_y = mesh.bounds_min.y;
    bounds.max_y = mesh.bounds_max.y;
    bounds.logical_path = map.source.logical_path;
    bounds.source_id = "terrain-extent";
    bounds.authority = "project-authored";
    auto controller = camera::BoundedTacticalController::create(constants, bounds,
        {target[0], ground, -target[1]}, zoom, yaw, width, height);
    if (!controller) return Result::failure(controller.error());
    const camera::TacticalFrame& frame = controller.value().frame();
    result.camera.width = frame.width;
    result.camera.height = frame.height;
    result.camera.vertical_fov_degrees = frame.vertical_fov_degrees;
    result.camera.near_plane = frame.near_plane;
    result.camera.far_plane = frame.far_plane;
    result.camera.eye = frame.eye;
    result.camera.target = frame.target;
    result.camera.up = frame.up;
    result.zoom = zoom;
    result.yaw_degrees = yaw;
    result.distance = controller.value().state().distance;
    result.pitch_degrees = controller.value().state().pitch_degrees;
    return Result::success(std::move(result));
}

} // namespace eawr::presentation::godot_backend::land_look
