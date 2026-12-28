#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/lighting/distance_fog.hpp"
#include "eawr/presentation/lighting/lighting.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/presentation/camera/camera.hpp"
#include "eawr/presentation/space/space.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// E-space-environment-v1 (P1 #27, rescoped 2026-09-24): the pure half of the
// default space map view. Environment 0's primary and secondary sky, the map's
// planet and nebula placements and an approximate sun, seen through a default
// tactical camera. It is judged by eye against the original; every
// approximation below is a project policy, and the ones that matter are on the
// fidelity list of plan/phase-1/README.md. Nothing here opens a file or
// touches a graphics API. Vectors are in the TED/ALO source basis
// (right-handed, X right, Y forward, Z up) unless a name says render.
namespace eawr::presentation::space {

inline constexpr std::string_view environment_scene_id = "E-space-environment-v1";

// -- environment light 0 --------------------------------------------------------

// Light 0 (the sun) of one environment record, per
// docs/behaviour/p1-effective-environment.md R-LIT-01 and R-LIT-03..05.
struct EnvironmentLight final {
    // (sin a cos e, -cos a cos e, sin e) for heading a (0x08) and elevation
    // e (0x0b), radians. Unit length, pointing toward the light.
    assets::Vec3f toward_light;
    // Colour 0 (0x00) times intensity 0 (0x05).
    assets::Vec3f diffuse;
    // Specular colour (0x03) times 2 times intensity 0.
    assets::Vec3f specular;
    // Ambient colour (0x04), unscaled.
    assets::Vec3f ambient;
};

// Empty when one of those minis is absent, too short or not finite (R-DEC-07
// fails closed). For a repeated id the last complete occurrence wins (R-DEC-02).
[[nodiscard]] std::optional<EnvironmentLight> environment_light(const assets::EnvironmentDescriptor& environment);

// R-DEC-08 and R-FOG-01: the record's distance fog (colour 0x0f, enable 0x10, start 0x11, end 0x12). Empty when the colour
// mini is short or not finite, which fails the record like the light minis (R-DEC-04); a record without the fog minis gives
// the defaults (fog off).
[[nodiscard]] std::optional<lighting::DistanceFog> environment_fog(const assets::EnvironmentDescriptor& environment);

// R-SKY-02: the sky object's orientation triple (first, 0, third) in degrees,
// from minis 0x1d/0x1f (primary) or 0x1e/0x20 (secondary). An absent or
// malformed mini reads 0, the record default.
[[nodiscard]] assets::Vec3f sky_orientation_degrees(const assets::EnvironmentDescriptor& environment, bool secondary);

// R-SKY-05: effective XML scale, defaulting to one; malformed and non-positive
// values fail (legacy #6658).
[[nodiscard]] std::optional<float> sky_object_scale(const data::EffectiveObject& object);

// -- transforms -------------------------------------------------------------------

// Row-major 3x4 affine transform: rows [r0 r1 r2 t].
using Affine = std::array<float, 12>;
inline constexpr Affine identity_affine{1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};

// R-ROT-01: v -> T + Rz(z) Ry(y) Rx(x) Rz(+90 degrees) (scale v) for an
// orientation triple (x, y, z) in degrees. R-ROT-02 (that TED mini 5 feeds this
// triple) is taken as the working reading; it is on the fidelity list.
[[nodiscard]] Affine object_transform(const assets::Vec3f& position, const assets::Vec3f& orientation_degrees,
                                      float scale) noexcept;
[[nodiscard]] assets::Vec3f transform_point(const Affine& transform, const assets::Vec3f& point) noexcept;
[[nodiscard]] assets::Vec3f transform_direction(const Affine& transform, const assets::Vec3f& direction) noexcept;
// The renderer's single basis change (x, y, z) -> (x, z, -y) applied to a
// source-basis transform, so that it can be handed to a render instance.
[[nodiscard]] Affine render_affine(const Affine& source) noexcept;
[[nodiscard]] assets::Vec3f render_from_source(const assets::Vec3f& source) noexcept;

// -- which placements are environment objects (the #32 hook) ----------------------

enum class EnvironmentFamily : std::uint8_t { none, planet, nebula };
[[nodiscard]] std::string_view to_string(EnvironmentFamily family) noexcept;

// A model with a visible Planet.fx or Planet_Deathstar.fx surface is a planet; otherwise one with a
// visible Nebula.fx surface is a nebula. The environment composes exactly
// these placements, every surface of their model included; the populated scene
// composes everything else.
[[nodiscard]] EnvironmentFamily environment_family(const assets::Model& model) noexcept;

// BML-01: the still mesh the original makes of a decoration when the map has loaded. The placement's turn and scale and
// the bones move the vertex positions; normal and tangent frame stay as the model file stores them, so the object is lit
// as if it were not turned. A bone that turns to the camera or the light gives its mesh nothing, not even its own place
// (BML-04). The result has no bone: nothing on it animates or turns. It is drawn with the translation of `placement` alone.
[[nodiscard]] assets::Model merged_decoration(const assets::Model& model, const Affine& placement);

// -- surfaces of one environment model ---------------------------------------------

enum class SceneRoute : std::uint8_t {
    meshgloss,            // MeshGloss.fx: the sky MeshGloss route, unlit policy
    meshadditive,         // MeshAdditive.fx: the t0 additive route
    meshadditive2x,       // MeshAdditive2x.fxo: doubled, saturated additive colour
    meshadditive_vcolor,  // MeshAdditiveVColor.fx: additive times vertex colour
    skydome,              // Skydome.fx: base and cloud layer under the scene light (docs/behaviour/skydome-effect.md)
    planet,               // Planet.fx: plan_environment_effect t0
    nebula,               // Nebula.fx: plan_environment_effect t0
    legacy_mesh,          // companion surfaces, using the ordinary scene selector
    missing_effect,       // ALDEFAULT-01: mounted-file lookup selects the green placeholder
    unsupported,
};
[[nodiscard]] std::string_view to_string(SceneRoute route) noexcept;
// Existing hand-adapter qualification, shared with activation reporting.
[[nodiscard]] bool has_environment_adapter(std::string_view shader) noexcept;

// The authored values of a Skydome.fx surface that names a CloudTexture (SKD-01..06). An unauthored value takes the stock
// effect's own default.
struct SkydomeMaterial final {
    std::string cloud_texture;
    assets::Vec3f emissive{0.0F, 0.0F, 0.0F};
    float cloud_scale{0.0025F};
    float cloud_scroll_rate{0.0025F};
    // The cloud layer moves only when both values are set; a still sky needs no clock.
    [[nodiscard]] bool scrolls() const noexcept { return cloud_scale != 0.0F && cloud_scroll_rate != 0.0F; }
};
// SKD-02: the light a sky takes on `outward`, its negated normal: sun and ambient, without the two fill lights. `all` and `fill`
// are the scene's matrices, which both hold the ambient term; vector and matrices share one basis.
[[nodiscard]] assets::Vec3f skydome_irradiance(const lighting::IrradianceMatrices& all, const lighting::IrradianceMatrices& fill,
    const assets::Vec3f& ambient, const assets::Vec3f& outward) noexcept;
// Engine-free reference of the arithmetic, for contracts. `irradiance` is the value of skydome_irradiance.
struct SkydomeVertex final {
    assets::Vec3f tint;
    float cloud_weight{};
    std::array<float, 2> cloud_uv{};
};
[[nodiscard]] SkydomeVertex skydome_vertex(const SkydomeMaterial& material, const assets::Vec3f& irradiance,
    const assets::Vec4f& vertex_colour, const std::array<float, 2>& uv, float time_seconds) noexcept;
[[nodiscard]] assets::Vec3f skydome_fragment(const SkydomeVertex& vertex, const assets::Vec3f& base, const assets::Vec4f& cloud) noexcept;

struct SceneSurface final {
    std::size_t mesh_index{};
    std::size_t submesh_index{};
    std::string mesh_name;
    std::string shader;
    SceneRoute route{SceneRoute::unsupported};
    // The mesh bone's authored billboard mode; 0 is none.
    std::uint32_t billboard{};
    std::int32_t mesh_bone{-1};
    // Empty when the surface can be drawn; otherwise why it is not.
    std::string problem;
    // Geometry qualified independently of legacy material requirements.
    // Native activation currently admits plain rigid surfaces only.
    bool native_geometry{};
    // BML-04: a quad that no longer turns shows its back, which the original does not draw.
    bool one_sided{};
    // One mesh, one submesh, no bones, in the model's own space. A plain
    // surface has its rigid bone chain baked in, and `bone_origin` is that
    // chain's bind-pose origin in model space; a billboard keeps its local
    // geometry, and `bone_origin` is its parent's.
    assets::Model model;
    assets::Vec3f bone_origin;
    std::string base_texture;
    // Authored values of the MeshGloss and additive routes (MeshAdditiveVColor
    // has no Color field and carries (1, 1, 1, 1)).
    std::optional<MeshGlossMaterial> meshgloss;
    std::optional<MeshAdditiveMaterial> meshadditive;
    // Set when a Skydome.fx surface names a CloudTexture.
    std::optional<SkydomeMaterial> skydome;
};

// Every submesh of every visible mesh, in mesh-then-submesh order. Hidden
// meshes are skipped. `effect_alias` names the program a model's shader really is in the mounted content (a mod that
// ships its own compiled Planet.fxo as a copy of its Planet_Deathstar.fxo): a non-empty answer replaces the surface's
// shader name before the route is chosen, so the surface takes that program's ordinary route (CEM-12).
[[nodiscard]] std::vector<SceneSurface> scene_surfaces(const assets::Model& model,
    const std::function<bool(std::string_view)>& effect_missing = {},
    const std::function<bool(const assets::Submesh&)>& native = {},
    const std::function<std::string(std::string_view)>& effect_alias = {});
// The largest distance from the model origin of a drawable non-billboard
// vertex; 0 when there is none.
[[nodiscard]] float surface_radius(std::span<const SceneSurface> surfaces) noexcept;

// -- billboards ---------------------------------------------------------------------

struct Billboard final {
    // Empty when placed.
    std::string problem;
    // The surface's quad baked to world space: boneless, one mesh.
    assets::Model model;
};

// Approximate mode-7 sun (the exact geometry is on the fidelity list): the
// retail placement of sun_retail.hpp evaluated at the pass camera with L the
// environment's toward-light vector, then pulled toward the eye so that its
// origin is at most `max_distance` away. The quad shrinks by the same factor,
// so its direction and angular size are kept.
[[nodiscard]] Billboard sun_billboard(const assets::Model& sky_model, const SceneSurface& surface,
                                      const assets::Vec3f& eye, const assets::Vec3f& target, const assets::Vec3f& up,
                                      const assets::Vec3f& toward_light, float max_distance);

// Retail mode 6 shifts the camera-facing quad from its parent's origin toward
// light 0 in the viewing plane. `distance` is the length of the bone's own
// authored translation; `face_scale` is its retained facing-axis scale. Inputs
// share one coordinate basis. The projected light is not renormalized.
[[nodiscard]] std::optional<assets::Vec3f> sunlight_glow_offset(const assets::Vec3f& toward_light,
    const assets::Vec3f& toward_eye, float distance, float face_scale) noexcept;

// Legacy geometry helper: a quad
// facing the eye (local +Y toward it, local +X along up x that direction) at
// the parent's origin under `object`, sized by `scale`, then moved toward the
// eye by `clearance` world units (away from it when negative) with its size
// changed by the same factor, so its angular size is kept. The view passes
// minus the planet's radius: the glow disc sits behind the planet and only its
// soft edge shows around the limb. Drawn over the face instead, the additive
// glow saturates the lit planet to white.
[[nodiscard]] Billboard facing_billboard(const SceneSurface& surface, const Affine& object, float scale,
                                         const assets::Vec3f& eye, const assets::Vec3f& up, float clearance);

// -- default camera ------------------------------------------------------------------

// The render far plane of the environment view. Skies keep their authored
// scale; environment_sky_radius below only places the sun billboard (0.9 times
// it). Backdrop objects (the planet, the sun, nebulae)
// lie far beyond Space_Mode's Far_Clip, so the view uses its own far plane:
// retail's widened background range (BP-75), 100000 (#6447).
inline constexpr float environment_far_plane = 100000.0F;
inline constexpr float environment_sky_radius = 48000.0F;

// A sky sphere is camera-centred, so scaling it uniformly about the eye changes nothing the eye sees. Retail draws the sky
// in a background scene and clears depth before the main scene, so a main-scene object always paints over it. Here the sky
// writes depth, so it would hide every main-scene pixel beyond its radius (a large sea plane ends in a curved edge against
// the sky's lower band). The drawn sky is therefore enlarged, never shrunk, to this radius, inside the render far plane.
inline constexpr float environment_sky_reach = environment_far_plane * 0.95F;

// The factor (at least 1) that brings a sky of the given world radius out to environment_sky_reach; 1 for a radius that is
// not positive and finite.
[[nodiscard]] float sky_reach_factor(float world_radius) noexcept;
// The factor the skies share: the first one with a positive, finite world radius sets it. A sky that draws nothing leaves it
// unset, so it does not fix the factor at 1 for a smaller sky that follows.
[[nodiscard]] std::optional<float> latch_sky_reach(std::optional<float> latched, float world_radius) noexcept;

// The largest value (scale or position) a placed object's transform takes: a guard against broken data, about ten times the
// original's background range (BP-75) and far inside what the fixed-point matrix holds. Maps place planets and moons out to
// 116,912 (legacy #12654). What is drawn of a far object is decided by far_draw_end below, not here.
inline constexpr double placed_matrix_limit = 1048576.0;
// Why a transform cannot be placed, for the report; empty when it can.
[[nodiscard]] std::optional<std::string> placed_matrix_problem(const Affine& transform);

// An object placed farther out than this on any axis is a far one: the former guard, so nearer objects stay as they were.
inline constexpr float far_placement_distance = 59'604.0F;
[[nodiscard]] bool far_placement(const Affine& transform) noexcept;
// BP-75: the original draws its background scene to exactly environment_far_plane, whatever the tactical camera authors. A
// map with a far background object ends its whole view there, so the planet is cut where the original cuts it. The world
// scene goes to where the camera stops drawing objects: its Object_Fade_End (0 when not authored) or its Far_Clip,
// whichever is nearer; a far world object gets that end. Both are depths along the view axis.
[[nodiscard]] float far_draw_end(float far_clip, float object_fade_end) noexcept;
// Whether the object's centre lies deeper than `end` in a view from `eye` to `target` (all in source space).
[[nodiscard]] bool beyond_draw_end(const Affine& transform, const assets::Vec3f& eye, const assets::Vec3f& target,
                                   float end) noexcept;

// Space_Mode supplies the pose and near plane; the environment needs its own
// far plane to keep the camera-centred sky and distant backdrop in view.
[[nodiscard]] FixedCamera environment_view_camera(FixedCamera camera) noexcept;

// BP-04/BP-07: laser depth uses validated tactical clips, independently of
// the sky render range or whether an interactive camera bridge exists.
// The drawn pose, FOV and viewport are preserved; impacts use the render camera.
[[nodiscard]] FixedCamera environment_laser_camera(FixedCamera drawn,
                                                  const camera::Constants& tactical) noexcept;

// Move a sky or sky-owned sun instance by the eye displacement without changing
// its authored orientation, scale or local geometry.
[[nodiscard]] Affine camera_relative_sky_transform(const Affine& original,
    const assets::Vec3f& original_eye, const assets::Vec3f& current_eye) noexcept;
[[nodiscard]] std::optional<Affine> safe_camera_relative_sky_transform(const Affine& original,
    const assets::Vec3f& original_eye, const assets::Vec3f& current_eye) noexcept;

// The Space_Mode camera values the default view reads.
struct TacticalDefaults final {
    float distance{1000.0F};
    float pitch_degrees{50.0F};
    float fov_degrees{55.0F};
    float near_plane{10.0F};
    float yaw_degrees{0.0F};
};

inline constexpr std::string_view default_camera_policy =
    "target: the first Team_01_Spawn_Point_Marker placement (local player 1, lowest record), else the first "
    "Team_01_Base_Position_Marker, else the centre of the first source volume, else the source origin; "
    "yaw: Space_Mode Yaw_Default; distance, pitch, fov and near plane: Space_Mode "
    "Distance_Default, Pitch_Default, Fov_Default and Near_Clip; far plane: the environment far plane. A project "
    "policy for an opening skirmish view, not a recovered original camera";

struct DefaultCamera final {
    FixedCamera camera;
    // start_marker, volume_centre or origin.
    std::string target_kind;
    std::optional<std::uint32_t> target_record;
    std::string target_type;
    assets::Vec3f target_source;
    assets::Vec3f centre_source;
};

[[nodiscard]] DefaultCamera default_space_camera(const assets::Map& map, const TacticalDefaults& tactical,
                                                 std::uint32_t width, std::uint32_t height);

} // namespace eawr::presentation::space
