#pragma once
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/presentation/lighting/cloud_layer.hpp"
#include "eawr/presentation/lighting/effect_fog.hpp"
#include "eawr/presentation/space/environment_scene.hpp"
#include "eawr/presentation/skin_pose.hpp"
#include "eawr/presentation/render_churn.hpp"
#include "eawr/presentation/hull_batching.hpp"
#include "eawr/presentation/space/parked_places.hpp"
#include "eawr/presentation/space/view_cull.hpp"

#include "diagnostic_buffer.hpp"
#include "fade_order.hpp"
#include "fog_adapter.hpp"
#include "gpu_memory_ledger.hpp"
#include "instance_reconciliation.hpp"
#include "legacy/registry.hpp"
#include "missing_asset_waits.hpp"
#include "modern_shader_smoke.hpp"
#include "pass_submission.hpp"
#include "resource_lease_ledger.hpp"
#include "shader_adapter.hpp"
#include "stored_output.hpp"
#include "submission_plan.hpp"
#include "instance_lookup.hpp"
#include "upload_identity.hpp"
#include "translated_shader_cache.hpp"
#include "upload_identity_pool.hpp"
#include "texture_budget.hpp"
#include "model_digest_memo.hpp"
#include "mesh_rest_pose.hpp"
#include "model_recipe.hpp"
#include "texture_recipe.hpp"
#include "texture_census.hpp"
#include "texture_stream.hpp"
#include "resource_residency.hpp"
#include "upload_winding.hpp"
#include "distance_band.hpp"

namespace eawr::presentation::shader_material::routing { struct Surface; }

#include <chrono>
#include <unordered_set>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/basis.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/projection.hpp>
#include <godot_cpp/variant/string_name.hpp>
#include <godot_cpp/variant/transform3d.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <tuple>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

using namespace godot;

// Private declarations shared by the Godot renderer implementation files.
namespace eawr::presentation::godot_backend {

namespace detail { class MeshUploadChecks; }

[[nodiscard]] std::string utf8(const String& value);
[[nodiscard]] Transform3D transform_from(const std::array<float, 16>& matrix);
[[nodiscard]] Projection godot_matrix(const SphChannelMatrix& matrix);
[[nodiscard]] Projection godot_matrix(const std::array<float, 16>& matrix);
[[nodiscard]] std::optional<std::string> shadow_receiving_variant(const std::string_view source);
[[nodiscard]] std::optional<std::vector<std::string>> shader_tokens(const std::string_view code);

struct ReflectedUniform final {
    std::string name;
    Variant::Type type{Variant::NIL};
    std::int64_t hint{};
    std::string hint_string;
    // SH-42 #13184: the one token-derived fact a late binding check needs, precomputed at admission so the cache need
    // not keep the whole tokenised source. True only for a sampler Godot fills itself (screen/depth/normal-roughness).
    bool engine_supplied{};
};

struct CachedShader final {
    RID shader;
    std::vector<ReflectedUniform> uniforms;
    ~CachedShader();
};

class GodotShaderCache::Impl final {
public:
    std::map<std::string, std::shared_ptr<const CachedShader>, std::less<>> entries;
    detail::TranslatedShaderCache<CachedShader> translations;
    std::size_t source_bytes{};
    std::size_t refused_full{};
    // The one admission rule for every program: the exact backend source is the key, a full cache
    // (entries or bytes) refuses without eviction and the caller keeps ownership of its RID.
    [[nodiscard]] std::shared_ptr<const CachedShader> find(const std::string& source) const {
        const auto found = entries.find(source);
        return found == entries.end() ? nullptr : found->second;
    }
    [[nodiscard]] std::shared_ptr<const CachedShader> admit(
        const std::string& source, std::shared_ptr<CachedShader> program) {
        if (entries.size() >= GodotShaderCache::entry_limit
            || source.size() > GodotShaderCache::source_byte_limit - source_bytes) {
            ++refused_full;
            return nullptr;
        }
        entries.emplace(source, program);
        source_bytes += source.size();
        return program;
    }
};

[[nodiscard]] std::vector<ReflectedUniform> reflected_uniforms(RenderingServer& rendering, const RID& shader);
[[nodiscard]] std::optional<std::string> portable_limit_problem(
    const std::vector<ReflectedUniform>& uniforms, const std::vector<std::string>& tokens);

class GodotRenderer::Impl final {
    friend class GodotRenderer;
    friend struct detail::ModelRecipeProbe;
    friend struct detail::RecipeMemoryProbe;
public:
    using FogSelection = GodotRenderer::FogSelection;
    void set_texture_loader(detail::TextureLoader loader) { texture_loader_ = std::move(loader); }
    void set_model_loader(detail::ModelLoader loader) { model_loader_ = std::move(loader); }

    enum class MaterialUpload { success, shader_compile_failed, refused, failed };
    // Why upload_material refused a compiled shader (MaterialUpload::refused).
    struct MaterialRefusal final {
        std::string_view code;
        std::string_view subject; // "shader" or "material"
        std::string reason;
    };

    struct Resource final {
        struct Recipe final {
            detail::ModelRecipe model;
            std::shared_ptr<detail::TextureRecipe> texture;
            std::vector<std::pair<std::string, std::shared_ptr<detail::TextureRecipe>>> bindings;
        };
        RID mesh;
        // The surfaces this adapter added to `mesh` (it creates every one), so no later step asks the engine, which
        // waits for the render thread (render_sync).
        std::int32_t surface_count{};
        std::string filter_program; // mounted effect before scene::drawn_program chose an adapter
        bool battle_filtered{};
        std::uint64_t category_triangles{};
        std::uint64_t diagnostic_model_meshes{}, diagnostic_model_submeshes{};
        std::vector<std::string> diagnostic_surface_names;
        std::optional<AABB> diagnostic_bounds;
        // Rest-pose model-space bounds (all visible surfaces); sizes a batch group's culling box.
        std::optional<AABB> batch_bounds;
        float clump_tip{}; // the largest |1 - v| of its grass cards, 0 for every other mesh (G-10)
        // Surface census (diagnostic, B stage 0): rigid-on-bone, palette-skinned and unskinned surfaces of
        // the model, and how many distinct bones carry a rigid surface.
        std::uint32_t census_rigid_surfaces{}, census_palette_surfaces{}, census_plain_surfaces{}, census_rigid_bones{};
        // The one bone every surface of this model hangs on (all surfaces rigid, none palette-skinned or
        // unskinned), or -1. Such a piece can draw without an engine skeleton.
        std::int32_t rigid_bone{-1};
        Transform3D rigid_rest{}; // that bone in the rest pose, in which the vertices are stored
        bool light_axis{};        // that bone turns about its own upright axis towards the light (T-10)
        RID texture;
        // Per-binding textures (upload with BindingTexture entries), by name.
        std::vector<std::pair<std::string, RID>> binding_textures;
        RID shader;
        std::shared_ptr<const CachedShader> shared_shader;
        RID material;
        RenderPass pass{RenderPass::opaque};
        std::size_t bone_count{};
        std::vector<std::uint8_t> skin_used_bones;
        bool skinned{};
        bool cutout{};         // the shader leaves texels out by the texture's alpha, in the shadow as well
        bool stream_pending{}; // its textures are left to the stream (stream_pending_)
        bool hidden_geometry_collapses{};
        std::vector<std::uint32_t> billboard_modes;
        std::vector<std::int32_t> bone_parents;
        std::vector<Transform3D> bind_models;
        std::vector<float> billboard_distances;
        std::optional<Vector3> billboard_light;
        // Kept so an opt-in fog variant can be configured exactly like the
        // default material; neither is part of the asset's identity.
        MaterialDescription description;
        bool shadow_receiving{};
        bool clouded{}; // the source has the cloud layer's term; its fog-of-war variant takes the same
        // Shadows were on at upload, but the legacy source had no `unshaded`
        // render mode to replace, so the default shader is drawn instead.
        bool shadow_variant_failed{};
        // A repeated upload is a shared reference only for this identity.
        std::shared_future<detail::UploadIdentity> identity;
        // #2856: what this resource holds on the GPU, as ledger entries.
        std::vector<detail::GpuItem> gpu_items;
        // Admission-only state follows the existing frame fields, preserving their offsets.
        std::shared_ptr<const Recipe> recipe;
        std::optional<std::int32_t> priority{};
        // SAC-33: the other pass of a translated effect whose blend switch follows the object's own alpha. An object takes it
        // for as long as it fades. Made with the asset, from a program that was prepared at the load.
        struct Second final {
            MaterialDescription description;
            RID shader, material; // the shader is owned unless `shared_shader` is set
            std::shared_ptr<const CachedShader> shared_shader;
            bool cutout{}; // as Resource::cutout
            std::size_t owners{1U}; // live resources using both passes
            std::size_t sampler_users{}; // only complete, installed texture sets
        };
        std::shared_ptr<Second> second;
        bool sampler_user{};
        void acquire_pair_samplers() {
            if (second && !sampler_user && texture.is_valid()) {
                ++second->sampler_users;
                sampler_user = true;
            }
        }
    };

    struct FogConsumer final {
        GodotRenderer::FogConsumerKind kind{GodotRenderer::FogConsumerKind::batch_mesh_gloss};
        fog::ConsumerId id{}; // 0 while detached
        RID shader{};         // the fog variant while attached; owned unless `shared_shader` is set
        std::shared_ptr<const CachedShader> shared_shader{}; // set when the variant lives in the shader cache
        RID material{};       // the material registered with the fog backend
        fog::ConsumerId second_id{}; // the same for Resource::second of a translated asset
        std::optional<assets::Vec3f> land_prop_rgb{}; // retained across detach and residency changes
    };
    struct ExternalFogConsumer final {
        RID material;
        RID shader;
        fog::ConsumerId id{};
    };

    // Exists only while fog is enabled. Teardown order is explicit (see
    // disable_fog): consumers leave the cache before any material RID is
    // freed, and the cache releases its textures before the backend dies.
    struct FogRuntime final {
        FogSelection selection;
        std::unique_ptr<GodotFogBackend> backend;
        std::unique_ptr<fog::TextureCache> cache;
        std::optional<sim::fog::FogGridSet> grids; // immutable; last submitted set
        std::optional<std::uint64_t> submitted_tick;
        std::optional<fog::SubmitAction> last_action;
        std::optional<core::Diagnostic> last_rejection;
        bool derive_legacy_stages{};
    };

    struct SharedIdleSkeleton final {
        RID rid;
        std::uint64_t group{};
        std::vector<animation::Matrix> palette;
        std::vector<std::uint8_t> valid_bones;
        ~SharedIdleSkeleton();
    };
    struct SharedIdlePlan final {
        std::size_t surfaces{};
        std::vector<std::uint8_t> used;
    };
    struct SharedIdleBatchEntry final {
        std::shared_ptr<SharedIdleSkeleton> skeleton;
        const SkinPosePalette<Transform3D>* prev_prepared{};
        std::vector<std::uint8_t> diff;
    };
    [[nodiscard]] SharedIdlePlan& shared_idle_plan_slot(const std::uint64_t group) {
        if (group < 4096U) {
            if (shared_idle_plans_vec_.size() <= group) shared_idle_plans_vec_.resize(group + 1U);
            auto& plan = shared_idle_plans_vec_[group];
            if (plan.surfaces == 0U) shared_idle_plan_keys_.push_back(group);
            return plan;
        }
        return shared_idle_plans_[group];
    }
    [[nodiscard]] const SharedIdlePlan* find_shared_idle_plan(const std::uint64_t group) const noexcept {
        if (group < shared_idle_plans_vec_.size()) {
            const auto& plan = shared_idle_plans_vec_[group];
            return plan.surfaces != 0U ? &plan : nullptr;
        }
        if (shared_idle_plans_.empty()) return nullptr;
        const auto found = shared_idle_plans_.find(group);
        return found == shared_idle_plans_.end() ? nullptr : &found->second;
    }
    void clear_shared_idle_plans() noexcept {
        for (const std::uint64_t group : shared_idle_plan_keys_) shared_idle_plans_vec_[group].surfaces = 0U;
        shared_idle_plan_keys_.clear();
        if (!shared_idle_plans_.empty()) shared_idle_plans_.clear();
    }
    struct TranslatedValues;
    struct BatchGroup;
    struct Instance final {
        sim::AssetId asset_id{};
        RID rid;
        RID skeleton;
        std::shared_ptr<SharedIdleSkeleton> shared_idle_skeleton;
        Transform3D object_transform;
        detail::PlacedPiece placement; // #888: what it last sent, and the submit that carried it
        bool visible{true};
        // Shadow policy the RID got when it was created. set_casts_shadows only affects instances
        // created afterwards, so batching keys on this value, never on the asset's current flag.
        bool created_casts{true};
        bool shadow_only{}; // the asset's flag when the RID was created
        bool mirrored{}; // on the mirror picture's layer
        bool reserved_proxy{};
        bool applied_visible{true};
        std::uint64_t category_submit_frame{~std::uint64_t{0}};
        std::uint64_t category_surfaces{};
        render_categories::Role category_role{render_categories::Role::unknown};
        mutable bool category_casts{true};
        bool band_hidden{}, group_hidden{}, part_hidden{};
        bool light_far{}; // a shadow mesh too far towards the light (DEV-64)
        std::uint32_t caster_slot{}; // see caster_pieces_
        std::optional<std::array<float, 4>> object_sphere{}; // see set_object_sphere
        mutable RID diagnostic_cast_rid;
        mutable RenderingServer::ShadowCastingSetting diagnostic_cast_setting{RenderingServer::SHADOW_CASTING_SETTING_ON};
        // Instanced hulls (opt-in): while batched the retained instance stays, hidden, and its
        // transform lives in a group's multimesh slot. Leaving the group just unhides it.
        bool batch_hidden{}, batch_dirty{}, translated_parameters{}, translated_groupable{};
        std::uint32_t batch_group{}, batch_slot{};
        BatchGroup* batch_group_ptr{};
        // Skeleton-free rigid piece: the bone it hangs on, or -1 (skeleton or unskinned), and
        // that bone's palette matrix; the engine instance carries object_transform x bone_transform.
        std::int32_t rigid_bone{-1};
        Transform3D bone_transform{};
        // T-10: the turn towards the light, taken before the bone's palette matrix. Worked out when the piece is made or moved
        // and when the light changes, never per pose. Empty for every other piece.
        std::optional<Transform3D> light_turn{};
        bool light_due{}; // its pose had collapsed the bone, so the next submit tries again
        std::array<float, 4> local_sphere{0.0F, 0.0F, 0.0F, -1.0F}; // of its mesh, centre xyz + radius; negative: not known
        space::ParkedPlace parking{};                               // see send_place
        float wind_push{}; // how far the wind can push its grass cards, in the world
        std::array<float, 3> wind_room{}; // the room the engine has for that along each axis of the mesh; infinite: it always draws the object
        // BML-06: the middle of its merged object in the world, and what the box the engine has was made with, in the mesh's space.
        std::optional<Vector3> sort_middle{}, boxed_middle{};
        float sort_offset{};
        // Idle placement (the viewer's shared-idle group) whose last uploaded palette this instance's
        // skeleton still holds; 0 once anything else wrote or replaced it. See note_idle_unbound.
        std::uint64_t idle_group{};
        // What set_unit_opacity last applied, so that an object at full strength costs a translated effect no lookup.
        float opacity{1.0F};
        bool faded_out{};     // at zero the piece itself is hidden: an effect may not read the alpha, and a solid one would still write depth
        std::optional<float> fade_offset{}; // what order_fading_objects last sent; empty: the engine sorts by the middle of the mesh
        bool translation_failed{}; // stays hidden through batch reconciliation until evaluation succeeds
        std::shared_ptr<TranslatedValues> translated_values{};
        RID second_material{}; // Resource::Second while this instance draws with it
    };

    struct PendingPose final {
        sim::AssetId asset_id{};
        std::vector<animation::Matrix> palette{};
        std::vector<Transform3D> model_transforms{};
        std::shared_ptr<const SkinPosePalette<Transform3D>> prepared;
        // Idle placement whose last uploaded palette this retained pose is (0: written by anything else). An
        // instance created later from this pose starts out holding it too (see bind_instance_skin).
        std::uint64_t idle_group{};
        [[nodiscard]] const std::vector<animation::Matrix>& active_palette() const noexcept {
            return prepared ? prepared->palette : palette;
        }
        [[nodiscard]] const std::vector<Transform3D>& active_models() const noexcept {
            return prepared ? prepared->model_transforms : model_transforms;
        }
    };

    [[nodiscard]] core::Result<void> bind_skin_pose(sim::EntityId entity_id, sim::AssetId asset_id,
        const Resource& resource,
        std::shared_ptr<const SkinPosePalette<Transform3D>> prepared, std::uint64_t shared_idle_group = 0);
    [[nodiscard]] core::Result<void> bind_skin_pose_body(sim::EntityId entity_id, sim::AssetId asset_id,
        const Resource& resource,
        std::shared_ptr<const SkinPosePalette<Transform3D>> prepared, std::uint64_t shared_idle_group,
        bool& idle_tracked);
    // PF idle skin: the viewer skips a placement whose palette did not change, but only while every one of
    // its instances still holds that palette. Anything that writes, replaces or frees such a skeleton (or an
    // idle bind that did not land) records the placement here; the viewer drains the list before its next
    // idle upload and re-uploads exactly those placements.
    std::vector<std::uint64_t> idle_disturbed_;
    // Why placements were reported (cumulative; the viewer records per-sample deltas in the perf trace).
    std::array<std::uint64_t, 9> idle_reasons_{};
    void note_idle_unbound(Instance& instance, const IdleDisturbance reason) {
        if (!instance.idle_group) return;
        idle_disturbed_.push_back(instance.idle_group);
        ++idle_reasons_[static_cast<std::size_t>(reason)];
        instance.idle_group = 0;
    }
    void note_idle_missed(const std::uint64_t group, const IdleDisturbance reason) {
        idle_disturbed_.push_back(group);
        ++idle_reasons_[static_cast<std::size_t>(reason)];
    }
    // The retained pose stops being an idle upload (rewritten, copied over, cleared or dropped).
    void note_idle_unposed(PendingPose& pose, const IdleDisturbance reason) {
        if (!pose.idle_group) return;
        idle_disturbed_.push_back(pose.idle_group);
        ++idle_reasons_[static_cast<std::size_t>(reason)];
        pose.idle_group = 0;
    }
    void track_idle_binding(sim::EntityId entity_id, sim::AssetId asset_id, const Resource& resource,
        std::uint64_t shared_idle_group, bool bound);
    [[nodiscard]] core::Result<void> set_prepared_skin_pose(sim::EntityId entity_id, sim::AssetId asset_id,
        std::shared_ptr<const SkinPosePalette<Transform3D>> prepared, std::uint64_t shared_idle_group) {
        if (!prepared) return failure(diagnostic_codes::invalid_skin_pose,
            "skin pose contains a non-finite palette matrix");
        const auto* resource = skin_resource_lookup_.find(resources_, asset_id);
        if (!resource) return failure(diagnostic_codes::missing_asset,
            "cannot bind a skin pose to missing renderer asset " + std::to_string(asset_id));
        if (!resource->second.skinned || prepared->palette.size() != resource->second.bone_count)
            return failure(diagnostic_codes::invalid_skin_pose,
                "skin pose bone count does not match the uploaded skinned asset");
        return bind_skin_pose(entity_id, asset_id, resource->second, std::move(prepared), shared_idle_group);
    }
    explicit Impl(Node3D& owner, std::shared_ptr<GodotShaderCache> shaders, bool attach_scene);
    bool census_registered_{}; // texture census switch was on at construction
    std::unordered_map<sim::EntityId, render_categories::Role> category_roles_;
    struct DiagnosticOwner final {
        std::uint64_t unit{};
        std::string model;
        render_categories::HullPart part{render_categories::HullPart::unclassified};
        std::string object, layer, categories, xml_type, kind;
    };
    std::unordered_map<sim::EntityId, DiagnosticOwner> diagnostic_owners_;
    std::unordered_map<sim::EntityId, std::optional<AABB>> diagnostic_world_bounds_;
    render_categories::Sample diagnostic_groups_{};
    // Opt-in cost bound only; no atlas, no production LOD or pose skipping.
    struct DiagnosticQuad final { RID rid; Transform3D transform; bool visible{}; };
    RID diagnostic_quad_mesh_, diagnostic_quad_shader_, diagnostic_quad_material_;
    std::unordered_map<std::uint64_t, DiagnosticQuad> diagnostic_quads_;
    std::unordered_set<std::uint64_t> diagnostic_impostor_units_;
    void update_diagnostic_impostors(RenderingServer& rendering);
    void update_diagnostic_instances(RenderingServer& rendering);
    render_categories::Source category_source_{this, [](const void* owner, render_categories::Sample& sample) {
        const auto& self = *static_cast<const Impl*>(owner);
        if (render_categories::ablation != "off") {
            sample.fighter_units += self.diagnostic_groups_.fighter_units;
            sample.fighter_impostor_candidates += self.diagnostic_groups_.fighter_impostor_candidates;
            sample.fighter_impostor_quads += self.diagnostic_groups_.fighter_impostor_quads;
            sample.fighter_hull_surfaces += self.diagnostic_groups_.fighter_hull_surfaces;
            sample.fighter_attachment_surfaces += self.diagnostic_groups_.fighter_attachment_surfaces;
            sample.fighter_effect_surfaces += self.diagnostic_groups_.fighter_effect_surfaces;
            sample.fighter_requested_casters += self.diagnostic_groups_.fighter_requested_casters;
            sample.eligible_units += self.diagnostic_groups_.eligible_units;
            sample.compatible_groups += self.diagnostic_groups_.compatible_groups;
            sample.grouped_units += self.diagnostic_groups_.grouped_units;
            sample.potential_colour_saving += self.diagnostic_groups_.potential_colour_saving;
            sample.group_hidden_units += self.diagnostic_groups_.group_hidden_units;
            sample.t1_visible_pieces += self.diagnostic_groups_.t1_visible_pieces;
            sample.t1_visible_surfaces += self.diagnostic_groups_.t1_visible_surfaces;
            sample.t1_eligible_pieces += self.diagnostic_groups_.t1_eligible_pieces;
            sample.t1_groups += self.diagnostic_groups_.t1_groups;
            sample.t1_collapsed_surfaces += self.diagnostic_groups_.t1_collapsed_surfaces;
            sample.t1_collapsed_shadow_surfaces += self.diagnostic_groups_.t1_collapsed_shadow_surfaces;
            sample.t1_excluded_pass += self.diagnostic_groups_.t1_excluded_pass;
            sample.t1_excluded_billboard += self.diagnostic_groups_.t1_excluded_billboard;
            sample.t1_excluded_pose += self.diagnostic_groups_.t1_excluded_pose;
        }
        self.batch_fill_sample(sample);
        if (sample.frame % 60 == 0) {
            // Another renderer on the same viewport (the world-UI one) has few pieces: keep the larger census.
            render_categories::BatchCensus local;
            self.batch_census(local);
            const auto total = [](const render_categories::BatchCensus& value) {
                std::uint64_t sum{};
                for (const auto count : value.pieces) sum += count;
                return sum;
            };
            if (!sample.census.valid || total(local) > total(sample.census)) sample.census = local;
        }
        for (const auto& [entity, instance] : self.instances_) {
            static_cast<void>(entity);
            sample.record(instance.category_role, instance.category_submit_frame == sample.frame,
                instance.category_casts, instance.category_surfaces,
                self.resources_.contains(instance.asset_id) ? self.resources_.at(instance.asset_id).category_triangles : 0,
                instance.category_surfaces);
            if (render_categories::ablation != "off") {
                sample.band_hidden_instances += instance.band_hidden ? 1U : 0U;
                if (instance.category_role == render_categories::Role::hull) {
                    const auto provenance = self.diagnostic_owners_.find(entity);
                    const auto part = provenance == self.diagnostic_owners_.end()
                        ? render_categories::HullPart::unclassified : provenance->second.part;
                    if (part == render_categories::HullPart::turret) sample.declared_turret_surfaces += instance.category_surfaces;
                    else if (part == render_categories::HullPart::body) sample.other_hull_surfaces += instance.category_surfaces;
                    else sample.unclassified_hull_surfaces += instance.category_surfaces;
                    const auto resource = self.resources_.find(instance.asset_id);
                    if (resource != self.resources_.end()) for (const auto& name : resource->second.diagnostic_surface_names)
                        sample.named_hull_surfaces += name.empty() ? 0U : 1U;
                }
            }
        }
    }, [](const void* owner) { return static_cast<std::uint64_t>(static_cast<const Impl*>(owner)->viewport_.get_id()); }};
    bool attach_scene_{true};
    // GodotRenderer::set_play_uploads: no verify-and-release of kept snapshots, no blocking identity admission.
    bool play_uploads_{};

    ~Impl();

    void apply_lighting_params(RenderingServer& rendering, const RID& material) const;
    void apply_ambient_params(RenderingServer& rendering, const RID& material) const;
    void set_ambient_light(const std::array<float, 3>& rgb);
    void set_distance_fog(const std::optional<lighting::DistanceFog>& fog);

    void set_lighting(const GodotRenderer::LightingState& lighting);
    [[nodiscard]] const std::optional<GodotRenderer::LightingState>& lighting() const noexcept { return lighting_; }
    void apply_wind_params(RenderingServer& rendering, const RID& material, const MaterialDescription& source) const;
    // Binds the light lobes of the current lighting on a material of a family that reads them (CEM-32).
    void apply_light_lobe_params(RenderingServer& rendering, const RID& material, const MaterialDescription& source) const;
    // Binds the scene's sky cube as eawr_sky_cube on a material of a family that reads it (#8037). A scene that supplied
    // none gets a black one, created on first use, so the reflection term adds nothing.
    void apply_sky_cube_params(RenderingServer& rendering, const RID& material, const MaterialDescription& source) const;
    // Binds the retail unset-texture texel (legacy #9684) to every sampler of the material's family whose texture the
    // material leaves unset and whose family declares the rule.
    void apply_unbound_samplers(RenderingServer& rendering, const RID& material, const MaterialDescription& source) const;
    [[nodiscard]] SkyCubeCapture capture_sky_cube(std::span<const sim::EntityId> sky_entities, bool allow_partial);
    // The square 90 degree projection of a sky cube face camera; lives in renderer.cpp beside the player's projection.
    void project_sky_cube_camera(const RID& camera) const;
    void set_wind(const GodotRenderer::WindState& wind);

    void set_shadows_enabled(const bool enabled);
    void set_scene_bloom(const std::optional<lighting::bloom::SceneBloom>& bloom);
    [[nodiscard]] bool scene_bloom_active() const noexcept { return scene_bloom_active_; }

    void set_casts_shadows(const sim::AssetId asset_id, const bool casts);
    void set_shadow_only(const sim::AssetId asset_id, const bool shadow_only);
    // A shadow-only piece never gets another setting, which would show it. Where its shadow is left out, shown() hides it.
    [[nodiscard]] RenderingServer::ShadowCastingSetting shadow_setting(const sim::AssetId asset_id, const bool casts) const {
        return shadow_only_.contains(asset_id) ? RenderingServer::SHADOW_CASTING_SETTING_SHADOWS_ONLY
            : casts ? RenderingServer::SHADOW_CASTING_SETTING_ON : RenderingServer::SHADOW_CASTING_SETTING_OFF;
    }
    [[nodiscard]] bool set_mirror(GodotRenderer::MirrorPicture mirror);
    void aim_mirror(const FixedCamera& camera, float aspect);
    void orient_mirror_sun(const Transform3D& sun);
    void apply_mirror_params(RenderingServer& rendering, const RID& material, const MaterialDescription& source) const;
    void free_mirror(RenderingServer& rendering);
    [[nodiscard]] bool in_mirror(const std::array<float, 4>& sphere) const;
    void set_mirrored(sim::EntityId entity_id, bool mirrored);
    // Puts a piece on the mirror's layer, or takes it off, as mirrored_entities_ says.
    void join_mirror(RenderingServer& rendering, sim::EntityId entity_id, Instance& instance) const;

    // Live counts over registered resources: a failed upload is not counted
    // and a released resource is subtracted.
    [[nodiscard]] std::size_t shadow_receiving_materials() const noexcept { return shadow_receiving_; }
    [[nodiscard]] std::size_t shadow_variant_failures() const noexcept { return shadow_variant_failures_; }

    [[nodiscard]] core::Result<void> enable_fog(const GodotRenderer::FogOptions& options);

    void disable_fog();

    void set_fog_team(const std::uint32_t team);

    void reset_fog_stream(const std::uint64_t stream);

    [[nodiscard]] core::Result<void> declare_fog_consumer(sim::AssetId asset_id,
        std::optional<assets::Vec3f> land_prop_rgb);

    [[nodiscard]] core::Result<GodotRenderer::ExternalFogHandle> register_external_fog_material(
        const RID& material, const RID& shader);

    void unregister_external_fog_material(const GodotRenderer::ExternalFogHandle handle);

    [[nodiscard]] std::vector<GodotRenderer::ExternalFogEvidence> external_fog_evidence() const;

    [[nodiscard]] GodotRenderer::FogStatus fog_status() const;

    [[nodiscard]] std::vector<GodotRenderer::FogConsumerEvidence> fog_consumer_evidence() const;

    [[nodiscard]] core::Result<void> upload(
        const sim::AssetId asset_id,
        const ModelView& model,
        const assets::Texture& texture,
        const MaterialDescription& description,
        const std::span<const GodotRenderer::BindingTexture> binding_textures = {},
        ModelUpload retained_model = {}, const std::shared_ptr<const assets::Texture>& cached = {},
        ComposeTextureCache* compose = nullptr);
    [[nodiscard]] core::Result<void> upload_resource(sim::AssetId asset_id, const ModelView& model,
        const assets::Texture& texture, const MaterialDescription& description,
        std::span<const GodotRenderer::BindingTexture> binding_textures, ModelUpload retained_model,
        const std::shared_ptr<const assets::Texture>& cached = {}, bool streamable = true);
    [[nodiscard]] bool batch_translated_asset(sim::AssetId asset) const;
    [[nodiscard]] bool translated_colorizes(sim::AssetId asset) const;
    struct TranslationState;
    [[nodiscard]] core::Result<bool> upload_translation(sim::AssetId asset, const ModelView& model,
        const assets::Texture& texture, ModelUpload retained_model, const MaterialDescription* overrides = nullptr,
        GodotRenderer::ShaderScene scene = GodotRenderer::ShaderScene::world,
        ComposeTextureCache* compose = nullptr, float depth_scale = 1.0F);
    std::shared_ptr<TranslationState> translation_;
    void reset_translation_material(sim::AssetId asset);
    void share_hull(RenderingServer& rendering, sim::AssetId asset);
    void release_pair_samplers(RenderingServer& rendering, const Resource& resource) const;
    [[nodiscard]] bool separate_hull(RenderingServer& rendering, sim::AssetId asset, Resource& resource);
    void bind_translation_group(RenderingServer& rendering, RID group, const hull_batching::Key& key);
    void report_translation_batches() const;
    struct PipelineTrace;
    std::shared_ptr<PipelineTrace> pipeline_trace_;
    void enable_pipeline_trace();
    void trace_submitted_materials(std::uint64_t tick);
    void set_translation_camera(const FixedCamera& camera);
    void set_translation_grid();
    void apply_translation_weather();
    // The fog pair of the translated effects (R-FOG-10); a translation installed later reads it.
    lighting::FogVals effect_fog_{lighting::effect_fog_vals(std::nullopt)};
    GodotRenderer::BattleFilters battle_filters_;
    lighting::EffectFogCurves fog_curves_;
    // A legacy adapter's source with the distance fog as its last step, or nullopt for a program that does not fade to it.
    [[nodiscard]] std::optional<std::string> distance_fogged(std::string_view source, std::string_view program) const;
    lighting::EffectCloudReaders cloud_readers_; // none reads until a scene sets its cloud layer
    lighting::CloudCoordinates cloud_coordinates_{};
    [[nodiscard]] core::Result<void> set_cloud_layer(const assets::Texture& texture, const lighting::EffectCloudReaders& readers);
    void set_cloud_coordinates(const lighting::CloudCoordinates& coordinates);
    // The adapter source with the cloud term, or nullopt when this material has none.
    [[nodiscard]] std::optional<std::string> clouded_legacy_source(const MaterialDescription& source) const;
    void apply_translation_fog();
    // The scene lighting a translation reads (SPH_LIGHT_*, DIR_LIGHT_*): derived from the last set_lighting (the frozen P0
    // hemisphere constants before the first), in the source basis the translated materials run in (S-38).
    void apply_translation_lighting();
    void retire_translation(sim::AssetId asset);
    [[nodiscard]] core::Result<std::unique_ptr<shader_material::routing::Surface>> prepare_translation(
        const assets::Submesh& surface, std::vector<GodotRenderer::BindingTexture>& resolved,
        std::span<const MaterialBinding> overrides = {}, GodotRenderer::ShaderScene scene = GodotRenderer::ShaderScene::world,
        ComposeTextureCache* compose = nullptr);
    [[nodiscard]] core::Result<std::unique_ptr<shader_material::routing::Surface>> bind_translation(
        const assets::Submesh& surface, std::vector<GodotRenderer::BindingTexture>& resolved,
        std::span<const MaterialBinding> overrides, GodotRenderer::ShaderScene scene, ComposeTextureCache* compose);
    void update_translation(RenderingServer& rendering, sim::EntityId entity, Instance& instance, const Resource& resource, bool moved = true);
    // SAC-36: a pose that comes after the frame's submission writes the values of a part on one bone again. Every way to pose a part
    // or to take its pose away ends here, also when the pose has just given the part a skeleton.
    void follow_pose(sim::EntityId entity, const Resource& resource);
    std::uint64_t translated_frame_{~std::uint64_t{0}}; // the frame of the last submission

    [[nodiscard]] core::Result<void> retain(const sim::AssetId asset_id);

    [[nodiscard]] core::Result<void> release(const sim::AssetId asset_id);

    [[nodiscard]] std::vector<ResourceReference> resources() const {
        return leases_.resources();
    }

    [[nodiscard]] core::Result<void> set_skin_pose(
        const sim::EntityId entity_id,
        const sim::AssetId asset_id,
        const std::span<const animation::BonePose> bones);

    void begin_skin_batch(const bool enabled) {
        skin_work_ = {};
        skin_profile_ = enabled;
        skin_batch_active_ = true;
        idle_misses_.clear();
        skin_batch_.clear();
        shared_idle_batch_.clear();
        clear_shared_idle_plans();
    }
    [[nodiscard]] SkinPoseWork end_skin_batch() {
        skin_profile_ = false;
        skin_batch_active_ = false;
        idle_misses_.clear();
        skin_batch_.clear();
        shared_idle_batch_.clear();
        clear_shared_idle_plans();
        return skin_work_;
    }

    void clear_skin_pose(const sim::EntityId entity_id);
    void prepare_shared_idle_surface(std::uint64_t group, sim::EntityId entity_id, sim::AssetId asset_id);

    void set_billboard_light(const sim::AssetId asset_id, const std::array<float, 3>& toward_light);
    [[nodiscard]] core::Result<void> set_material_scalar(sim::AssetId asset_id, std::string_view binding, float value);
    [[nodiscard]] core::Result<void> set_material_vector3(sim::AssetId asset_id, std::string_view binding,
                                                         const std::array<float, 3>& value);
    [[nodiscard]] core::Result<void> set_material_priority(sim::AssetId asset_id, std::int32_t priority);
    void set_light_scale(sim::EntityId entity_id, const std::array<float, 3>& rgb);
    void set_tread_offset(sim::EntityId entity_id, const std::array<float, 2>& offset);
    void apply_light_scale(RenderingServer& rendering, sim::EntityId entity_id, const Instance& instance) const;
    void set_unit_colorization(sim::EntityId entity_id, const std::array<float, 3>& rgb);
    void clear_unit_colorization(sim::EntityId entity_id);
    void set_unit_hologram(sim::EntityId entity_id, const std::array<float, 3>& rgb, float fill);
    void clear_unit_hologram(sim::EntityId entity_id);
    void apply_unit_hologram(RenderingServer& rendering, sim::EntityId entity_id, const Instance& instance) const;
    void apply_unit_colorization(RenderingServer& rendering, sim::EntityId entity_id, const Instance& instance) const;
    void set_unit_opacity(sim::EntityId entity_id, float alpha);
    void set_object_opacity(std::span<const sim::EntityId> parts, float alpha);
    // Gives the solid parts of every fading object their place in the engine's sorting (SAC-33).
    void order_fading_objects();
    // Listens to the engine's "before the picture" signal exactly as long as a fading object is drawn.
    void follow_fading_objects();
    static void order_fading_thunk(std::int64_t address);
    void fading_part_returned(sim::EntityId entity); // with the strength it had
    void set_distance_fade(sim::EntityId entity_id, float fade);
    [[nodiscard]] bool sorted_by_distance(const Resource& resource) const noexcept;
    void set_sort_place(sim::EntityId entity_id, const std::array<float, 3>& middle, std::uint32_t number);
    void note_sort_place(RenderingServer& rendering, sim::EntityId entity_id, Instance& instance, const Resource& resource) const;
    [[nodiscard]] GodotRenderer::UploadedInstanceParameters uploaded_instance_parameters(sim::EntityId entity_id) const;
    void apply_distance_fade(RenderingServer& rendering, sim::EntityId entity_id, const Instance& instance) const;
    void set_beacon_style(sim::EntityId entity_id, const std::array<float, 3>& rgb);
    void apply_beacon_style(RenderingServer& rendering, sim::EntityId entity_id, Instance& instance);
    // OS-R1..OS-R3: the occlusion silhouette overlay (renderer_instances.cpp).
    void set_occlusion_silhouette(sim::EntityId entity_id, const std::array<std::uint8_t, 3>& rgb, std::uint8_t alpha);
    void clear_occlusion_silhouette(sim::EntityId entity_id);
    void show_occlusion_silhouette(sim::EntityId entity_id, bool shown);
    void apply_occlusion_silhouette(RenderingServer& rendering, sim::EntityId entity_id, const Instance& instance) const;
    void release_silhouette_material(RenderingServer* rendering, std::uint32_t key);
    void copy_instance_pose(sim::EntityId source, sim::EntityId target, float light_factor);
    void forget_instance_pose(sim::EntityId entity_id);
    [[nodiscard]] std::vector<std::uint8_t> skin_geometry_bones(sim::AssetId asset_id) const;
    // Borrowed until the next renderer mutation on this thread; join workers before mutation.
    [[nodiscard]] std::span<const std::uint8_t> skin_geometry_bones_view(sim::AssetId asset_id) const;
    void apply_unit_opacity(RenderingServer& rendering, sim::EntityId entity_id, Instance& instance) const;
    // Makes Resource::second and has the engine prepare its pipelines for this very mesh, on a hidden instance that lives a few
    // submits, so that the first fade of a battle prepares nothing.
    void make_second_material(RenderingServer& rendering, sim::AssetId asset, MaterialDescription description);
    void configure_second_material(RenderingServer& rendering, const Resource& resource) const;
    void service_second_materials(RenderingServer& rendering);
    void prepare_second_material(RenderingServer& rendering, sim::AssetId asset, const Resource& resource);
    // Frees the hidden copies of `asset`, or without one those that have been submitted often enough.
    void drop_prepared(RenderingServer& rendering, std::optional<sim::AssetId> asset);
    struct Preparing final { RID instance, skeleton; sim::AssetId asset{}; unsigned submits{}; };
    std::vector<Preparing> preparing_;

    [[nodiscard]] std::vector<GodotRenderer::SkinBindingEvidence> skin_bindings() const;

    [[nodiscard]] std::vector<GodotRenderer::SubmissionEvidence> submission_evidence() const {
        return submission_evidence_;
    }

    [[nodiscard]] std::size_t instance_count() const noexcept { return instances_.size(); }

    [[nodiscard]] GodotRenderer::SubmitWork submit_work() const noexcept {
        return {work_.submits, work_.pieces, work_.orders_built, work_.order_sorts, work_.transforms_sent,
                work_.billboard_refreshes, work_.sweeps};
    }

    [[nodiscard]] GodotRenderer::LifecycleCounts lifecycle_counts() const noexcept;

    [[nodiscard]] std::vector<GodotRenderer::InstanceEvidence> instance_evidence() const;
    [[nodiscard]] std::optional<std::array<float, 12>> bone_evidence(sim::EntityId entity, std::int32_t bone) const;
    void set_instance_visible(sim::EntityId entity, bool visible);
    static void apply_diagnostic_casting(RenderingServer& rendering, const Instance& instance,
                                         const RenderingServer::ShadowCastingSetting setting) {
        // The fighter traversal visits every retained instance each frame. Avoid
        // resending unchanged policy in that opt-in path; default calls retain
        // their original behaviour. Key by RID as well as policy so a copied
        // instance cannot carry a cached setting to newly allocated geometry.
        if (instance.diagnostic_cast_rid == instance.rid && instance.diagnostic_cast_setting == setting) return;
        instance.diagnostic_cast_rid = instance.rid;
        instance.diagnostic_cast_setting = setting;
        rendering.instance_geometry_set_cast_shadows_setting(instance.rid, setting);
    }
    // Whether the piece is on the screen, by its own instance or, with that hidden (batch_hidden), by its group.
    [[nodiscard]] static bool shown(const Instance& instance, const bool requested) {
        return render_categories::engine_visible(instance.category_role, requested)
            && !(instance.band_hidden && !render_categories::ablation.starts_with("shadows-band-"))
            && !instance.group_hidden && !instance.part_hidden && !instance.faded_out && !instance.translation_failed
            && !(instance.shadow_only && (instance.band_hidden || !render_categories::engine_casts(true)));
    }
    static void apply_visibility(RenderingServer& rendering, Instance& instance, bool requested) {
        const bool applied = shown(instance, requested) && !instance.batch_hidden && !instance.light_far;
        if (instance.applied_visible != applied) {
            rendering.instance_set_visible(instance.rid, applied);
            instance.applied_visible = applied;
        }
        instance.visible = requested;
    }
    // Shows a piece or takes it away. A part of a fading object that comes back is ordered again (SAC-33), also with the strength it had.
    void request_visibility(RenderingServer& rendering, const sim::EntityId entity, Instance& instance, const bool requested) {
        const bool returns = requested && !instance.visible && instance.opacity < 1.0F;
        apply_visibility(rendering, instance, requested);
        if (returns) fading_part_returned(entity);
    }
    void set_render_category(sim::EntityId entity_id, render_categories::Role role);
    void write_churn_census(std::ostream& output) const;

    void set_camera(const FixedCamera& camera);

    void submit(std::shared_ptr<const sim::RenderSnapshot> snapshot);

    [[nodiscard]] core::Result<CaptureResult> capture(const FixedCamera& camera);

    [[nodiscard]] static BackendInfo read_backend_info();

    [[nodiscard]] std::span<const core::Diagnostic> diagnostics() const {
        return diagnostics_.entries();
    }

    [[nodiscard]] core::Result<void> register_shared_texture(
        const std::string_view name, const assets::Texture& texture);

    [[nodiscard]] static std::shared_ptr<GodotRenderer::PreparedTextureArray> prepare_texture_array(
        std::vector<assets::Texture> layers, std::uint32_t edge, unsigned threads, GodotRenderer::TextureArrayStorage storage,
        std::size_t allowed_work);
    [[nodiscard]] static GodotRenderer::TextureArrayStorage texture_array_storage(
        const GodotRenderer::PreparedTextureArray& prepared) noexcept;
    [[nodiscard]] core::Result<void> register_prepared_texture_array(
        std::string_view name, const std::shared_ptr<GodotRenderer::PreparedTextureArray>& prepared);
    [[nodiscard]] core::Result<void> register_shared_pair(std::string_view array_name,
        const std::shared_ptr<GodotRenderer::PreparedTextureArray>& prepared, std::string_view texture_name,
        const assets::Texture& texture, GodotRenderer::PairRefusal refusal);

    [[nodiscard]] std::size_t shared_texture_count() const noexcept { return shared_textures_.size(); }

private:
    [[nodiscard]] fog::StreamTeam fog_key() const noexcept {
        return {fog_->selection.stream, fog_->selection.team};
    }

    void apply_fog();

    [[nodiscard]] static std::optional<std::string> fog_uniform_problem(
        RenderingServer& rendering, const RID& shader);

    [[nodiscard]] static std::optional<std::string> derived_fog_source(const Resource& resource, bool land_prop = false);

    [[nodiscard]] static std::optional<GodotRenderer::FogConsumerKind> fog_consumer_kind(
        RenderingServer& rendering, const Resource& resource, const bool derive_legacy,
        std::string& reason);

    void set_surface_material(RenderingServer& rendering, const Resource& resource, const RID& material) const;

    [[nodiscard]] std::optional<core::Diagnostic> attach_fog_consumer(
        const sim::AssetId asset_id, FogConsumer& consumer);

    void detach_fog_consumer(const sim::AssetId asset_id, FogConsumer& consumer);
    // Switches the fog of war stage in the material of a translated surface (SAC-28); `land_prop_rgb` as for the consumer.
    void translated_fog_of_war(RenderingServer& rendering, sim::AssetId asset_id, const RID& material, bool on,
        const std::optional<assets::Vec3f>& land_prop_rgb) const;
    // Whether a translated surface takes the directional shadow under the light that is set (SAC-30).
    void translated_shadows(RenderingServer& rendering, sim::AssetId asset_id) const;

    [[nodiscard]] std::optional<core::Diagnostic> attach_external_fog_consumer(ExternalFogConsumer& consumer);

    void detach_external_fog_consumer(ExternalFogConsumer& consumer);

    [[nodiscard]] core::Diagnostic make_diagnostic(
        const std::string_view code, std::string message) const;

    void fail(const std::string_view code, std::string message) {
        diagnostics_.push(make_diagnostic(code, std::move(message)));
    }

    [[nodiscard]] core::Diagnostic pushed(const std::string_view code, std::string message);

    [[nodiscard]] core::Result<void> failure(const std::string_view code, std::string message);

    // Instanced hulls (renderer_batching.cpp). All of this is inert unless hull_batching::enabled.
public:
    struct BatchGroup final {
        RID multimesh, instance;
        sim::AssetId asset{};
        std::uint32_t capacity{}, members{};           // CPU slots include members outside the view
        std::uint32_t buffer_capacity{};               // MultiMesh rows for the compacted visible set
        std::uint64_t surfaces{};
        bool casts{true}, dirty{}, mirrored{};
        std::uint64_t cull_serial{~std::uint64_t{0}};  // the view_serial_ this group was last uploaded for
        std::uint32_t drawn{};                          // members the engine draws (all of them with culling off)
        PackedFloat32Array upload_buffer;               // reused MultiMesh buffer; first drawn * 12 floats hold the last upload
        std::array<float, 4> local_sphere{};          // rest-pose centre xyz + radius
        std::vector<float> transforms;                // capacity * 12, row-major 3x4 per slot
        std::vector<std::array<float, 4>> spheres;    // per-slot world bounding sphere
        std::vector<std::array<float, 4>> casters;    // of shadow meshes: per slot the caster_sphere, by which the limit goes
    };
private:
    struct BatchCounters final {
        std::uint64_t flushes{}, uploads{}, audits{}, repairs{}, key_builds{}, slots_seen{}, slots_drawn{}, buffer_rows{};
    };
    [[nodiscard]] bool batch_active() const noexcept;
    void batch_mark(sim::EntityId entity);
    void batch_mark_asset(sim::AssetId asset);
    void batch_write_transform(sim::EntityId entity, Instance& instance);
    void batch_update(RenderingServer& rendering, bool advance = true);
    void batch_forget(RenderingServer* rendering, sim::EntityId entity, Instance& instance);
    void batch_shutdown(RenderingServer& rendering);
    void batch_apply(RenderingServer& rendering, std::vector<hull_batching::Registry::Change> changes);
    [[nodiscard]] std::optional<hull_batching::Key> batch_key(sim::EntityId entity, const Instance& instance,
                                                              bool* pose_exit = nullptr) const;
    [[nodiscard]] bool rest_pose(sim::EntityId entity, const Instance& instance, const Resource& resource) const;
    // First reason a piece cannot join a hull group, in the order of the batching key; `eligible` means it can.
    enum class BatchReject : std::uint8_t { eligible, hidden, no_rid, no_resource, no_mesh, translated,
        non_opaque, billboard, opacity, posed };
    [[nodiscard]] BatchReject batch_reject(sim::EntityId entity, const Instance& instance) const;
    void batch_fill_sample(render_categories::Sample& sample) const;
    void batch_census(render_categories::BatchCensus& census) const;
    hull_batching::Registry batch_registry_;
    std::unordered_map<std::uint32_t, BatchGroup> batch_groups_;
    std::vector<float> batch_rows_;  // scratch of batch_update: the rows in view of one group
    std::vector<sim::EntityId> batch_dirty_;
    std::uint64_t batch_serial_{};
    mutable BatchCounters batch_counters_;
    // The camera as set_camera last saw it, for the group upload's view cull; view_serial_ moves whenever it changes.
    std::optional<space::ViewCull> view_cull_;
    std::array<float, 13> view_numbers_{};
    std::uint64_t view_serial_{};
    // DEV-64: how far towards the light an object may stand and still cast. Empty: anywhere.
    struct CasterPiece final { Instance* instance{}; std::array<float, 4> sphere{}; bool left_out{}; };
    std::optional<lighting::caster_reach::View> reach_view_;
    std::optional<double> caster_limit_;
    lighting::caster_reach::Point caster_toward_{};
    std::vector<CasterPiece> caster_pieces_; // every shadow mesh without an engine skeleton; Instance::caster_slot is its index + 1
    std::uint64_t caster_switches_{};
    void update_caster_limit(RenderingServer& rendering);
    void place_caster(RenderingServer& rendering, Instance& instance); // it is new, stands elsewhere or got a skeleton
    void forget_caster(Instance& instance);
    void set_object_sphere(sim::EntityId entity_id, const std::array<float, 4>& sphere);
    [[nodiscard]] static bool always_casts(const Instance& instance) noexcept;
    [[nodiscard]] std::array<float, 4> caster_sphere(const Instance& instance) const;
    std::unordered_map<sim::EntityId, std::array<float, 4>> object_spheres_;
    void leave_out_caster(RenderingServer& rendering, CasterPiece& piece);
    [[nodiscard]] GodotRenderer::CasterReachStats caster_reach_stats() const;
    // The direction the sun's light travels, long enough to reach the view from anywhere on the map; zero without shadows.
    [[nodiscard]] std::array<float, 3> shadow_sweep() const;
    // The camera or the light changed: the groups upload again, and objects waiting out of view are sent if they are in it now.
    void view_changed(RenderingServer& rendering);
    // Sends an object's position to the engine, unless neither it, its shadow nor the place the engine still has can be
    // seen: then it waits until the view reaches one of them. Every position of a single object goes through here.
    void send_place(RenderingServer& rendering, Instance& instance);
    void note_bounds(Instance& instance, const Resource& resource);
    [[nodiscard]] float wind_push(const Resource& resource) const;
    void send_engine_box(RenderingServer& rendering, Instance& instance, const Transform3D& world) const; // G-10, BML-06
    [[nodiscard]] bool place_seen(const Instance& instance, const std::array<float, 4>& sphere) const;
    space::ParkedPlaces<Instance> parked_;
    std::array<float, 3> sweep_{}; // shadow_sweep() at the last view_changed

    using InstanceMap = std::unordered_map<sim::EntityId, Instance>;
    InstanceMap::iterator remove_instance(RenderingServer* rendering, const InstanceMap::iterator instance);

    // The engine transform of an instance: the object, and for a skeleton-free piece also its bone.
    [[nodiscard]] static Transform3D world_transform(const Instance& instance) noexcept {
        return instance.rigid_bone >= 0 ? instance.object_transform * instance.bone_transform : instance.object_transform;
    }
    // True when a piece of this resource draws without an engine skeleton: its whole model is rigid on one bone, so
    // the instance transform is object x palette[bone], rewritten when the object or that bone moves. Always on
    // (presentation only: the pixels are the skinned ones up to float rounding). Never billboards, the
    // translated pieces that SAC-38 names or non-projectile proxy copies. Per-instance translated parameters are deliberately
    // not a gate: they are numeric shader uniforms (they never read the skeleton) and arrive after the instance is
    // bound, so a bind-time check could not cover them.
    [[nodiscard]] bool skeleton_free_piece(sim::AssetId asset, const Resource& resource) const;
    [[nodiscard]] bool translated_takes_bone(sim::AssetId asset) const; // SAC-38
    // A skeleton-free piece that needs one after all, posed by `palette`. It keeps the skeleton until its model is replaced.
    void give_skeleton(RenderingServer& rendering, Instance& instance, const std::vector<animation::Matrix>& palette);
    // Not static: a skeleton-free member of a hull group keeps its bone in its group slot, which only the renderer owns.
    [[nodiscard]] bool apply_skin_pose(
        RenderingServer& rendering, Instance& instance, const PendingPose& pose,
        std::span<const std::uint8_t> changes = {}, SkinPoseWork* work = nullptr,
        SkinWriteCensus* census = nullptr, std::size_t path = 1);

    // Billboard instances set_camera re-aims: walking every instance each frame cost ~1.5 ms in an 8-player
    // battle. Candidates are noted when an instance gets its asset and dropped lazily once gone or not billboarded;
    // an upload that gives a resource billboard bones makes the next set_camera rebuild the set from all instances.
    void note_billboard_candidate(sim::EntityId entity, sim::AssetId asset);
    bool turn_to_light(sim::EntityId entity, Instance& instance, const Resource& resource);
    [[nodiscard]] GodotRenderer::LightAxisStats light_axis_stats() const;
    void refresh_billboards(RenderingServer& rendering, const sim::EntityId entity,
                            const Instance& instance, const Resource& resource);

    void bind_instance_skin(
        RenderingServer& rendering,
        Instance& instance,
        const Resource& resource,
        const PendingPose* pose,
        SkinWriteCensus* census = nullptr,
        bool without_skeleton = false);

    // #2856: the pooled texture for this content, created on first use; its
    // item (one pool reference) is appended to `items`.
    // `known` is the texture_item the caller already made for `source` (its pixels are not hashed again).
    [[nodiscard]] bool acquire_texture(RenderingServer& rendering, const assets::Texture& source, RID& target,
        std::vector<detail::GpuItem>& items, const detail::GpuItem* known = nullptr);
    [[nodiscard]] bool acquire_texture(RenderingServer& rendering, const detail::TextureRecipe& recipe, RID& target,
        std::vector<detail::GpuItem>& items);
    void release_texture(RenderingServer& rendering, const detail::GpuItem& item);
    // A shared texture the engine made that is not registered or counted yet; keep_shared does that.
    struct SharedMade final {
        std::string key;
        RID texture;
        detail::GpuItem item;
        detail::TextureOwnerKind owner;
        const assets::Source* source;
    };
    [[nodiscard]] core::Result<SharedMade> make_shared_texture(
        RenderingServer& rendering, const std::string& key, const assets::Texture& texture);
    [[nodiscard]] core::Result<SharedMade> make_shared_array(RenderingServer& rendering, const std::string& key,
        const std::shared_ptr<GodotRenderer::PreparedTextureArray>& prepared);
    void keep_shared(const SharedMade& made);
    void note_shared_census(detail::TextureOwnerKind owner_kind, const std::string& name,
        const detail::GpuItem& item, const assets::Source* source);
    // `drop` top mips are left out (GM-04); 0 uploads the whole stored chain.
    [[nodiscard]] static RID create_texture(RenderingServer& rendering, const assets::Texture& source,
        std::uint32_t drop = 0);
    // GM-04: rebuild pooled textures at the current budget drop, in place, at most `limit` of
    // them; true when none is left above it.
    bool apply_texture_drop(RenderingServer& rendering, std::size_t limit = ~std::size_t{});
    // GM-04: once a frame: finish a pending drop a few textures at a time, else measure the
    // device when due (process-wide cadence) and raise the drop when over budget.
    void enforce_texture_budget(RenderingServer& rendering);
    // The engine's frames drawn, which stamps texture releases for the budget (0 without an engine).
    [[nodiscard]] static std::uint64_t drawn_frame();
    detail::TextureDropProgress texture_drop_;

    [[nodiscard]] static bool shader_compiled(
        RenderingServer& rendering, const RID& shader, const StringName& declared);

    [[nodiscard]] static std::optional<std::string> with_compile_probe(std::string source);

    [[nodiscard]] static std::string compile_failure_message(
        const MaterialDescription& source, const bool shadow_receiving, const sim::AssetId asset_id);

    [[nodiscard]] static std::string material_label(const MaterialDescription& source, const bool shadow_receiving);

    [[nodiscard]] static std::optional<std::string_view> legacy_shader_source(
        const MaterialDescription& source);

    [[nodiscard]] MaterialUpload upload_material(
        RenderingServer& rendering,
        const MaterialDescription& source,
        Resource& target,
        MaterialRefusal& refusal);

    void configure_material(
        RenderingServer& rendering,
        const MaterialDescription& source,
        const RID& material,
        const RID& texture,
        const std::vector<std::pair<std::string, RID>>& binding_textures) const;

    using StreamPlaces = detail::StreamedPlaces<AABB>;
    // With authored_binormals every vertex also carries its binormal as
    // CUSTOM0 coefficients (legacy::binormal_coefficients). With clump_centres UV2 holds the first two bone weights as stored:
    // the middle of a grass clump (G-03). `places` receives the boxes of a streamed asset (#12672).
    [[nodiscard]] bool upload_mesh(RenderingServer& rendering, const ModelView& source, Resource& target,
        bool authored_binormals = false, bool resident = true,
        legacy::AuthoredNormal authored_normal = legacy::AuthoredNormal::unread, bool clump_centres = false,
        StreamPlaces::Shape* places = nullptr, const detail::MeshUploadChecks* checks = nullptr);
    // Tells our own grass shader where the mesh of its cards lies in the model, unless the land map already did (G-03).
    static void bind_clump_frame(RenderingServer& rendering, Resource& resource);
    [[nodiscard]] bool admit_resource(RenderingServer& rendering, sim::AssetId asset, Resource& resource);
    void evict_resource(RenderingServer& rendering, sim::AssetId asset, Resource& resource);
    void reconcile_residency(RenderingServer& rendering, std::span<const sim::RenderInstance> instances);
    // The textures of a resource now on the card: their snapshots are verified and released. Over the card's budget
    // resources come back during play, so there the slow ones keep theirs (TextureRecipe::keep_generated).
    void textures_uploaded(Resource& resource);
    // Over budget: every resource keeps, or gets back, those snapshots. True when all of them are here.
    [[nodiscard]] bool snapshots_kept();
    std::shared_ptr<detail::TextureRecipe> keep_texture(const assets::Texture& texture, const detail::GpuItem& item,
        const std::shared_ptr<const assets::Texture>& cached);

    [[nodiscard]] static bool shared_name(const std::string& value) {
        return value.starts_with("shared:");
    }
    [[nodiscard]] static std::string shared_key(const std::string& value) {
        return value.substr(std::string_view("shared:").size());
    }

    void free_resource(RenderingServer& rendering, const Resource& resource);

    // Adapter queries synchronize with the rendering thread. A renderer keeps the same device
    // and method throughout its lifetime, including on the diagnostic and capture paths.
    const BackendInfo backend_ = read_backend_info();
    Node3D& owner_;
    std::shared_ptr<GodotShaderCache> shader_cache_;
    RID scenario_;
    RID viewport_;
    RID camera_;
    Transform3D view_transform_;
    std::unordered_set<sim::EntityId> billboard_candidates_;
    bool billboard_candidates_stale_ = true;
    RID environment_;
    stored_output::Compositor stored_compositor_;
    // Declared before resources so it also outlives their digest futures.
    std::unique_ptr<detail::UploadIdentityPool> upload_identity_pool_;
    // The pool used for async texture verification; null leaves it synchronous.
    [[nodiscard]] detail::UploadIdentityPool* verify_pool() {
        if (!detail::TextureRecipe::async_verify_enabled()) return nullptr;
        return &identity_pool();
    }
    // The one pool of identity and verification jobs, made on first use in the mode GodotRenderer::set_external_upload_backpressure set.
    [[nodiscard]] detail::UploadIdentityPool& identity_pool() {
        if (!upload_identity_pool_) {
            upload_identity_pool_ = std::make_unique<detail::UploadIdentityPool>();
            upload_identity_pool_->set_external_backpressure(external_upload_backpressure_);
        }
        return *upload_identity_pool_;
    }
    bool external_upload_backpressure_{};
    std::map<sim::AssetId, Resource> resources_;
    // Repeated bindings of the same skinned assets. Release invalidates the
    // slot before removing its resource, including when its ID will be reused.
    detail::InstanceLookup<decltype(resources_), 4096> skin_resource_lookup_;
    std::map<std::string, RID> shared_textures_;
    std::vector<detail::GpuItem> shared_gpu_items_;
    // Texture census only (switch on): owner class and name of each shared registration.
    std::vector<std::tuple<detail::TextureOwnerKind, std::string, detail::GpuItem>> shared_census_;
    struct PooledTexture final {
        RID rid;
        std::uint64_t references{};
        // GM-04: the ledger item as resident now, the top mips left out, and the source's mip
        // edges and byte counts, so a later drop knows what each level costs.
        detail::GpuItem item;
        std::uint32_t dropped{};
        std::vector<std::array<std::uint32_t, 2>> mip_edges;
        std::vector<std::uint64_t> mip_bytes;
        bool rebuild_failed{};  // the engine refused a rebuild; not retried
        bool chained{};         // its wanted mip chain was made, or could not be
    };
    std::map<std::pair<std::uint64_t, std::uint64_t>, PooledTexture> texture_pool_;
    // Texture stream (--eawr-texture-stream): unit uploads leave their textures out; two workers make them once a
    // drawn instance, or the viewer's look-ahead, asks, and the frame thread installs them. A drawn instance in the
    // camera's view never waits longer than this submit: what is not ready is made or awaited here.
    using Stream = detail::TextureStream<PooledTexture, std::function<std::optional<PooledTexture>()>>;
    [[nodiscard]] static std::optional<PooledTexture> make_pooled(RenderingServer& rendering,
        const assets::Texture& source, const detail::GpuItem& item, std::uint32_t drop);
    void commit_pooled(RenderingServer& rendering, PooledTexture pooled);
    [[nodiscard]] static Stream::Job stream_job(RenderingServer& rendering, const detail::TextureRecipe& recipe,
        bool arrival = false);
    void stream_request(RenderingServer& rendering, const Resource& resource, bool urgent, bool arrival = false);
    void stream_install(RenderingServer& rendering, sim::AssetId asset);
    void stream_service(RenderingServer& rendering, std::uint64_t tick);
    // An asset starts to wait for its textures, and stops: served, released or evicted.
    void stream_wait(sim::AssetId asset, Resource& resource, StreamPlaces::Shape shape);
    void stream_leave(RenderingServer* rendering, sim::AssetId asset, Resource& resource);
    void stream_discard(RenderingServer* rendering, const Stream::Key& key);
    // Has a worker make the smaller levels of a pooled texture that wants them, and puts the finished ones in place.
    void chain_start(RenderingServer& rendering, const detail::TextureRecipe& recipe);
    void chain_start(RenderingServer& rendering, const Resource& resource);
    void chain_install(RenderingServer& rendering);
    detail::WantedChains chains_;
    detail::TextureWaiters stream_waiters_;
    detail::ArrivalTextureWindow arrival_textures_;
    StreamPlaces stream_places_; // where the pieces of the waiting assets are
    std::set<sim::AssetId> stream_pending_; // Resource::stream_pending says the same of one asset
    detail::PendingTextureGate stream_gate_;
    std::vector<const InstanceMap::value_type*> stream_drawn_; // this submit's pieces whose asset still waits
    std::unique_ptr<Stream> stream_;
    std::optional<space::ViewCull> stream_wide_; // twice the view: its textures go ahead in the queue
    bool stream_uploads_{};                      // the caller's uploads are units drawn through submit
    std::uint64_t stream_frames_{}, stream_requested_{}, stream_installed_{}, stream_misses_{}, stream_over16_{};
    double stream_miss_ms_{}, stream_worst_ms_{};
    std::uint64_t unshared_textures_{};
    std::optional<GodotRenderer::LightingState> lighting_;
    std::optional<std::array<float, 3>> ambient_;
    std::optional<GodotRenderer::WindState> wind_;
    bool scene_bloom_active_{};
    // The mirror picture of flat water.
    std::optional<GodotRenderer::MirrorPicture> mirror_;
    std::unordered_set<sim::EntityId> mirrored_entities_;
    RID mirror_viewport_, mirror_camera_, mirror_environment_, mirror_compositor_, mirror_light_, mirror_light_instance_;
    water_view::Rectangle mirror_area_{}; // around all pieces of the water
    bool mirror_drawn_{};
    RID sun_light_;
    RID sun_instance_;
    bool depth_clamp_noted_{};  // EAWR-RENDER-0009 is printed once
    mutable RID sky_cube_;
    // The one-texel textures a legacy sampler reads when its texture parameter is unset (legacy #9684), indexed by
    // legacy::UnboundSampler; made on first use.
    mutable std::array<RID, 3> unbound_textures_{};
    std::chrono::steady_clock::time_point sky_cube_retry_at_{};
    double sky_cube_capture_ms_{0.0};
    Ref<Image> sky_cube_image_;
    std::optional<std::array<std::array<float, 3>, 6>> sky_cube_means_;
    std::set<sim::AssetId> non_casting_;
    std::set<sim::AssetId> shadow_only_;
    std::size_t shadow_receiving_{};
    std::size_t shadow_variant_failures_{};
    detail::ResourceLeaseLedger leases_;
    InstanceMap instances_;
    detail::InstanceLookup<InstanceMap> instance_lookup_;
    detail::IdleInstanceMisses<4096> idle_misses_;
    detail::SubmissionPresence presence_;
    struct ProxyReservations {
        PayloadBudget fallback;
        PresentationBudget* budget{&fallback};
        std::unordered_map<sim::EntityId, std::size_t> charges;
        ~ProxyReservations() {
            for (const auto& [entity, bytes] : charges) {
                static_cast<void>(entity);
                budget->release(ResourceKind::gpu_proxy, bytes);
            }
        }
    } proxy_;
    std::unordered_map<sim::EntityId, PendingPose> skin_poses_;
    // Immutable palettes shared by the entities whose first pose has the same bytes; values only, nothing keyed by address.
    SkinPoseIntern<Transform3D> skin_intern_;
    std::vector<std::uint8_t> skin_changes_;
    SkinPoseWork skin_work_{};
    SkinWriteCensus skin_census_{};
    bool skin_profile_{};
    SkinPoseBatch<Transform3D> skin_batch_;
    bool skin_batch_active_{};
    // Each idle index has exactly one prepared palette object in a batch;
    // pointer identity therefore identifies its placement for this batch only.
    std::unordered_map<const SkinPosePalette<Transform3D>*, SharedIdleBatchEntry> shared_idle_batch_;
    std::unordered_map<std::uint64_t, SharedIdlePlan> shared_idle_plans_;
    std::vector<SharedIdlePlan> shared_idle_plans_vec_;
    std::vector<std::uint64_t> shared_idle_plan_keys_;
    [[nodiscard]] static bool detach_shared_idle(RenderingServer& rendering, Instance& instance);
    static void release_instance_skeleton(RenderingServer* rendering, Instance& instance);
    static void retire_replaced_skeleton(RenderingServer& rendering, Instance& instance);
    BillboardPoseScratch<Transform3D> billboard_pose_;
    detail::RigidRestCache rigid_rest_;
    // Per-entity light scale RGB (set_light_scale); absent means (1, 1, 1).
    std::unordered_map<sim::EntityId, std::array<float, 3>> light_scales_;
    std::unordered_map<sim::EntityId, std::array<float, 2>> tread_offsets_;
    // Allocated once per coloured piece, retained while capture progress changes.
    std::unordered_map<sim::EntityId, std::array<float, 3>> colorizations_;
    // #9390: capture hologram colour and fill (set_unit_hologram); absent means the authored values.
    struct Hologram {
        std::array<float, 3> rgb{};
        float fill{-1.0F};
        friend bool operator==(const Hologram&, const Hologram&) = default;
    };
    std::unordered_map<sim::EntityId, Hologram> holograms_;
    // Per-entity opacity (set_unit_opacity); absent means 1. Geometry transparency shares the
    // smooth blend across every material (space-fog-presentation.md FW-18, FW-19).
    std::unordered_map<sim::EntityId, float> opacities_;
    detail::FadingObjects fading_objects_; // set_object_opacity
    bool following_fades_{};
    // Merged props (set_sort_place): the middle in the world and the amount taken off the distance.
    std::unordered_map<sim::EntityId, std::pair<Vector3, float>> sort_places_;
    // Per-entity distance fade (set_distance_fade); absent means 1.
    std::unordered_map<sim::EntityId, float> distance_fades_;
    std::unordered_map<sim::EntityId, std::array<float, 3>> beacon_colours_;
    RID beacon_fill_shader_, beacon_fill_material_, beacon_outline_shader_, beacon_outline_material_;
    // OS-06: entity -> packed rgba (alpha in the low byte); one mark+draw material pair per distinct packed colour,
    // shared by every entity of that colour and freed with its last user.
    struct SilhouetteMaterial final { RID mark, draw; std::uint32_t users{}; };
    std::unordered_map<sim::EntityId, std::uint32_t> silhouettes_;
    std::unordered_set<sim::EntityId> silhouettes_held_; // set, but not drawn now (OS-08): the mark pass alone
    std::unordered_map<std::uint32_t, SilhouetteMaterial> silhouette_materials_;
    RID silhouette_mark_shader_, silhouette_draw_shader_, silhouette_held_material_;
    detail::MissingAssetWaits missing_waits_;
    std::vector<GodotRenderer::SubmissionEvidence> submission_evidence_;
    // #888: the submission state kept between frames. The order's resource
    // pointers stay valid while upload_generation_ is unchanged (every upload
    // and release of resources_ advances it).
    detail::SubmissionOrder<Resource> order_;
    detail::SubmitWork work_;
    bool measure_submit_{}, fine_submit_{};
    GodotRenderer::SubmitTimings submit_timings_{};
    std::uint64_t upload_generation_{};
    std::uint64_t submit_serial_{};
    std::uint64_t billboard_generation_{};
    std::uint64_t billboard_applied_generation_{};
    bool light_axis_stale_{};       // the light stands elsewhere: the next submit turns the light-axis pieces
    std::uint64_t light_turns_{};   // how often one was turned
    detail::DiagnosticBuffer diagnostics_;
    std::map<sim::AssetId, FogConsumer> fog_consumers_;
    std::map<GodotRenderer::ExternalFogHandle, ExternalFogConsumer> external_fog_consumers_;
    GodotRenderer::ExternalFogHandle next_external_fog_handle_{1};
    std::map<sim::AssetId, std::string> fog_unsupported_;
    std::optional<FogRuntime> fog_;
    // Keep the eager frame state at its original offsets. Fitting submits only read the flag.
    detail::ResourceResidency residency_;
    bool snapshots_requested_{};
    std::vector<std::shared_ptr<detail::TextureRecipe>> snapshots_returning_;
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::weak_ptr<detail::TextureRecipe>> texture_recipes_;
    detail::TextureLoader texture_loader_;
    detail::ModelLoader model_loader_;
    detail::ModelRecipe::Batch admission_model_;
    detail::ModelRecipeStats model_stats_;
    // The digest of each shared model object, so the surfaces of one model hash it once.
    detail::ModelDigestMemo model_digests_;
    [[nodiscard]] detail::UploadIdentity model_digest(const std::shared_ptr<const assets::Model>& model);
    // Recipes whose model digest a pool worker is computing: their geometry is released when it is ready (see
    // ModelRecipe::uploaded_deferred). Polled by every upload, so nothing waits for a hash.
    std::vector<std::shared_ptr<const Resource::Recipe>> pending_model_digests_;
    void settle_model_digests();
    // The post-upload release of a model's kept geometry: deferred to the pool when there is one, else taken now.
    void release_model_geometry(const Resource::Recipe& recipe, const std::shared_ptr<const Resource::Recipe>& kept);
    std::size_t model_reload_failures_{};
};

} // namespace eawr::presentation::godot_backend
