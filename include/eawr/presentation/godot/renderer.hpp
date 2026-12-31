#pragma once
#include "eawr/assets/memory.hpp"

#include "eawr/presentation/godot/translation_trace.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/presentation/model_upload.hpp"
#include "eawr/presentation/skin_pose_profile.hpp"
#include "eawr/presentation/render_categories.hpp"
#include "eawr/presentation/presentation_budget.hpp"
#include "eawr/presentation/proxy_reservation.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/fog/fog.hpp"
#include "eawr/presentation/lighting/caster_reach.hpp"
#include "eawr/presentation/lighting/distance_fog.hpp"
#include "eawr/presentation/lighting/scene_bloom.hpp"
#include "eawr/presentation/water_view.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace godot {
class Node3D;
class Viewport;
class RID;
}

namespace eawr::presentation::shader_activation { struct Artifact; struct Generation; }

namespace eawr::presentation::lighting { class EffectFogCurves; class EffectCloudReaders; struct CloudCoordinates; }

namespace eawr::presentation::godot_backend {

class ComposeTextureCache;
namespace detail { struct ModelRecipeProbe; struct RecipeMemoryProbe; }

// Mode/setup-owned immutable shader acceptance. Exact backend source is the key;
// materials, bindings, textures and all mutable renderer state remain local.
// A full cache falls back to ordinary resource ownership, without eviction.
class GodotShaderCache final {
public:
    // Sized for one Galactic Conquest session: the galaxy layers and every battle it starts share one
    // cache, which holds the distinct program texts of all of them (a few dozen to ~100 on a large mod).
    static constexpr std::size_t entry_limit = 256;
    static constexpr std::size_t source_byte_limit = 2 * 1024 * 1024;
    // `refused_full` counts programs that fell back to resource ownership because a limit was reached.
    struct Stats final { std::size_t entries{}, source_bytes{}, refused_full{}; };
    // SH-42 counting (proposal 2): what the cache keeps alive past a battle release, so a diagnostic run can tell
    // over-kept token text from the compact reflection a late sampler check actually needs. Vector-byte figures count
    // the element objects (capacity * sizeof element); character figures sum the string payloads separately, so a
    // reader can see the overlap for short strings instead of double-counting them (as write_translation_memory does).
    struct Memory final {
        std::size_t entries{}, source_bytes{}, refused_full{};
        std::size_t uniform_entries{}, uniform_vector_bytes{}, uniform_characters{};
    };
    // SH-42 #13184 verification: re-derive the old engine-supplied answer from each cached source and compare it to
    // the stored flag. `mismatches` must stay 0; `supplied` counts the flags that are set, so that a run which met no
    // engine-supplied sampler cannot pass for a proof. Diagnostic runs only.
    struct FlagCheck final { std::size_t shaders{}, uniforms{}, supplied{}, mismatches{}; };
    GodotShaderCache();
    ~GodotShaderCache();
    [[nodiscard]] Stats stats() const noexcept;
    // Walks every live entry; for the diagnostic report only, never the hot upload path.
    [[nodiscard]] Memory memory() const;
    [[nodiscard]] FlagCheck flag_check() const;
private:
    friend class GodotRenderer;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

namespace fog_diagnostic_codes {
// A declared fog consumer is not a supported fog-stub-v1 material.
inline constexpr std::string_view unsupported_consumer = "EAWR-FOG-0006";
} // namespace fog_diagnostic_codes

// Why an idle placement was reported by GodotRenderer::take_idle_skin_disturbance (counted per cause).
enum class IdleDisturbance : std::uint8_t {
    missing_instance, bind_failed, asset_mismatch, billboard, other_bind, cleared, copied, removed, replaced
};

// Godot owns the window, graphics device, swapchain, resize dispatch and final
// presentation. This adapter owns only RenderingServer resources attached to
// the host node's viewport/scenario; one node bootstraps any number of entities.
class GodotRenderer final : public Renderer {
public:
    using ProxyOutcome = presentation::ProxyOutcome;
    using ProxyResult = presentation::ProxyResult;
    struct ProxyInstance {
        sim::EntityId entity{}, source{};
        sim::AssetId asset{};
        bool fixed_projectile_pose{}; // No clip, idle or turret can change this projectile's bone pose.
    };
    // Creates only instance/skeleton RIDs, sharing uploaded mesh/material recipes.
    // Atomic: refusal/failure releases every partial instance and byte reservation.
    // allocation_gate is an optional test-only failure injection seam.
    [[nodiscard]] ProxyResult reserve_proxy_instances(std::span<const ProxyInstance> instances,
        const std::function<bool()>& allocation_gate = {});
    // The provider must outlive the renderer; replacement requires no live reservations.
    [[nodiscard]] bool set_proxy_budget(PresentationBudget* budget);
    [[nodiscard]] ResourceBudgetSnapshot proxy_budget() const;
    // Load-time estimate for another ordinary composed copy. Counts retained
    // mesh and instance/skeleton payload; resident shared textures are excluded.
    // Driver allocation overhead is unknown. Reads cached recipes only.
    [[nodiscard]] std::optional<std::uint64_t> model_copy_bytes(std::span<const sim::AssetId> assets) const;
    // Explicit main-thread diagnostic probe; deduplicates retained CPU owners.
    // GPU eviction keeps recipes alive. VFS and renderer model bytes overlap.
    [[nodiscard]] assets::RetainedPayload recipe_memory() const;
    void owner_census(diagnostics::OwnerCensus& output) const;
    // The main-thread callback returns empty after this renderer is destroyed.
    [[nodiscard]] std::function<assets::RetainedPayload()> recipe_memory_probe() const;
    // Opt-in texture owner census (--eawr-texture-census, default off). With the switch off no record is
    // kept anywhere and the probe returns an empty string. On, the probe builds one JSON snapshot of every
    // live GPU texture (main thread only; never call it per frame). Set the switch before any upload.
    static void set_texture_census(bool enabled) noexcept;
    [[nodiscard]] static bool texture_census_enabled() noexcept;
    [[nodiscard]] std::function<std::string(std::string_view phase)> texture_census_probe() const;
    // One census JSON per live renderer that holds textures, for load-phase snapshots (main thread only).
    // Empty with the switch off. Only renderers created after the switch was set are walked.
    [[nodiscard]] static std::vector<std::string> texture_census_snapshots(std::string_view label);
    // Install before uploading. Captured mounted content must outlive renderer
    // recipes; each recipe freezes its loader, including across later changes.
    // Only a byte-identical reload permits releasing the CPU texture snapshot.
    // Load-time prototype (opt-in, off by default): verify uploaded texture snapshots on the identity pool, not the caller.
    static void set_async_texture_verify(bool on);
    void set_texture_loader(std::function<std::optional<assets::Texture>(const assets::Source&)> loader);
    // Same contract for model geometry: after admission the recipe keeps only the source and a
    // content digest; re-admission reloads and fails (counted) if the digest differs.
    void set_model_loader(std::function<std::optional<assets::Model>(const assets::Source&)> loader);
    // Cumulative (never decremented): recipes ever released / recipes that could never release (derived, no loader or path).
    [[nodiscard]] std::pair<std::size_t, std::size_t> model_recipe_counts() const;
    // Cumulative re-admissions refused because the reloaded model no longer matched its digest.
    [[nodiscard]] std::size_t model_reload_failures() const;
    // A presentation overlay shares the scene without replacing its camera/environment.
    explicit GodotRenderer(godot::Node3D& host, std::shared_ptr<GodotShaderCache> shaders = {},
        bool attach_scene = true);
    ~GodotRenderer() override;

    // Activation/main thread only. Uses the normal material compiler and
    // reflected admission and returns a retained immutable shader pin with a
    // private offscreen surface. The next drawn frame hands the engine's
    // pipelines of that surface to its worker threads; nothing waits for them.
    [[nodiscard]] core::Result<std::shared_ptr<const shader_activation::Artifact>> begin_shader_prewarm(
        const MaterialDescription& material);
    // Draws the surface of one begun pin alone, waits for the render thread and
    // releases the surface. Without success the program must not be used.
    [[nodiscard]] core::Result<void> finish_shader_prewarm(const shader_activation::Artifact& begun);
    // After uploads and lighting are ready. Each optional step uses the current
    // renderer and must run within the load job that owns it.
    using BattleAA = std::pair<int, int> (*)(godot::Viewport&); // MSAA mode and screen-space AA mode
    void prepare_battle_pipelines(const std::function<void(std::function<bool()>)>& enqueue, BattleAA settings);
    // Numeric values from the admitted instance-register plan; material and
    // texture resources are prepared at upload, outside frame submission.
    [[nodiscard]] core::Result<void> set_translated_parameters(sim::EntityId entity,
        std::span<const MaterialBinding> parameters);
    // MT-10: canonical adapter program -> texture uniforms that ask for anisotropic minification.
    using BattleFilters = std::map<std::string, std::vector<std::string>, std::less<>>;
    void set_battle_filters(const BattleFilters& filters);
    // At battle teardown, before engine culling. Batched members contribute their own surfaces.
    [[nodiscard]] std::size_t filtered_battle_surfaces() const;
    using ShaderTexture = std::pair<std::string, std::shared_ptr<const assets::Texture>>;
    // The optional composition cache is borrowed only during this call.
    using ShaderTextureResolver = std::function<std::optional<ShaderTexture>(std::string_view, ComposeTextureCache*)>;
    // Whether the native translation may try a surface of this program; empty: every admitted one. A surface it declines
    // takes the caller's own route untouched and is not counted in translation_work().
    using ShaderAdmission = std::function<bool(std::string_view shader)>;
    // Installed at the loading boundary. Empty generation performs no route work.
    void set_shader_generation(std::shared_ptr<const shader_activation::Generation> generation,
        ShaderTextureResolver textures, ShaderAdmission admission = {});
    [[nodiscard]] bool admitted_shader(std::string_view shader) const;
    // Load planning only. Visit the file samplers of admitted variants in selection order.
    void visit_shader_samplers(std::string_view shader,
        const std::function<void(std::string_view parameter, std::string_view default_name)>& visit) const;
    [[nodiscard]] bool usable_shader(const assets::Submesh& surface, ComposeTextureCache* compose = nullptr);
    // Why usable_shader is false for a surface: the translator's refusal text, empty when the effect is simply not admitted.
    // `technique` receives the name of the technique the surface is drawn with, empty when it is refused or not admitted.
    [[nodiscard]] std::string shader_refusal(const assets::Submesh& surface, std::string* technique = nullptr);
    // Loading-only native attempt, before a caller prepares legacy-only
    // texture dependencies. False leaves the existing adapter path available.
    // `scene`: the background of a space map (sky, stars, planets) is a scene of its own in the original, with the sun and the
    // ambient colour as its only lights and no distance fog; a sky also lies behind everything. `depth_scale` is
    // that of MaterialDescription. A planet that is blended and yet writes depth is not translated.
    // The result says how the caller orders the material, and is empty when the surface is not translated.
    enum class ShaderScene : std::uint8_t { world, background, planet, sky };
    struct TranslatedPass final { RenderPass pass{RenderPass::opaque}; bool writes_depth{}; };
    [[nodiscard]] core::Result<std::optional<TranslatedPass>> upload_shader_material(sim::AssetId asset, const assets::Model& model,
        ShaderScene scene = ShaderScene::world, float depth_scale = 1.0F);
    [[nodiscard]] bool shader_translation_enabled() const;
    [[nodiscard]] bool translated_asset(sim::AssetId asset) const;
    // The BendScale an uploaded grass material draws with: of its mesh, else of its effect, else 1 (G-10).
    [[nodiscard]] float clump_bend(sim::AssetId asset) const;
    // A translated asset whose program declares the Colorization parameter: set_unit_colorization reaches it, like the
    // colorizing hand adapters.
    [[nodiscard]] bool translated_colorizes(sim::AssetId asset) const;
    // `late_compiles`: programs of translated surfaces that the activation had not prepared (SAC-04, SAC-06); must stay 0.
    struct TranslationWork final {
        std::size_t uploaded{}, approximated{}, refused{}, missing_green{}, late_compiles{}, late_refusals{}, second_materials{}, second_meshes{};
        std::size_t scene_updates{}, transform_updates{}, object_updates{}, computed_updates{}, parameter_calls{}, cached{}, cpu_surfaces{}, grouped{};
        std::size_t model_surfaces{}, mirrored{}, singular{}, evaluations{};
        std::size_t scene_camera_calls{}, material_calls{}, instance_calls{}, group_creation_calls{};
        // Cumulative, sampled at the same boundary as the renderer submit counters.
        [[nodiscard]] TranslationCounters counters() const noexcept {
            return {scene_updates, transform_updates, object_updates, computed_updates, parameter_calls,
                cached, cpu_surfaces, grouped, model_surfaces, mirrored, singular, evaluations,
                scene_camera_calls, material_calls, instance_calls, group_creation_calls};
        }
    };
    [[nodiscard]] TranslationWork translation_work() const;
    // Once at report time, only for --eawr-translated-batch-census.
    void write_translation_memory(std::ostream& output) const;

    GodotRenderer(GodotRenderer&&) noexcept;
    GodotRenderer& operator=(GodotRenderer&&) noexcept;

    // Uploading identical render content under a live asset ID adds a lease
    // to the same RID bundle. Different model, texture or material content
    // fails with EAWR-RENDER-0002 and changes nothing; replacing an asset is
    // release (to the last lease) followed by upload. The identity covers
    // only the uploaded content, not renderer state chosen at upload time:
    // after set_lighting enables shadows, an identical re-upload of a live
    // asset shares the bundle compiled without the shadow-receiving variant.
    //
    // After Godot's compiler accepts the shader, and before a material RID
    // exists, the compiled shader is admitted against its reflected uniforms
    // (#22). It must build on every Vulkan driver and, for the Compatibility
    // fallback, on every GL 3.3 driver: at most five material samplers (the
    // Compatibility renderer binds its own samplers at the top ten of the 16
    // guaranteed texture units) and at most 16384 bytes of std140 material
    // uniforms (the Vulkan and GL 3.3 minimum); otherwise EAWR-RENDER-0007. Every binding must
    // name a declared uniform, once, of a kind Godot applies unchanged (an
    // integer to int/float/bool, a scalar to float, a float3 to vec3, vec2 or
    // a source_color vec3, a float4 to vec4 or a source_color vec4, a texture
    // to one sampler), and every material sampler must be bound; otherwise
    // EAWR-RENDER-0001. The legacy route's bindings are the ALO's authored
    // effect parameters: one its adapter does not declare is not consumed,
    // and the renderer binds BaseTexture itself. The fog texture and
    // engine-supplied samplers (hint_screen_texture, hint_depth_texture,
    // hint_normal_roughness_texture) need no binding. A refused upload frees
    // every RID it created and leaves the registry unchanged.
    [[nodiscard]] core::Result<void> upload(
        sim::AssetId asset_id,
        const assets::Model& model,
        const assets::Texture& texture,
        const MaterialDescription& material) override;
    // A texture for one named texture-valued binding of a material (P1 #27:
    // Planet.fx samples BaseTexture and CloudTexture). Every other
    // texture-valued binding keeps the upload's primary texture, except a
    // legacy family's own extra samplers (the bump colorize NormalTexture,
    // #199): without their entry the upload fails with EAWR-RENDER-0001.
    struct BindingTexture final {
        std::string binding;
        assets::Texture texture;
        // An immutable compose-cache entry may outlive eviction for this upload and its identity job.
        // Ordinary value uploads and generated placeholders still use the inline texture.
        std::shared_ptr<const assets::Texture> cached{};
        [[nodiscard]] const assets::Texture& image() const noexcept { return cached ? *cached : texture; }
    };
    // upload() with per-binding textures. Each entry must name a distinct
    // texture-valued binding of `material`, or the upload fails with
    // EAWR-RENDER-0001 and creates nothing. The upload identity covers every
    // bound texture; with no entries this is exactly upload() above.
    [[nodiscard]] core::Result<void> upload(
        sim::AssetId asset_id,
        const assets::Model& model,
        const assets::Texture& texture,
        const MaterialDescription& material,
        std::span<const BindingTexture> binding_textures);
    // Retains the immutable cache owner and its optional surface selection for
    // eviction/re-admission; no decoded geometry is copied into the recipe.
    [[nodiscard]] core::Result<void> upload(
        sim::AssetId asset_id, const ModelUpload& model,
        const assets::Texture& texture, const MaterialDescription& material,
        std::span<const BindingTexture> binding_textures = {});
    // The compose cache owns immutable pixels. A recipe and its identity
    // job may keep that same snapshot after eviction from the cache.
    [[nodiscard]] core::Result<void> upload_cached(
        sim::AssetId asset_id, const ModelUpload& model,
        const std::shared_ptr<const assets::Texture>& texture, const MaterialDescription& material,
        std::span<const BindingTexture> binding_textures = {}, ComposeTextureCache* compose = nullptr);
    // Shared material textures (P1-06 terrain layers, sky clouds). A binding
    // whose string value is "shared:<name>" binds the named shared texture
    // instead of the asset's own texture; an upload naming an unregistered
    // one fails with EAWR-RENDER-0005 and creates nothing. Shared textures
    // are owned by the renderer, live until it is destroyed and cannot be
    // replaced. An array's layers are decompressed to RGBA8, resized to
    // `edge` x `edge` and given a full mip chain, so layers of different
    // sizes and block formats fit one Texture2DArray. They can also stay
    // block-compressed (see TextureArrayStorage).
    [[nodiscard]] core::Result<void> register_shared_texture(
        std::string_view name, const assets::Texture& texture);
    // In two parts, so the layer work (decompress, convert, resize, mip chain: seconds for a terrain with many large layers)
    // runs off the thread that owns the renderer. prepare_texture_array touches no renderer and no server: any thread, at most
    // `threads` layers at a time (the caller included). It takes the layers over and frees each one as soon as its image is
    // made, so the files and the images of a large set are never in memory together. `allowed_work`: blocks may take as much work
    // as unpacking this many layers; 0 is as many as there are.
    // register_prepared_texture_array, on the renderer's thread, only creates the layered texture.
    enum class TextureArrayStorage : std::uint8_t {
        unpacked, // RGBA8
        blocks,   // BC3, a quarter of the memory; unpacked after all when that loads faster (block_layers.hpp)
    };
    struct PreparedTextureArray;
    [[nodiscard]] static std::shared_ptr<PreparedTextureArray> prepare_texture_array(std::vector<assets::Texture> layers,
        std::uint32_t edge, unsigned threads, TextureArrayStorage storage = TextureArrayStorage::unpacked, std::size_t allowed_work = 0);
    [[nodiscard]] static TextureArrayStorage texture_array_storage(const PreparedTextureArray& prepared) noexcept;
    [[nodiscard]] core::Result<void> register_prepared_texture_array(
        std::string_view name, const std::shared_ptr<PreparedTextureArray>& prepared);
    // An array and a texture that are of use only together, for a look the scene can do without. Both are made, and the engine is
    // asked whether the card really has them, which waits for the render thread. Unless both are there neither is registered or
    // counted, what was made is freed, and the failure says which one was refused.
    enum class PairRefusal : std::uint8_t { none, array, texture }; // a developer's check: this one counts as refused once it is made
    [[nodiscard]] core::Result<void> register_shared_pair(std::string_view array_name,
        const std::shared_ptr<PreparedTextureArray>& prepared, std::string_view texture_name, const assets::Texture& texture,
        PairRefusal refusal = PairRefusal::none);
    [[nodiscard]] std::size_t shared_texture_count() const noexcept;

    // #2856: GPU memory accounting for the whole process (every renderer).
    // `live` resources hold `live_bytes`; `unique` distinct contents among
    // them would hold `unique_bytes` if each were uploaded once; `reuses`
    // counts requests served by a resident copy instead. Bytes are
    // this adapter's estimates; the device_* fields are Godot's own counters.
    struct GpuMemoryCategory final {
        std::uint64_t live{}, live_bytes{}, unique{}, unique_bytes{};
        std::uint64_t compressed_bytes{}, uncompressed_bytes{}, uploads{}, reuses{};
    };
    // #3027 GM-04: the adaptive texture budget. `device_bytes` is the device-local memory the
    // budget was taken from (0: unknown, unconstrained) and `source` where it came from;
    // `texture_budget` is what the pool may hold now (nine tenths of the device less
    // `other_bytes`, the device memory outside the pool), `resident_bytes` what it holds;
    // `drop` top mips are left out of every texture now, at least `minimum_drop` (the detail
    // setting); `downsized` textures were rebuilt smaller after their upload; `over_budget`
    // checks (uploads and frames) still found the pool over budget at the deepest drop;
    // `rebuild_failures` rebuilds the engine refused (those textures keep their older drop);
    // `constrained` is whether a device budget applies at all (texture_budget means nothing
    // without one).
    struct TextureBudgetFacts final {
        std::uint64_t device_bytes{};
        std::string source;
        std::uint64_t texture_budget{}, other_bytes{}, resident_bytes{};
        std::uint32_t drop{}, minimum_drop{};
        std::uint64_t downsized{}, over_budget{}, rebuild_failures{};
        bool constrained{};
        // #13663, with set_memory_rule: how much may lie in main memory, and the levels chosen before the battle loaded.
        bool keeps_loaded{};
        std::uint64_t overflow_bytes{};
        std::uint32_t planned_drop{};
    };
    struct GpuMemory final {
        GpuMemoryCategory textures, texture_arrays, meshes;
        std::uint64_t device_textures{}, device_buffers{}, device_total{};
        // What the engine used of the memory blocks it took from the driver, both read at one moment (that of the sample
        // before this one, unless the caller waits): blocks_used over all heaps, blocks_taken on the card, blocks_taken_system in main memory. 0: not known.
        std::uint64_t blocks_used{}, blocks_taken{}, blocks_taken_system{};
        TextureBudgetFacts budget{};
        std::uint64_t deferred{}, admissions{}, evictions{}, dormant{}, admission_failures{};
    };
    // wait: the blocks are those of now, for a moment of loading; it holds the caller until the render thread has caught up.
    [[nodiscard]] static GpuMemory gpu_memory(bool wait = false);
    // Off: every texture upload creates its own GPU copy (the footprint
    // before content sharing), for measurement only. On by default.
    static void set_texture_sharing(bool enabled) noexcept;
    // --eawr-texture-stream: unit textures are made off the frame thread, ahead of their first draw.
    static void set_texture_stream(bool enabled) noexcept;
    // While set, uploads are units drawn through submit, whose textures may be streamed.
    void stream_uploads(bool units) noexcept;
    // Look-ahead: start the streamed textures of assets that will be drawn soon.
    void prefetch_textures(std::span<const sim::AssetId> assets);
    // Optional look-ahead for alternates which might never be drawn.
    void prewarm_textures(std::span<const sim::AssetId> assets);
    // GM-04: take the budget from `bytes` of device memory instead of the device's own figure
    // (a forced small budget for tests and small-card checks); 0 goes back to the device's.
    static void set_device_memory_override(std::uint64_t bytes);
    // #13663: nothing on the card is made smaller or taken off it. The textures of a battle are made `texture_drop` levels
    // smaller from the start, and up to `overflow_bytes` beyond the card count as room (main memory). Off by default.
    static void set_memory_rule(bool on);
    [[nodiscard]] static bool memory_rule();
    static void plan_battle_memory(std::uint64_t overflow_bytes, std::uint32_t texture_drop);
    // GM-04 measurement switch: no budget, no device probe and no counter reads.
    static void disable_texture_budget();
    // GM-04: the texture detail setting: drop at least this many top mips (0..4) everywhere.
    static void set_texture_mip_drop(std::uint32_t levels);
    [[nodiscard]] core::Result<void> retain(sim::AssetId asset_id) override;
    [[nodiscard]] core::Result<void> release(sim::AssetId asset_id) override;
    [[nodiscard]] std::vector<ResourceReference> resources() const override;

    // Presentation-only pose state. The palette contains one asset-basis skin
    // matrix per model bone; the adapter performs the sole render-basis
    // conjugation and binds it to this entity's Godot skeleton RID.
    [[nodiscard]] core::Result<void> set_skin_pose(
        sim::EntityId entity_id,
        sim::AssetId asset_id,
        std::span<const animation::BonePose> bones);
    // Value-only preparation can run on workers. The opaque immutable result owns
    // its Godot matrix values; it has no renderer/resource references or engine handles.
    class PreparedSkinPose final {
    public:
        PreparedSkinPose() = default;
        [[nodiscard]] explicit operator bool() const noexcept { return data_ != nullptr; }
    private:
        friend class GodotRenderer;
        struct Data;
        std::shared_ptr<const Data> data_;
    };
    [[nodiscard]] static PreparedSkinPose prepare_skin_pose(std::span<const animation::BonePose> bones,
        SkinPoseWork* work = nullptr);
    // True when both are valid and would upload byte-identical palettes. Pure: safe on workers.
    [[nodiscard]] static bool same_skin_pose(const PreparedSkinPose& left, const PreparedSkinPose& right) noexcept;
    // Main-thread publication; preserves request order and retains ordinary diff uploads.
    [[nodiscard]] core::Result<void> set_prepared_skin_pose(sim::EntityId entity_id,
        sim::AssetId asset_id, const PreparedSkinPose& pose, std::uint64_t shared_idle_group = 0);
    // Serial idle pose batch: each source span stays immutable until end.
    // End forgets source addresses; surface-owned immutable palettes survive.
    // Attribution is optional and never controls whether preparation is shared.
    void begin_skin_batch(bool enabled);
    // Main-thread only, during an idle skin batch; group matches the later prepared bind.
    void prepare_shared_idle_surface(std::uint64_t group, sim::EntityId entity_id, sim::AssetId asset_id);
    [[nodiscard]] SkinPoseWork end_skin_batch();
    // Main thread. Appends, then forgets, every idle placement (the shared_idle_group a prepared bind used)
    // whose instances may no longer all hold the palette last uploaded for it: a live pose, clear, copy,
    // replacement or retirement touched one, or one idle bind did not land. A caller that skips an unchanged
    // placement's upload must upload the placements reported here again (and any placement it has not
    // uploaded since the instances were created, which it already knows).
    void take_idle_skin_disturbance(std::vector<std::uint64_t>& groups);
    // Cumulative counts behind those reports, indexed by IdleDisturbance.
    [[nodiscard]] std::array<std::uint64_t, 9> idle_skin_disturbance_reasons() const;
    // Ends the entity's stored pose; a live skinned instance returns to its
    // rest palette. A pose survives the entity's absence from a snapshot (a
    // caller may pose once and resubmit later), so the renderer cannot tell
    // a retired entity from an absent one: a caller that retires entity IDs
    // must clear their poses, or the pose store grows with every posed ID.
    // Clearing an entity without a pose does nothing.
    void clear_skin_pose(sim::EntityId entity_id);
    // FW-26: freeze an independent instance's palette and RGB light state.
    // Geometry and authored team colour remain on the retained mesh asset.
    void copy_instance_pose(sim::EntityId source, sim::EntityId target, float light_factor);
    void forget_instance_pose(sim::EntityId entity_id);
    // Diagnostic provenance comes from the producer, never from a mesh/type name.
    void set_render_category(sim::EntityId entity_id, render_categories::Role role);
    // Opt-in producer identity, established while the model-owning unit is composed.
    void set_diagnostic_owner(sim::EntityId entity_id, std::uint64_t unit, std::string_view model,
                              render_categories::HullPart part = render_categories::HullPart::unclassified,
                              std::string_view object = {}, std::string_view layer = {},
                              std::string_view categories = {}, std::string_view xml_type = {},
                              std::string_view kind = {});
    // Opt-in render-counter diagnostic; census allocation occurs only at report phases.
    void write_churn_census(std::ostream& output) const;
    // Immutable upload metadata, copied before worker visibility preparation.
    // Empty if missing, unskinned, independently deformed, or the uploaded
    // triangles cannot be proved degenerate when their weighted bones hide.
    [[nodiscard]] std::vector<std::uint8_t> skin_geometry_bones(sim::AssetId asset_id) const;
    // Borrowed until the next renderer mutation on this thread; join workers before mutation.
    [[nodiscard]] std::span<const std::uint8_t> skin_geometry_bones_view(sim::AssetId asset_id) const;
    // Presentation scale for an individual billboard surface. Environment
    // glows may enlarge their authored quad to clear the opaque planet rim.
    // World-space direction toward light 0 for a mode-6 sunlight glow bone.
    void set_billboard_light(sim::AssetId asset_id, const std::array<float, 3>& toward_light);
    // Presentation-only: a new value for one scalar binding the asset's
    // material was uploaded with, such as an effect clock (#185). The upload
    // identity and leases are unchanged. A missing asset fails with
    // EAWR-RENDER-0003; a binding the material does not have, one that is not
    // a scalar, or a non-finite value fails with EAWR-RENDER-0001. A failure
    // changes nothing.
    [[nodiscard]] core::Result<void> set_material_scalar(sim::AssetId asset_id, std::string_view binding,
                                                       float value);
    // Same contract for an existing finite vector3 binding, including fog variants.
    [[nodiscard]] core::Result<void> set_material_vector3(sim::AssetId asset_id, std::string_view binding,
                                                         const std::array<float, 3>& value);
    // Presentation ordering for backdrop transparents, including any later fog variant.
    [[nodiscard]] core::Result<void> set_material_priority(sim::AssetId asset_id, std::int32_t priority);
    // Presentation-only: the entity's own light scale RGB (FoC's per-object
    // model light scale (the debug build), e.g. the shield colour flash), multiplied into the
    // lit diffuse of the legacy adapters through their per-instance
    // eawr_unit_light_scale. It holds while the entity is absent and applies
    // when its instance is (re)created; (1, 1, 1) ends it. Surfaces whose
    // shader has no such uniform are unchanged.
    void set_light_scale(sim::EntityId entity_id, const std::array<float, 3>& rgb);
    void set_tread_offset(sim::EntityId entity_id, const std::array<float, 2>& offset);
    // WBP-50: stored RGB ownership colour, consumed only inside each shader's
    // colourise mask. Shared materials and noncolourising surfaces stay intact.
    // Holds across absence/recreation; unchanged values send no renderer update.
    void set_unit_colorization(sim::EntityId entity_id, const std::array<float, 3>& rgb);
    void clear_unit_colorization(sim::EntityId entity_id);
    // #9390: the capture point's hologram (debug build hologram colour and
    // fill): stored RGB for the Color of every MeshAdditive-family surface of the entity and, for the
    // MeshAdditiveOffset surfaces, the fill whose UVOffset is (0, fill / 2). A fill below zero leaves the authored
    // offset. Holds across absence/recreation; unchanged values send no update. Other surfaces are untouched.
    void set_unit_hologram(sim::EntityId entity_id, const std::array<float, 3>& rgb, float fill);
    void clear_unit_hologram(sim::EntityId entity_id);
    // Presentation-only: the entity's own opacity (#535, docs/behaviour/space-fog-presentation.md
    // FW-16 to FW-18: the local player's fog fading a unit in or out). It holds while the entity
    // is absent and applies when its instance is (re)created; 1 (fully opaque) ends it. Applied as
    // smooth geometry transparency, shared by hull and attachment materials (FW-19).
    void set_unit_opacity(sim::EntityId entity_id, float alpha);
    // The same opacity for all drawn parts of one object, in the order in which they are put together. While it fades, the
    // object is drawn as one thing: its solid parts take the distance of the first part and lie over each other in this
    // order (SAC-33). At full strength nothing is left to do in a frame.
    void set_object_opacity(std::span<const sim::EntityId> parts, float alpha);
    // Presentation-only: the entity's distance fade (WGP-02b, the galactic map's camera-distance fade of a model object), multiplied
    // into the colour of its MeshShield surfaces through their per-instance eawr_distance_fade. It is a channel of its own, not the
    // light scale, because the tactical scene sets the light scale of shield pieces (nebula, arrival, cloak, flash) and tactical
    // shields stay as they were. It holds while the entity is absent and applies when its instance is (re)created; 1 ends it.
    void set_distance_fade(sim::EntityId entity_id, float fade);
    // BML-06: whether the engine sorts the surfaces of this asset by their distance, and the place of one object in that order: the
    // middle of the merged object it belongs to (render axes, in the world) and its number among the parts of that object. It holds
    // while the entity is absent, and does nothing for an asset that is not sorted.
    [[nodiscard]] bool sorted_by_distance(sim::AssetId asset_id) const;
    void set_sort_place(sim::EntityId entity_id, const std::array<float, 3>& middle, std::uint32_t number);
    // Evidence: the per-instance shader parameters the rendering server holds for the entity's instance (read back from the server,
    // not the renderer's own bookkeeping). `instance` is false while the entity has no instance.
    struct UploadedInstanceParameters final {
        bool instance{};
        std::array<float, 3> light_scale{1.0F, 1.0F, 1.0F};
        float distance_fade{1.0F};
        float opacity{1.0F};
    };
    [[nodiscard]] UploadedInstanceParameters uploaded_instance_parameters(sim::EntityId entity_id) const;
    // Presentation-only beacon fill and silhouette; retained while the instance is absent.
    void set_beacon_style(sim::EntityId entity_id, const std::array<float, 3>& rgb);
    // OS-R1 to OS-R3 (docs/behaviour/occlusion-silhouettes.md): the entity's parts hidden behind other geometry are drawn
    // as a flat silhouette of `rgb` (0..255) blended at `alpha` (0..255). Presentation only; retained while the instance
    // is absent, cleared by clear_occlusion_silhouette or by forget_instance_pose. One shared material per distinct
    // colour; no allocation per frame once a colour has been seen.
    void set_occlusion_silhouette(sim::EntityId entity_id, const std::array<std::uint8_t, 3>& rgb, std::uint8_t alpha);
    void clear_occlusion_silhouette(sim::EntityId entity_id);
    // OS-08: whether the silhouette that is set is drawn now. Setting one shows it; a held one keeps its material and still
    // stops the silhouettes of the units behind it.
    void show_occlusion_silhouette(sim::EntityId entity_id, bool shown);
    // Test and report seam: the colour currently set (rgba, alpha in the low byte), and how many silhouette materials exist.
    [[nodiscard]] std::optional<std::uint32_t> occlusion_silhouette_of(sim::EntityId entity_id) const;
    [[nodiscard]] std::size_t occlusion_silhouette_material_count() const;

    struct SkinBindingEvidence final {
        sim::EntityId entity_id{};
        sim::AssetId asset_id{};
        std::size_t bone_count{};
    };
    [[nodiscard]] std::vector<SkinBindingEvidence> skin_bindings() const;

    struct SubmissionEvidence final {
        sim::EntityId entity_id{};
        sim::AssetId asset_id{};
        RenderPass pass{RenderPass::opaque};
    };
    // Runtime qualification reads this after submit(). It is observed from the
    // same ordered work list that creates/updates RenderingServer instances;
    // it is not a restatement of render_pass_order.
    [[nodiscard]] std::vector<SubmissionEvidence> submission_evidence() const;
    [[nodiscard]] std::size_t instance_count() const noexcept;

    // #888: the submission work so far, as counts (never wall-clock). A
    // submit rebuilds the pass order only when the snapshot's pieces or the
    // uploads changed, and sends a piece's transform only when it moved.
    struct SubmitWork final {
        std::uint64_t submits{};
        std::uint64_t pieces{};
        std::uint64_t orders_built{};
        std::uint64_t order_sorts{};
        std::uint64_t transforms_sent{};
        std::uint64_t billboard_refreshes{};
        std::uint64_t sweeps{};
    };
    [[nodiscard]] SubmitWork submit_work() const noexcept;
    struct SubmitTimings final {
        double planning_ms{}, instances_ms{}, tail_ms{}, transform_calls_ms{};
        double sweep_ms{}, batch_ms{}, fog_ms{};
        bool index_rebuilt{};
    };
    void measure_submit(bool enabled, bool fine) noexcept;
    [[nodiscard]] bool submit_timing_enabled() const noexcept;
    [[nodiscard]] SubmitTimings submit_timings() const noexcept;

    // Resource churn qualification (#22). The counts are this adapter's own
    // registry; instance_evidence() reads each live instance's mesh and
    // skeleton back from RenderingServer instead of restating bookkeeping.
    struct LifecycleCounts final {
        std::size_t assets{};
        std::size_t instances{};
        std::size_t skeletons{};
        // Pieces that draw without an engine skeleton (their bone is folded into the instance transform).
        std::size_t skeleton_free{};
        // Stored poses, bound to an instance or pending one. A pose survives
        // its entity's absence from a snapshot and ends with its asset's
        // release, clear_skin_pose, or a replacing set_skin_pose.
        std::size_t skin_poses{};
        // Entities whose snapshot asset is not uploaded; each is reported
        // once as EAWR-RENDER-0003 when its wait starts, not every submit.
        std::size_t missing_asset_waits{};
    };
    [[nodiscard]] LifecycleCounts lifecycle_counts() const noexcept;
    struct InstanceEvidence final {
        sim::EntityId entity_id{};
        sim::AssetId asset_id{};
        std::int64_t mesh_surfaces{};
        std::int64_t skeleton_bones{};
        // Any skeleton bone transform differs from identity.
        bool skeleton_posed{};
        // The visibility the adapter last applied through set_instance_visible (RenderingServer has no getter).
        bool visible{true};
    };
    [[nodiscard]] std::vector<InstanceEvidence> instance_evidence() const;
    // GPU qualification: the live skeleton palette, read from RenderingServer.
    [[nodiscard]] std::optional<std::array<float, 12>> bone_evidence(sim::EntityId entity, std::int32_t bone) const;
    // Hide a submitted instance without retiring its live skeleton/pose.
    void set_instance_visible(sim::EntityId entity, bool visible);
    void flush_instance_changes();
    void set_camera(const FixedCamera& camera);
    // False only when a sphere (render basis) lies wholly outside the view the last set_camera() gave, the window's shape
    // and ViewCull's margin included. True before the first camera.
    [[nodiscard]] bool in_view(const std::array<float, 3>& centre, float radius) const noexcept;
    // Whether listing a piece of this asset, seen or not, decides what the renderer holds of it: its streamed textures
    // still wait for their first draw, or textures come and go with what a frame lists (over the memory budget).
    [[nodiscard]] bool listing_loads(sim::AssetId asset_id) const noexcept;

    // Scene lighting (P1-04). Without a call to set_lighting every legacy
    // material keeps the frozen P0 hemisphere constants. With one, the three
    // irradiance matrices (render basis, column-major) are bound as
    // eawr_sph_r/g/b on every current and future material, and one
    // directional light travelling opposite `toward_light` is created. When
    // `shadows` is set before an upload, legacy materials uploaded afterwards
    // are compiled in a shadow-receiving variant: `unshaded` becomes
    // `ambient_light_disabled` and a light() function multiplies the surface
    // by mix(shadow_floor, 1, ATTENUATION) per channel. Under the stored-value
    // colour mode that multiplies stored values, like the retail stencil
    // darkening; the Compatibility fallback multiplies linear ones. The directional light's
    // shadow covers `shadow_max_distance` in a `shadow_atlas_size` atlas, either as
    // one orthogonal map or cascaded by view depth into parallel splits at
    // `shadow_split_offsets` (fractions of the distance), optionally blended
    // across split borders. The light's shadow bias and normal bias are set
    // only when given; unset, RenderingServer's own light defaults apply
    // unchanged (the behaviour before these fields existed). RenderingServer
    // cannot restore a default on a live light, so set_lighting replaces a
    // previously tuned light when a later state leaves either bias unset.
    enum class ShadowLayout : std::uint8_t { orthogonal, parallel_2_splits, parallel_4_splits };
    enum class ShadowFilter : std::uint8_t { soft_low, soft_medium, soft_high };
    struct LightingState final {
        std::array<std::array<float, 16>, 3> sph{};
        // SPH_LIGHT_FILL (the two fill lights and ambient, without the sun)
        // and the sun's diffuse colour, for adapters that light the sun per
        // pixel (the bump colorize DX9 technique, #199).
        std::array<std::array<float, 16>, 3> sph_fill{};
        std::array<float, 3> sun_diffuse{2.0F, 1.88F, 1.72F};
        std::array<float, 3> toward_light{0.0F, 1.0F, 0.0F};
        std::array<float, 3> specular{2.0F, 1.88F, 1.72F};
        bool shadows{};
        std::array<float, 3> shadow_floor{0.5F, 0.5F, 0.5F};
        float shadow_max_distance{4096.0F};
        std::int32_t shadow_atlas_size{4096};
        ShadowFilter shadow_filter{ShadowFilter::soft_low};
        ShadowLayout shadow_layout{ShadowLayout::orthogonal};
        std::array<float, 3> shadow_split_offsets{0.1F, 0.2F, 0.5F};
        bool shadow_blend_splits{};
        std::optional<float> shadow_bias;
        std::optional<float> shadow_normal_bias;
        // LIGHT_PARAM_SHADOW_BLUR. RenderingServer's default of 0 turns off
        // the soft filter and the depth bias, which Godot scales by it.
        std::optional<float> shadow_blur;
        // Independent ambient RGB, before spherical fill contributions (CEM-12).
        std::array<float, 3> ambient{0.08F, 0.08F, 0.10F};
        // DEV-64: a shadow mesh far towards the light from all ground in view is left out. Without this every one casts.
        std::optional<lighting::caster_reach::Reach> caster_reach;
    };
    void set_lighting(const LightingState& lighting);
    // Environment-only input for families that read independent ambient.
    // Preserves the current SH, sun, shadow policy and global atlas settings.
    void set_ambient_light(const std::array<float, 3>& rgb);
    // The environment's distance fog (lighting/distance_fog.hpp), shared by every fogged legacy adapter of every scene on
    // this device. Empty, or a disabled fog, draws none: the constants return to (0, 1) and a white colour. The renderer
    // that set its fog last is drawn; when it goes, the one before it is drawn again (lighting::SceneFogs). A renderer
    // without a scene of its own (attach_scene false) changes nothing unless it calls this.
    void set_distance_fog(const std::optional<lighting::DistanceFog>& fog);
    // R-FOG-08: off while the tactical overview is on. The scene keeps its fog and draws it again afterwards.
    void show_distance_fog(bool shown);
    // The shared values as they were last written, for reports and tests.
    [[nodiscard]] static lighting::FogGlobals drawn_distance_fog() noexcept;
    // The fog curves of the mounted effect files (R-FOG-07). Set before the first upload: a material takes its program's
    // curve when it is made. Without it every fogged adapter uses the original's straight line.
    void set_fog_curves(const lighting::EffectFogCurves& curves);
    // The curve of one program, for a shader made outside the renderer (the land ground and water).
    [[nodiscard]] lighting::FogCurve fog_curve(std::string_view program) const;
    // The map's cloud layer (docs/behaviour/map-cloud-layer.md): its texture, and which mounted effect files read it. First
    // set before the first upload: a material takes the cloud term when it is made. A later call gives the same materials
    // another texture (a light change in a battle) and keeps the readers. Without a layer no source changes. The
    // values are shared by the device: the renderer that set its layer last is drawn, and when it goes the one before it
    // is drawn again. A renderer that never calls this changes nothing.
    [[nodiscard]] core::Result<void> set_cloud_layer(
        const assets::Texture& texture, const lighting::EffectCloudReaders& readers);
    // Where the clouds stand now. Ignored without a layer; repeating the current state changes nothing.
    void set_cloud_coordinates(const lighting::CloudCoordinates& coordinates);
    // The time of the open water's textures in seconds (`eawr_water_time`), one value for every piece of the plane.
    void set_water_time(float seconds);
    // The state of the last set_lighting call; empty before the first. Viewer
    // adapters outside the renderer (bump-mapped particles) follow it.
    [[nodiscard]] const std::optional<LightingState>& lighting() const noexcept;
    // Foliage wind (#147): the scene wind vector (render basis) and the scene
    // clock in seconds, bound as eawr_wind and eawr_scene_time on every
    // current and future material of a legacy family whose vertex stage reads
    // them (Tree.fx, Grass.fx), fog variants included. Without a call those
    // materials keep their shader defaults: no wind and time 0. Repeating the
    // current state changes nothing.
    struct WindState final {
        std::array<float, 3> wind{};
        float scene_time{};
        friend constexpr bool operator==(const WindState&, const WindState&) noexcept = default;
    };
    void set_wind(const WindState& wind);
    // The scene effect clock in seconds, the engine TIME input of translated surfaces (legacy #3824, FD-74, A-12): the same
    // value the viewer hands the hand adapters as eawr_effect_time. One float per frame, read by every translated surface;
    // 0 until the first call (a new scene's clock). Non-finite values are ignored; without shader translation it does nothing.
    // One writer owns the clock: `writer` identifies the caller (its address); the first writer of a shader generation claims
    // it, and a later call from another writer with a different value is ignored and reported once (EAWR-SHADER-ROUTE-0007),
    // so two scene owners that disagree cannot make the translated surfaces alternate between two clocks. A second writer
    // that hands the same value changes nothing.
    void set_effect_clock(const void* writer, float seconds);
    // The scene's sky cube (#8643): renders the given instances (a land map's sky dome and sun) once from the origin into six
    // 128-texel faces, and binds the result as eawr_sky_cube on every current and future material of a family that reads it
    // (the reflective hulls). The six faces come from one frame (six small viewports and one forced draw), so call it at
    // scene setup, not every frame. Results: captured (every given instance drew); not_ready (an instance does not exist
    // yet, a cheap check: call again after the next submit); failed (the draw or the texture failed: the cube stays black,
    // do not retry, a retry costs a frame). With allow_partial a set whose instances are not all present is captured from
    // those that are (captured_partial) instead of reporting not_ready, so a dome that never completes is bounded by the caller.
    enum class SkyCubeCapture { captured, captured_partial, not_ready, failed };
    [[nodiscard]] SkyCubeCapture capture_sky_cube(std::span<const sim::EntityId> sky_entities, bool allow_partial = false);
    // The last capture's setup time in milliseconds (instances marked to textures installed), 0 before a capture.
    [[nodiscard]] double sky_cube_capture_milliseconds() const;
    // The captured cube's mean colour per face (stored values, 0..1, face order +X -X +Y -Y +Z -Z), or nullopt before a capture.
    [[nodiscard]] std::optional<std::array<std::array<float, 3>, 6>> sky_cube_face_means() const;
    // The captured cube's atlas (3 x 2 faces) as PNG bytes; empty before a capture.
    [[nodiscard]] std::vector<std::byte> sky_cube_atlas_png() const;
    // The mirror picture of flat water (LWD-14 to LWD-18, docs/behaviour/land-water-draw.md): the scene seen from the eye mirrored
    // at `height`, cut off below it. The picture is a map of the water surface, so a material that declares
    // `uniform sampler2D eawr_mirror ` reads it at the world place (x, z, 1) . eawr_mirror_u and . eawr_mirror_v, two values shared
    // by all materials; its alpha is 0
    // where nothing is mirrored. It is drawn only while the camera sees one of the water's `pieces`.
    struct MirrorPicture final {
        float height{};
        std::vector<water_view::Rectangle> pieces;
        std::uint32_t edge{512};
        // Lower-case names of the object types that are mirrored (LWD-17).
        std::set<std::string> types;
        // Ice: alpha 0 where nothing is mirrored, because the sky cube stands there. Water: the picture starts white, as the
        // original's does (LWD-18), so that a surface that only adds light darkens nothing and a half see-through one mixes with white.
        bool empty_places{};
    };
    // The layer of the mirrored instances; a program knows the mirror camera by CAMERA_VISIBLE_LAYERS.
    static constexpr std::uint32_t mirror_layer = water_view::mirror_layer;
    // Set before the scene names its objects (set_object_type, set_mirrored); what is named by neither is not mirrored. False when the
    // graphics card refuses the picture: nothing of it stays then, and no material may read it.
    [[nodiscard]] bool set_mirror(MirrorPicture mirror);
    // Takes the picture away again, for a scene whose water does not read it after all.
    void drop_mirror();
    // An object that is mirrored whatever its type is (the ground).
    void set_mirrored(sim::EntityId entity_id);
    // The type of the object that this piece belongs to: it is mirrored when the picture takes that type. Models are shared between
    // types, so the model does not say it. Nothing happens in a scene without the picture; a copy of an object keeps its part.
    void set_object_type(sim::EntityId entity_id, std::string_view type);
    // Whether the last camera drew the mirror picture.
    [[nodiscard]] bool mirror_drawn() const noexcept;
    // Runtime toggle of the directional shadow; materials are unchanged.
    void set_shadows_enabled(bool enabled);
    // Scene bloom (#201): the retail SceneBloom post pass with one
    // environment's parameters (docs/rendering.md#bloom), or none to turn it
    // off, which is the default. It exists only on a RenderingDevice backend;
    // on the Compatibility fallback the call changes nothing and
    // scene_bloom_active() stays false.
    void set_scene_bloom(const std::optional<lighting::bloom::SceneBloom>& bloom);
    [[nodiscard]] bool scene_bloom_active() const noexcept;
    // Instances of `asset_id` created afterwards do not cast shadows (for
    // example a skydome that encloses the scene). The flag belongs to the
    // asset ID, not to one upload: it survives release, so a release-then-
    // upload replacement keeps it until set_casts_shadows(asset_id, true).
    void set_casts_shadows(sim::AssetId asset_id, bool casts);
    // Instances of `asset_id` created afterwards are drawn into the shadow map and nowhere else (the shadow mesh of a tree). The
    // flag stays like that of set_casts_shadows, which does not apply to such an asset.
    void set_shadow_only(sim::AssetId asset_id, bool shadow_only);
    // The live pieces whose bone the file turns towards the light (T-10), how many stand turned, how many of them a shared batch
    // draws, and how often one was turned since the start: once when it is made or moved, and once for each new light.
    struct LightAxisStats final {
        std::size_t pieces{};
        std::size_t turned{};
        std::size_t grouped{};
        std::uint64_t turns{};
    };
    [[nodiscard]] LightAxisStats light_axis_stats() const;
    // DEV-64: the live shadow meshes the limit applies to, how many of them it leaves out in the present view, the limit itself
    // (along the light) and how often it left one out or took one back.
    struct CasterReachStats final {
        std::size_t pieces{};
        std::size_t left_out{};
        std::optional<double> limit;
        std::uint64_t switches{};
    };
    [[nodiscard]] CasterReachStats caster_reach_stats() const;
    [[nodiscard]] bool caster_left_out(sim::EntityId entity_id) const;
    // The sphere (centre, radius) around the whole object that a shadow mesh belongs to, in the object's own space and render axes.
    // The limit of DEV-64 then goes by it instead of by the shadow mesh alone. It holds while the entity is absent.
    void set_object_sphere(sim::EntityId entity_id, const std::array<float, 4>& sphere);
    // Registered legacy materials compiled in the shadow-receiving variant,
    // and those whose adapter source had no `unshaded` render mode to
    // replace. Both are live counts: a failed upload is not counted and a
    // final release subtracts its resource.
    [[nodiscard]] std::size_t shadow_receiving_materials() const noexcept;
    [[nodiscard]] std::size_t shadow_variant_failures() const noexcept;

    // During play (a mid-battle append) an upload must not wait on this thread's behalf: the kept CPU snapshots of its
    // textures and model are not re-read and released after the upload (they stay resident), and the upload-identity
    // hashing never blocks on the worker pool's admission budget. Presentation only; the identity values are the same.
    void set_play_uploads(bool enabled) noexcept;
    [[nodiscard]] bool play_uploads() const noexcept;

    // A staged load that holds its next step while upload_backlogged() is true turns this on: the upload-identity and
    // verification pool then never makes this thread wait for its admission budget (a frame of 100 ms or more); the loader
    // waits between its steps instead. The budget is overshot by what one step submits. Presentation only.
    void set_external_upload_backpressure(bool enabled);
    // True while any renderer in that mode has its identity/verification work above the pool budget. Any thread.
    [[nodiscard]] static bool upload_backlogged() noexcept;
    static void wait_for_upload_space(std::chrono::microseconds limit);

    // Synthetic fog-stub-v1 binding (P1-07, #28/#32): harness policy, not retail
    // fog semantics. It is off by default. Until enable_fog() no fog resource
    // exists, snapshot fog grids are ignored and every material keeps its
    // exact default shader; disable_fog() returns to that state.
    //
    // While enabled, each submit() hands the snapshot's immutable grid set to
    // a renderer-owned fog::TextureCache for the explicit (stream, team)
    // selection, with that cache's revision, team and failure rules. A
    // missing selected grid unbinds every consumer (dark) and reports
    // `rejected`; another team is never substituted. The selection and all
    // fog resources are presentation state: they never change asset IDs,
    // leases or snapshots.
    //
    // Asset consumers are declared per uploaded asset. Supported are exactly:
    //  - legacy BatchMeshGloss.fx sph_t1/sph_t1_p0 (opaque), which is drawn
    //    with fixed_mesh_shader_opaque_fog while fog is enabled and with its
    //    unchanged default material otherwise;
    //  - legacy BatchMeshAlpha.fx sph_t1/sph_t1_p0 (transparent), which is
    //    drawn with fixed_mesh_shader_alpha_fog while fog is enabled and with
    //    its unchanged default material otherwise;
    //  - legacy BatchMeshGloss.fx (opaque) and BatchMeshAlpha.fx
    //    (transparent) sph_t0/sph_t0_p0 (#200), drawn with their derived
    //    fog variant (derived_legacy_fog_variant) while fog is enabled and
    //    with their unchanged default material otherwise;
    //  - modern_spatial materials whose compiled shader itself declares the
    //    fog uniforms (sampler2D eawr_fog_texture, vec2 eawr_fog_origin,
    //    eawr_fog_extent, eawr_fog_size, bool eawr_fog_bound). The texture
    //    must reflect as a Texture2D resource and be declared lexically as
    //    exactly one plain sampler2D; integer, cube, array and 3D samplers,
    //    and declarations hidden behind the preprocessor, are refused. No
    //    shader text is added to them;
    //  - only with FogOptions::derive_legacy_stages, declared while fog is
    //    enabled: every other accepted legacy adapter whose source
    //    derived_legacy_fog_variant accepts, drawn with that derived variant
    //    while fog is enabled and with its unchanged default otherwise.
    // Anything else is refused with EAWR-FOG-0006 and recorded. External
    // caller-owned materials use the same compiled-uniform validation, but
    // have opaque handles and never enter the asset/surface evidence path.
    //
    // While attached, an unbound consumer (awaiting a grid, missing team,
    // stream reset) is forced dark with explicit overrides (bound false, no
    // texture, neutral mapping), whatever its shader defaults or earlier
    // overrides say. Detaching (disable, release, destruction) restores the
    // fog uniform values the material had before it was attached.
    struct FogSelection final {
        std::uint64_t stream{};
        std::uint32_t team{};
        friend constexpr bool operator==(const FogSelection&, const FogSelection&) noexcept = default;
    };
    struct FogOptions final {
        FogSelection selection;
        // Largest fog texture edge accepted (see GodotFogBackend); a lower
        // value models a device limit.
        std::uint32_t max_texture_dimension{sim::fog::max_grid_dimension};
        // Land map fog (#28): accept every legacy adapter with a derived fog
        // stage, not only the fixed BatchMesh passes. Off keeps the exact
        // consumer set above.
        bool derive_legacy_stages{false};
    };
    enum class FogReadiness : std::uint8_t {
        disabled,      // fog mode off; no fog resources exist
        awaiting_grid, // enabled, but no grid set submitted for the selection yet
        ready,         // the selected grid is bound to every attached consumer
        rejected,      // the last fog submit failed; see FogStatus::last_rejection
    };
    enum class FogConsumerKind : std::uint8_t {
        batch_mesh_gloss,
        modern_spatial,
        batch_mesh_alpha,
        legacy_derived,
    };
    struct UnsupportedFogConsumer final {
        sim::AssetId asset_id{};
        std::string reason;
    };
    struct FogStatus final {
        FogReadiness readiness{FogReadiness::disabled};
        std::optional<FogSelection> selection;
        // Tick of the snapshot whose grid set was last handed to the cache.
        std::optional<std::uint64_t> submitted_tick;
        // Revision of the grid bound to the consumers, if any.
        std::optional<std::uint64_t> bound_revision;
        std::optional<fog::SubmitAction> last_action;
        std::optional<core::Diagnostic> last_rejection;
        // After a rejection: the previous binding of the same selection stays.
        bool binding_retained{};
        fog::CacheStats cache;
        std::size_t live_textures{};
        std::size_t attached_consumers{};
        std::size_t declared_consumers{}; // asset and external declarations
        std::size_t external_consumers{};
        std::vector<UnsupportedFogConsumer> unsupported;
        [[nodiscard]] bool ready() const noexcept { return readiness == FogReadiness::ready; }
    };
    // Observed from RenderingServer state, not from bookkeeping.
    struct FogConsumerEvidence final {
        sim::AssetId asset_id{};
        FogConsumerKind kind{FogConsumerKind::batch_mesh_gloss};
        bool attached{};
        std::size_t surfaces{};
        std::size_t surfaces_with_default_material{};
        std::size_t surfaces_with_fog_material{};
        bool translated_shadow_receiver{};
        // RenderingServer's code of the asset's own shader, and of the fog
        // variant while one is attached (fixed BatchMesh passes only).
        std::string default_shader_code{};
        std::string fog_shader_code{};
        // RenderingServer's material_get_param of each fog uniform on the
        // material the asset draws (the fog material while attached, else its
        // own), as "<Variant type>:<value>"; "Nil:<null>" means no override.
        std::vector<std::pair<std::string, std::string>> fog_parameters{};
    };
    using ExternalFogHandle = std::uint64_t;
    struct ExternalFogEvidence final {
        ExternalFogHandle handle{};
        bool attached{};
        bool bound{};
        std::vector<std::pair<std::string, std::string>> fog_parameters;
    };

    // Starts a fresh fog lifetime (a previous one is disabled first) and
    // attaches every declared consumer, unbound until a grid arrives. It is
    // all or nothing: if any consumer's fog variant fails (EAWR-RENDER-0007)
    // or an external consumer cannot attach, fog is left disabled, the
    // declarations are unchanged, every failure is in diagnostics() and the
    // first is returned.
    [[nodiscard]] core::Result<void> enable_fog(const FogOptions& options);
    void disable_fog();
    // Reapplies the last submitted grid set to the new team at once.
    void set_fog_team(std::uint32_t team);
    // Seek or new stream: releases the current stream's textures (revision 1
    // is accepted again) and selects `stream`; consumers are dark until the
    // next submit.
    void reset_fog_stream(std::uint64_t stream);
    // While fog is enabled the consumer attaches at once; if its fog variant
    // fails, the declaration fails with that EAWR-RENDER-0007 diagnostic and
    // the asset stays undeclared on its default material.
    // LC-87: only static land scenery passes a tint. This selects the
    // surface filter on the legacy material, never an instance to draw.
    [[nodiscard]] core::Result<void> declare_fog_consumer(sim::AssetId asset_id,
        std::optional<assets::Vec3f> land_prop_rgb = std::nullopt);
    // The caller owns both RIDs and must unregister before freeing either.
    // Declarations survive disable/enable for as long as those RIDs remain live.
    // A registration that cannot attach to enabled fog fails and is not kept.
    [[nodiscard]] core::Result<ExternalFogHandle> register_external_fog_material(
        const godot::RID& material, const godot::RID& shader);
    void unregister_external_fog_material(ExternalFogHandle handle);
    [[nodiscard]] std::vector<ExternalFogEvidence> external_fog_consumers() const;
    [[nodiscard]] FogStatus fog_status() const;
    [[nodiscard]] std::vector<FogConsumerEvidence> fog_consumers() const;

    void submit(std::shared_ptr<const sim::RenderSnapshot> snapshot) override;
    [[nodiscard]] core::Result<CaptureResult> capture(const FixedCamera& camera) override;
    [[nodiscard]] BackendInfo backend_info() const override;
    [[nodiscard]] std::span<const core::Diagnostic> diagnostics() const override;

private:
    [[nodiscard]] core::Result<void> upload_model(
        sim::AssetId asset_id, const ModelUpload& model, const assets::Texture& texture,
        const MaterialDescription& material, std::span<const BindingTexture> binding_textures,
        const std::shared_ptr<const assets::Texture>& cached, ComposeTextureCache* compose = nullptr);
    friend struct detail::ModelRecipeProbe;
    friend struct detail::RecipeMemoryProbe;
    class Impl;
    std::unique_ptr<Impl> impl_;
    std::shared_ptr<const bool> memory_probe_lifetime_{std::make_shared<const bool>(true)};
};

[[nodiscard]] constexpr std::string_view to_string(const GodotRenderer::ShadowFilter filter) noexcept {
    switch (filter) {
    case GodotRenderer::ShadowFilter::soft_low: return "soft_low";
    case GodotRenderer::ShadowFilter::soft_medium: return "soft_medium";
    case GodotRenderer::ShadowFilter::soft_high: return "soft_high";
    }
    return "unknown";
}

[[nodiscard]] constexpr std::string_view to_string(const GodotRenderer::ShadowLayout layout) noexcept {
    switch (layout) {
    case GodotRenderer::ShadowLayout::orthogonal: return "orthogonal";
    case GodotRenderer::ShadowLayout::parallel_2_splits: return "parallel_2_splits";
    case GodotRenderer::ShadowLayout::parallel_4_splits: return "parallel_4_splits";
    }
    return "unknown";
}

} // namespace eawr::presentation::godot_backend
