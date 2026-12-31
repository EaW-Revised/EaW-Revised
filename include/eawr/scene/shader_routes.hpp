#pragma once

// Which route draws a placed surface of a given shader program, and an audit of a mounted mod stack for the shader names
// that no route handles. The audit is the load check's answer to "which layers will a mod silently lose": a surface whose
// shader has no hand-written adapter, no alias, no planet/environment/missing-effect route and no native translation is
// reported shader_unsupported at populate time and its layer is not drawn (scene::Cause::shader_unsupported does not block
// the placement). The same classification runs here over model headers, before any map is loaded.

#include "eawr/core/load_note.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::scene {

enum class ShaderRoute : std::uint8_t {
    hand_adapter,     // a legacy selector (including its compiled-name and source-name aliases)
    planet,           // the stock planet material on a unit or prop
    missing_effect,   // the effect file is absent from the mounted view: the engine's built-in material
    environment,      // drawn only as a sky (skydome, starfield gloss): on a placed object the surface is dropped
    intentional_skip, // stencil shadow volumes (a shadow pass, never colour) and is_undrawn_effect
    translated,       // admitted by the native shader translation (experimental, off by default)
    unhandled,        // none of the above: the surface is reported shader_unsupported and its layer is dropped
};

[[nodiscard]] std::string_view to_string(ShaderRoute route) noexcept;

// The route of one surface. `effect_missing` is scene::missing_material_effect for the program; `translated` is whether the
// native translation admitted it (always false where no renderer runs).
[[nodiscard]] ShaderRoute shader_route(std::string_view shader, bool effect_missing, bool translated = false) noexcept;

// The names only the space environment draws (assets/environment_shaders.hpp, the table the environment scene's route
// selection also reads).
[[nodiscard]] bool is_environment_route_shader(std::string_view shader) noexcept;

// Whether a placed object loses a surface of this route without anyone having decided so: nothing draws it at all, or only the
// sky does. These surfaces are named in the log and counted as unhandled; the other undrawn ones are left out on purpose.
[[nodiscard]] bool is_dropped_on_objects(ShaderRoute route) noexcept;

// Effects whose surfaces stay undrawn on purpose: map markers, collision meshes and the light visualiser. The reasons, and
// what is still unknown about the original, are in docs/behaviour/undrawn-effects.md. shader_route answers intentional_skip
// for them, so the `gaps` translation policy leaves them out too. This is the one place to change. Either extension counts.
[[nodiscard]] bool is_undrawn_effect(std::string_view shader) noexcept;

// Which surfaces the native shader translation may draw (docs/behaviour/shader-activation.md, SAC-12..15).
enum class TranslationPolicy : std::uint8_t {
    off,  // none
    gaps, // a surface no other route draws or skips, and one whose effect file our own shader was not checked against
    all,  // every admitted effect, also one a hand adapter draws
};
// What a player gets without a switch. The translator exists for Windows only; elsewhere our own shaders draw everything. The load
// check's note says what happens under it.
#ifdef _WIN32
inline constexpr TranslationPolicy default_translation_policy = TranslationPolicy::gaps;
#else
inline constexpr TranslationPolicy default_translation_policy = TranslationPolicy::off;
#endif

// The policy one command-line argument names: `--eawr-shader-translation` alone is `all`, `--eawr-shader-translation=<off|gaps|all>`
// names one. nullopt for any other argument, an unknown value included (is_translation_argument tells the two apart).
[[nodiscard]] std::optional<TranslationPolicy> parse_translation_policy(std::string_view argument) noexcept;
[[nodiscard]] bool is_translation_argument(std::string_view argument) noexcept;

// Whether `policy` lets the native translation try a surface of this program, by its name alone; shader_route decides what a gap
// is. A name one of our own shaders draws is also tried when its mounted file is unchecked (scene/checked_effects.hpp).
[[nodiscard]] bool translation_tries(TranslationPolicy policy, std::string_view shader, bool effect_missing) noexcept;

struct ShaderAuditEntry final {
    std::string shader;        // first spelling seen
    std::string layer;         // the mounted layer that supplies the winning model files
    std::string example_model; // a logical path of one model that names it
    std::uint64_t meshes{};    // visible submeshes naming it
    std::uint64_t models{};    // winning model files naming it on a visible mesh
    std::string unmarked_effect{}; // in unhandled only: mounted game effect path excluded by SAC-13 for lack of a vertex marker
};

struct ShaderAuditRouteEntry final {
    ShaderAuditEntry use;
    ShaderRoute route{ShaderRoute::unhandled};
};

// A model with a visible surface of a program only the sky draws (ShaderRoute::environment).
struct ShaderAuditSkyUse final {
    std::string shader;  // the smallest spelling in this model
    std::string layer;
    std::string model;   // logical path
    std::uint64_t meshes{};
    bool backdrop{};     // the model has a planet or nebula surface too, so a space map draws all of it as its backdrop
};

struct ShaderAudit final {
    std::uint64_t models_scanned{};
    std::uint64_t models_unreadable{};
    std::uint64_t visible_meshes{};
    // Visible submesh count per route (every route, so a reader sees how much of the stack each one carries).
    std::map<ShaderRoute, std::uint64_t> by_route;
    // Optional census, including handled entries; grouped by layer, name and route.
    std::vector<ShaderAuditRouteEntry> routes;
    // The unhandled names, per layer, ordered by layer then descending mesh count then name.
    std::vector<ShaderAuditEntry> unhandled;
    // Every model with a sky-only surface, in the scan's order.
    std::vector<ShaderAuditSkyUse> sky_uses;
};

// Scans every winning model of data/art/models in the mounted view by its chunk headers only. `translated` may be empty.
// `mesh_detail` is the MeshDetail setting (docs/graphics-features.md): like the draw selection, only the one authored
// `_LODn` level of a model that setting picks counts (scene/mesh_levels.hpp); an untagged mesh always counts. A negative
// value (the default, the census tool's existing numbers) counts every visible mesh of every level.
[[nodiscard]] ShaderAudit audit_model_shaders(const vfs::Vfs& filesystem, bool (*translated)(std::string_view) = nullptr,
                                               bool collect_routes = false, float mesh_detail = -1.0F);

// What a populate actually dropped. A surface of a drawn placement that has no material (its shader is unsupported) is not
// drawn; this groups those surfaces by shader so a map's report says which layers of which models are missing. Stencil
// shadow volumes and is_undrawn_effect surfaces are listed with route intentional_skip and left out of `unhandled_surfaces`.
// A sky-only surface on a placed object is listed with route environment and counted there (is_dropped_on_objects).
struct DroppedLayer final {
    std::string shader;       // first spelling seen
    ShaderRoute route{ShaderRoute::unhandled};
    std::uint64_t surfaces{}; // dropped surfaces over every drawn placement (one per placement and submesh)
    std::uint64_t placements{};
    std::string object_type;  // the first placement's object type
    std::string model_path;   // and its model
};

struct DroppedLayers final {
    std::uint64_t surfaces{};            // every dropped surface
    std::uint64_t unhandled_surfaces{};  // those of is_dropped_on_objects (the real gap)
    std::vector<DroppedLayer> by_shader; // descending surface count, then name
};

// `drawn` are the placements the scene draws (a land placement that is drawable, a space placement whose role is drawn).
[[nodiscard]] DroppedLayers dropped_layers(std::span<const Placement* const> drawn);

// {"surfaces": n, "unhandled_surfaces": n, "by_shader": [{"shader", "route", "surfaces", "placements", "object_type",
// "model_path"}, ...]}
[[nodiscard]] std::string dropped_layers_json(const DroppedLayers& dropped);

// One log line: "N dropped surfaces (M unhandled): Shader xK, ..." or "no dropped surfaces".
[[nodiscard]] std::string dropped_layers_summary(const DroppedLayers& dropped);

// One class C note per unhandled (layer, shader), action skipped_object: the layer-relative file is the example model.
[[nodiscard]] std::vector<core::LoadNote> shader_audit_notes(const ShaderAudit& audit);

// The model file names (lower case, no folder or extension) that game objects other than skies name as their land or space
// model, each with the first such object. `definitions` is a catalog's list; a variant that inherits its model is covered by
// the object it inherits from.
[[nodiscard]] std::map<std::string, std::string> object_model_types(std::span<const data::Definition> definitions);

// One class C note per (layer, sky-only shader) that an object of `object_models` uses: that part of the object is not drawn.
// A model that is only a sky, or a space map's backdrop, gives none.
[[nodiscard]] std::vector<core::LoadNote> sky_effect_notes(const ShaderAudit& audit,
                                                           const std::map<std::string, std::string>& object_models);

inline constexpr std::string_view shader_unrouted_code = "EAWR-LOAD-2000";
inline constexpr std::string_view sky_effect_code = "EAWR-LOAD-2002";

} // namespace eawr::scene
