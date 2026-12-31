#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/core/result.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/presentation/lighting/cloud_layer.hpp"
#include "eawr/presentation/terrain/terrain.hpp"
#include "eawr/sim/snapshot.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The land map's look (P1-06 #27): blended terrain layers, a camera-centred
// skydome with its sun, approximate water, and the default tactical framing.
// Everything here is a clean-room modern_spatial adapter: it reads the TED and
// ALO data through the engine-free terrain module and draws through the
// GodotRenderer, never through a translated TERRAIN, SKYDOME or WATER effect.
namespace eawr::presentation::godot_backend::land_look {

// Decoded texture for a declared name, or nothing when it does not resolve.
using TextureLookup = std::function<std::optional<assets::Texture>(std::string_view declared)>;

// ---- terrain -----------------------------------------------------------------

inline constexpr std::string_view terrain_adapter_id = "eawr-terrain-blend-v2";

// The terrain surface shader (unshaded) or its SH-lit, shadow-receiving
// variant. Both declare `void vertex() {` and a single `    ALBEDO = ...;`
// statement, which is what the fog variant builder edits.
// `relief` lights each layer through its relief texture with the sun's highlight
// (docs/behaviour/land-ground-relief.md); it needs the lit one.
[[nodiscard]] std::string terrain_shader(bool lit, bool relief = false);

struct TerrainBlendReport final {
    std::size_t layers{};
    std::size_t layer_textures{}; // the pictures they share; each one is on the card once
    bool layers_compressed{};     // and is block-compressed there
    std::uint32_t layer_edge{};
    std::size_t unresolved_layers{};
    std::size_t reliefs{}; // relief textures on the card, 0 when the relief is off
    std::uint32_t relief_edge{};
    std::size_t flat_reliefs{}; // layers that use the flat one
    bool relief_blocks{};       // the relief textures are block-compressed on the card
    std::string relief_refused; // why the relief could not be drawn; the ground is then drawn without it
};

// The terrain blend's textures and the layer images, ready for the renderer: everything register_terrain_blend does that
// does not touch the renderer (the layer lookups, the cell and parameter textures, and the layers' decompress, resize and
// mip chain), so a staged load can make it on a worker and leave the main thread only the registration.
struct PreparedTerrainBlend final {
    std::uint32_t edge{};
    assets::Texture cells;
    assets::Texture params;
    std::shared_ptr<GodotRenderer::PreparedTextureArray> images;
    std::size_t layer_count{};
    std::size_t layer_textures{};
    std::size_t unresolved_layers{};
    assets::Vec4f grid{};
    std::size_t reliefs{}; // relief textures, 0 when the relief is off
    std::uint32_t relief_edge{};
    std::shared_ptr<GodotRenderer::PreparedTextureArray> relief_images;
    std::size_t flat_reliefs{};
    assets::Texture corner_normals; // with the reliefs
};

// Any thread; `materials` is only read. `image_threads`: how many files are read, and then how many layers are made, at once, so
// `lookup` is called from that many threads. `corner_normals`
// (terrain::corner_normals) makes the relief's textures too; empty is without relief. `relief_storage`: how the card holds them;
// `colour_storage`: the same for the colour textures.
[[nodiscard]] core::Result<PreparedTerrainBlend> prepare_terrain_blend(
    const terrain::BlendMap& blend, const std::vector<assets::TerrainMaterial>& materials, const TextureLookup& lookup,
    unsigned image_threads, const std::vector<assets::Vec3f>& corner_normals = {},
    GodotRenderer::TextureArrayStorage relief_storage = GodotRenderer::TextureArrayStorage::blocks,
    GodotRenderer::TextureArrayStorage colour_storage = GodotRenderer::TextureArrayStorage::unpacked);

// The renderer's thread: registers the layer array, the per-cell layers and the per-layer mapping table on the
// renderer, and returns the bindings every terrain surface material carries. When the relief textures are refused it goes on
// without them: `report.relief_refused` says why, and the material must then draw the ground without relief.
// `refusal`: a developer's check of that way; it acts as if the card had refused that one of the two.
[[nodiscard]] core::Result<std::vector<MaterialBinding>> register_prepared_terrain_blend(
    GodotRenderer& renderer, PreparedTerrainBlend& prepared, TerrainBlendReport& report,
    GodotRenderer::PairRefusal refusal = GodotRenderer::PairRefusal::none);

// Both parts in one call.
[[nodiscard]] core::Result<std::vector<MaterialBinding>> register_terrain_blend(
    GodotRenderer& renderer, const terrain::BlendMap& blend,
    const std::vector<assets::TerrainMaterial>& materials, const TextureLookup& lookup, unsigned image_threads,
    TerrainBlendReport& report, const std::vector<assets::Vec3f>& corner_normals = {},
    GodotRenderer::TextureArrayStorage relief_storage = GodotRenderer::TextureArrayStorage::blocks,
    GodotRenderer::PairRefusal refusal = GodotRenderer::PairRefusal::none,
    GodotRenderer::TextureArrayStorage colour_storage = GodotRenderer::TextureArrayStorage::unpacked);

// ---- sky -----------------------------------------------------------------------

struct SkyInputs final {
    // The dome is drawn around the eye at this fraction of the active
    // camera's far distance, so terrain nearer than that draws in front.
    float dome_fraction{0.9F};
    // Environment light 0, toward the light, source basis. Without it the
    // sun billboard is not drawn.
    std::optional<assets::Vec3f> toward_sun;
};

struct SkyComposition final {
    std::size_t dome_surfaces{};
    std::size_t sun_surfaces{};
    std::size_t skipped_surfaces{};
    std::vector<std::string> skipped;
    // Domes whose cloud layer moves: their eawr_effect_time follows the scene's effect clock.
    std::vector<sim::AssetId> scrolling_assets;
};

// Uploads each Skydome.fx surface as a camera-centred dome with its own base
// and cloud textures, and each MeshAdditive surface on a mode-7 sun bone as a
// camera-facing additive billboard placed toward the sun. Other surfaces are
// skipped and named.
[[nodiscard]] core::Result<SkyComposition> compose_sky(
    GodotRenderer& renderer, const assets::Model& model, const TextureLookup& lookup,
    const SkyInputs& inputs, sim::AssetId& next_asset, sim::EntityId& next_entity,
    std::vector<sim::RenderInstance>& instances);

// R-LIT-01 of docs/behaviour/p1-effective-environment.md: light 0 heading
// (0x08) and elevation (0x0b), radians, toward the light.
[[nodiscard]] std::optional<assets::Vec3f> toward_sun(const assets::EnvironmentDescriptor& environment);

// The colour behind the sky (0x15, stored values); the loader's default without the field.
[[nodiscard]] assets::Vec3f sky_background(const assets::EnvironmentDescriptor& environment);

// ---- water ----------------------------------------------------------------------

// How the map-wide plane is drawn (docs/behaviour/land-water-draw.md). `standard`: water as `mirror`, ice and lava by their own rules
// without a mirror picture. `stand_in` is one even sheet for all three, for comparing and when a program is refused; `none` leaves the plane out,
// for measuring the ground below it; `soft_shore` (0) is the original's cheapest step for water; `waves` (1) adds the waves, the
// view through the water and the sky; `mirror` (2) adds the mirror picture, for ice too. Ice and lava draw by their own rules in
// every value but `stand_in` and `none`.
enum class WaterLook { standard, stand_in, none, soft_shore, waves, mirror };
[[nodiscard]] std::optional<WaterLook> parse_water_look(std::string_view text) noexcept;
[[nodiscard]] std::string_view water_look_name(WaterLook look) noexcept;
// A developer's check of step 2: what counts as refused. `picture`: the mirror picture; `tile`: the second tile, before its upload;
// `setup`: the second tile, after its upload.
enum class WaterRefusal { none, picture, tile, setup };
[[nodiscard]] WaterRefusal parse_water_refusal(std::string_view text) noexcept;
// What `standard` means for this map's plane; every other value is itself.
[[nodiscard]] WaterLook drawn_water_look(WaterLook wanted, const std::optional<terrain::WaterPlane>& plane) noexcept;
// The next cheaper way to draw the plane, for a step that was refused; `stand_in` is the last.
[[nodiscard]] WaterLook cheaper_water_look(WaterLook look, std::uint32_t family) noexcept;

// The mirror picture this map's plane needs at the step that reads it: size from Water_Render_Target_Resolution (LWD-14), or `edge`
// when it is not 0 (for measuring), and the types that take part (LWD-17). Nothing for dry maps and lava.
[[nodiscard]] std::optional<GodotRenderer::MirrorPicture> mirror_for(const vfs::Vfs& filesystem, const assets::Map& map,
    const assets::ObjectTypeCatalog& types, std::uint32_t edge);

struct WaterComposition final {
    std::string status{"absent"};
    std::string cause;
    std::optional<terrain::WaterPlane> plane;
    bool plane_drawn{};
    std::size_t rivers_drawn{};
    std::size_t water_decoration_tracks_drawn{};
    std::size_t terrain_tracks_drawn{};
    std::uint32_t rivers_skipped{};
    WaterLook look{WaterLook::standard};
    // Why the wanted step was refused, the first reason; `look` is the cheaper one that is drawn then.
    std::string refused;
    // The plane's textures move: the battle's ground clock goes to `eawr_water_time` (LWD-08).
    bool moving{};
    // The tracks whose texture moves: the same clock goes to their `eawr_track_time` (TT-10).
    std::vector<sim::AssetId> track_clock_assets;
    // How many objects the plane is; each is left out of the picture by its own bounds.
    std::size_t plane_pieces{};
};

// Live terrain and water share one RGB multiplier at zero sight. The diagnostic
// grid keeps its exact cell samples and has no colour binding.
[[nodiscard]] std::optional<assets::Vec3f> land_fog_colour(const vfs::Vfs& filesystem);
[[nodiscard]] std::string with_map_fog(std::string shader, bool live);

// R-12: the effect that draws a water plane of this family.
[[nodiscard]] constexpr std::string_view water_effect(const std::uint32_t family) noexcept {
    return family == 2 ? "TerrainLava.fx" : family == 3 ? "TerrainIce.fx" : "TerrainWater.fx";
}

// #11479, R-FOG-09: the environment's distance fog on the ground and on the land water, by the curves of the mounted effects.
// The ground fades first and is then multiplied by the fog of war, a pass that fades too; without a fog-of-war grid the ground is in full
// sight and that pass is white. The water holds the fog of war in
// its own pass, so it fades last; `effect` is the one its family picks (R-12: water, lava or ice); empty for a track, which stays out of the distance fog.
[[nodiscard]] std::string ground_with_fogs(const GodotRenderer& renderer, std::string shader, bool map_fog, bool live);
// LWD-16: the ground of the mirror picture has no fog of war; the water that shows it has. For a scene with the picture only.
[[nodiscard]] std::string ground_in_mirror(std::string shader);
[[nodiscard]] std::string water_with_fogs(const GodotRenderer& renderer, std::string shader, std::string_view effect,
    bool map_fog, bool live);

// A terrain track's program (TT-05..TT-09): lit by the map's lights, or as stored when lighting is off.
[[nodiscard]] std::string track_shader(bool lit);

// The approximate map-wide plane and the authored terrain tracks, submitted
// in track then water-decoration order using mini 0x10 for classification. `clouds`: the scene's cloud layer readers, null
// without a layer; the plane takes the cloud shadows when its effect file reads them. `sky_colour`: sky_background of the light.
// `look`: from drawn_water_look; `mirror` needs a renderer that has the mirror picture (GodotRenderer::set_mirror).
[[nodiscard]] core::Result<WaterComposition> compose_water(
    GodotRenderer& renderer, const assets::Map& map, const terrain::Mesh& mesh,
    const TextureLookup& lookup, sim::AssetId& next_asset, sim::EntityId& next_entity,
    std::vector<sim::RenderInstance>& instances, bool lit, float time,
    bool diagnostic_fog, std::optional<assets::Vec3f> live_fog, const lighting::EffectCloudReaders* clouds = nullptr,
    WaterLook look = WaterLook::soft_shore, assets::Vec3f sky_colour = {0.3F, 0.3F, 1.0F}, WaterRefusal check = WaterRefusal::none);

// ---- camera ---------------------------------------------------------------------

struct TacticalRequest final {
    std::optional<float> zoom;
    std::optional<float> yaw_degrees;
    // Source X/Y of the camera target.
    std::optional<std::array<float, 2>> target;
};

struct TacticalDefault final {
    FixedCamera camera;
    float zoom{};
    float yaw_degrees{};
    float distance{};
    float pitch_degrees{};
    std::array<float, 3> target_source{};
    std::string target_origin;
    std::string tactical_xml_sha256;
};

// The Land_Mode tactical camera from the effective-VFS XML constants, at the
// default distance and yaw, aimed at the first Player_0 spawn marker (the
// skirmish start), else the terrain centre, at the terrain height there.
[[nodiscard]] core::Result<TacticalDefault> tactical_default(
    const vfs::Vfs& filesystem, const assets::Map& map, const terrain::Mesh& mesh,
    std::uint32_t width, std::uint32_t height, const TacticalRequest& request);

} // namespace eawr::presentation::godot_backend::land_look
