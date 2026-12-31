#pragma once
#include "eawr/scene/mesh_levels.hpp"
#include "eawr/assets/memory.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/core/result.hpp"
#include "eawr/data/xml_fwd.hpp"
#include "eawr/sim/commands.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/snapshot.hpp"
#include "eawr/sim/world.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>
#include <utility>

// Static scene builder (P1-11). Application/data side: it reads a loaded TED
// map and the effective XML catalog and produces a deterministic static scene
// of fixed transforms and stable asset IDs. The simulation never sees XML, VFS
// paths or engine resources; it is handed only what `Scene::instances()`
// returns. Nothing here depends on an engine.
namespace eawr::diagnostics { class OwnerCensus; }
namespace eawr::scene {

inline constexpr std::uint32_t contract_version = 1;

namespace diagnostic_codes {
inline constexpr std::string_view nonfinite = "EAWR-SCENE-0001";
inline constexpr std::string_view overflow = "EAWR-SCENE-0002";
inline constexpr std::string_view invalid_workers = "EAWR-SCENE-0003";
} // namespace diagnostic_codes

// Why a placement does not fully resolve. Every cause is counted; none is a
// reason to drop the placement from the scene or from a denominator.
enum class Cause : std::uint8_t {
    crc_absent,              // record carries no valid type CRC
    crc_missing,             // CRC matches no active catalog winner
    crc_collision,           // CRC matches several winners
    object_unresolvable,     // catalog could not resolve the effective object
    model_undeclared,        // no model tag anywhere in the derive chain
    model_not_in_vfs,        // declared model name probes to no file
    model_particle_system,   // model is a particle ALO, not a mesh model
    model_failed_to_load,    // model file exists but did not decode
    model_has_no_surface,    // model decodes with no visible submesh
    texture_unresolved,      // a declared texture parameter probes to no file
    shader_unsupported,      // a visible submesh selects an unsupported program
    effect_unresolved,       // an attached proxy effect probes to no file
    scale_invalid,           // Scale_Factor is malformed or not positive
    position_absent,         // record carries no position mini
    orientation_three_axis,  // historical evidence cause; sourced finite triples no longer emit it
    transform_nonfinite,     // a TED float is NaN or infinite
    transform_overflow,      // a converted value leaves the Q24 range
    orientation_absent,      // record carries no valid orientation mini
};

[[nodiscard]] std::string_view to_string(Cause cause) noexcept;
[[nodiscard]] std::span<const Cause> all_causes() noexcept;

// Whether a cause means the placement cannot be drawn at all, as opposed to
// being drawn with some of its surfaces or effects missing.
[[nodiscard]] bool blocks_drawing(Cause cause) noexcept;

struct Issue final {
    Cause cause{};
    // The unresolved name (a model, texture, shader or effect name, or the
    // CRC in hex). Never a host path.
    std::string detail;

    friend bool operator==(const Issue&, const Issue&) = default;
};

// Where a resolved value came from. For an XML value this is the tag, the
// object in the derive chain that supplied it and that object's source file;
// for a model-derived value the tag names the model field.
struct Provenance final {
    std::string tag;
    std::string source_object_id;
    std::string logical_path;
    std::uint64_t line{};
};

// The legacy-effect selectors the versioned material interface accepts. This
// table is the one shared copy on the data side; a structural test holds it
// equal to plan/inventories/godot-material-coverage.json.
struct LegacySelector final {
    std::string_view program;
    std::string_view technique;
    std::string_view pass;
    // The descriptor's render phase: a transparent-phase effect is drawn in
    // the transparent pass, everything else in the opaque pass.
    bool transparent{};
    // The selected adapter computes on stored 8-bit values as retail does
    // (docs/rendering.md colour policy), so colour constants such as the team
    // colour bind as stored values, not decoded to linear light.
    bool stored_values{};
};
[[nodiscard]] std::span<const LegacySelector> legacy_selectors() noexcept;
// ASCII case-insensitive; the .fx and .fxo spellings of a program are the same effect (CEM-05, assets/effect_name.hpp).
[[nodiscard]] const LegacySelector* find_legacy_selector(std::string_view program) noexcept;

// Static placements select ALT0 and hide girder meshes when a model has an
// intact ALT0 state; models without one keep their authored visible meshes.
[[nodiscard]] bool static_mesh_visible(const assets::Model& model, const assets::Mesh& mesh) noexcept;

// Capture-point XML marks objects whose idle clips select different visible
// bones for each owner. The bones whose first-frame visibility differs among
// those clips are ownership art; an uncaptured point draws only its invariant
// meshes (and follows the ALO bind visibility for the others).
[[nodiscard]] std::vector<std::uint8_t> capture_variant_bones(
    const assets::Model& model, std::span<const assets::Animation> idle_clips);
[[nodiscard]] bool uncaptured_mesh_visible(const assets::Model& model,
    const assets::Mesh& mesh, std::span<const std::uint8_t> variant_bones) noexcept;

// Team colour (P1-11 #32). A placement's owner is the signed 32-bit TED
// 1100/1113/1200 mini 2 (last valid occurrence). On an editor-authored map
// player index i is the i-th faction the catalog loads, in registry order
// (docs/asset-formats.md). WGT-120: without team colours, and for a neutral
// owner always, the colour is the type's nonzero <No_Colorization_Color>, else
// that faction's; with team colours (BuildInput::player_colours) it is the
// faction's <Color>. The first three 0..255 components count. Status:
//   faction_colour     resolved from the faction (the provenance names the tag)
//   type_colour        resolved from the object's type
//   owner_absent       no valid mini 2
//   owner_unmapped     the index names no loaded faction
//   colour_undeclared  neither type nor faction declares a colour
//   colour_invalid     the faction's colour is not three or four integers in 0..255
[[nodiscard]] std::span<const std::string_view> team_colour_statuses() noexcept;

// Whether an effect declares the engine-driven Colorization parameter (the
// P1-02 descriptor corpus), so a consumer binds the owner's team colour to it.
// The program is matched like find_legacy_selector.
[[nodiscard]] bool colorizes(std::string_view program) noexcept;

// Whether the original, at map load, merges every decoration (Is_Decoration) of this model into one mesh per group of
// neighbours: each mesh has one material, none is a tree or skinned, and nothing but meshes hangs on the model. The merge
// moves the positions only, so such an object is lit with the normals of its file (BML-01, docs/behaviour/batch-mesh-light.md).
[[nodiscard]] bool merged_into_one_mesh(const assets::Model& model) noexcept;

// The Colorization binding for a program without a legacy selector: each
// 0..255 sRGB-encoded channel decoded to linear light, alpha 1. Every
// colorizing selector computes on stored values and takes the overload below.
[[nodiscard]] assets::Vec4f colorization_binding(const std::array<std::uint8_t, 3>& rgb) noexcept;

// The Colorization binding for a team colour on `program`'s selected
// technique: each channel as the stored value 0..255 / 255 when that adapter
// computes on stored values, decoded to linear light otherwise; alpha 1.
[[nodiscard]] assets::Vec4f colorization_binding(
    std::string_view program, const std::array<std::uint8_t, 3>& rgb) noexcept;

// The factions in the order player indices name them: active faction
// definitions by registry then definition order, each id once.
[[nodiscard]] std::vector<std::string> faction_order(const data::Catalog& catalog);

struct TextureBinding final {
    std::string parameter;
    std::string declared;
    std::string resolved;  // logical path, empty when unresolved
};

struct Surface final {
    std::uint32_t mesh_index{};
    std::uint32_t submesh_index{};
    std::string mesh_name;
    // The authored effect name, or the program it really is in the mounted content (AssetAccess::effect_alias).
    std::string shader;
    // The scene has a material for it: a legacy selector, the missing-effect fallback, a native translation or the
    // planet material (`planet_effect`, which has no selector). A consumer that must build the material itself asks
    // draws_in_space() (or checks planet_effect) instead of reading this alone.
    bool supported{};
    std::string technique;
    std::string pass;
    std::vector<TextureBinding> textures;
    // ALDEFAULT-01: effect lookup failed; use the built-in green material.
    bool effect_missing{};
    bool translated{};
    // The stock planet material (Planet.fx, t0/t0_p0 fallback) on a unit or prop surface. It is supported, but it is
    // not a legacy selector: the viewer builds its material through the environment planet adapter
    // (presentation::space::plan_environment_effect), so material_selector() stays null for it.
    bool planet_effect{};
    // What the renderer uploads for it, known here because the model is in hand: a battle adds it up before it loads (#13663).
    bool skinned{};
    std::uint32_t vertices{}, indices{};
};

// Whether `program` names the stock planet material (matched like find_legacy_selector).
[[nodiscard]] bool is_planet_effect(std::string_view program) noexcept;

// Whether the space compose can build a material for the surface: a supported surface with a legacy selector (or its
// markers) or the planet material. The one definition of "drawable in a space scene" for supported surfaces.
[[nodiscard]] inline bool draws_in_space(const Surface& surface) noexcept;

// The renderer-owned selector used only after mounted-file lookup establishes
// absence. The authored effect name remains on Surface for evidence.
[[nodiscard]] const LegacySelector& missing_effect_selector() noexcept;
// Admission marker only: its empty program cannot validate as a legacy
// material. A failed native upload therefore omits an unknown effect.
[[nodiscard]] inline const LegacySelector& translated_material_selector() noexcept {
    static constexpr LegacySelector selector{}; return selector;
}
[[nodiscard]] const LegacySelector* material_selector(const Surface& surface) noexcept;

// The one way from a shader name in a model to the selector of ours that draws it in a mounted view. A surface of a static scene
// has gone this way already (material_selector above); whatever draws a model's surface by itself asks here and never looks the
// name up on its own, because a mod's file may be another form of the effect (compiled_effect_alias).
struct MountedSelector final {
    const LegacySelector* selector{}; // null: none of ours draws it
    bool effect_missing{};            // no effect file: `selector` is the built-in material
};
[[nodiscard]] MountedSelector mounted_selector(const vfs::Vfs& filesystem, std::string_view shader);

inline bool draws_in_space(const Surface& surface) noexcept {
    return surface.supported && (surface.planet_effect || material_selector(surface) != nullptr);
}

struct AttachedEffect final {
    std::string proxy_name;
    std::string resolved;  // logical path, empty when unresolved
    std::uint32_t bone{};
    // True when the file was found only after removing a trailing
    // `_ALT<digits>` from the proxy name.
    bool alternate_suffix_removed{};
};

// A model as the scene sees it: resolved once per distinct logical path.
struct ModelFacts final {
    std::string logical_path;
    std::string sha256;
    int highest_lod{-1};
    std::vector<Surface> surfaces;
    std::vector<AttachedEffect> effects;
    std::string idle_animation;  // logical path, empty when none was found
    bool loaded{};
    bool particle_system{};
};

// Asset access is injected so the builder never opens a host path and tests
// can supply in-memory assets. `exists` probes a canonical logical path;
// `model` loads one, returning nullptr when the path does not decode, and
// `particle_system` says whether a failed load was a particle ALO. Callers own
// any caching.
struct AssetAccess final {
    std::function<bool(std::string_view logical_path)> exists;
    std::function<const assets::Model*(std::string_view logical_path)> model;
    std::function<std::string(std::string_view logical_path)> sha256;
    std::function<bool(std::string_view logical_path)> particle_system;
    std::function<bool(const assets::Submesh& surface)> admitted_shader{};
    // Whether the compiled effect at a path declares every named floating-point parameter.
    std::function<bool(std::string_view logical_path, std::span<const std::string_view> names)> effect_declares{};
    // CEM-12: the program an authored effect name really is in the mounted content, or empty (mounted_effect_alias). An access
    // that no mount stands behind has none: the scene then lists the authored program.
    std::function<std::string(std::string_view program)> effect_alias{};
    // The content fingerprint of the compiled effect at a path (assets::effect_version); none when it has none.
    std::function<std::optional<std::uint64_t>(std::string_view logical_path)> effect_content{};
};

// ALDEFAULT-01: only absence of both source and compiled effects selects the
// built-in fallback. A present but unsupported effect stays unsupported.
// With no existence provider, absence has not been established.
[[nodiscard]] bool missing_material_effect(const AssetAccess& access, std::string_view program);

// CEM-12: a mod may ship the `Planet_Deathstar` family's code as its own compiled `Planet` effect; the engine then runs that
// family for every model that names Planet.fx. Returns "Planet_Deathstar.fx" when `program` is Planet.fx and the mounted
// Planet effect is that family: it declares every shading input only that family has, or it has the content hash of the
// mounted Planet_Deathstar effect (a mod need not ship that file). Otherwise an empty string: the stock Planet effect
// declares none of those inputs and keeps the stock route. Data-driven: nothing names a mod.
// CEM-32: likewise "MeshBumpLobesColorize.fx", a project label, when `program` is MeshBumpColorize.fx and the mounted effect
// declares the light lobe strengths only that hull effect has.
// CEM-17, CEM-19: likewise the selector that the mounted version's line in the table of checked effects names.
[[nodiscard]] std::string compiled_effect_alias(const AssetAccess& access, std::string_view program);
// The program a surface naming `program` is drawn with: its alias where the caller resolves them, else the name itself.
[[nodiscard]] std::string drawn_program(const AssetAccess& access, std::string_view program);
// compiled_effect_alias for the mounted files, found once per mount; safe on any thread. It reads the files a player sees
// (Vfs::display_files), never as a part of a match's content agreement.
[[nodiscard]] std::string mounted_effect_alias(const vfs::Vfs& filesystem, std::string_view program);
// CEM-32: whether a mod's lobe hull effect is drawn with its own selector (the default). Off, for a comparison: it has the stock look.
void set_lobe_hulls(bool on) noexcept;

// Resolve each model proxy in ordinal order, including the documented ALT-number fallback.
// Shared by scene construction and runtime hardpoint attachments (BP-67).
[[nodiscard]] std::vector<AttachedEffect> model_proxy_effects(const AssetAccess& access, const assets::Model& model);

// WBP-17: runtime construction keeps authored alternate meshes available.
[[nodiscard]] std::vector<Surface> construction_surfaces(const AssetAccess& access, const std::string& path);
[[nodiscard]] std::optional<std::uint32_t> mesh_alternate(std::string_view name) noexcept;

// WBS-03: the highest alternate any part of the model names, meshes and effect proxies alike; empty when none does.
[[nodiscard]] std::optional<std::uint32_t> highest_alternate(const assets::Model& model) noexcept;

// WBS-02, WBS-05: the alternate a placement drawn from the map itself shows its effects in. Its meshes are those of the
// intact state (static_mesh_visible), and an object that takes damage in a battle is drawn by the session instead.
inline constexpr std::uint32_t static_effect_alternate = 0;
// The `_LOD<n>` level whose effects show at mesh detail `detail`: the level selected_mesh_lod picks, counted over every
// part of the model like highest_alternate (project choice: no scanned model tags an effect with a level). Empty when no
// part names one.
[[nodiscard]] std::optional<std::uint32_t> effect_detail_level(const assets::Model& model, float detail) noexcept;

// Fixed transform in the TED source basis (right-handed, X-right, Y-forward,
// Z-up), already in the simulation's Q24 representation.
struct Transform final {
    std::array<std::int64_t, 3> position_raw{};
    std::int64_t yaw_degrees_raw{};
    std::int64_t scale_raw{sim::math::Fixed::scale};
    sim::math::Mat3x4 matrix{};
};

struct Placement final {
    std::uint64_t scene_ordinal{};
    sim::EntityId entity_id{};
    std::string map_logical_path;
    std::uint32_t record_ordinal{};
    std::optional<std::uint32_t> serialized_object_id;
    std::optional<std::uint32_t> type_crc;

    std::string object_id;
    Provenance object_provenance;

    std::string model_declared;
    Provenance model_provenance;
    std::string model_path;
    int highest_lod{-1};
    sim::AssetId asset_id{};  // 0 when no model resolved

    std::int64_t scale_raw{sim::math::Fixed::scale};
    bool scale_declared{};
    Provenance scale_provenance;

    // Team colour (see team_colour_statuses). The owner is the TED record's
    // player index; the colour is its type's or faction's, with provenance.
    std::optional<std::int32_t> owner_player;
    std::string owner_faction;
    enum class CaptureState : std::uint8_t { uncaptured, controlled };
    // A gameplay owner can later select the corresponding idle clip. TED's
    // editor owner_player remains separate from this runtime capture state.
    bool capture_point{};
    bool decoration{};  // Is_Decoration; see merged_into_one_mesh
    bool reinforcement_point{};  // A station may have a faction model without capture behaviour.
    bool marker{};               // UDE-05, #13635: the scene gives a marker no model.
    CaptureState capture_state{CaptureState::uncaptured};
    std::string capture_owner_faction;
    std::optional<std::array<std::uint8_t, 3>> team_colour;
    std::string team_colour_status{"owner_absent"};
    Provenance team_colour_provenance;
    std::string idle_animation;
    std::string idle_animation_status{"none"};
    Provenance idle_animation_provenance;

    std::vector<Surface> surfaces;
    std::vector<AttachedEffect> effects;
    std::optional<Transform> transform;
    std::vector<Issue> issues;  // sorted by cause then detail, unique
    // BP-70: the root model is a particle system the object runs as its own effect (no mesh, no skeleton).
    bool particle_root{};
    // #8526: the model loads but has no mesh (a bare skeleton), and the object's hardpoints hang Model_To_Attach
    // art on its bones. It has no surface of its own and draws through those attachments.
    bool attachment_owner{};

    [[nodiscard]] bool resolved() const noexcept { return issues.empty(); }
    [[nodiscard]] bool drawable() const noexcept;
    // drawable(), or a resolved, placed attachment owner whose hardpoint art carries its whole look (#8526).
    [[nodiscard]] bool composable() const noexcept;
};

[[nodiscard]] inline int placement_mesh_lod(const Placement& placement, const float detail) {
    int highest = placement.highest_lod;
    for (const auto& surface : placement.surfaces) highest = std::max(highest, mesh_levels(surface.mesh_name).lod);
    return selected_mesh_lod(highest, detail);
}

struct SceneAsset final {
    sim::AssetId asset_id{};
    std::string logical_path;
    std::string sha256;
};

// Compact diagnostic grouping. A placement contributes once to each distinct
// issue (cause/detail); the model path stays empty when resolution stopped
// before model lookup. Shadow-volume issues remain visible here even when a
// different surface makes the placement drawable.
struct IssueGroup final {
    Cause cause{};
    std::string object_id;
    std::string model_path;
    std::string detail;
    std::uint64_t count{};

    friend bool operator==(const IssueGroup&, const IssueGroup&) = default;
};

struct Scene final {
    std::uint32_t contract_version{scene::contract_version};
    std::string map_logical_path;
    std::string map_sha256;
    std::string map_kind;
    std::vector<SceneAsset> assets;  // sorted by logical path; ids 1..N
    std::vector<Placement> placements;  // scene order
    std::string scene_sha256;

    [[nodiscard]] std::uint64_t count(Cause cause) const noexcept;
    [[nodiscard]] std::uint64_t resolved_count() const noexcept;
    [[nodiscard]] std::uint64_t drawable_count() const noexcept;
    // What the simulation receives: one fixed transform and stable asset ID
    // per drawable placement, in scene order.
    [[nodiscard]] std::vector<sim::RenderInstance> instances() const;
};

[[nodiscard]] std::vector<IssueGroup> issue_groups(const Scene& scene);

struct BuildInput final {
    const assets::Map* map{};
    std::string map_sha256;
    const data::Catalog* catalog{};
    AssetAccess access;
    // BP-70: a live-session object placed past the map's records (not a map record). A particle-system
    // root model is such an object's effect; the same model on a map record stays on the map particle route.
    bool live_objects{};
    // WGT-120: the battle runs with team colours (a skirmish). Off: a campaign battle, a demo map, a map opened alone.
    bool player_colours{};
    // WGT-57/101: props the battle adds to the map's records (replacements of a destroyed planet backdrop), taken in
    // order after the map's own placements; their record ordinals lie past the map's.
    const std::vector<assets::Placement>* extra_placements{};
};

struct ExecutionStats final {
    std::size_t workers_requested{};
    std::size_t partitions_completed{};
    std::size_t placement_count{};
    std::vector<std::size_t> partition_placement_counts;
    std::size_t observed_worker_threads{};
};

struct BuildResult final {
    Scene scene;
    ExecutionStats execution;
};

// Exact conversion of an IEEE-754 binary32 value to Q24, rounding once to
// nearest with ties to even. NaN and infinity fail with `nonfinite`; a value
// outside the signed 64-bit raw range fails with `overflow`. The conversion
// is integer-only, so it does not depend on the host floating-point mode.
[[nodiscard]] core::Result<sim::math::Fixed> fixed_from_binary32(float value);

// The one conversion from a placed object's TED/XML orientation to its model
// transform (R-ROT-01, yaw-only form): the model first turns a fixed +90
// degrees about its own +Z, then yaws by `yaw` degrees counter-clockwise about
// source +Z, scales uniformly by `scale` and translates. The quarter turn is
// exact, so it adds no rounding. FoC keeps the same triple verbatim as the
// object's facing, so the simulation's heading is `yaw` itself (0 along +X,
// R-ROT-04); a model whose nose is on model -Y is drawn heading that way.
[[nodiscard]] core::Result<sim::math::Mat3x4> placement_transform(
    sim::math::Fixed x, sim::math::Fixed y, sim::math::Fixed z,
    sim::math::Fixed yaw_degrees, sim::math::Fixed scale);

// The same with a roll of `roll_degrees` about the object's forward axis between
// the quarter turn and the yaw (R-ROT-01 with pitch zero: Rz(yaw) Rx(roll)
// Rz(+90)); a live ship banking in a turn (#351). A zero roll is exactly the
// yaw-only form.
[[nodiscard]] core::Result<sim::math::Mat3x4> placement_transform(
    sim::math::Fixed x, sim::math::Fixed y, sim::math::Fixed z,
    sim::math::Fixed yaw_degrees, sim::math::Fixed roll_degrees, sim::math::Fixed scale);

// The full R-ROT-01 form, Rz(yaw) Ry(pitch) Rx(roll) Rz(+90), for an object whose facing
// triple has all three angles, such as a tumbling breakoff prop (#391). A zero pitch is
// exactly the roll form above.
[[nodiscard]] core::Result<sim::math::Mat3x4> placement_transform(
    sim::math::Fixed x, sim::math::Fixed y, sim::math::Fixed z, sim::math::Fixed yaw_degrees,
    sim::math::Fixed pitch_degrees, sim::math::Fixed roll_degrees, sim::math::Fixed scale);

// The transform a build gives `placement`'s object at the pose of `source`; empty where that pose does not convert. For a
// placement already built at another pose: nothing else in it depends on the pose.
[[nodiscard]] std::optional<Transform> transform_at(const Placement& placement, const assets::Placement& source);

// The model file scene::build gives a placement of `object_id` in a `kind` map: the kind-specific model tag where the
// object declares one, else Model_Name, probed in the VFS as the build does. Empty when the object does not resolve, names no
// model or the file is not mounted. A read-ahead hint only (nothing decodes or validates the model), so a caller that
// reads ahead of a build asks the same file the build will.
[[nodiscard]] std::string placement_model_path(const data::Catalog& catalog, const AssetAccess& access,
                                               std::string_view object_id, std::optional<assets::MapKind> kind);

[[nodiscard]] Scene build(const BuildInput& input);
// The same ordered placements and asset IDs as build(), for callers that
// discard the temporary scene. No scene serialization or scene digest.
[[nodiscard]] std::vector<Placement> build_placements(const BuildInput& input);
[[nodiscard]] core::Result<BuildResult> build(const BuildInput& input,
                                               const sim::PartitionExecutor& executor);

inline constexpr std::uint64_t default_model_cache_budget_bytes = 128ULL << 20U;

// Memoising AssetAccess over a mounted VFS, for callers that build many scenes
// against one mount. Decoded models are immutable and shared by resolved file
// identity. Strong cache retention is unlimited until a byte budget is set;
// explicit owners and each wrapper's raw model pointers survive cache eviction.
// A persistent source of per-file SHA-256 receipts (the model-facts store implements it, platform/model_facts.hpp). The asset
// cache asks it before hashing the bytes of a model it is decoding and tells it the hash it computed. It is handed the bytes the
// caller holds, so an implementation can check them against what it recorded; the answer must be the SHA-256 of exactly those
// bytes as far as the store's trust model (path, size, modification time and a cheap content check, docs/model-facts-store.md)
// can tell. An implementation that cannot vouch for a path (no stamp, a preparation view) answers nothing. A digest that came
// from here is tagged as such in the asset cache and is never used by an identity consumer (a view with a content contract, a
// multiplayer load): those hash the bytes. Thread-safe: decode-ahead readers call it concurrently.
class FileHashCache {
public:
    virtual ~FileHashCache() = default;
    // The 64-digit lower-case hex SHA-256 recorded for the path's current source and these bytes, or empty (no record, stale,
    // damaged, or the content check differs).
    [[nodiscard]] virtual std::string lookup(const vfs::Vfs& filesystem, std::string_view logical_path,
                                             std::span<const std::byte> bytes) = 0;
    // Remember the SHA-256 (64 hex digits) just computed from these bytes of the path's current source.
    virtual void record(const vfs::Vfs& filesystem, std::string_view logical_path, std::span<const std::byte> bytes,
                        std::string_view sha256_hex) = 0;
};
// The process-wide cache (nullptr: every file is hashed from its bytes, as before).
void set_file_hash_cache(std::shared_ptr<FileHashCache> cache);
[[nodiscard]] std::shared_ptr<FileHashCache> file_hash_cache();

class VfsAssetCache final {
    struct ModelStore;
public:
    struct ModelStats final {
        std::uint64_t calls{}, hits{}, misses{}, unique_loads{};
        std::uint64_t entries{}, successful_entries{}, failed_entries{}, particle_entries{};
        std::uint64_t cache_budget_bytes{}, cache_retained_bytes{}, cache_evictions{};
        // Actual decode attempts after the GC preparation boundary, including
        // late arrival fallbacks. Initial campaign preparation is not included.
        // A tactical (non-GC) load counts the decodes after end_model_load the same way.
        std::uint64_t gameplay_loads{}, battle_loads{}, battle_load_boundaries{};
        std::string first_gameplay_model; // Empty when the zero-gameplay-decode gate passes.
        // release_raw_pins(): calls that released this mount's wrapper pins, pins dropped, and calls refused because
        // the load phase was over (the gate that keeps the release out of gameplay; expected 0).
        std::uint64_t raw_pin_releases{}, raw_pins_released{}, raw_pin_release_refused{};
        // Owner-census diagnostic: decodes a fresh LRU of each budget would have done over
        // the same request sequence (no effect on the real cache). Empty when census is off.
        struct BudgetReplay final { std::uint64_t budget_bytes{}, decodes{}; };
        std::vector<BudgetReplay> budget_replay;
        // Current live decoded allocations, including caller/renderer owners;
        // calls/hits/misses/unique_loads above are cumulative work counters.
        assets::PayloadCapacity capacity;
    };
    explicit VfsAssetCache(const vfs::Vfs& filesystem);
    ~VfsAssetCache();
    VfsAssetCache(const VfsAssetCache&) = delete;
    VfsAssetCache& operator=(const VfsAssetCache&) = delete;

    [[nodiscard]] AssetAccess access();
    void set_admitted_shaders(std::function<bool(const assets::Submesh&)> admitted) { admitted_shader_ = std::move(admitted); }
    [[nodiscard]] bool exists(std::string_view logical_path);
    // The returned pointer remains valid until this cache wrapper is destroyed.
    class ModelPreparationScope;
    // The decoded-model store. Every wrapper of a mount shares the mount's store, unless it is given a private one: a
    // preparation running ahead beside a shown scene must not change that scene's cache policy. Null means the mount's.
    using StoreHandle = std::shared_ptr<ModelStore>;
    [[nodiscard]] static StoreHandle make_private_store();
    VfsAssetCache(const vfs::Vfs& filesystem, StoreHandle store);
    using ModelIdentity = std::tuple<bool, std::string, std::string, std::string, vfs::AssetOrigin>;
    // Exactly the shared store key; resolves the winning source without reading model bytes.
    [[nodiscard]] ModelIdentity model_identity(std::string_view logical_path) const;
    [[nodiscard]] const assets::Model* model(std::string_view logical_path, const ModelPreparationScope* preparation = nullptr);
    [[nodiscard]] core::Result<std::shared_ptr<const assets::Model>> shared_model(std::string_view logical_path);
    // Returns the hash of the same bytes used for this decode, even if the bounded store cannot retain the model.
    [[nodiscard]] core::Result<std::shared_ptr<const assets::Model>> shared_model(std::string_view logical_path, std::string& digest,
        const ModelPreparationScope* preparation = nullptr, bool* digest_from_store = nullptr);
    // Decode-ahead (scene::ModelPrefetch): the same decode as shared_model, but the store does not admit the result to
    // its LRU and the census does not see the request. Negative results are retained without a payload charge.
    // For successful results the caller's shared_ptr is the only owner, so a model nobody
    // asks for is freed when the caller drops it. The first ordinary request for the path admits it, as if it had
    // decoded it itself.
    // `wanted` (may be empty) is asked once, when this request already holds the store's entry and has not decoded yet. When
    // it says no, nothing is decoded and the result is a success holding null. The entry comes first because an ordinary
    // request that arrives after the answer then shares it, instead of both decoding the file.
    [[nodiscard]] core::Result<std::shared_ptr<const assets::Model>> shared_model_ahead(std::string_view logical_path,
        const std::function<bool()>& wanted = {});
    // Drops this wrapper's pins from model(): every pointer model() returned earlier becomes invalid, and a model
    // nothing else owns (no renderer recipe, no strong-LRU entry) is freed, so the load budget can bound it. For a
    // load that composes many models one at a time, called between them. Allowed only while a battle load is open
    // (not after end_model_load, not in galactic gameplay outside a ModelLoadScope): returns false and counts a refusal
    // otherwise, so a gameplay frame can never pay for it.
    bool release_raw_pins();
    [[nodiscard]] std::string sha256(std::string_view logical_path);
    // Whether decodes may take a model's file hash from the process FileHashCache and record the one they compute (default on;
    // never with a content contract either way). The setting belongs to the mount's shared model store, so it covers every
    // wrapper of the mount, the decode-ahead readers' included: the multiplayer table loads turn it off for their duration.
    void set_file_hash_cache_enabled(bool enabled) noexcept;
    [[nodiscard]] bool file_hash_cache_enabled() const noexcept;
    // Identity use of this wrapper's hashes: a view with a content contract, or a mount whose file hash cache is off (every
    // multiplayer load). Such a request is never answered with a digest that came from the FileHashCache, however it was
    // retained (the model store's entries, the mount-wide memo, this wrapper's memo): the bytes are hashed.
    [[nodiscard]] bool identity_hashes() const noexcept;
    [[nodiscard]] bool particle_system(std::string_view logical_path);
    // Only a bounded preparation owns policy: changes below become visible in call order after it closes.
    // A ModelLoadScope opened during a bounded preparation ends that bound early, replays pending policy,
    // then opens a real unbounded battle bracket. The old preparation scope cannot restore policy afterwards.
    // Legacy fallback preparations own no policy: setters and battle brackets apply immediately as usual.
    // Shared by every wrapper of this mounted VFS. Bounds cache-owned vector
    // capacity, never decoding or asset size; zero disables successful retention.
    void set_model_cache_budget(std::uint64_t bytes);
    // Tactical (non-GC) load bracket. begin bounds the strong cache from the first decode (the caller derives the byte
    // count; this library never queries the OS) and re-opens the load phase; end applies the final budget and closes
    // it, so a decode after it counts in ModelStats::gameplay_loads. Both are ignored inside a ModelLoadScope.
    void begin_model_load(std::uint64_t bytes);
    void end_model_load(std::uint64_t bytes);
    // Call once after campaign preparation. This changes cache ownership only;
    // renderer/shared/raw owners keep their pins. An unbounded value is the A/B control.
    void begin_galactic_gameplay(std::uint64_t bytes);
    // A mounted content set may survive a return to the menu. The next
    // campaign prepares with full sharing again and starts fresh phase counters.
    void begin_galactic_preparation();
    // For an ordered preparation consumer that asks at most once per identity. Existing full entries stay protected
    // until that consumer asks for them, so a warm menu cache adds no redecodes. The byte budget bounds unprotected
    // retention; remaining protection is removed and the final budget applied before restoring the incoming policy.
    // Ineligible phases or unproven live entries leave BASE policy untouched. Only a second owned window throws.
    // bounded=false selects the legacy no-op scope; it still refuses an already owned bounded window.
    // Only requests carrying this scope's token release initial protection; unrelated wrappers cannot consume it.
    class ModelPreparationScope final {
    public:
        ModelPreparationScope(const vfs::Vfs& filesystem, std::uint64_t bytes, bool bounded = true, StoreHandle store = {});
        ~ModelPreparationScope();
        ModelPreparationScope(const ModelPreparationScope&) = delete;
        ModelPreparationScope& operator=(const ModelPreparationScope&) = delete;
        [[nodiscard]] bool active() const;
        [[nodiscard]] std::uint64_t initial_bytes() const noexcept { return initial_bytes_; }
        [[nodiscard]] const std::string& fallback_reason() const noexcept { return fallback_reason_; }
    private:
        friend class VfsAssetCache;
        std::shared_ptr<ModelStore> models_;
        std::uint64_t initial_bytes_{};
        std::string fallback_reason_;
    };
    // A later battle may re-read evicted models only inside its loading gate.
    // Restore initial-load sharing there, then the budget in effect at entry.
    class ModelLoadScope final {
    public:
        explicit ModelLoadScope(const vfs::Vfs& filesystem);
        ~ModelLoadScope();
        ModelLoadScope(const ModelLoadScope&) = delete;
        ModelLoadScope& operator=(const ModelLoadScope&) = delete;
    private:
        std::shared_ptr<ModelStore> models_;
    };
    [[nodiscard]] ModelStats model_stats() const;
    // Explicit snapshot only: shared LRU identities plus this wrapper's raw pins.
    // No decoding, cache trimming, or expired-entry removal.
    void owner_census(diagnostics::OwnerCensus& output) const;
    // Complete registration requires activation before any wrapper exists.
    static void enable_owner_census(const vfs::Vfs& filesystem, bool fresh_mount = false);

private:
    struct Loaded;
    [[nodiscard]] std::shared_ptr<const Loaded> loaded_model(std::string_view logical_path, bool ahead = false,
        const ModelPreparationScope* preparation = nullptr, const std::function<bool()>& wanted = {}); // null when not wanted
    void remember_loaded_hash(std::string_view logical_path, const Loaded& loaded);
    const vfs::Vfs* filesystem_;
    std::function<bool(const assets::Submesh&)> admitted_shader_;
    std::shared_ptr<ModelStore> models_;
    // Protected by the shared model-store mutex; first use pins a raw result. Keyed by the Loaded address, so the
    // iteration order differs between runs: only the owner census walks it, and its output sums do not depend on order.
    std::map<const Loaded*, std::shared_ptr<const Loaded>> raw_models_;
    // Intrusive diagnostic registration only when this mount opted in.
    VfsAssetCache* census_previous_{};
    VfsAssetCache* census_next_{};
    bool census_registered_{};
    std::map<std::string, bool, std::less<>> exists_;
    std::map<std::string, std::string, std::less<>> hashes_;
    std::set<std::string, std::less<>> store_hashes_; // the paths of hashes_ whose digest came from the FileHashCache
};

// Canonical text the scene hash is computed over. Exposed so a test can show
// what the hash covers and that it names no host path.
[[nodiscard]] std::string canonical_text(const Scene& scene);

} // namespace eawr::scene
