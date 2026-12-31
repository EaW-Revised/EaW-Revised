#include "eawr/assets/asset_degrade.hpp"
#include "eawr/presentation/animation/degraded_clips.hpp"
#include "eawr/assets/memory.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../revised_layer.hpp"
#include "../sky_dome_shader.hpp"
#include "eawr/core/ascii.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/json_text.hpp"
#include "galactic_mode_internal.hpp"
#include "distance_fade.hpp"
#include "station_hover.hpp"
#include "battle_content.hpp"
#include "family_textures.hpp"
#include "galactic_texture_chain.hpp"
#include "galactic_texture_name.hpp"
#include "galactic_surface_note.hpp"
#include "galactic_surface_lod.hpp"
#include "galaxy_asset_ahead.hpp"
#include "texture_volumes.hpp"
#include "viewer_path.hpp"
#include "model_preview.hpp"
#include "mesh_detail_setting.hpp"
#include "settings_store.hpp"
#include "planet_thumbnail_model.hpp"
#include "planet_effect_defaults.hpp"
#include "shader_activation_owner.hpp"

#include "eawr/core/sha256.hpp"
#include "eawr/assets/effect_name.hpp"
#include "eawr/core/text.hpp"
#include "eawr/mods/game_layout.hpp"
#include "eawr/presentation/camera/constants_source.hpp"
#include "eawr/presentation/model_upload.hpp"
#include "eawr/presentation/space/environment_scene.hpp"
#include "eawr/presentation/space/space.hpp"
#include "eawr/scene/scene.hpp"

#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <pugixml.hpp>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <sstream>
#include <unordered_set>
#include <utility>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace galactic_detail {
namespace {

using eawr::viewer::galactic::PlanetEffectDefaults;
using eawr::viewer::galactic::bind_planet_atmosphere;
using eawr::viewer::galactic::mounted_planet_defaults;

// Unshaded vertex colour: ALBEDO is the stored value (docs/rendering.md).
constexpr std::string_view overlay_shader = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, depth_draw_opaque;
void fragment() {
    ALBEDO = COLOR.rgb;
}
)GODOT";

[[nodiscard]] char fold(const char value) noexcept {
    return static_cast<char>(core::ascii_lower(static_cast<unsigned char>(value)));
}

[[nodiscard]] bool ieq(const std::string_view left, const std::string_view right) noexcept {
    return core::iequals(left, right);
}

void synchronize_zoom_rotation(assets::Animation& clip) {
    // WGP-04 / WGUI-60/62, U-10: retain the owner's continuous overview
    // spin on matching focused bones. Retail mismatch handling is unverified.
    // Share the spin relative to each first pose, preserving authored rest
    // orientation (different mesh-local bases can compensate it), offsets,
    // scale, visibility and unrelated parts. Presentation-only seam.
    const auto multiply = [](const assets::Vec4f& a, const assets::Vec4f& b) {
        return assets::Vec4f{a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y,
            a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x,
            a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w,
            a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z};
    };
    for (auto& track : clip.tracks) {
        const auto tag = track.bone_name.find("_ALT1");
        if (tag == std::string::npos || (tag + 5 < track.bone_name.size()
            && track.bone_name[tag + 5] >= '0' && track.bone_name[tag + 5] <= '9')) continue;
        auto overview_name = track.bone_name;
        overview_name.replace(tag, 5, "_ALT0");
        const auto overview = std::find_if(clip.tracks.begin(), clip.tracks.end(),
            [&](const auto& candidate) { return candidate.bone_name == overview_name; });
        if (overview == clip.tracks.end() || overview->samples.size() != track.samples.size() || track.samples.empty()) continue;
        const auto first = overview->samples.front().rotation;
        const float norm = first.x*first.x + first.y*first.y + first.z*first.z + first.w*first.w;
        if (norm == 0.0F) continue; // The player reports invalid authored rotations.
        const auto reference = multiply(assets::Vec4f{-first.x/norm, -first.y/norm, -first.z/norm, first.w/norm},
            track.samples.front().rotation);
        track.rotation_interpolation = overview->rotation_interpolation;
        for (std::size_t frame = 0; frame < track.samples.size(); ++frame)
            track.samples[frame].rotation = multiply(overview->samples[frame].rotation, reference);
    }
}

// The scene's texture rule is the shared resolver's (#6771 row 4, galactic_texture_name.hpp).
[[nodiscard]] std::optional<std::string> probe_texture(const vfs::Vfs& filesystem, const std::string_view name) {
    return eawr::viewer::galactic::scene_texture_path(filesystem, name);
}

// WGP-01: the same data-driven lighting drives Planet.fx and all legacy surfaces. Without game data the synthetic fixture uses
// a neutral axis.
[[nodiscard]] space::EnvironmentEffectInputs galaxy_effect_inputs(const presentation::lighting::Environment& environment) {
    space::EnvironmentEffectInputs inputs;
    inputs.id = "galactic-light-0";
    inputs.time_seconds = 0.0F;
    inputs.light_scale = {1.0F, 1.0F, 1.0F, 1.0F};
    const auto direction = environment.lights[0].direction;
    inputs.light_direction = space::render_from_source({-direction.x, -direction.y, -direction.z});
    inputs.ambient_light = {0.05F, 0.05F, 0.05F};
    inputs.diffuse_light = {0.5F, 0.5F, 0.5F};
    inputs.specular_light = {0.0F, 0.0F, 0.0F};
    return inputs;
}

// The material one surface of a galaxy model is drawn with and the textures it names. The upload and the texture read-ahead's plan
// both read it here, so the read-ahead offers exactly what the upload will ask for.
struct SurfaceMaterial final {
    MaterialDescription material;
    std::vector<std::pair<std::string, std::string>> declared; // binding, declared texture name
    const scene::LegacySelector* legacy_selector{};            // set for a legacy-effect surface
    std::string skip;                                          // not empty: the surface cannot be drawn, and why
};

// Whether no layer ships a file for this effect (ALDEFAULT-01).
[[nodiscard]] bool missing_effect(const vfs::Vfs& filesystem, const std::string_view shader) {
    scene::AssetAccess access{};
    access.exists = [&](const std::string_view path) { return static_cast<bool>(filesystem.stat(path)); };
    return scene::missing_material_effect(access, shader);
}

// ALDEFAULT-01: a surface no adapter draws, whose effect is in no mounted file (source or compiled), draws the built-in
// opaque green placeholder instead of nothing. A mounted effect without an adapter stays skipped.
[[nodiscard]] std::optional<SurfaceMaterial> missing_effect_plan(const vfs::Vfs& filesystem, const space::SceneSurface& surface) {
    if (surface.route != space::SceneRoute::unsupported || !missing_effect(filesystem, surface.shader)) return std::nullopt;
    const auto& selector = scene::missing_effect_selector();
    SurfaceMaterial result;
    result.material.schema_version = MaterialDescription::current_schema_version;
    result.material.route = MaterialRoute::legacy_effect;
    result.material.pass = RenderPass::opaque;
    result.material.program = std::string(selector.program);
    result.material.technique = std::string(selector.technique);
    result.material.pass_name = std::string(selector.pass);
    return result;
}

// The surface hangs on a mode-6 billboard bone: the sunlight glow (a planet's glow quad or atmosphere ring).
[[nodiscard]] bool surface_takes_sunlight(const assets::Model& model, const space::SceneSurface& surface) noexcept {
    return surface.mesh_bone >= 0 && static_cast<std::size_t>(surface.mesh_bone) < model.bones.size()
        && galactic_view::billboard_takes_sunlight(model.bones[static_cast<std::size_t>(surface.mesh_bone)].billboard);
}

[[nodiscard]] SurfaceMaterial plan_surface_material(const assets::Model& model, const space::SceneSurface& surface,
                                                    const space::EnvironmentEffectInputs& inputs,
                                                    const PlanetEffectDefaults& defaults) {
    SurfaceMaterial result{
        MaterialDescription{
            .schema_version = MaterialDescription::current_schema_version,
            .route = MaterialRoute::modern_spatial,
            .pass = RenderPass::opaque,
            .program = {},
            .technique = {},
            .pass_name = {},
            .bindings = {},
        },
        {},
        nullptr,
        {},
    };
    // PS-09: galaxy nebula surfaces use the same authored material plan as space environments.
    const std::string alias = defaults.mounted ? scene::mounted_effect_alias(*defaults.mounted, surface.shader) : std::string();
    const bool mounted_planet = surface.route == space::SceneRoute::planet && !alias.empty();
    if ((surface.route == space::SceneRoute::planet && !mounted_planet) || surface.route == space::SceneRoute::nebula) {
        const space::EnvironmentEffectPlan plan = space::plan_environment_effect(
            model, surface.mesh_index, surface.submesh_index, surface.route == space::SceneRoute::planet ? "galaxy_scroll" : "t0", inputs);
        if (plan.status != space::EnvironmentEffectStatus::ready) {
            result.skip = "plan " + std::string(space::to_string(plan.status)) + ": " + plan.detail;
            return result;
        }
        result.material = plan.material;
        result.declared = plan.textures;
        if (surface.route == space::SceneRoute::planet && !legacy::bindings::find(result.material, "CloudScrollRate")) {
            if (!defaults.cloud_scroll_rate) { result.skip = "mounted planet effect has no readable cloud rate default"; return result; }
            result.material.bindings.push_back({"CloudScrollRate", *defaults.cloud_scroll_rate});
        }
        // GPR-01: a model that omits the atmosphere fields takes the mounted effect's declared defaults, as the effect does. The
        // rim factor needs both fields: Atmosphere is bound only when AtmospherePower is too, else no rim (plan_atmosphere_bindings).
        if (surface.route == space::SceneRoute::planet) bind_planet_atmosphere(result.material, defaults);
        return result;
    }
    // A Skydome.fx surface (a galaxy model's star sphere) is drawn with the plain sky program: BaseTexture unlit, the
    // cloud layer not drawn. The lit two-layer program of the space sky waits for a galaxy picture (skydome-effect.md).
    if (surface.route == space::SceneRoute::skydome) {
        if (surface.base_texture.empty()) {
            result.skip = "the Skydome.fx surface declares no BaseTexture";
            return result;
        }
        result.material.program = std::string(skydome_sky_shader);
        result.material.bindings.push_back({"eawr_diffuse", std::string{"asset"}});
        result.declared.emplace_back("BaseTexture", surface.base_texture);
        return result;
    }
    // MeshAdditiveEmissive.fx is a mod effect (the mod ships it compiled only): its additive blend is drawn with the
    // MeshAdditive adapter and its Emissive value is not read. Approximated, unverified (docs/behaviour/walks/gc-presentation.md, WGP-02a).
    const scene::LegacySelector* selector = scene::find_legacy_selector(
        assets::same_effect(surface.shader, "MeshAdditiveEmissive.fx") ? std::string_view("MeshAdditive.fx")
            : alias.empty() ? std::string_view(surface.shader) : std::string_view(alias));
    // CEM-30: alDefault has an adapter for a mod that ships the file. Without the file the name is a missing effect, which gets
    // the placeholder (missing_effect_plan).
    if (selector != nullptr && selector->program == legacy::al_default::family.program
        && (defaults.mounted == nullptr || missing_effect(*defaults.mounted, surface.shader))) selector = nullptr;
    result.legacy_selector = selector;
    if (selector == nullptr) {
        result.skip = "no legacy selector for " + surface.shader;
        return result;
    }
    result.material.route = MaterialRoute::legacy_effect;
    result.material.pass = selector->transparent ? RenderPass::transparent : RenderPass::opaque;
    result.material.program = std::string(selector->program);
    result.material.technique = std::string(selector->technique);
    result.material.pass_name = std::string(selector->pass);
    // MT-07: a sunlight glow drawn by the mounted MeshAdditive effect takes that effect's anisotropic sampling.
    if (defaults.glow_anisotropic && assets::same_effect(surface.shader, "MeshAdditive.fx")
        && surface_takes_sunlight(model, surface))
        result.material.technique = "t0_anisotropic";
    for (const assets::MaterialParameter& parameter : model.meshes[surface.mesh_index].submeshes[surface.submesh_index].parameters)
        result.material.bindings.push_back({parameter.name, parameter.value});
    if (legacy::samples_base_texture(result.material)) result.declared.emplace_back("BaseTexture", surface.base_texture);
    return result;
}

[[nodiscard]] bool surface_reads_clock(const space::SceneRoute route, const MaterialDescription& material) {
    if (route == space::SceneRoute::nebula) return true;
    if (material.route == MaterialRoute::legacy_effect) return legacy::reads_effect_time(material);
    if (route != space::SceneRoute::planet) return false;
    return legacy::bindings::scalar_or(material, "CloudScrollRate", 0.0F) != 0.0F;
}

// legacy #6726: the chain policy of a declared binding. BaseTexture: the effect's policy (planets: the plain colour chain, as
// every environment texture; a sunlight glow: MT-06); the other planet-plan textures take the plain chain too.
[[nodiscard]] scene::TextureProcessing declared_processing(const SurfaceMaterial& planned, const space::SceneRoute route,
                                                           const std::string_view binding, const bool sunlight_glow) {
    const bool base = ieq(binding, "BaseTexture");
    return base || route == space::SceneRoute::planet
        ? galactic_base_processing(planned.legacy_selector, base && sunlight_glow) : scene::TextureProcessing::none;
}

// The family textures of a legacy-effect surface that the effect samples as tangent-space normal maps (only for an effect that chains).
[[nodiscard]] std::vector<std::string> normal_map_names(const SurfaceMaterial& planned) {
    std::vector<std::string> normal_maps;
    if (planned.legacy_selector != nullptr && texture_processing_for(*planned.legacy_selector) != scene::TextureProcessing::none)
        for (const std::string_view slot : normal_binding_names(*planned.legacy_selector)) {
            const MaterialBinding* binding = legacy::bindings::find(planned.material, slot);
            if (const auto* named = binding == nullptr ? nullptr : std::get_if<std::string>(&binding->value))
                normal_maps.push_back(*named);
        }
    return normal_maps;
}

[[nodiscard]] scene::TextureProcessing family_processing(const SurfaceMaterial& planned, const space::SceneRoute route,
                                                         const std::string_view name,
                                                         const std::vector<std::string>& normal_maps) {
    return planned.legacy_selector == nullptr ? scene::TextureProcessing::none
        : galactic_family_processing(*planned.legacy_selector, name, normal_maps, route == space::SceneRoute::planet);
}

[[nodiscard]] PlanetEffectDefaults mounted_defaults(const vfs::Vfs& filesystem) {
    PlanetEffectDefaults result = mounted_planet_defaults(filesystem);
    result.mounted = &filesystem;
    return result;
}

// The texture read-ahead's plan: what the upload will ask for, per surface, in the order it asks.
class GalaxyTexturePlanner final : public GalaxyAssetAhead::TexturePlanner {
public:
    GalaxyTexturePlanner(const vfs::Vfs& filesystem, space::EnvironmentEffectInputs inputs)
        : filesystem_(&filesystem), inputs_(std::move(inputs)), defaults_(mounted_defaults(filesystem)) {}
    [[nodiscard]] std::vector<GalaxyAssetAhead::TextureWant> wants(const assets::Model& model) const override {
        std::vector<GalaxyAssetAhead::TextureWant> result;
        for (const space::SceneSurface& surface : space::scene_surfaces(model)) {
            const SurfaceMaterial planned = plan_surface_material(model, surface, inputs_, defaults_);
            if (!planned.skip.empty()) continue;
            bool resolved = true;
            for (const auto& [binding, name] : planned.declared) {
                const auto path = probe_texture(*filesystem_, name);
                if (!path) { resolved = false; break; } // the upload skips the surface here
                result.push_back({*path, declared_processing(planned, surface.route, binding, surface_takes_sunlight(model, surface))});
            }
            if (!resolved || planned.material.route != MaterialRoute::legacy_effect) continue;
            const auto normal_maps = normal_map_names(planned);
            static_cast<void>(family_binding_textures(planned.material, [&](const std::string_view name) -> std::optional<assets::Texture> {
                if (const auto path = probe_texture(*filesystem_, name))
                    result.push_back({*path, family_processing(planned, surface.route, name, normal_maps)});
                return std::nullopt;
            }));
        }
        return result;
    }

private:
    const vfs::Vfs* filesystem_;
    space::EnvironmentEffectInputs inputs_;
    PlanetEffectDefaults defaults_;
};

// Q24 render instance matrix from a source-basis affine.
[[nodiscard]] std::optional<sim::math::Mat3x4> instance_matrix(const space::Affine& source) {
    const space::Affine render = space::render_affine(source);
    sim::math::Mat3x4 result{};
    constexpr double fixed_scale = static_cast<double>(sim::math::Fixed::scale);
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            const double value = static_cast<double>(render[row * 4 + column]) * fixed_scale;
            if (!std::isfinite(value) || std::abs(value) > 1.0e12) return std::nullopt;
            result.rows[row][column] = sim::math::Fixed::from_raw(static_cast<std::int64_t>(std::llround(value)));
        }
    }
    return result;
}

// R-ROT-01 / WGP-02c / GHUD-S78: every planet object, on the world layer or behind it (the galaxy backdrop), and its
// authored attachments share the fixed model-space quarter turn before uniform scale and translation.
[[nodiscard]] std::optional<sim::math::Mat3x4> planet_matrix(const galactic_view::Vec3& position,
    const float scale, const bool turned) {
    if (turned) return instance_matrix({0.0F, -scale, 0.0F, position.x, scale, 0.0F, 0.0F, position.y,
        0.0F, 0.0F, scale, position.z});
    return instance_matrix({scale, 0.0F, 0.0F, position.x, 0.0F, scale, 0.0F, position.y,
                            0.0F, 0.0F, scale, position.z});
}

// GFC-47: preserve the anchor translation while turning the unit-scale model.
[[nodiscard]] std::optional<sim::math::Mat3x4> station_matrix(const galactic_view::Vec3& at, float angle) {
    const float cosine = std::cos(angle), sine = std::sin(angle);
    return instance_matrix({cosine, -sine, 0.0F, at.x, sine, cosine, 0.0F, at.y,
        0.0F, 0.0F, 1.0F, at.z});
}

// WGP-09: the cursor's columns are X = (0, 0, 1) x Z, Y = Z x X and Z toward the eye, each
// normalized, at unit scale on the planet. A camera straight above the planet has no X; draw nothing.
[[nodiscard]] std::optional<sim::math::Mat3x4> cursor_matrix(const galactic_view::Vec3& at, const assets::Vec3f& eye) {
    const auto normalized = [](const assets::Vec3f value) -> std::optional<assets::Vec3f> {
        const float length = std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
        if (!std::isfinite(length) || length <= 0.0F) return std::nullopt;
        return assets::Vec3f{value.x / length, value.y / length, value.z / length};
    };
    const auto z = normalized({eye.x - at.x, eye.y - at.y, eye.z - at.z});
    const auto x = z ? normalized({-z->y, z->x, 0.0F}) : std::nullopt;
    const auto y = x ? normalized({z->y * x->z - z->z * x->y, z->z * x->x - z->x * x->z, z->x * x->y - z->y * x->x})
                     : std::nullopt;
    if (!y) return std::nullopt;
    return instance_matrix({x->x, y->x, z->x, at.x, x->y, y->y, z->y, at.y, x->z, y->z, z->z, at.z});
}

[[nodiscard]] std::array<float, 3> render(const galactic_view::Vec3& source) {
    return galactic_view::render_point(source);
}

void ring(std::vector<Overlay::Vertex>& lines, const galactic_view::Vec3& centre, const float radius,
          const galactic_view::Rgb& colour) {
    constexpr int segments = 40;
    for (int index = 0; index < segments; ++index) {
        const float a = 2.0F * std::numbers::pi_v<float> * static_cast<float>(index) / static_cast<float>(segments);
        const float b = 2.0F * std::numbers::pi_v<float> * static_cast<float>(index + 1) / static_cast<float>(segments);
        lines.push_back({render({centre.x + radius * std::cos(a), centre.y + radius * std::sin(a), centre.z}), colour});
        lines.push_back({render({centre.x + radius * std::cos(b), centre.y + radius * std::sin(b), centre.z}), colour});
    }
}

// An octahedron: the skeleton's fleet marker.
void diamond(std::vector<Overlay::Vertex>& triangles, const galactic_view::Vec3& centre, const float size,
             const galactic_view::Rgb& colour) {
    const galactic_view::Vec3 points[6] = {
        {centre.x + size, centre.y, centre.z}, {centre.x - size, centre.y, centre.z},
        {centre.x, centre.y + size, centre.z}, {centre.x, centre.y - size, centre.z},
        {centre.x, centre.y, centre.z + size * 1.5F}, {centre.x, centre.y, centre.z - size * 1.5F}};
    constexpr int faces[8][3] = {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4}, {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};
    for (const auto& face : faces) {
        // Upper faces full colour, lower faces darker, so the marker reads as solid.
        const float shade = face[2] == 4 ? 1.0F : 0.55F;
        for (const int corner : face) {
            triangles.push_back({render(points[corner]), {colour.r * shade, colour.g * shade, colour.b * shade}});
        }
    }
}

// A UV sphere: the placeholder for a planet without a drawable model.
void sphere(std::vector<Overlay::Vertex>& triangles, const galactic_view::Vec3& centre, const float radius,
            const galactic_view::Rgb& colour) {
    constexpr int rings = 12;
    constexpr int sectors = 24;
    const auto point = [&](const int ring_index, const int sector) {
        const float theta = std::numbers::pi_v<float> * static_cast<float>(ring_index) / static_cast<float>(rings);
        const float phi = 2.0F * std::numbers::pi_v<float> * static_cast<float>(sector) / static_cast<float>(sectors);
        return galactic_view::Vec3{centre.x + radius * std::sin(theta) * std::cos(phi),
                                   centre.y + radius * std::sin(theta) * std::sin(phi),
                                   centre.z + radius * std::cos(theta)};
    };
    for (int ring_index = 0; ring_index < rings; ++ring_index) {
        // Darker towards the bottom, so the flat colour still reads as a ball.
        const float shade = 1.0F - 0.6F * static_cast<float>(ring_index) / static_cast<float>(rings);
        const galactic_view::Rgb tint{colour.r * shade, colour.g * shade, colour.b * shade};
        for (int sector = 0; sector < sectors; ++sector) {
            const auto a = point(ring_index, sector);
            const auto b = point(ring_index + 1, sector);
            const auto c = point(ring_index + 1, sector + 1);
            const auto d = point(ring_index, sector + 1);
            for (const auto& corner : {a, b, c, a, c, d}) triangles.push_back({render(corner), tint});
        }
    }
}

[[nodiscard]] RID add_surface(RenderingServer& rendering, const RID& material, const std::vector<Overlay::Vertex>& vertices,
                              const RenderingServer::PrimitiveType primitive) {
    PackedVector3Array positions;
    PackedColorArray colours;
    positions.resize(static_cast<int64_t>(vertices.size()));
    colours.resize(static_cast<int64_t>(vertices.size()));
    for (std::size_t index = 0; index < vertices.size(); ++index) {
        const Overlay::Vertex& vertex = vertices[index];
        positions.set(static_cast<int64_t>(index), Vector3(vertex.position[0], vertex.position[1], vertex.position[2]));
        colours.set(static_cast<int64_t>(index), Color(vertex.colour.r, vertex.colour.g, vertex.colour.b, 1.0F));
    }
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = positions;
    arrays[Mesh::ARRAY_COLOR] = colours;
    const RID mesh = rendering.mesh_create();
    rendering.mesh_add_surface_from_arrays(mesh, primitive, arrays);
    rendering.mesh_surface_set_material(mesh, 0, material);
    return mesh;
}

} // namespace

std::optional<std::string> resolve_texture(const vfs::Vfs& filesystem, const std::string_view name) {
    return probe_texture(filesystem, name);
}

std::string json(const std::string_view value) {
    return eawr::core::json_quote(value);
}

std::string utf8(const String& value) {
    const CharString converted = value.utf8();
    return std::string(converted.get_data(), converted.length());
}

std::string hash_bytes(const std::span<const std::byte> bytes) {
    return core::sha256_hex(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
}

bool Overlay::build(const RID& scenario, const std::vector<Vertex>& lines, const std::vector<Vertex>& triangles) {
    // Live snapshot refreshes replace geometry; retain no handles from the previous overlay.
    release();
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (rendering == nullptr || !scenario.is_valid()) return false;
    shader_ = rendering->shader_create();
    rendering->shader_set_code(shader_, String(std::string(overlay_shader).c_str()));
    material_ = rendering->material_create();
    rendering->material_set_shader(material_, shader_);
    if (!lines.empty()) {
        line_mesh_ = add_surface(*rendering, material_, lines, RenderingServer::PRIMITIVE_LINES);
        line_instance_ = rendering->instance_create2(line_mesh_, scenario);
        line_vertices_ = lines.size();
    }
    if (!triangles.empty()) {
        triangle_mesh_ = add_surface(*rendering, material_, triangles, RenderingServer::PRIMITIVE_TRIANGLES);
        triangle_instance_ = rendering->instance_create2(triangle_mesh_, scenario);
        triangle_vertices_ = triangles.size();
    }
    return true;
}

void Overlay::release() {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (rendering == nullptr) return;
    for (RID* rid : {&line_instance_, &triangle_instance_, &line_mesh_, &triangle_mesh_, &material_, &shader_}) {
        if (rid->is_valid()) rendering->free_rid(*rid);
        *rid = RID();
    }
    line_vertices_ = 0;
    triangle_vertices_ = 0;
}

} // namespace galactic_detail

using namespace galactic_detail;

bool GalacticMode::State::mount() {
    if (options.setup_content) {
        const auto& setup = *options.setup_content;
        if (!setup.filesystem || !setup.catalog || setup.profile.empty()) {
            failure = "the campaign setup content snapshot is incomplete";
            return false;
        }
    }
    if (options.game_root.empty() && options.mod_root.empty()) return true;  // placeholders only
    const auto folders = mods::game_folders(options.game_root);
    const std::filesystem::path expansion = folders.expansion / "Data";
    const std::filesystem::path base = folders.base / "Data";
    if (!std::filesystem::is_directory(base)) {
        failure = "the galactic mode needs a game root with GameData/Data";
        return false;
    }
    std::vector<std::pair<std::string, std::filesystem::path>> roots;
    if (!options.mod_root.empty()) {
        if (!std::filesystem::is_directory(expansion)) {
            failure = "the Remake profile requires corruption/Data";
            return false;
        }
        profile = "remake";
        for (const auto& layer : vfs::mod_chain_roots(options.mod_root)) roots.push_back(layer);
        roots.emplace_back("expansion", expansion);
    } else {
        profile = std::filesystem::is_directory(expansion) ? "foc" : "eaw";
        if (profile == "foc") roots.emplace_back("expansion", expansion);
    }
    roots.emplace_back("base", base);
    mount_revised_layer(roots);
    content_folders.clear();
    for (const auto& root : roots) content_folders.push_back(ViewerPath::utf8(root.second.parent_path()));
    auto chain = vfs::resolve_manifest_chain(roots);
    if (!chain) {
        failure = core::format_diagnostic(chain.error());
        return false;
    }
    std::vector<std::string> requested_layers;
    for (const auto& manifest : chain.value()) requested_layers.push_back(manifest.mount.layer_id);
    if (options.setup_content) {
        const auto& setup = *options.setup_content;
        if (setup.matches_chain(options.game_root, options.mod_root, profile, requested_layers)) {
            filesystem = setup.filesystem;
            audio_catalog = setup.catalog;
            layers = setup.layers;
            shader_generation = setup.shader_generation;
            shader_receipt = setup.shader_receipt;
            shaders_settled = setup.shaders_settled;
            return true;
        }
        core::gc_load::trace.mark("gc.mount.content_chain_mismatch");
    }
    std::vector<vfs::MountSpec> specs;
    for (auto& manifest : chain.value()) {
        layers.push_back(manifest.mount.layer_id);
        specs.push_back(std::move(manifest.mount));
    }
    auto mounted = vfs::Vfs::mount(specs);
    if (!mounted) {
        failure = core::format_diagnostic(mounted.error());
        return false;
    }
    filesystem = std::make_shared<const vfs::Vfs>(std::move(mounted.value()));
    return true;
}

bool GalacticMode::State::load_camera_constants() {
    if (!filesystem) return true; // Stock values for the synthetic fixture.
    const auto bytes = filesystem->open("data/xml/gameconstants.xml");
    if (!bytes) { failure = core::format_diagnostic(bytes.error()); return false; }
    pugi::xml_document document;
    const auto parsed = document.load_buffer(bytes.value().data(), bytes.value().size(),
        pugi::parse_default | pugi::parse_doctype);
    if (!parsed) { failure = "galactic camera constants XML could not be parsed"; return false; }
    for (const auto node : document.children()) {
        if (node.type() == pugi::node_doctype) { failure = "galactic camera constants forbid a document type"; return false; }
    }
    const auto root = document.document_element();
    if (!ieq(root.name(), "GameConstants")) { failure = "galactic camera constants require GameConstants"; return false; }
    galactic_view::CameraConstants loaded;
    presentation::camera::StrategicScrollConstants strategic;
    int strategic_found = 0;
    std::set<std::string> seen;
    for (const auto node : root.children()) {
        const std::string_view tag = node.name();
        float* scalar = nullptr;
        galactic_view::Vec3* vector = nullptr;
        if (ieq(tag, "Strategic_Min_Scroll_Speed")) { scalar = &strategic.min_speed; ++strategic_found; }
        else if (ieq(tag, "Strategic_Max_Scroll_Speed")) { scalar = &strategic.max_speed; ++strategic_found; }
        else if (ieq(tag, "Strategic_Edge_Scroll_Region")) { scalar = &strategic.edge_region; ++strategic_found; }
        else if (ieq(tag, "Strategic_Offscreen_Scroll_Region")) { scalar = &strategic.offscreen_region; ++strategic_found; }
        else if (ieq(tag, "Galactic_Scroll_Plane")) scalar = &loaded.scroll_plane;
        else if (ieq(tag, "Galactic_Right_Button_Scroll_Speed_Factor")) scalar = &loaded.right_scroll_factor;
        else if (ieq(tag, "GMC_InitialPitchAngleDegrees")) scalar = &loaded.initial_pitch;
        else if (ieq(tag, "GMC_ZoomedPitchAngleDegrees")) scalar = &loaded.focused_pitch;
        else if (ieq(tag, "GMC_InitialPullbackDistance")) scalar = &loaded.initial_pullback;
        else if (ieq(tag, "GMC_ZoomedPullbackPlanetRadiusFraction")) scalar = &loaded.focused_pullback;
        else if (ieq(tag, "GMC_ZoomedPositionOffsetPlanetRadiusFractions")) vector = &loaded.focused_offset;
        else if (ieq(tag, "GMC_ZoomTime")) scalar = &loaded.zoom_seconds;
        else if (ieq(tag, "GMC_Battle_Zoom_Time")) scalar = &loaded.battle_zoom_seconds;
        else if (ieq(tag, "GMC_Battle_Fade_Time")) scalar = &loaded.battle_fade_seconds;
        else if (ieq(tag, "Galactic_Zoom_Light_Level")) scalar = &loaded.focused_light;
        else if (ieq(tag, "Galactic_Zoom_In_Light_Angle")) vector = &loaded.in_angles;
        else if (ieq(tag, "Galactic_Zoom_In_Station_Rotation")) scalar = &orbit_hud.rotation_rate;
        else if (ieq(tag, "Galactic_Zoom_Out_Light_Angle")) vector = &loaded.out_angles;
        else continue; // Other constants belong to their consumers.
        std::string folded;
        for (const char character : tag) folded.push_back(fold(character));
        if (!seen.insert(folded).second) { failure = "duplicate galactic camera constant " + std::string(tag); return false; }
        std::string text;
        for (const auto child : node.children()) {
            if (child.type() != pugi::node_pcdata && child.type() != pugi::node_cdata) {
                failure = "galactic camera constant is not text: " + std::string(tag); return false;
            }
            text += child.value();
        }
        std::replace(text.begin(), text.end(), ',', ' ');
        std::istringstream input(text);
        input.imbue(std::locale::classic());
        bool valid = scalar ? static_cast<bool>(input >> *scalar) : static_cast<bool>(input >> vector->x >> vector->y >> vector->z);
        input >> std::ws;
        valid = valid && input.eof() && (scalar ? std::isfinite(*scalar)
            : std::isfinite(vector->x) && std::isfinite(vector->y) && std::isfinite(vector->z));
        if (!valid) { failure = "invalid galactic camera constant " + std::string(tag); return false; }
    }
    if (!(loaded.zoom_seconds > 0.0F && loaded.initial_pullback > 0.0F && loaded.focused_pullback > 0.0F)
        || loaded.right_scroll_factor < 0.0F || loaded.focused_light < 0.0F
        || loaded.initial_pitch <= -90.0F || loaded.initial_pitch >= 0.0F
        || loaded.focused_pitch <= -90.0F || loaded.focused_pitch >= 0.0F) {
        failure = "galactic camera constants have an invalid domain"; return false;
    }
    const auto tactical_bytes = filesystem->open("data/xml/tacticalcameras.xml");
    if (!tactical_bytes) { failure = core::format_diagnostic(tactical_bytes.error()); return false; }
    const auto tactical_hash = hash_bytes(tactical_bytes.value());
    const auto constants_hash = hash_bytes(bytes.value());
    auto edge_constants = presentation::camera::load_constants(
        {tactical_bytes.value(), "data/xml/tacticalcameras.xml", tactical_hash},
        {bytes.value(), "data/xml/gameconstants.xml", constants_hash}, presentation::camera::Mode::space);
    if (!edge_constants) { failure = core::format_diagnostic(edge_constants.error()); return false; }
    edge_scroll_constants = std::move(edge_constants.value().constants);
    strategic_scroll_constants.reset();
    if (strategic_found == 4) {
        // The original uses these as authored (WGUI-140: min above max is a falling slope, a negative region is just a number):
        // only what the arithmetic cannot take is left out, and then the project pan stays; a mod never fails the load here.
        const bool usable = std::isfinite(strategic.min_speed) && std::isfinite(strategic.max_speed)
            && std::isfinite(strategic.edge_region) && std::isfinite(strategic.offscreen_region) && strategic.offscreen_region > 0.0F;
        if (usable) {
            strategic.acceleration = edge_scroll_constants->scroll_acceleration_factor;
            strategic.deceleration = edge_scroll_constants->scroll_deceleration_factor;
            strategic_scroll_constants = strategic;
        } else {
            godot::UtilityFunctions::push_warning("EAWR galactic: the Strategic_* scroll constants are not usable (the off-screen region must be above zero); the project pan stays");
        }
    }
    camera_constants = loaded;
    constants_sha256 = constants_hash;
    return true;
}

bool GalacticMode::State::upload_models() {
    if (filesystem) {
        const auto* saved = ActiveSettings::get();
        const auto selected = eawr::viewer::mesh_detail_setting(*filesystem, saved ? saved->video.detail_level : 3);
        apply_texture_detail(eawr::viewer::texture_mip_levels(*filesystem));
        if (selected) mesh_detail = *selected;
        else UtilityFunctions::printerr("EAWR load note: MeshDetail unavailable; project fallback uses the most detailed level");
    }
    // Detail timers (presentation only, nothing saved or hashed): the summed wall time of each kind of work the loader's thread
    // does in this phase, written as one span each when the phase ends. The kinds do not overlap.
    struct Detail final {
        using Clock = std::chrono::steady_clock;
        Clock::time_point start{Clock::now()};
        Clock::duration model_take{}, texture_take{}, gpu{};
        std::size_t models{}, textures{};
        ~Detail() {
            const auto emit = [&](const char* name, const Clock::duration total) { core::gc_load::trace.span(name, start, start + total); };
            emit("gc.upload_models.model_take", model_take);
            emit("gc.upload_models.texture_take", texture_take);
            emit("gc.upload_models.gpu_upload", gpu);
            core::gc_load::trace.mark("gc.upload_models.counts.models=" + std::to_string(models) + ".textures=" + std::to_string(textures));
        }
    } detail;
    const auto timed = [](Detail::Clock::duration& total, auto&& work) {
        const auto begin = Detail::Clock::now();
        struct Add final { Detail::Clock::duration& total; Detail::Clock::time_point begin; ~Add() { total += Detail::Clock::now() - begin; } } add{total, begin};
        return work();
    };
    // The read-ahead (models and textures with their chain) ends with this phase, whichever way it ends.
    struct Finish final {
        std::shared_ptr<GalaxyAssetAhead> ahead;
        ~Finish() { if (ahead) ahead->finish(); }
    } read_ahead{asset_ahead};
    if (asset_ahead) asset_ahead->start();
    std::map<std::string, std::size_t> by_path;
    using SharedTexture = std::shared_ptr<const assets::Texture>;
    std::map<std::string, SharedTexture> textures;
    sim::AssetId next_asset = 1;
    // Census runs only: every 12th distinct model, sample where the upload phase holds its memory.
    std::size_t marked_bucket = std::numeric_limits<std::size_t>::max();
    const auto sample_memory = [&] {
        if (!MemoryAttribution::enabled() || models.size() / 12 == marked_bucket) return;
        marked_bucket = models.size() / 12;
        std::uint64_t texture_bytes = 0;
        for (const auto& entry : textures) texture_bytes += assets::payload_capacity(*entry.second).texture_payload_bytes;
        MemoryAttribution::load_detail("gc.upload_models", models.size(), texture_bytes);
    };
    std::size_t chained_by_upload = 0; // legacy #6726: textures this thread gave a chain (none while the read-ahead runs)
    double chain_seconds = 0.0;        // and the wall time that took
    // legacy #6726: a mod texture that stops above 1x1 gets its chain once per path and policy, at scene load (never per frame; on
    // the read-ahead's threads when they run); a complete chain is untouched. The same file wanted with two policies is two entries.
    const auto load_texture = [&](const std::string_view declared, std::string& logical,
                                  const scene::TextureProcessing processing) -> SharedTexture {
        const auto path = probe_texture(*filesystem, declared);
        if (!path) return {};
        logical = *path;
        const std::string key = ComposeTextureCache::key(*path, processing);
        if (const auto cached = textures.find(key); cached != textures.end()) return cached->second;
        return timed(detail.texture_take, [&]() -> SharedTexture {
            auto loaded = asset_ahead ? asset_ahead->take_texture(*path, processing) : assets::load_texture(*filesystem, *path);
            if (!loaded) return {};
            if (!asset_ahead) {
                const auto chain_start = std::chrono::steady_clock::now();
                if (apply_galactic_chain(loaded.value(), processing)) {
                    ++chained_by_upload;
                    chain_seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - chain_start).count();
                }
            }
            auto normalized = space::normalize_texture(std::move(loaded).value());
            if (!normalized) return {};
            ++detail.textures;
            return textures.emplace(key, std::make_shared<const assets::Texture>(std::move(normalized).value())).first->second;
        });
    };
    const auto environment = content ? content->lighting : galactic_view::galaxy_lighting({});
    const space::EnvironmentEffectInputs inputs = galaxy_effect_inputs(environment);
    const PlanetEffectDefaults defaults = filesystem ? mounted_defaults(*filesystem) : PlanetEffectDefaults{};
    // ASD-01: one load note per refused asset and stage, however many objects share it. Published at the next HUD update,
    // whichever way this phase ends.
    animation::DegradedClips degraded;
    struct PublishDegraded final {
        animation::DegradedClips& clips;
        std::vector<core::LoadNote>& pending;
        ~PublishDegraded() { for (auto& note : clips.drain()) pending.push_back(std::move(note)); }
    } publish_degraded{degraded, pending_texture_notes};

    // Upload the fleet asset while stationed too, so the first departure can
    // reuse it without a load during snapshot publication.
    {
        std::vector<std::pair<galactic_view::ObjectId, std::string>> authored;
        for (const auto& planet : galaxy->planets) authored.emplace_back(planet.id, planet.destroyed_model);
        destroyed_preloads = destroyed_models_of(authored);
    }
    const auto objects = render_objects(true);
    for (const galactic_view::PlanetView& planet : objects) {
        GodotRenderer& target = planet_renderer(planet.id);
        const std::string model_key = std::to_string(planet_layer(planet.id)) + ":" + planet.model;
        planet_model_requests[planet.id] = {planet_layer(planet.id), planet.model};
        if (!filesystem || planet.model.empty()) {
            planet_models[planet.id] = std::nullopt;
            continue;
        }
        if (const auto known = by_path.find(model_key); known != by_path.end()) {
            planet_models[planet.id] = models[known->second].status == "drawn" ? std::optional(known->second) : std::nullopt;
            continue;
        }
        sample_memory();
        ModelUpload upload;
        upload.layer = planet_layer(planet.id);
        upload.logical_path = planet.model;
        const auto finish = [&]() {
            by_path.emplace(model_key, models.size());
            planet_models[planet.id] = upload.status == "drawn" ? std::optional(models.size()) : std::nullopt;
            models.push_back(std::move(upload));
        };
        // One read: the hash is of the bytes that were decoded (from the read-ahead when it has the model).
        auto taken = timed(detail.model_take, [&] {
            return asset_ahead ? asset_ahead->take_model(planet.model) : scene::read_hash_decode_model(*filesystem, planet.model);
        });
        upload.sha256 = std::move(taken.sha256);
        auto& loaded = taken.model;
        if (!loaded) {
            upload.cause = core::format_diagnostic(loaded.error());
            // ASD-01: an unreadable model leaves the object undrawn; the note names the file and the mod that supplied it.
            degraded.add(assets::asset_degraded_note(*filesystem, planet.model, assets::DegradedAsset::model,
                                                     assets::DegradedStage::load, loaded.error()));
            finish();
            continue;
        }
        ++detail.models;
        const auto owner = std::make_shared<const assets::Model>(std::move(loaded).value());
        const assets::Model& model = *owner;
        const auto levels = eawr::viewer::model_preview::unit_levels(model, std::nullopt, mesh_detail);
        const auto surfaces = eawr::viewer::model_preview::unit_surfaces(model, levels);
        auto bind_player = animation::Player::create(model);
        if (bind_player) {
            auto bind = bind_player.value().sample({0.0F, animation::PlaybackMode::clamp, 0.0F});
            if (bind) {
                const auto bone = std::find_if(model.bones.begin(), model.bones.end(),
                    [](const auto& value) { return ieq(value.name, "station_ALT1"); });
                if (bone != model.bones.end()) {
                    const auto& matrix = bind.value().bones[static_cast<std::size_t>(bone - model.bones.begin())].model_asset;
                    upload.station_anchor = galactic_view::Vec3{matrix[12], matrix[13], matrix[14]};
                }
                if (planet.id == orbit_station_id) {
                    std::vector<std::array<float, 16>> matrices;
                    for (const auto& pose : bind.value().bones) matrices.push_back(pose.model_asset);
                    upload.station_pick = galactic_view::station_pick_mesh(model, matrices);
                }
                auto bounds =eawr::viewer::model_preview::posed_bounds(model, surfaces, bind.value().bones);
                if (bounds) {
                    upload.x_extent = (bounds.value->max[0] - bounds.value->min[0]) * 0.5F;
                    upload.model_bounds = std::array<float, 6>{bounds.value->min[0], bounds.value->min[1], bounds.value->min[2],
                        bounds.value->max[0], bounds.value->max[1], bounds.value->max[2]};
                    // #8158: the body is what the planet surfaces draw; the additive glow shell around it is wider and soft, and
                    // a model without a planet surface (asteroids, black hole) is its own body.
                    std::vector<eawr::viewer::model_preview::UnitSurface> body;
                    for (const auto& scene_surface : space::scene_surfaces(model)) {
                        if (scene_surface.route != space::SceneRoute::planet) continue;
                        for (const auto& surface : surfaces)
                            if (surface.mesh == scene_surface.mesh_index && surface.submesh == scene_surface.submesh_index)
                                body.push_back(surface);
                    }
                    auto extent = bounds.value;
                    if (!body.empty()) {
                        if (auto planet_bounds = eawr::viewer::model_preview::posed_bounds(model, body, bind.value().bones))
                            extent = planet_bounds.value;
                    }
                    for (std::size_t axis = 0; axis < 3; ++axis) {
                        upload.body_half_extents[axis] = (extent->max[axis] - extent->min[axis]) * 0.5F;
                        upload.body_radius = std::max(upload.body_radius, upload.body_half_extents[axis]);
                    }
                }
            }
        }
        std::optional<assets::Animation> idle_clip;
        std::vector<animation::BonePose> reference_bones;
        const std::string idle_path = planet.model.substr(0, planet.model.find_last_of('.')) + "_idle_00.ala";
        // ASD-01: an idle clip the loader refuses (empty file, no root group, ...) is a degradation, never a failed start: the
        // object keeps its model, plays no idle clip, and one load note names the file and the mod that supplied it.
        if (filesystem->stat(idle_path)) idle_clip = degraded.load(*filesystem, idle_path);
        if (idle_clip) {
            if (options.zoom_probe_planet) {
                // The probe is opt-in and measures the authored clip; a clip that does not fit the model gives it nothing to measure.
                if (auto original = degraded.bind(*filesystem, model, *idle_clip, idle_path)) {
                    auto reference = original->sample({0.0F, animation::PlaybackMode::clamp, 0.0F});
                    if (!reference) {
                        degraded.add(assets::asset_degraded_note(*filesystem, idle_path, assets::DegradedAsset::animation,
                                                                 assets::DegradedStage::bind, reference.error()));
                    } else {
                        reference_bones = std::move(reference.value().bones);
                        upload.authored_idle_probe.emplace(std::move(*original));
                    }
                }
            }
            synchronize_zoom_rotation(*idle_clip);
        }
        // Layer models may attach authored particle systems to their bones.
        // Resolve every proxy through the same asset rule as map attachments.
        if (!model.proxies.empty()) {
            scene::AssetAccess access{};
            access.exists = [&](const std::string_view path) { return static_cast<bool>(filesystem->stat(path)); };
            const auto effects = scene::model_proxy_effects(access, model);
            for (std::size_t ordinal = 0; ordinal < model.proxies.size(); ++ordinal) {
                const auto& proxy = model.proxies[ordinal];
                if (!proxy.visible || proxy.bone >= model.bones.size() || effects[ordinal].resolved.empty()
                    || !viewer::galactic::surface_uploaded(proxy.name, levels.lod)) continue;
                upload.proxies.push_back({ordinal, proxy.bone, effects[ordinal].resolved,
                    eawr::viewer::model_preview::mesh_levels(proxy.name).alt, {}});
                if (auto binding = particles::bind_proxy_mesh(model, ordinal))
                    upload.proxies.back().mesh = std::move(binding.value());
            }
            if (!upload.proxies.empty()) {
                if (idle_clip) upload.proxy_player = degraded.bind(*filesystem, model, *idle_clip, idle_path);
                if (!upload.proxy_player && bind_player) upload.proxy_player.emplace(std::move(bind_player.value()));
            }
        }
        for (const space::SceneSurface& surface : space::scene_surfaces(model)) {
            if (!viewer::galactic::surface_uploaded(surface.mesh_name, levels.lod)) continue;
            ModelUpload::Surface item;
            item.mesh = surface.mesh_name;
            item.bone = surface.mesh_bone;
            if (item.bone >= 0 && static_cast<std::size_t>(item.bone) < reference_bones.size()) {
                const auto reference = animation::Player::asset_to_render_transform(reference_bones[item.bone].skin_asset);
                // Inverse of the normalized first-pose rotation. The probe
                // measures visible spin relative to this authored alignment.
                for (std::size_t column = 0; column < 3; ++column) {
                    float length = 0.0F;
                    for (std::size_t row = 0; row < 3; ++row) length += reference[column*4 + row]*reference[column*4 + row];
                    length = std::sqrt(length);
                    if (length == 0.0F) { failure = "zoom probe has a collapsed reference basis"; return false; }
                    for (std::size_t row = 0; row < 3; ++row)
                        item.spin_reference[row*4 + column] = reference[column*4 + row] / length;
                }
            }
            item.alternate = eawr::viewer::model_preview::mesh_levels(surface.mesh_name).alt;
            item.sunlight_glow = surface_takes_sunlight(model, surface);
            item.shader = surface.shader;
            item.route = std::string(space::to_string(surface.route));
            const auto skip = [&](std::string cause) {
                // A backdrop or layer object that loses a surface is a degradation, never silent (the world layer's planets keep their own paths).
                if (upload.layer != 0)
                    degraded.add(viewer::galactic::surface_skipped_note(*filesystem, planet.model, surface.mesh_name, surface.shader, cause));
                item.cause = std::move(cause);
                upload.surfaces.push_back(std::move(item));
            };
            SurfaceMaterial planned = plan_surface_material(model, surface, inputs, defaults);
            const auto placeholder = planned.skip.empty() ? std::nullopt : missing_effect_plan(*filesystem, surface);
            if (placeholder) planned = *placeholder;
            if (!planned.skip.empty()) {
                skip(std::move(planned.skip));
                continue;
            }
            // Environment surfaces are a material inspection view: their baked
            // geometry drops the skeleton. Keep the authored mesh/submesh and
            // complete bone palette for the shared animated/billboard renderer.
            const eawr::presentation::ModelUpload geometry{owner, ModelSurface{surface.mesh_index, surface.submesh_index, false}};
            MaterialDescription material = planned.material; // `planned` stays whole: the chain policy reads its bindings
            const auto& declared = planned.declared;
            SharedTexture primary;
            std::vector<GodotRenderer::BindingTexture> extra;
            std::string missing;
            if (placeholder || !legacy::samples_base_texture(material)) // neither samples a base texture
                primary = std::make_shared<const assets::Texture>(family_placeholder_texture(legacy::TexturePlaceholder::black));
            for (const auto& [binding, name] : declared) {
                std::string logical;
                auto texture = load_texture(name, logical, declared_processing(planned, surface.route, binding, item.sunlight_glow));
                if (!texture) {
                    missing = binding + " " + name + " does not resolve";
                    break;
                }
                if (ieq(binding, "BaseTexture")) {
                    item.texture = logical;
                    primary = std::move(texture);
                } else {
                    extra.push_back({binding, {}, std::move(texture)});
                }
            }
            if (!missing.empty() || !primary) {
                skip(missing.empty() ? std::string("the surface binds no BaseTexture") : missing);
                continue;
            }
            if (material.route == MaterialRoute::legacy_effect) {
                std::string unused;
                const auto normal_maps = normal_map_names(planned);
                for (auto& family : family_binding_textures(material, [&](const std::string_view name) {
                         return load_texture(name, unused, family_processing(planned, surface.route, name, normal_maps));
                     })) {
                    extra.push_back(std::move(family));
                }
            }
            // AVC-02/05: use the tactical renderer's authored UV-scroll clock
            // admission. A model without an idle clip can still animate.
            const bool effect_clock = surface_reads_clock(surface.route, material);
            if (legacy::reads_effect_time(material)) material.bindings.push_back({"eawr_effect_time", 0.0F});
            item.asset = next_asset++;
            auto uploaded = timed(detail.gpu, [&] { return target.upload_cached(item.asset, geometry, primary, material, extra); });
            if (!uploaded) {
                item.asset = 0;
                skip(core::format_diagnostic(uploaded.error()));
                continue;
            }
            if (idle_clip) {
                // ASD-01: a clip that parses but does not fit this model plays nothing; the surface is still drawn.
                if (auto player = degraded.bind(*filesystem, model, *idle_clip, idle_path)) item.idle.emplace(std::move(*player));
            }
            if (effect_clock) {
                upload.effect_clock_assets.push_back(item.asset);
                scenes[upload.layer].timed_assets.insert(item.asset);
            }
            // A part of the surface the view does not draw (the sky's cloud layer, or a priority the renderer refused) is
            // named in the scene report and, on a layer model, noted once.
            std::string part;
            if (surface.route == space::SceneRoute::skydome) {
                if (surface.skydome) part = "Skydome.fx cloud layer (CloudTexture, CloudScale, CloudScrollRate) is not drawn; only BaseTexture is";
                // The star sphere draws behind the layer's other surfaces: the space sky's lowest priority (it writes no depth).
                if (auto ordered = target.set_material_priority(item.asset, -128); !ordered)
                    part += (part.empty() ? "" : "; ") + std::string("draw order: ") + core::format_diagnostic(ordered.error());
            }
            if (!part.empty()) {
                if (upload.layer != 0)
                    degraded.add(viewer::galactic::surface_part_skipped_note(*filesystem, planet.model, surface.mesh_name, surface.shader, part));
                item.cause = std::move(part);
            }
            item.effect_light = galactic_view::planet_surface_takes_effect_light(
                surface.route == space::SceneRoute::planet, material.route == MaterialRoute::legacy_effect);
            item.status = "drawn";
            asset_alternates[item.asset] = item.alternate;
            upload.status = "drawn";
            upload.surfaces.push_back(std::move(item));
        }
        // A model may be particles only (hidden meshes and proxies): the planet still takes it.
        if (!upload.proxies.empty()) upload.status = "drawn";
        if (upload.status != "drawn" && upload.cause.empty()) upload.cause = "no surface of the model could be drawn";
        // The other layers' objects noted each surface as it was skipped.
        if (upload.layer == 0 && upload.status != "drawn")
            for (auto& note : viewer::galactic::undrawn_planet_notes(*filesystem, planet.model, upload.surfaces)) degraded.add(std::move(note));
        finish();
    }
    if (chained_by_upload != 0)
        UtilityFunctions::print("[eawr-gc] galactic texture chains: ", static_cast<int64_t>(chained_by_upload), " textures, ",
            static_cast<int64_t>(chain_seconds * 1000.0), " ms");
    return refresh_model_instances();
}

void GalacticMode::State::prepare_asset_ahead(const galactic_view::GalaxySnapshotStub& scene) {
    // Solo restore prepares the same scene before applying the checkpoint.
    if (!filesystem || options.lan_start || options.campaign == galactic_view::synthetic_campaign) return;
    // The order upload_models asks in: the planets, the authored stations, the fleet model, the selection cursor.
    std::vector<std::string> paths;
    for (const auto& planet : scene.planets) paths.push_back(planet.model);
    {
        std::vector<std::pair<galactic_view::ObjectId, std::string>> authored;
        for (const auto& planet : scene.planets) authored.emplace_back(planet.id, planet.destroyed_model);
        for (const auto& [layer, path] : destroyed_models_of(authored)) paths.push_back(path);
    }
    for (const auto& [name, art] : production_art)
        if (art.station && !art.galactic_model.empty()) paths.push_back(art.galactic_model);
    if (content && !content->fleet_model.empty()) paths.push_back(content->fleet_model);
    for (const auto& [name, art] : production_art)
        if (!art.fleet_override_model.empty()) paths.push_back(art.fleet_override_model);
    paths.emplace_back(selection_cursor_model);
    const auto environment = content ? content->lighting : galactic_view::galaxy_lighting({});
    asset_ahead = std::make_shared<GalaxyAssetAhead>(*filesystem, std::move(paths),
        std::make_unique<GalaxyTexturePlanner>(*filesystem, galaxy_effect_inputs(environment)),
        game_data_volumes_solid_state(ViewerPath::utf8(options.game_root), ViewerPath::utf8(options.mod_root)));
}

bool GalacticMode::State::refresh_model_instances() {
    const auto measured = measure_frame(FramePhase::instances);
    // Rebuild immutable instance values from cached uploads; no models or textures reload.
    instances.clear();
    instance_planets.clear();
    shell_planets.clear();
    fleet_model_colours.clear();
    galaxy_planet_ids.clear();
    for (const auto& planet : galaxy->planets) galaxy_planet_ids.insert(planet.id);
    for (auto& scene : scenes) {
        scene.instances.clear();
        scene.applied_surfaces.reset();
    }
    const auto objects = render_objects();
    // Explicit before/after GPU control: reproduce the former planet matrix
    // in a synthetic overview only, never in an authored campaign.
    // WGP-02c: the layer an object is drawn on does not change its transform, so the backdrop turns too.
    const bool turn_planets = !fixture_enabled(GalacticHudFixture::Feature::unaligned_planets);
    // Keep each object surface identity across topology changes. Inserting the
    // focused station must not inherit the selection cursor's faction light scale.
    for (const galactic_view::PlanetView& planet : objects) {
        // WGP-16: a fleet marker's model follows the types it holds, so a marker whose uploaded model is no longer its
        // model is looked up again.
        const auto requested = std::pair{planet_layer(planet.id), planet.model};
        const auto remembered = planet_model_requests.find(planet.id);
        // A new authored choice invalidates a refused upload too. An unchanged refusal remains cached.
        if (!planet_models.contains(planet.id) || remembered == planet_model_requests.end() || remembered->second != requested) {
            const auto upload = std::find_if(models.begin(), models.end(), [&](const auto& model) {
                return model.logical_path == planet.model && model.layer == planet_layer(planet.id) && model.status == "drawn";
            });
            planet_models[planet.id] = upload == models.end() ? std::nullopt
                : std::optional(static_cast<std::size_t>(upload - models.begin()));
            planet_model_requests[planet.id] = requested;
        }
        const auto chosen = planet_models.at(planet.id);
        if (!chosen) continue;
        // Decide the grid shell per planet model, not per asset: a mod model without alternate 2 keeps its normal draw.
        if (galactic_view::has_shell_surface(models[*chosen].surfaces)) shell_planets.insert(planet.id);
        const bool cursor = planet.id == selection_cursor_id;
        const auto marker = std::find_if(galaxy->fleets.begin(), galaxy->fleets.end(),
            [&](const auto& item) { return item.fleet == planet.id; });
        const bool fleet = marker != galaxy->fleets.end();
        const auto matrix = cursor ? std::optional(selection_cursor.matrix)
            : fleet ? instance_matrix(galactic_view::fleet_model_transform(planet.position, marker->facing, planet.scale))
            : planet.id == orbit_station_id ? station_matrix(planet.position, orbit_hud.rotation)
            : planet_matrix(planet.position, planet.scale, turn_planets && galaxy_planet_ids.contains(planet.id));
        if (!matrix) {
            failure = "planet " + std::to_string(planet.id) + " has a transform outside Q24";
            return false;
        }
        for (const ModelUpload::Surface& surface : models[*chosen].surfaces) {
            if (surface.status != "drawn") continue;
            const auto [piece, inserted] = piece_entities.try_emplace(
                std::pair{planet.id, surface.asset}, next_piece_entity);
            if (inserted) ++next_piece_entity;
            const sim::EntityId entity = piece->second;
            const sim::RenderInstance instance{entity, surface.asset, *matrix};
            instances.push_back(instance);
            scenes[planet_layer(planet.id)].instances.push_back(instance);
            instance_planets.emplace(entity, planet.id);
            // WGP-09: the cursor's light scale is its faction colour.
            if (cursor) planet_renderer(planet.id).set_light_scale(entity, selection_cursor.tint);
            if (fleet) {
                // WGP-16: the fleet's colourisation material consumes its
                // actual owner's colour, independently of planet HUD colours.
                planet_renderer(planet.id).set_unit_colorization(entity,
                    {planet.colour.r, planet.colour.g, planet.colour.b});
                fleet_model_colours[planet.id] = planet.colour;
                scene_refresh.invalidate(planet_layer(planet.id));
            }
            // WGP-05/06's inspected geometry-colour path consumes only the
            // HUD name's secondary colour, pending #1155. Planet.fx and
            // MeshAdditive have no unit-colorization input; do not invent a tint.
        }
    }
    // Retire absent pieces and their pending renderer state. Fleet churn must
    // not retain an entry for every object that ever appeared in this session.
    std::erase_if(piece_entities, [this](const auto& piece) {
        if (instance_planets.contains(piece.second)) return false;
        planet_renderer(piece.first.first).forget_instance_pose(piece.second);
        return true;
    });
    for (auto& scene : scenes)
        std::erase_if(scene.applied_visibility, [this](const auto& entry) { return !instance_planets.contains(entry.first); });
    std::erase_if(hidden_pieces, [this](const auto entity) { return !instance_planets.contains(entity); });
    apply_distance_fade();
    return true;
}

// WGP-02b: every submitted model object is drawn with a light-scale alpha equal to the camera-distance fade of its model, unless its
// type sets Exclude_From_Distance_Fade (fleet markers, stations and the cursor author no such type here, so they are not excluded).
// Blended and opaque meshes multiply their alpha by it (the unit opacity); the additive and shield programs draw their colour times the
// light-scale RGB and alpha (A-04), so the fade scales their light scale on top of the object's own tint (the selection cursor's faction
// colour); the shield program takes the fade through its own channel, because the tactical scene sets the light scale of shield pieces and
// tactical shields stay as they were. Each scene uses its own near depth: 10 for the nonworld passes (WGP-01a), the camera's own for the world scene. At normal
// zooms only the galaxy backdrop is visibly affected: a planet, fleet marker or station fades only while the camera is within half its
// own extent of it.
void GalacticMode::State::apply_distance_fade() {
    if (!galaxy || !content || !renderer) return;
    const auto eye_source = space::source_from_render(camera.eye);
    const galactic_view::Vec3 eye{eye_source.x, eye_source.y, eye_source.z};
    distance_fade_report.clear();
    for (const galactic_view::PlanetView& planet : render_objects()) {
        const std::size_t layer = planet_layer(planet.id);
        const auto art = content->art.find(planet.id);
        const bool excluded = art != content->art.end() && art->second.exclude_distance_fade;
        const auto chosen = planet_models.find(planet.id);
        if (chosen == planet_models.end() || !chosen->second) continue;
        const auto& model = models[*chosen->second];
        float fade = 1.0F;
        if (!excluded && model.model_bounds) {
            const auto& box = *model.model_bounds;
            const std::array<float, 3> half{std::abs(box[3] - box[0]) * 0.5F * planet.scale,
                std::abs(box[4] - box[1]) * 0.5F * planet.scale, std::abs(box[5] - box[2]) * 0.5F * planet.scale};
            fade = galactic_view::galactic_distance_fade(eye, planet.position, galactic_view::scene_near_plane(layer, camera.near_plane), half);
        }
        const std::array<float, 3> tint = planet.id == selection_cursor_id ? selection_cursor.tint : std::array<float, 3>{1.0F, 1.0F, 1.0F};
        DistanceFadeEntry entry{planet.id, layer, model.logical_path, excluded, fade, 0, 0, 0, {tint[0] * fade, tint[1] * fade, tint[2] * fade}, std::nullopt, std::nullopt, std::nullopt};
        std::vector<sim::EntityId> parts;
        for (const ModelUpload::Surface& surface : model.surfaces) {
            if (surface.status != "drawn") continue;
            const auto piece = piece_entities.find({planet.id, surface.asset});
            if (piece == piece_entities.end()) continue;
            const auto kind = galactic_view::distance_fade_surface_kind(surface.shader);
            if (kind == galactic_view::DistanceFadeSurface::additive) {
                planet_renderer(planet.id).set_light_scale(piece->second, entry.light_scale);
                ++entry.additive_surfaces;
                if (!entry.additive_piece) entry.additive_piece = piece->second;
            } else if (kind == galactic_view::DistanceFadeSurface::shield) {
                planet_renderer(planet.id).set_distance_fade(piece->second, fade);
                ++entry.shield_surfaces;
                if (!entry.shield_piece) entry.shield_piece = piece->second;
            } else {
                parts.push_back(piece->second);
                ++entry.alpha_surfaces;
                if (!entry.alpha_piece) entry.alpha_piece = piece->second;
            }
        }
        planet_renderer(planet.id).set_object_opacity(parts, fade);
        distance_fade_report.push_back(std::move(entry));
    }
}

bool GalacticMode::State::build_overlay() {
    std::vector<Overlay::Vertex> lines;
    std::vector<Overlay::Vertex> triangles;
    if (!route_styles && !filesystem) for (const galactic_view::RouteView& route : galaxy->routes) {
        lines.push_back({render(route.a), route.colour});
        lines.push_back({render(route.b), route.colour});
    }
    for (const galactic_view::PlanetView& planet : galaxy->planets) {
        if (planet_layer(planet.id) != 0) continue;
        const float radius = galactic_view::skeleton_planet_radius * planet.scale;
        // The ownership ring: the skeleton's ownership cue beside the planet
        // colour (WGP-05 colours the planet geometry itself; that is the
        // planet presentation work).
        if (options.campaign == galactic_view::synthetic_campaign) ring(lines, planet.position, radius * 1.35F, planet.colour);
        if (!planet_models.at(planet.id)) sphere(triangles, planet.position, radius, planet.colour);
    }
    for (const galactic_view::FleetMarker& marker : galaxy->fleets) {
        // WGP-07: orbit presence belongs to the planet HUD, not a world model.
        if (!marker.transit) continue;
        if (!content || content->fleet_model.empty()) diamond(triangles, marker.position, marker.transit ? 4.0F : 3.5F, marker.colour);
    }
    if (!overlay.build(scenes[0].host->get_world_3d()->get_scenario(), lines, triangles)) {
        failure = "the galactic overlay could not be built";
        return false;
    }
    return true;
}

bool GalacticMode::State::service_corruption(const double elapsed) {
    const auto measured = measure_frame(FramePhase::corruption);
    if (!galaxy || !content) return true;
    auto& publication = corruption_frame_publication;
    publication.planets.clear(); publication.effects.clear(); publication.seat = galaxy->local.seat;
    if (corruption_publication) publication = *corruption_publication;
    if (!corruption_publication && displayed_snapshot)
        galactic_view::observed_corruption(*displayed_snapshot, *galaxy, content->corruption_particle,
            publication, corruption_observation_scratch);
    if (options.hud_provider) options.hud_provider->corruption_frame(*this, elapsed);
    // WGP-193: authored target effects follow successful committed ability notices,
    // independently of persistent corruption and without reconstructing simulation outcomes.
    if (game && audio_catalog && galaxy_setup.ability_host) {
        const auto events = game->galactic_events_after(effect_event_cursor, sim::SeatId{galaxy->local.seat});
        for (const auto& published : events.events) {
            if (!published.feedback) continue;
            const auto& notice = *published.feedback;
            // WGP-50: a sabotage or a super weapon hack attaches its GameConstants effect to the planet.
            if (const auto effect = galactic_view::ability_effect(notice, galaxy->local.player, content->ability_effects)) {
                const auto at = std::find_if(galaxy->planets.begin(), galaxy->planets.end(), [&](const auto& row) { return row.id == notice.planet; });
                if (at == galaxy->planets.end()) continue;
                auto [art, inserted] = script_particle_art.try_emplace(std::string(effect->particle_type));
                if (inserted) art->second = galactic_view::load_particle_object_art(*audio_catalog, effect->particle_type);
                publication.effects.push_back({published.cursor, notice.planet, effect->kind, art->second.target_particle, at->position,
                    static_cast<std::size_t>(art->second.layer), art->second.lifetime_seconds, std::nullopt, art->second.scale});
                continue;
            }
            if (notice.kind != sim::galactic::GalacticFeedbackNotice::Kind::planet_destroyed) continue;
            if (notice.player != galaxy->local.player) continue;
            const auto name = production_names.find(notice.source_type);
            const auto& profiles = galaxy_setup.ability_host->profiles;
            const auto ability_profile = std::find_if(profiles.begin(), profiles.end(), [&](const auto& row) { return row.type == notice.source_type; });
            const auto planet = std::find_if(galaxy->planets.begin(), galaxy->planets.end(), [&](const auto& row) { return row.id == notice.planet; });
            if (name == production_names.end() || ability_profile == profiles.end() || !ability_profile->destruction || planet == galaxy->planets.end()) continue;
            auto [art, inserted] = destruction_effect_art.try_emplace(notice.source_type);
            if (inserted) art->second = galactic_view::load_destruction_effect_art(*audio_catalog, name->second, ability_profile->destruction->name);
            if (audio) audio->ability_sound(art->second.target_sfx, {planet->position.x, planet->position.y, planet->position.z});
            publication.effects.push_back({published.cursor, notice.planet, galactic_view::GalacticEffectKind::planet_destruction,
                art->second.target_particle, planet->position, static_cast<std::size_t>(art->second.layer),
                art->second.lifetime_seconds, notice.logical_frame, art->second.scale});
            ++destruction_effect_events;
        }
        effect_event_cursor = events.through;
    }
    // GOL-21: the particle objects story scripts made on planets since the last frame. They live their authored time.
    script_particle_effects.clear();
    if (game && audio_catalog) {
        const auto attached = game->particle_attaches_after(script_particle_cursor);
        script_particle_cursor = attached.through;
        for (const auto& [cursor, attach] : attached.rows) {
            const auto planet = std::find_if(galaxy->planets.begin(), galaxy->planets.end(),
                [&](const auto& row) { return row.id == attach.object; });
            if (planet == galaxy->planets.end()) continue; // a unit or fleet receiver is not drawn
            auto [art, inserted] = script_particle_art.try_emplace(attach.type);
            if (inserted) art->second = galactic_view::load_particle_object_art(*audio_catalog, attach.type);
            // The sequence's top bit keeps these apart from the ability effects in the owner's one-shot table.
            script_particle_backlog.push_back({cursor | (std::uint64_t{1} << 63), attach.object,
                galactic_view::GalacticEffectKind::script_particle, attach.type, planet->position,
                static_cast<std::size_t>(art->second.layer), art->second.lifetime_seconds, attach.galactic_frame,
                1.0F, !fixture_enabled(GalacticHudFixture::Feature::unaligned_planets)});
        }
    }
    for (auto& fact : publication.planets) galactic_view::configure_corruption(fact, content->corruption_parameters);
    corruption_visuals.update(*galaxy, publication, content->corruption_style.link_distance);
    const auto mounted = filesystem ? filesystem : (battle_content ? battle_content->filesystem : nullptr);
    if (!mounted || !audio_catalog) return true;
    const auto injected_frame = options.hud_provider ? options.hud_provider->corruption_display_frame() : std::nullopt;
    const auto logical_frame = injected_frame.value_or(displayed_snapshot ? displayed_snapshot->clock().galactic_frame : 0);
    galactic_view::take_spawn_slice(script_particle_backlog, script_particle_effects,
        galactic_view::script_particles_per_service, [&](const galactic_view::GalacticEffectFact& row) {
            const auto born = row.born_frame.value_or(logical_frame);
            return row.lifetime_seconds && logical_frame >= born
                && static_cast<double>(logical_frame - born) / sim::galactic::galactic_frames_per_second >= *row.lifetime_seconds;
        });
    std::array<bool, 4> occupied_layers{};
    script_particle_effects.insert(script_particle_effects.end(), corruption_visuals.one_shots.begin(),
        corruption_visuals.one_shots.end());
    for (const auto& effect : script_particle_effects) if (effect.layer) occupied_layers.at(*effect.layer) = true;
    for (const auto& attachment : corruption_visuals.attachments) {
        auto [entry, inserted] = corruption_particle_layers.try_emplace(attachment.fact.particle_type);
        if (inserted) entry->second = static_cast<std::size_t>(galactic_view::galactic_particle_layer(*audio_catalog, attachment.fact.particle_type));
        occupied_layers.at(entry->second) = true;
    }
    for (std::size_t layer = 0; layer < corruption_particles.size(); ++layer) {
        auto& particles = corruption_particles[layer];
        if (!particles && occupied_layers[layer] && scenes[layer].host)
            particles = std::make_unique<CorruptionParticles>(*scenes[layer].host, mounted);
        if (particles && !particles->service(corruption_visuals, *audio_catalog, *content, layer, camera, elapsed, failure)) return false;
        if (particles && !particles->service_effects(script_particle_effects, *audio_catalog, layer,
            logical_frame, camera, elapsed, failure)) return false;
    }
    const auto& style = content->corruption_style;
    if (!corruption_lines && content->corruption_line_system
        && std::any_of(corruption_visuals.connections.begin(), corruption_visuals.connections.end(), [](const auto& connection) { return !connection.path; })) {
        const auto layer = static_cast<std::size_t>(galactic_view::galactic_particle_layer(*audio_catalog, style.line_particle));
        if (scenes[layer].host) corruption_lines = std::make_unique<CorruptionParticles>(*scenes[layer].host, mounted);
    }
    if (corruption_lines && content->corruption_line_system
        && !corruption_lines->service_lines(corruption_visuals, *galaxy, style, *content->corruption_line_system,
            logical_frame, camera, elapsed, failure)) return false;
    auto& quads = corruption_quads; quads.clear();
    auto& planets = corruption_planet_index; planets.clear();
    for (const auto& planet : galaxy->planets) planets.emplace(planet.id, &planet);
    planets.sort();
    auto& facts = corruption_fact_index; facts.clear();
    for (const auto& fact : publication.planets) facts.emplace(fact.planet, &fact);
    facts.sort();
    const Vector3 eye(camera.eye[0], camera.eye[1], camera.eye[2]);
    for (const auto& connection : corruption_visuals.connections) {
        if (!connection.path || style.path_width <= 0 || style.path_texture.empty()) continue;
        const auto a = planets.find(connection.from), b = planets.find(connection.to);
        const auto fact = facts.find(connection.from);
        if (a == planets.end() || b == planets.end() || fact == facts.end()) continue;
        const auto point = [&](const galactic_view::Vec3 value) {
            const auto p = galactic_view::render_point({value.x+style.path_offset.x, value.y+style.path_offset.y, value.z+style.path_offset.z});
            return Vector3(p[0], p[1], p[2]);
        };
        const Vector3 start = point(a->second->position), end = point(b->second->position);
        if ((end-start).length_squared() == 0) continue;
        const Vector3 side = (end-start).normalized().cross(eye-(start+end)*0.5F).normalized()*style.path_width*0.5F;
        const auto colour = galactic_view::corruption_path_colour(style, *fact->second);
        RouteGeometry::Quad quad;
        const std::array<Vector3, 4> corners{start-side, end-side, end+side, start+side};
        for (std::size_t i = 0; i < corners.size(); ++i) quad.points[i] = {corners[i].x, corners[i].y, corners[i].z};
        quad.colour = {colour[0], colour[1], colour[2], colour[3]}; quads.push_back(quad);
    }
    if (!corruption_paths && !quads.empty() && scenes[0].host) {
        corruption_paths = std::make_unique<RouteGeometry>();
        if (!corruption_paths->initialize(scenes[0].host->get_world_3d()->get_scenario(), *mounted, style.path_texture, failure)) return false;
    }
    corruption_path_quads = quads.size();
    if (corruption_paths && quads != corruption_uploaded_quads) {
        corruption_paths->update(quads);
        corruption_uploaded_quads.assign(quads.begin(), quads.end());
    }
    return true;
}

bool GalacticMode::State::service_station_rotation(const double elapsed,
    const double admission_rate, const bool synchronizer_paused) {
    constexpr auto fps = static_cast<float>(sim::galactic::galactic_frames_per_second);
    // Explicit injected provider inputs for the covering GPU case, independent
    // of machine speed and the asynchronous simulation publication.
    const auto injected = options.hud_provider ? options.hud_provider->rotation_input(frames) : std::nullopt;
    const bool fixture = injected.has_value();
    const double input_elapsed = injected ? injected->elapsed : elapsed;
    const bool input_paused = synchronizer_paused || (injected && injected->paused);
    const float advances = orbit_hud.display_clock.advance(input_elapsed, admission_rate, input_paused);
    if (fixture && frames >= 1 && frames <= orbit_hud.rotation_probe_advances.size())
        orbit_hud.rotation_probe_advances[frames - 1] = advances;
    orbit_hud.display_delta = StationDisplayClock::render_delta(advances, fps);
    // GFC-47: the enabled HUD render tail supplies this input even while the
    // galaxy alone is paused. A zero input leaves the station's pose unchanged.
    if (!orbit_hud.shown || !map_input.gates.hud_enabled || orbit_hud.display_delta == 0.0F) return false;
    orbit_hud.rotation += orbit_hud.display_delta * orbit_hud.rotation_rate;
    ++orbit_hud.rotation_updates;
    const auto matrix = station_matrix(orbit_hud.position, orbit_hud.rotation);
    if (!matrix) { failure = "focused station rotation has an invalid transform"; return false; }
    for (auto& instance : scenes[0].instances)
        if (instance_planets.at(instance.entity_id) == orbit_station_id) instance.fixed_transform = *matrix;
    return true;
}

std::vector<galactic_view::PlanetView> GalacticMode::State::render_objects(const bool preload_fleets) const {
    std::vector<galactic_view::PlanetView> result = galaxy->planets;
    // GHUD-S78: load authored station display assets once, before publication changes.
    // Their identities are presentation-only and never enter a campaign command.
    if (preload_fleets) {
        // The planets' destroyed-state models load with the scene too, so a planet that gets destroyed needs no load.
        for (std::size_t slot = 0; slot < destroyed_preloads.size(); ++slot) {
            galactic_view::PlanetView object;
            object.id = destroyed_model_id_base - slot; object.name = "Destroyed_Planet_Model"; object.model = destroyed_preloads[slot].second;
            result.push_back(std::move(object));
        }
        for (const auto& [name, art] : production_art) {
            if (!art.station || art.galactic_model.empty()) continue;
            galactic_view::PlanetView object;
            object.id = orbit_station_id; object.name = name; object.model = art.galactic_model;
            result.push_back(std::move(object));
        }
    } else if (orbit_hud.shown) {
        galactic_view::PlanetView object;
        object.id = orbit_station_id; object.name = "Focused station";
        object.model = orbit_hud.model; object.position = orbit_hud.position;
        result.push_back(std::move(object));
    }
    if (preload_fleets) {
        // WGP-16: the ordinary model must be uploaded even when every initial fleet has an override, or a later
        // ordinary departure has no model to instance. These placeholders are used only during the upload pass.
        if (content && !content->fleet_model.empty()) {
            galactic_view::PlanetView object;
            object.id = fleet_override_id; object.name = "Galactic_Fleet_Default"; object.model = content->fleet_model;
            result.push_back(std::move(object));
        }
        // A fleet that gains an override member needs no load during a snapshot publication either.
        std::set<std::string> loaded;
        for (const auto& [name, art] : production_art) {
            if (art.fleet_override_model.empty() || !loaded.insert(art.fleet_override_model).second) continue;
            galactic_view::PlanetView object;
            object.id = fleet_override_id; object.name = "Galactic_Fleet_Override"; object.model = art.fleet_override_model;
            result.push_back(std::move(object));
        }
    }
    // WGP-16: the model a fleet's marker uses, from the types it holds; the stock marker when none authors an override.
    const auto override_of = [this](const sim::galactic::TypeId type) -> std::string {
        const auto name = production_names.find(type);
        const auto art = name == production_names.end() ? production_art.end() : production_art.find(name->second);
        return art == production_art.end() ? std::string{} : art->second.fleet_override_model;
    };
    std::map<galactic_view::ObjectId, const sim::galactic::Fleet*> published;
    if (displayed_snapshot) for (const auto& fleet : displayed_snapshot->fleets()) published.emplace(fleet.id, &fleet);
    if (content && !content->fleet_model.empty()) for (const auto& marker : galaxy->fleets) {
        if (!marker.transit && !preload_fleets) continue; // WGP-07: HUD orbit presence.
        galactic_view::PlanetView object;
        object.id = marker.fleet;
        object.name = "Galactic_Fleet";
        const auto source = published.find(marker.fleet);
        object.model = source == published.end() ? content->fleet_model
            : galactic_view::fleet_marker_model(source->second->members, content->fleet_model, override_of);
        object.position = marker.position;
        object.position.z += content->fleet_layer_z;
        object.scale = content->fleet_scale;
        object.owner = marker.owner;
        object.owner_faction = marker.faction;
        object.colour = fleet_display_colour(marker); // WGUI-187-S6: the model colourisation is the resolver colour
        result.push_back(std::move(object));
    }
    // WGP-09: loaded with the scene, drawn only while shown.
    if (filesystem && (preload_fleets || selection_cursor.shown)) {
        galactic_view::PlanetView object;
        object.id = selection_cursor_id;
        object.name = "Galactic_Cursor";
        object.model = std::string(selection_cursor_model);
        object.scale = 1.0F;
        result.push_back(std::move(object));
    }
    return result;
}

void GalacticMode::State::service_selection_cursor() {
    // WGP-09: shown while a revealed planet is selected and the camera is zoomed out; the
    // light scale is the faction colour the planet name shows (Neutral while ownership is hidden).
    // Before the scene uploads its models there is nothing to place.
    if (!renderer || !galaxy || !planet_models.contains(selection_cursor_id)) return;
    SelectionCursor desired;
    const auto planet = std::find_if(galaxy->planets.begin(), galaxy->planets.end(),
        [&](const auto& value) { return value.id == selected_planet; });
    const auto facts = hud_facts.find(selected_planet);
    if (!tactical && selected_planet != 0 && planet != galaxy->planets.end()
        && facts != hud_facts.end() && facts->second.discovered
        && seat_flight().state() == galactic_view::CameraState::overview) {
        if (const auto matrix = cursor_matrix(planet->position, space::source_from_render(camera.eye))) {
            desired.shown = true;
            desired.planet = selected_planet;
            desired.matrix = *matrix;
            desired.tint = {facts->second.name_colour.r, facts->second.name_colour.g, facts->second.name_colour.b};
        }
    }
    if (desired.shown == selection_cursor.shown && (!desired.shown
        || (desired.matrix == selection_cursor.matrix && desired.tint == selection_cursor.tint))) return;
    // A new cursor, or one whose faction changed, restarts its idle clip; a moved one keeps it.
    desired.started = selection_cursor.shown && desired.tint == selection_cursor.tint ? selection_cursor.started : animation_time;
    const bool toggled = desired.shown != selection_cursor.shown;
    selection_cursor = desired;
    if (toggled) {
        if (!refresh_model_instances()) return;
        submit();
        return;
    }
    // Only the cursor's pieces change; the world renderer resends just those.
    for (auto& instance : scenes[0].instances) {
        if (instance_planets.at(instance.entity_id) != selection_cursor_id) continue;
        instance.fixed_transform = selection_cursor.matrix;
        renderer->set_light_scale(instance.entity_id, selection_cursor.tint);
    }
    apply_distance_fade(); // the tint above replaced the faded light scale of the cursor's additive pieces
    for (auto& instance : instances)
        if (instance_planets.at(instance.entity_id) == selection_cursor_id) instance.fixed_transform = selection_cursor.matrix;
    renderer->submit(std::make_shared<const sim::RenderSnapshot>(galaxy->tick, scenes[0].instances));
}

// GHUDL-23: while a battle is pending for this seat its planet's light scale pulses red: the red channel is
// 1 + 6 x level x (sin(phase) + 1), the phase advancing GUI_Cycle_Speed a second from the moment the battle is shown, green
// and blue unchanged. (The original sets the highlight's colour to GUI_Cycle_Color and then overwrites it with its flash
// time, 6, 0 and 0; the authored colour never shows.) The planet returns to its own light when the battle is gone.
void GalacticMode::State::service_battle_highlight() {
    if (!renderer || !galaxy) return;
    if (!battle_highlight.constants) {
        battle_highlight.constants = std::pair{0.0, 0.0};
        if (filesystem) if (auto constants = filesystem->open("data/xml/gameconstants.xml")) {
            pugi::xml_document document;
            if (document.load_buffer(constants.value().data(), constants.value().size()))
                battle_highlight.constants = std::pair{document.document_element().child("GUI_Cycle_Speed").text().as_double(0.0),
                    document.document_element().child("GUI_Darken_Level").text().as_double(0.0)};
        }
    }
    const auto planet = tactical ? galactic_view::ObjectId{} : pending_battle_planet;
    const auto paint = [&](const galactic_view::ObjectId id, const std::array<float, 3>& rgb) {
        bool any = false;
        for (const auto& [key, entity] : piece_entities)
            if (key.first == id) { planet_renderer(id).set_light_scale(entity, rgb); any = true; }
        if (any) scene_refresh.invalidate(planet_layer(id));
    };
    if (planet != battle_highlight.planet) {
        if (battle_highlight.planet) paint(battle_highlight.planet, {1.0F, 1.0F, 1.0F});
        battle_highlight.planet = planet;
        battle_highlight.started = animation_time;
    }
    if (!planet) return;
    const auto [speed, level] = *battle_highlight.constants;
    const double pulse = level * (std::sin((animation_time - battle_highlight.started) * speed) + 1.0);
    paint(planet, {static_cast<float>(1.0 + 6.0 * pulse), 1.0F, 1.0F});
}

namespace galactic_detail {

// PS-08: the search pictures decode a planet model by the galaxy upload's rules above (material plan, texture chain, idle clip
// and its zoom-rotation sync), without its read-ahead, census or load notes; a refusal is the model's cause instead.
PreparedPlanetModel prepare_planet_thumbnail_model(const vfs::Vfs& filesystem, const std::string& logical_path, const int alternate,
                                                   const presentation::lighting::Environment& environment, const float mesh_detail) {
    PreparedPlanetModel result;
    result.path = logical_path;
    auto taken = scene::read_hash_decode_model(filesystem, logical_path);
    if (!taken.model) { result.cause = core::format_diagnostic(taken.model.error()); return result; }
    const assets::Model& model = taken.model.value();
    auto levels = eawr::viewer::model_preview::unit_levels(model, std::nullopt, mesh_detail);
    levels.alt = alternate; // PS-08: frame the same close-up or hidden-shell surfaces the row draws.
    const auto chosen = eawr::viewer::model_preview::unit_surfaces(model, levels);
    if (auto bind_player = animation::Player::create(model)) {
        if (auto bind = bind_player.value().sample({0.0F, animation::PlaybackMode::clamp, 0.0F})) {
            if (auto bounds = eawr::viewer::model_preview::posed_bounds(model, chosen, bind.value().bones))
                result.bounds = std::array<float, 6>{bounds.value->min[0], bounds.value->min[1], bounds.value->min[2],
                    bounds.value->max[0], bounds.value->max[1], bounds.value->max[2]};
        }
    }
    std::optional<assets::Animation> idle_clip;
    const std::string idle_path = logical_path.substr(0, logical_path.find_last_of('.')) + "_idle_00.ala";
    if (filesystem.stat(idle_path)) {
        // As on the map, a refused idle clip is a degradation: the model draws without it.
        if (auto clip = assets::load_animation(filesystem, idle_path)) {
            idle_clip = std::move(clip.value());
            synchronize_zoom_rotation(*idle_clip);
        }
    }
    const space::EnvironmentEffectInputs inputs = galaxy_effect_inputs(environment);
    const PlanetEffectDefaults defaults = mounted_defaults(filesystem);
    std::map<std::string, assets::Texture> textures;
    const auto load_texture = [&](const std::string_view declared, const scene::TextureProcessing processing) -> std::optional<assets::Texture> {
        const auto path = probe_texture(filesystem, declared);
        if (!path) return std::nullopt;
        const std::string key = ComposeTextureCache::key(*path, processing);
        if (const auto cached = textures.find(key); cached != textures.end()) return cached->second;
        auto loaded = assets::load_texture(filesystem, *path);
        if (!loaded) return std::nullopt;
        static_cast<void>(apply_galactic_chain(loaded.value(), processing));
        auto normalized = space::normalize_texture(loaded.value());
        if (!normalized) return std::nullopt;
        return textures.emplace(key, std::move(normalized.value())).first->second;
    };
    std::string last_skip;
    for (const space::SceneSurface& surface : space::scene_surfaces(model)) {
        if (!galactic_view::surface_drawn(eawr::viewer::model_preview::mesh_levels(surface.mesh_name).alt, alternate)) continue;
        SurfaceMaterial planned = plan_surface_material(model, surface, inputs, defaults);
        const auto placeholder = planned.skip.empty() ? std::nullopt : missing_effect_plan(filesystem, surface);
        if (placeholder) planned = *placeholder;
        if (!planned.skip.empty()) { last_skip = std::move(planned.skip); continue; }
        PreparedPlanetSurface item;
        item.geometry = model;
        item.geometry.meshes = {model.meshes[surface.mesh_index]};
        item.geometry.meshes.front().submeshes = {model.meshes[surface.mesh_index].submeshes[surface.submesh_index]};
        item.material = planned.material;
        std::optional<assets::Texture> primary;
        if (placeholder || !legacy::samples_base_texture(planned.material))
            primary = family_placeholder_texture(legacy::TexturePlaceholder::black);
        bool missing = false;
        for (const auto& [binding, name] : planned.declared) {
            auto texture = load_texture(name, declared_processing(planned, surface.route, binding, surface_takes_sunlight(model, surface)));
            if (!texture) { missing = true; last_skip = binding + " " + name + " does not resolve"; break; }
            if (ieq(binding, "BaseTexture")) primary = std::move(texture);
            else item.extra.push_back({binding, std::move(*texture)});
        }
        if (missing || !primary) { if (!missing) last_skip = "the surface binds no BaseTexture"; continue; }
        item.primary = std::move(*primary);
        if (item.material.route == MaterialRoute::legacy_effect) {
            const auto normal_maps = normal_map_names(planned);
            for (auto& family : family_binding_textures(item.material, [&](const std::string_view name) {
                     return load_texture(name, family_processing(planned, surface.route, name, normal_maps));
                 }))
                item.extra.push_back(std::move(family));
        }
        item.effect_clock = surface_reads_clock(surface.route, item.material);
        if (legacy::reads_effect_time(item.material)) item.material.bindings.push_back({"eawr_effect_time", 0.0F});
        if (idle_clip) {
            if (auto player = animation::Player::create(item.geometry, &*idle_clip)) item.idle.emplace(std::move(player.value()));
        }
        result.surfaces.push_back(std::move(item));
    }
    if (result.surfaces.empty()) result.cause = last_skip.empty() ? std::string("the model has no surface for the requested alternate") : last_skip;
    return result;
}

} // namespace galactic_detail

} // namespace eawr::presentation::godot_backend
