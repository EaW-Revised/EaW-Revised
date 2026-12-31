#include "map_mode_internal.hpp"
#include "render_profile_viewport.hpp"
#include "shader_activation_owner.hpp"
#include "space_removed_records.hpp"
#include "undrawn_live_log.hpp"
#include "eawr/scene/shader_routes.hpp"
#include "land_point_models.hpp"

#include "compose_texture_cache.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/presentation/lighting/clump_turn.hpp"
#include "eawr/presentation/live/live_units.hpp"
#include "family_textures.hpp"
#include "missing_texture.hpp"
#include "model_pick_mesh.hpp"
#include "galactic/galactic_texture_chain.hpp"
#include "legacy/registry.hpp"
#include "eawr/scene/merge_order.hpp"

#include <chrono>
#include <map>
#include <utility>

#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

namespace eawr::presentation::godot_backend {

namespace {

// Static placements are composed before the land population. Resolve only the new point slots here
// with the same live placement, shader admission and mesh detail as SpacePopulation::classify_arrival.
// A missing, marker-only or unsupported replacement must leave its map record intact.
bool drawable_point_slot(scene::BuildInput input, const BattleScene::PlacedUnit& ship,
                         std::size_t slot, float mesh_detail) {
    const auto* definition = input.catalog->find(ship.object_id, data::Category::game_object);
    const auto effective = input.catalog->resolve(ship.object_id, data::Category::game_object);
    if (!definition || !effective) return false;
    assets::Map map;
    map.source = input.map->source;
    map.kind = assets::MapKind::land;
    auto& source = map.placements.emplace_back();
    source.key = {map.source, static_cast<std::uint32_t>(slot)};
    source.type_crc = 0U;
    source.type_resolution = assets::TypeResolution::unique;
    source.type_candidates.push_back({.logical_name = definition->id, .source = definition->root.source,
        .model_name = {}, .land_model_name = {}, .space_model_name = {}});
    source.position = ship.position;
    source.orientation_degrees = assets::SourceVec3{0.0F, 0.0F, ship.yaw_degrees};
    source.orientation_status = assets::OrientationStatus::yaw_only;
    input.map = &map;
    input.live_objects = true;
    const auto placements = scene::build_placements(input);
    const scene::ObjectResolver resolve = [&](std::string_view id, data::Category category)
        -> std::optional<data::EffectiveObject> {
        auto object = input.catalog->resolve(id, category);
        if (!object) return std::nullopt;
        return std::move(object).value();
    };
    return placements.size() == 1
        && drawable_land_point(placements.front(), scene::live_unit_tags(effective.value(), resolve), mesh_detail);
}

// The scene builder emits transforms in the TED source basis. The renderer
// consumes snapshot matrices in its render basis, where the documented
// conversion is (x, y, z) -> (x, z, -y). That conversion is a signed
// permutation, so conjugating by it moves raw Q24 values without rounding.
[[nodiscard]] sim::math::Mat3x4 source_to_render(const sim::math::Mat3x4& source) {
    using Fixed = sim::math::Fixed;
    constexpr std::array<std::size_t, 3> axis{0, 2, 1};
    constexpr std::array<std::int64_t, 3> sign{1, 1, -1};
    sim::math::Mat3x4 result{};
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 3; ++column) {
            result.rows[row][column] = Fixed::from_raw(
                sign[row] * sign[column] * source.rows[axis[row]][axis[column]].raw());
        }
        result.rows[row][3] = Fixed::from_raw(sign[row] * source.rows[axis[row]][3].raw());
    }
    return result;
}

[[nodiscard]] float to_float(const sim::math::Fixed value) {
    return static_cast<float>(static_cast<double>(value.raw())
        / static_cast<double>(sim::math::Fixed::scale));
}

struct SurfaceUpload final {
    sim::AssetId renderer_asset{};
    std::optional<std::vector<animation::BonePose>> pose;
    // Source-basis bounds of the posed surface in model space.
    std::array<float, 3> minimum{};
    std::array<float, 3> maximum{};
    // The drawn submesh and its bone, for bounds under another pose.
    const assets::Submesh* submesh{};
    std::int32_t bone{-1};
    // #147: the farthest a vertex of this surface moves in the wind. A tree
    // surface moves BendScale x z_max^2 x |wind| / H^2, H being the placed
    // model's world box height (tree_sway holds all but the 1 / H^2); a grass
    // surface a fixed distance in the world.
    float tree_sway{};
    float grass_sway{};
    bool cards{}; // of grass, which turn to the picture: the bounds hold every turn (G-10)
    bool shadow_only{}; // the shadow mesh of the model
};

// Only its depth is ever drawn. The far side of the closed mesh casts, so that a trunk does not darken its own lit side.
inline constexpr std::string_view shadow_mesh_shader =
    "shader_type spatial;\nrender_mode unshaded, cull_front;\nvoid fragment() {\n    ALBEDO = vec3(0.0);\n}\n";

// The model with this one surface.
[[nodiscard]] assets::Model single_surface(const assets::Model& model, const scene::Surface& surface) {
    const assets::Mesh& source = model.meshes[surface.mesh_index];
    assets::Model single;
    single.source = model.source;
    single.bones = model.bones;
    assets::Mesh mesh = source;
    mesh.submeshes = {source.submeshes[surface.submesh_index]};
    single.meshes.push_back(std::move(mesh));
    return single;
}

// Without an idle clip each rigid mesh draws at its bone's bind-pose attachment. Empty for a surface that follows no bone.
[[nodiscard]] std::optional<std::vector<animation::BonePose>> bind_pose_of(const assets::Model& single) {
    if (single.bones.empty() || (single.meshes.front().bone < 0 && single.meshes.front().submeshes.front().skin_bones.empty())) return {};
    auto player = animation::Player::create(single);
    if (!player) return {};
    auto pose = player.value().sample({});
    if (!pose) return {};
    return std::move(pose.value().bones);
}

// #147: the model's bone matrices under its reference (bind) pose, source
// basis. Empty for a model without bones or one whose pose does not sample,
// so every mesh keeps its authored frame.
[[nodiscard]] std::vector<lighting::wind::Matrix> reference_bones(const assets::Model& model) {
    std::vector<lighting::wind::Matrix> bones;
    if (model.bones.empty()) return bones;
    auto player = animation::Player::create(model);
    if (!player) return bones;
    auto pose = player.value().sample({});
    if (!pose) return bones;
    for (const animation::BonePose& bone : pose.value().bones) bones.push_back(bone.model_asset);
    return bones;
}

// #147: the wind inputs of one Tree.fx or Grass.fx surface, bound on its
// material: the placed model's bend box in render-basis object space and the
// rows taking the render-basis model VERTEX to source-basis mesh space (a
// rigid mesh's vertices are stored in its bone's frame).
void bind_wind_frame(MaterialDescription& material, const lighting::wind::Box& box, const assets::Mesh& mesh,
    const assets::Submesh& submesh, const std::vector<lighting::wind::Matrix>& bones) {
    const assets::Vec3f& c = box.centre;
    const assets::Vec3f& h = box.half_extent;
    material.bindings.push_back({"eawr_bend_box_min", assets::Vec3f{c.x - h.x, c.z - h.z, -(c.y + h.y)}});
    material.bindings.push_back({"eawr_bend_box_max", assets::Vec3f{c.x + h.x, c.z + h.z, -(c.y - h.y)}});
    std::optional<lighting::wind::Matrix> mesh_from_model;
    if (mesh.bone >= 0 && static_cast<std::size_t>(mesh.bone) < bones.size() && submesh.skin_bones.empty()) {
        mesh_from_model = lighting::wind::invert_affine(bones[static_cast<std::size_t>(mesh.bone)]);
    }
    const lighting::wind::Matrix m = mesh_from_model.value_or(lighting::wind::Matrix{
        1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F});
    // Source (x, y, z) = render (x, -z, y), so the source-basis row
    // (a, b, c, t) reads the render VERTEX as (a, c, -b, t).
    const auto row = [&m](const std::size_t i) { return assets::Vec4f{m[i], m[8 + i], -m[4 + i], m[12 + i]}; };
    material.bindings.push_back({"eawr_mesh_x", row(0)});
    material.bindings.push_back({"eawr_mesh_y", row(1)});
    material.bindings.push_back({"eawr_mesh_z", row(2)});
}

// Model-space source-basis bounds of a submesh's vertices under a pose.
void posed_bounds(const assets::Submesh& submesh, const std::int32_t bone,
    const std::vector<animation::BonePose>* pose, const bool cards, std::array<float, 3>& minimum, std::array<float, 3>& maximum) {
    if (cards) {
        const bool posed = pose && bone >= 0 && static_cast<std::size_t>(bone) < pose->size();
        lighting::clump_turn::Box box;
        for (const assets::Vertex& vertex : submesh.vertices)
            lighting::clump_turn::hold_turn(box, posed ? (*pose)[static_cast<std::size_t>(bone)].model_asset : lighting::clump_turn::unmoved,
                vertex.position, {vertex.bone_weights[0], vertex.bone_weights[1]});
        minimum = box.low;
        maximum = box.high;
        return;
    }
    minimum = {1e30F, 1e30F, 1e30F};
    maximum = {-1e30F, -1e30F, -1e30F};
    for (const assets::Vertex& vertex : submesh.vertices) {
        std::array<float, 3> point{vertex.position.x, vertex.position.y, vertex.position.z};
        if (pose && bone >= 0 && static_cast<std::size_t>(bone) < pose->size()) {
            // Rigid vertices are stored in their bone's space; palette-skinned ones in bind model space.
            const animation::BonePose& posed = (*pose)[static_cast<std::size_t>(bone)];
            const animation::Matrix& m = submesh.skin_bones.empty() ? posed.model_asset : posed.skin_asset;
            point = {m[0] * point[0] + m[4] * point[1] + m[8] * point[2] + m[12],
                     m[1] * point[0] + m[5] * point[1] + m[9] * point[2] + m[13],
                     m[2] * point[0] + m[6] * point[1] + m[10] * point[2] + m[14]};
        }
        for (std::size_t axis = 0; axis < 3; ++axis) {
            minimum[axis] = std::min(minimum[axis], point[axis]);
            maximum[axis] = std::max(maximum[axis], point[axis]);
        }
    }
}

// The binding that colours a colorizing surface: the placement's team colour
// replaces any authored Colorization.
void bind_team_colour(MaterialDescription& material, const std::array<std::uint8_t, 3>& colour) {
    std::erase_if(material.bindings, [](const MaterialBinding& binding) { return binding.name == "Colorization"; });
    material.bindings.push_back({"Colorization", scene::colorization_binding(material.program, colour)});
}

// MT-02 and MT-04 (docs/behaviour/texture-mip-upload.md), land compose: the one loader for the textures of the placed units,
// buildings and props. The policy is the space compose's (space_base_processing_for and binding_processing_for, chosen by
// effect phase, family slot and format, never by file or mod name): grass and bushes get their missing levels like walls; the chain is completed here, on the loading thread, once per path and policy,
// while the map composes, so no chain is built during the battle. A complete chain or an unsupported format comes back as
// decoded. tests/presentation/renderer/test_land_texture_chain.py fails on a raw assets::load_texture in this file.
[[nodiscard]] core::Result<assets::Texture> load_placement_texture(
    const vfs::Vfs& filesystem, const std::string_view logical_path, const scene::TextureProcessing processing) {
    auto loaded = assets::load_texture(filesystem, logical_path);
    if (loaded) {
        core::load_profile::Scope scope(core::load_profile::Phase::texture_chain_placement);
        apply_galactic_chain(loaded.value(), processing);
    }
    return loaded;
}

// BML-05 and BML-06: how the see-through surfaces of the merged decorations are sorted, for (place in the list, surface).
using SortPlaces = std::map<std::pair<std::size_t, std::size_t>, scene::SortPlace>;

// The box around the corners of one surface where the merge puts them, in the space of the map. A card of grass keeps the shape it
// has in the file: only its middle is turned (BML-07).
[[nodiscard]] scene::MergedPart merged_part(const SurfaceUpload& upload, const scene::Placement& placement) {
    const bool posed = upload.pose && upload.bone >= 0 && static_cast<std::size_t>(upload.bone) < upload.pose->size();
    const auto& bone = posed ? (*upload.pose)[static_cast<std::size_t>(upload.bone)].model_asset : lighting::clump_turn::unmoved;
    lighting::clump_turn::Place place{};
    for (std::size_t row = 0; row < 3; ++row) for (std::size_t column = 0; column < 4; ++column)
        place[4 * column + row] = to_float(placement.transform->matrix.rows[row][column]);
    const auto carried = [](const lighting::clump_turn::Place& by, const std::array<float, 3>& at) {
        std::array<float, 3> point{};
        for (std::size_t axis = 0; axis < 3; ++axis) point[axis] = by[axis] * at[0] + by[4 + axis] * at[1] + by[8 + axis] * at[2] + by[12 + axis];
        return point;
    };
    lighting::clump_turn::Box box;
    for (const assets::Vertex& vertex : upload.submesh->vertices) {
        const std::array<float, 2> middle = upload.cards ? std::array{vertex.bone_weights[0], vertex.bone_weights[1]}
            : std::array{vertex.position.x, vertex.position.y};
        auto point = carried(place, carried(bone, {middle[0], middle[1], vertex.position.z}));
        point[0] += vertex.position.x - middle[0];
        point[1] += vertex.position.y - middle[1];
        box.hold(point);
    }
    return {box.low, box.high};
}

} // namespace

struct MapMode::State::PlacementComposition final {
    using Colour = std::optional<std::array<std::uint8_t, 3>>;
    std::map<sim::AssetId, assets::Vec3f> scenery_tints;
    std::map<sim::AssetId, std::vector<std::uint8_t>>* capture_variants{};
    std::set<sim::AssetId>* capture_checked{};
    std::map<sim::AssetId, const scene::Placement*>* first_use{};
    std::map<sim::AssetId, std::set<Colour>>* asset_colours{};
    std::map<std::string, assets::Texture>* textures{};
    std::map<std::tuple<sim::AssetId, std::size_t, Colour, bool>, SurfaceUpload>* uploads{};
    std::map<sim::AssetId, lighting::wind::Box>* bend_boxes{};
    std::set<sim::AssetId> non_casting;  // models without a shadow mesh
    std::map<sim::AssetId, std::shared_ptr<const presentation::ui::PickMesh>> blockers; // OS-08: those with collidable meshes
    Colour (*surface_colour)(const scene::Placement&, const scene::Surface&){};
    // BML-01: the models the original merges when a decoration uses them, and which kinds of placement use each model.
    std::set<sim::AssetId> mergeable;
    std::map<sim::AssetId, std::set<bool>> decoration_uses;

    // Of every decoration that is merged and sorted by distance. The uploads must exist.
    [[nodiscard]] SortPlaces merged_sort_places(const std::vector<scene::Placement>& placements, const GodotRenderer& renderer) const;
    [[nodiscard]] const SurfaceUpload* upload_of(const scene::Placement& placement, const std::size_t index) const {
        const Colour colour = surface_colour(placement, placement.surfaces[index]);
        const bool merged = placement.decoration && mergeable.contains(placement.asset_id);
        auto found = uploads->find(std::make_tuple(placement.asset_id, index, colour, merged));
        // Only a surface that lights a merged object differently has an upload of its own for it.
        if (found == uploads->end() && merged)
            found = uploads->find(std::make_tuple(placement.asset_id, index, colour, false));
        return found == uploads->end() ? nullptr : &found->second;
    }
};

SortPlaces MapMode::State::PlacementComposition::merged_sort_places(const std::vector<scene::Placement>& placements,
    const GodotRenderer& renderer) const {
    const auto start = std::chrono::steady_clock::now();
    std::map<std::pair<std::string_view, sim::AssetId>, std::vector<std::size_t>> types;
    for (std::size_t index = 0; index < placements.size(); ++index)
        if (const auto& placement = placements[index]; placement.drawable() && placement.decoration && mergeable.contains(placement.asset_id))
            types[{placement.object_id, placement.asset_id}].push_back(index);
    SortPlaces result;
    std::size_t objects = 0, count = 0, largest = 0;
    for (const auto& [type, members] : types) {
        std::vector<std::vector<std::uint32_t>> groups; // made for the first surface that needs them
        for (std::size_t surface = 0; surface < placements[members.front()].surfaces.size(); ++surface) {
            const SurfaceUpload* const first = upload_of(placements[members.front()], surface);
            if (first == nullptr || first->submesh == nullptr || first->submesh->vertices.empty() || !renderer.sorted_by_distance(first->renderer_asset)) continue;
            if (groups.empty()) {
                std::vector<std::array<float, 2>> ground;
                for (const std::size_t member : members) {
                    const auto& rows = placements[member].transform->matrix.rows;
                    ground.push_back({to_float(rows[0][3]), to_float(rows[1][3])});
                }
                groups = scene::merge_groups(ground);
                objects += members.size();
                count += groups.size();
                for (const auto& group : groups) largest = std::max(largest, group.size());
            }
            std::vector<scene::MergedPart> parts;
            for (const std::size_t member : members) parts.push_back(merged_part(*first, placements[member]));
            const auto places = scene::merged_sort_places(groups, parts, first->submesh->vertices.size(), first->submesh->indices.size() / 3U);
            for (std::size_t member = 0; member < members.size(); ++member) result.emplace(std::pair{members[member], surface}, places[member]);
        }
    }
    if (objects != 0) {
        const auto spent = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        godot::UtilityFunctions::print(godot::String::utf8(("EAWR merged see-through props: " + std::to_string(objects) + " in "
            + std::to_string(count) + " groups, the largest has " + std::to_string(largest) + ", " + std::to_string(spent) + " ms").c_str()));
    }
    return result;
}

void MapMode::State::collect_capture_variants(scene::VfsAssetCache& cache, PlacementComposition& work) {
    // XML CAPTURE_POINT behavior marks the stateful placements. Their ALO
    // meshes are all authored visible, while the matching idle clips vary
    // visibility at the faction emblem bones. Cache that data per model; the
    // placement's capture_state is the Phase 2 owner input.
    for (const scene::Placement& placement : scene->placements) {
        if (!placement.capture_point || placement.asset_id == 0
            || !(*work.capture_checked).insert(placement.asset_id).second) continue;
        const assets::Model* model = cache.model(placement.model_path);
        if (model == nullptr) continue;
        std::vector<assets::Animation> idle_clips;
        const std::string stem = placement.model_path.substr(0, placement.model_path.size() - 4);
        for (int index = 0; index <= 9; ++index) {
            const std::string path = stem + "_idle_0" + std::to_string(index) + ".ala";
            if (!filesystem->stat(path)) continue;
            if (auto clip = assets::load_animation(*filesystem, path)) idle_clips.push_back(std::move(clip.value()));
        }
        auto variants = scene::capture_variant_bones(*model, idle_clips);
        if (std::any_of(variants.begin(), variants.end(), [](const std::uint8_t value) { return value != 0U; })) {
            (*work.capture_variants).emplace(placement.asset_id, std::move(variants));
        }
    }
}

void MapMode::State::collect_placement_colours(PlacementComposition& work) {
    for (const scene::Placement& placement : scene->placements) {
        if (placement.asset_id != 0 && (!fog || placement.drawable())) {
            (*work.first_use).try_emplace(placement.asset_id, &placement);
            (*work.asset_colours)[placement.asset_id].insert(placement.team_colour);
            work.decoration_uses[placement.asset_id].insert(placement.decoration);
        }
        if (!placement.drawable()) continue;
        ++team_colour_by_status[placement.team_colour_status];
        if (placement.team_colour) team_colour_factions.try_emplace(placement.owner_faction, *placement.team_colour);
    }
}

void MapMode::State::upload_placement_surfaces(scene::VfsAssetCache& cache, PlacementComposition& work, sim::AssetId& next_asset, float wind_speed) {
    UndrawnLiveLog undrawn;
    for (const scene::SceneAsset& asset : scene->assets) {
        const auto use = (*work.first_use).find(asset.asset_id);
        if (use == (*work.first_use).end()) continue; // no composed placement uses it (#6144: e.g. only removed records)
        const assets::Model* model = cache.model(asset.logical_path);
        if (model == nullptr) continue;
        const bool mergeable = scene::merged_into_one_mesh(*model);
        if (mergeable) work.mergeable.insert(asset.asset_id);
        const std::vector<scene::Surface>& surfaces = use->second->surfaces;
        std::map<std::string, std::size_t> unknown_shaders;
        for (const scene::Surface& surface : surfaces)
            if (!surface.supported
                && scene::is_dropped_on_objects(scene::shader_route(surface.shader, surface.effect_missing, surface.translated)))
                ++unknown_shaders[surface.shader];
        for (const auto& [shader, count] : unknown_shaders)
            if (const auto line = undrawn.note_unknown_shader(shader, use->second->object_id, asset.logical_path, count))
                godot::UtilityFunctions::print(godot::String::utf8(line->c_str()));
        std::optional<std::vector<lighting::wind::Matrix>> wind_bones;
        const bool casts_shadow = scene::model_casts_shadow(*model);
        if (!casts_shadow) work.non_casting.insert(asset.asset_id);
        if (live_session && live_session->land_terrain()
            && std::any_of(model->meshes.begin(), model->meshes.end(), [](const assets::Mesh& mesh) { return mesh.collidable; })) {
            if (!wind_bones) wind_bones = reference_bones(*model);
            auto mesh = viewer::model_pick_mesh(*model, *wind_bones);
            presentation::ui::index_pick_mesh(mesh);
            work.blockers.emplace(asset.asset_id, std::make_shared<const presentation::ui::PickMesh>(std::move(mesh)));
        }
        const std::size_t uploaded_before = surfaces_uploaded;
        bool shadow_mesh_uploaded = false;
        std::vector<sim::AssetId> drawn_assets;
        for (std::size_t index = 0; index < surfaces.size(); ++index) {
            const scene::Surface& surface = surfaces[index];
            const scene::LegacySelector* selector = scene::material_selector(surface);
            if (scene::is_shadow_volume_shader(surface.shader)) { // as in the original, the shadow mesh casts, whatever is seen of the model
                const assets::Model single = single_surface(*model, surface);
                const MaterialDescription material{
                    .schema_version = MaterialDescription::current_schema_version,
                    .route = MaterialRoute::modern_spatial,
                    .pass = RenderPass::opaque,
                    .program = std::string(shadow_mesh_shader),
                    .technique = {},
                    .pass_name = {},
                    .bindings = {},
                    .own_program_only = true,
                };
                if (const auto uploaded = renderer->upload(next_asset, single, untextured_texel(), material); !uploaded) {
                    // What is seen of the model then casts.
                    ++surfaces_failed;
                    if (first_surface_failure.empty()) first_surface_failure = core::format_diagnostic(uploaded.error());
                    continue;
                }
                SurfaceUpload upload;
                upload.renderer_asset = next_asset++;
                upload.shadow_only = true;
                upload.pose = bind_pose_of(single);
                posed_bounds(single.meshes.front().submeshes.front(), single.meshes.front().bone, upload.pose ? &*upload.pose : nullptr, false,
                    upload.minimum, upload.maximum);
                renderer->set_shadow_only(upload.renderer_asset, true);
                ++renderer_assets;
                (*work.uploads).emplace(std::make_tuple(asset.asset_id, index, PlacementComposition::Colour{}, false), std::move(upload));
                shadow_mesh_uploaded = true;
                continue;
            }
            if (!surface.supported || selector == nullptr) {
                ++surfaces_unsupported;
                // Never uploaded or drawn, so it cannot show unattenuated
                // colour; listed, not a fog failure (shadow volumes on Naboo).
                if (fog) fog_uncomposed.push_back(asset.logical_path + " surface "
                    + std::to_string(index) + " shader " + surface.shader
                    + ": not drawn (scene surface or legacy selector unsupported)");
                continue;
            }
            const assets::Mesh& source_mesh = model->meshes[surface.mesh_index];
            const assets::Model single = single_surface(*model, surface);
            const assets::Submesh& submesh = single.meshes.front().submeshes.front();

            assets::Texture texture = untextured_texel();
            const scene::TextureProcessing base_processing = surface.effect_missing
                ? scene::TextureProcessing::none : space_base_processing_for(*selector);
            for (const scene::TextureBinding& binding : surface.textures) {
                if (!ieq(binding.parameter, "BaseTexture")) continue;
                if (binding.resolved.empty()) {
                    if (!surface.effect_missing && !binding.declared.empty()) texture = report_missing_texture(binding.declared);
                    continue;
                }
                // Held per path and policy: one file wanted by two effects is two entries.
                const std::string key = ComposeTextureCache::key(binding.resolved, base_processing);
                auto found = (*work.textures).find(key);
                if (found == (*work.textures).end()) {
                    auto decoded = load_placement_texture(*filesystem, binding.resolved, base_processing);
                    found = (*work.textures).emplace(key,
                        decoded ? std::move(decoded.value()) : report_missing_texture(binding.declared)).first;
                }
                texture = found->second;
            }
            MaterialDescription authored{
                .schema_version = MaterialDescription::current_schema_version,
                .route = MaterialRoute::legacy_effect,
                .pass = selector->transparent ? RenderPass::transparent : RenderPass::opaque,
                .program = std::string(selector->program),
                .technique = std::string(selector->technique),
                .pass_name = std::string(selector->pass),
                .bindings = {},
            };
            if (!surface.effect_missing) for (const assets::MaterialParameter& parameter : submesh.parameters) {
                authored.bindings.push_back({parameter.name, parameter.value});
            }
            if (legacy::reads_effect_time(authored)) {
                authored.bindings.push_back({"eawr_effect_time", 0.0F});
            }
            float tree_sway = 0.0F;
            float card_tip = 0.0F;
            bool cards = false;
            if (legacy::reads_wind(authored)) {
                if (!wind_bones) wind_bones = reference_bones(*model);
                const auto box = lighting::wind::model_bend_box(*model, *wind_bones);
                if (box) (*work.bend_boxes).emplace(asset.asset_id, *box);
                bind_wind_frame(authored, box.value_or(lighting::wind::Box{}), source_mesh, submesh, *wind_bones);
                if (selector->program == "Grass.fx") {
                    cards = true;
                    for (const assets::Vertex& vertex : submesh.vertices) card_tip = std::max(card_tip, std::abs(1.0F - vertex.texcoord[0].y));
                } else {
                    const float bend_scale = std::abs(legacy::bindings::scalar_or(authored, "BendScale", 1.0F));
                    float height = 0.0F;
                    for (const assets::Vertex& vertex : submesh.vertices) {
                        height = std::max(height, std::abs(vertex.position.z));
                    }
                    tree_sway = bend_scale * height * height * wind_speed;
                }
            }
            const std::optional<std::vector<animation::BonePose>> bind_pose = bind_pose_of(single);
            // The chain of each further texture the family samples, by its declared name, as in the space compose.
            std::vector<std::pair<std::string, scene::TextureProcessing>> binding_chains;
            if (!surface.effect_missing) {
                for (const SampledBinding& slot : sampled_bindings(*selector)) {
                    const MaterialBinding* binding = legacy::bindings::find(authored, slot.name);
                    if (const auto* declared = binding == nullptr ? nullptr : std::get_if<std::string>(&binding->value))
                        binding_chains.emplace_back(*declared, binding_processing_for(slot.normal));
                }
            }
            // The family's own samplers (NormalTexture, #199) through the
            // scene's resolved references.
            const std::vector<GodotRenderer::BindingTexture> family_textures = family_binding_textures(authored,
                [&](const std::string_view declared) -> std::optional<assets::Texture> {
                    for (const scene::TextureBinding& binding : surface.textures) {
                        if (binding.declared != declared || binding.resolved.empty()) continue;
                        const auto chain = std::find_if(binding_chains.begin(), binding_chains.end(),
                            [&](const auto& entry) { return entry.first == declared; });
                        const scene::TextureProcessing processing = chain == binding_chains.end()
                            ? scene::TextureProcessing::none : chain->second;
                        const std::string key = ComposeTextureCache::key(binding.resolved, processing);
                        auto found = (*work.textures).find(key);
                        if (found == (*work.textures).end()) {
                            auto decoded = load_placement_texture(*filesystem, binding.resolved, processing);
                            if (!decoded) return std::nullopt;
                            found = (*work.textures).emplace(key, std::move(decoded.value())).first;
                        }
                        return found->second;
                    }
                    return std::nullopt;
                });
            const std::set<PlacementComposition::Colour> uncoloured{PlacementComposition::Colour{}};
            const std::set<PlacementComposition::Colour>& colours = !surface.effect_missing && scene::colorizes(surface.shader)
                ? (*work.asset_colours)[asset.asset_id] : uncoloured;
            const bool splits = mergeable && legacy::stored_light_normals(authored);
            const std::set<bool> kinds = splits ? work.decoration_uses[asset.asset_id] : std::set<bool>{false};
            std::vector<std::pair<PlacementComposition::Colour, bool>> variants;
            for (const PlacementComposition::Colour& colour : colours)
                for (const bool merged : kinds) variants.emplace_back(colour, merged);
            for (const auto& [colour, merged] : variants) {
                MaterialDescription material = authored;
                material.merged_object = merged;
                if (colour) bind_team_colour(material, *colour);
                const auto uploaded = renderer->upload(next_asset, single, texture, material, family_textures);
                if (!uploaded) {
                    ++surfaces_failed;
                    if (fog) fog_unsupported.push_back(asset.logical_path + " surface "
                        + std::to_string(index) + ": upload failed: "
                        + core::format_diagnostic(uploaded.error()));
                    if (first_surface_failure.empty()) {
                        first_surface_failure = core::format_diagnostic(uploaded.error());
                    }
                    continue;
                }
                SurfaceUpload upload;
                upload.renderer_asset = next_asset++;
                drawn_assets.push_back(upload.renderer_asset);
                // Every static prop darkens, also one whose effect does not read the fog of war. A tree takes the value at its
                // own place as a whole (FOW-06).
                if ((fog || land_fog) && !surface.effect_missing) {
                    const auto tint = work.scenery_tints.find(asset.asset_id);
                    const auto declared = renderer->declare_fog_consumer(upload.renderer_asset,
                        tint == work.scenery_tints.end() ? std::nullopt : std::optional{tint->second});
                    if (!declared) fog_unsupported.push_back(asset.logical_path + " surface "
                        + std::to_string(index) + " asset " + std::to_string(upload.renderer_asset)
                        + ": " + core::format_diagnostic(declared.error()));
                }
                if (!casts_shadow) renderer->set_casts_shadows(upload.renderer_asset, false);
                ++surfaces_uploaded;
                if (colour) ++team_colour_variants;
                if (legacy::reads_wind(material)) {
                    ++(selector->program == "Grass.fx" ? wind_grass_surfaces : wind_tree_surfaces);
                }
                upload.tree_sway = tree_sway;
                // The effect may declare a BendScale that the mesh leaves out, and only the uploaded material knows it.
                if (cards) upload.grass_sway = lighting::clump_turn::wind_push(renderer->clump_bend(upload.renderer_asset), wind_speed, card_tip);
                upload.cards = cards;
                upload.pose = bind_pose;
                upload.submesh = &model->meshes[surface.mesh_index].submeshes[surface.submesh_index];
                upload.bone = single.meshes.front().bone;
                posed_bounds(submesh, upload.bone, upload.pose ? &*upload.pose : nullptr, cards,
                    upload.minimum, upload.maximum);
                ++renderer_assets;
                if (legacy::reads_effect_time(material) && !renderer->translated_asset(upload.renderer_asset)) effect_clock_assets.push_back(upload.renderer_asset);
                (*work.uploads).emplace(std::make_tuple(asset.asset_id, index, colour, merged), std::move(upload));
            }
        }
        if (shadow_mesh_uploaded) {
            for (const sim::AssetId drawn : drawn_assets) renderer->set_casts_shadows(drawn, false);
            models_casting_from_shadow_mesh.push_back(asset.logical_path);
        }
        // A model without a drawn surface (a marker) is no scenery and stays out of the report.
        if (!casts_shadow && surfaces_uploaded != uploaded_before) models_without_shadow_mesh.push_back(asset.logical_path);
    }
}

void MapMode::State::compose_placement_instances(scene::VfsAssetCache& cache, PlacementComposition& work, std::vector<sim::RenderInstance>& instances, sim::EntityId& next_entity) {
    // Idle clips, one player per (model, clip). A placement whose clip does
    // not bind keeps the bind pose and is counted by status.
    struct ClipBinding final {
        std::optional<std::size_t> clip;
        std::string status;
    };
    std::map<std::pair<std::string, std::string>, ClipBinding> clip_players;
    const std::uint32_t final_sample = options.particle_frames - 1U;
    const auto bind_clip = [&](const scene::Placement& placement) -> std::optional<std::size_t> {
        if (placement.idle_animation_status != "corpus_naming_observed" || placement.idle_animation.empty()) {
            ++unit_clip_status["clip_absent"];
            return std::nullopt;
        }
        const auto key = std::make_pair(placement.model_path, placement.idle_animation);
        auto found = clip_players.find(key);
        if (found == clip_players.end()) {
            ClipBinding binding{std::nullopt, "bound"};
            const assets::Model* model = cache.model(placement.model_path);
            auto decoded = assets::load_animation(*filesystem, placement.idle_animation);
            if (model == nullptr || !decoded) {
                binding.status = "clip_decode_failed";
            } else if (auto player = animation::Player::create(*model, &decoded.value()); !player) {
                binding.status = "clip_binding_failed";
            } else if (!particles::map_owner_sample(player.value(), final_sample)) {
                // The owner clock needs an integral frame rate (exact n/30 s).
                binding.status = "clip_rate_unsupported";
            } else {
                binding.clip = unit_clips.size();
                unit_clips.push_back(std::make_shared<const animation::Player>(std::move(player.value())));
            }
            found = clip_players.emplace(key, std::move(binding)).first;
        }
        ++unit_clip_status[found->second.status];
        return found->second.clip;
    };
    // Retail starts every created land object's Idle_Anim_00 the same way as
    // a space object's (#157): at Idle_Anim_00_Rate_Mod from a random frame,
    // looping when Loop_Idle_Anim_00 is set, restarted by an IDLE behaviour
    // named in Behavior or LandBehavior. Land has no DUMMY_STARSHIP exception.
    const auto idle_placement = [&](const scene::Placement& placement, const std::size_t clip) {
        IdlePlacement idle{.clip = clip};
        if (auto object = catalog->resolve(placement.object_id, data::Category::game_object)) {
            const DeclaredIdle declared = declared_idle(scene::idle_tags(object.value(), assets::MapKind::land));
            idle.playback = declared.playback;
            if (declared.rejected_rate) idle_rate_rejected[placement.object_id] = *declared.rejected_rate;
        }
        idle.start_frame = placement_start_frame(placement, unit_clips[clip]->playable_frames());
        IdleObject& entry = idle_objects[placement.object_id];
        entry.clip = placement.idle_animation;
        entry.playback = idle.playback;
        ++entry.placements;
        return idle;
    };
    // Captures show each placement's pose at the held sample plus the idle
    // offset, so the attributable bounds are taken there; the live view has
    // no capture to attribute.
    const std::uint64_t capture_tick = static_cast<std::uint64_t>(final_sample) + idle_offset.value_or(0U);

    terrain_snapshot = std::make_shared<const sim::RenderSnapshot>(0, instances);
    const SortPlaces sort_places = work.merged_sort_places(scene->placements, *renderer);
    std::vector<presentation::ui::OcclusionGate::Blocker> silhouette_scenery;
    for (const scene::Placement& placement : scene->placements) {
        if (!placement.drawable()) continue;
        const int selected_lod = scene::placement_mesh_lod(placement, mesh_detail);
        const sim::math::Mat3x4 matrix = source_to_render(placement.transform->matrix);
        Bounds bounds{.minimum = {1e30F, 1e30F, 1e30F}, .maximum = {-1e30F, -1e30F, -1e30F}, .shadow_pieces = {}};
        bool drawn = false;
        bool animated = false;
        bool any_skinned = false;
        float sway = 0.0F;
        for (std::size_t index = 0; index < placement.surfaces.size(); ++index) {
            if (!scene::mesh_lod_selected(scene::mesh_levels(placement.surfaces[index].mesh_name), selected_lod)) continue;
            const SurfaceUpload* upload = work.upload_of(placement, index);
            if (upload != nullptr && upload->pose) any_skinned = true;
        }
        const std::optional<std::size_t> clip = any_skinned ? bind_clip(placement) : std::nullopt;
        std::optional<std::size_t> idle;
        std::optional<animation::Pose> capture_pose;
        if (clip) {
            idle = idle_placements.size();
            idle_placements.push_back(idle_placement(placement, *clip));
            const IdlePlacement& bound = idle_placements.back();
            if (auto pose = animation::sample_idle(*unit_clips[*clip], bound.playback, bound.start_frame,
                    capture_tick, particles::map_owner_ticks_per_second)) {
                capture_pose = std::move(pose.value());
            } else {
                ++idle_sample_failures;
            }
        }
        const auto variants = (*work.capture_variants).find(placement.asset_id);
        const assets::Model* capture_model = placement.capture_point
            && placement.capture_state == scene::Placement::CaptureState::uncaptured
            && variants != (*work.capture_variants).end() ? cache.model(placement.model_path) : nullptr;
        const auto selected_upload = [&](const std::size_t index) -> const SurfaceUpload* {
            if (!scene::mesh_lod_selected(scene::mesh_levels(placement.surfaces[index].mesh_name), selected_lod)) return nullptr;
            if (capture_model != nullptr) {
                const auto& surface = placement.surfaces[index];
                const auto& mesh = capture_model->meshes[surface.mesh_index];
                if (!scene::uncaptured_mesh_visible(*capture_model, mesh, variants->second)) return nullptr;
            }
            return work.upload_of(placement, index);
        };
        bool any_seen = false; // a model that cannot be drawn leaves no shadow either
        std::array<float, 3> whole_low{1e30F, 1e30F, 1e30F}, whole_high{-1e30F, -1e30F, -1e30F}; // the model with its shadow mesh
        for (std::size_t index = 0; index < placement.surfaces.size(); ++index) {
            const SurfaceUpload* upload = selected_upload(index);
            if (upload == nullptr) continue;
            any_seen = any_seen || !upload->shadow_only;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                whole_low[axis] = std::min(whole_low[axis], upload->minimum[axis]);
                whole_high[axis] = std::max(whole_high[axis], upload->maximum[axis]);
            }
        }
        for (std::size_t index = 0; index < placement.surfaces.size(); ++index) {
            const SurfaceUpload* upload = selected_upload(index);
            if (upload == nullptr || (upload->shadow_only && !any_seen)) continue;
            const sim::EntityId entity = next_entity++;
            instances.push_back({entity, upload->renderer_asset, matrix});
            renderer->set_object_type(entity, placement.object_id);
            if (upload->shadow_only) { // in no count and no bounds of what is drawn
                bounds.shadow_pieces.push_back(entity);
                if (whole_low[0] <= whole_high[0]) { // from the axes of the file to those of the renderer
                    const auto middle = [&](const std::size_t axis) { return (whole_low[axis] + whole_high[axis]) * 0.5F; };
                    const float radius = std::hypot(whole_high[0] - whole_low[0], whole_high[1] - whole_low[1], whole_high[2] - whole_low[2]) * 0.5F;
                    renderer->set_object_sphere(entity, {middle(0), middle(2), -middle(1), radius});
                }
                if (upload->pose) {
                    if (const auto posed = renderer->set_skin_pose(entity, upload->renderer_asset, *upload->pose); !posed && first_surface_failure.empty())
                        first_surface_failure = core::format_diagnostic(posed.error());
                    if (idle) animated_instances.push_back({entity, upload->renderer_asset, *idle});
                }
                continue;
            }
            if (const auto sorted = sort_places.find({static_cast<std::size_t>(&placement - scene->placements.data()), index}); sorted != sort_places.end()) {
                const auto& middle = sorted->second.middle;
                renderer->set_sort_place(entity, {middle[0], middle[2], -middle[1]}, sorted->second.number);
            }
            // S-33: a translated colorizing surface takes the placement's team colour per entity, as the stored 0..1 value,
            // whatever its effect is called; the placement without a colour keeps the authored or declared value.
            if (placement.team_colour && !placement.surfaces[index].effect_missing
                && renderer->translated_colorizes(upload->renderer_asset)) {
                const auto& rgb = *placement.team_colour;
                renderer->set_unit_colorization(entity, {static_cast<float>(rgb[0]) / 255.0F,
                    static_cast<float>(rgb[1]) / 255.0F, static_cast<float>(rgb[2]) / 255.0F});
            }
            ++unit_instances;
            drawn = true;
            sway = std::max(sway, upload->grass_sway);
            if (const auto box = (*work.bend_boxes).find(placement.asset_id);
                upload->tree_sway > 0.0F && box != (*work.bend_boxes).end()) {
                // W-04: the world box height through the placement's absolute matrix.
                const assets::Vec3f& half = box->second.half_extent;
                const sim::math::Mat3x4& m = placement.transform->matrix;
                const float height = 2.0F * (std::abs(to_float(m.rows[2][0]) * half.x)
                    + std::abs(to_float(m.rows[2][1]) * half.y) + std::abs(to_float(m.rows[2][2]) * half.z));
                if (height > 0.0F) sway = std::max(sway, upload->tree_sway / (height * height));
            }
            std::array<float, 3> low = upload->minimum;
            std::array<float, 3> high = upload->maximum;
            if (upload->pose) {
                ++skinned_instances;
                const auto posed = renderer->set_skin_pose(
                    entity, upload->renderer_asset, *upload->pose);
                if (!posed && first_surface_failure.empty()) {
                    first_surface_failure = core::format_diagnostic(posed.error());
                }
                if (idle) {
                    animated_instances.push_back({entity, upload->renderer_asset, *idle});
                    animated = true;
                    if (capture_pose) {
                        posed_bounds(*upload->submesh, upload->bone, &capture_pose->bones, upload->cards, low, high);
                    }
                }
            }
            if (low[0] > high[0]) continue;
            // Source-basis model box -> source-basis world box -> render
            // basis, the same conversion the snapshot matrix got.
            lighting::clump_turn::Place place{};
            for (std::size_t row = 0; row < 3; ++row) for (std::size_t column = 0; column < 4; ++column)
                place[4 * column + row] = to_float(placement.transform->matrix.rows[row][column]);
            const auto world = lighting::clump_turn::carried({low, high}, place);
            const std::array<float, 3> render_low{world.low[0], world.low[2], -world.high[1]};
            const std::array<float, 3> render_high{world.high[0], world.high[2], -world.low[1]};
            for (std::size_t axis = 0; axis < 3; ++axis) {
                bounds.minimum[axis] = std::min(bounds.minimum[axis], render_low[axis]);
                bounds.maximum[axis] = std::max(bounds.maximum[axis], render_high[axis]);
            }
        }
        if (animated) ++units_animated;
        if (sway > 0.0F && bounds.minimum[0] <= bounds.maximum[0]) {
            // The wind is horizontal (source z 0), so only render x and z widen.
            for (const std::size_t axis : {std::size_t{0}, std::size_t{2}}) {
                bounds.minimum[axis] -= sway;
                bounds.maximum[axis] += sway;
            }
            ++wind_widened_placements;
        }
        bounds.casts_shadow = !work.non_casting.contains(placement.asset_id);
        if (drawn && bounds.minimum[0] <= bounds.maximum[0]) unit_bounds.push_back(bounds);
        if (const auto blocker = work.blockers.find(placement.asset_id); drawn && blocker != work.blockers.end()) {
            silhouette_scenery.push_back({blocker->second, {}});
            for (std::size_t row = 0; row < 3; ++row) for (std::size_t column = 0; column < 4; ++column)
                silhouette_scenery.back().model_to_world[row * 4 + column] = to_float(placement.transform->matrix.rows[row][column]);
        }
    }
    if (live_session) live_session->set_silhouette_scenery(std::move(silhouette_scenery));
}

bool MapMode::State::compose_placements(const assets::Map& map,
    std::vector<sim::RenderInstance>& instances, sim::AssetId& next_asset,
    sim::EntityId& next_entity, const std::optional<assets::Vec3f> land_fog_rgb) {
    if (!catalog) {
        failure = "populate requires the XML catalog, which did not load";
        return false;
    }
    scene::VfsAssetCache cache(*filesystem);
    if (renderer) admit_scene_shaders(cache, *renderer);
    scene::BuildInput input;
    input.map = &map;
    input.map_sha256 = map_hash;
    input.catalog = &*catalog;
    input.access = cache.access();
    input.player_colours = live_session && live_session->player_colours(); // WGT-120
    scene = scene::build(input);
    // #6144: the live land start (prepared before this composition) names the records it removed; they are not composed.
    removed_land_placements = strip_removed_placements(*scene, live_session ? live_session->start_data() : nullptr);
    // #6992: the markers the land start replaced with owned pads and pre-built structures are drawn by the session.
    if (live_options.land && live_session) {
        auto records = live_session->land_session_records();
        for (const auto& [slot, record] : live_session->land_point_records())
            if (drawable_point_slot(input, live_session->placed_ships().at(slot), slot, mesh_detail))
                records.push_back(record);
        session_owned_land_placements = strip_session_owned_placements(*scene, records);
    }
    build_attached_plan(cache);
    std::map<sim::AssetId, std::vector<std::uint8_t>> capture_variants;
    std::set<sim::AssetId> capture_checked;
    PlacementComposition work;
    if (land_fog_rgb && live_session && live_session->start_data() && live_session->tables()) {
        // WLEN-40/41, LC-89. Classify the surviving map art by effective
        // behaviour once per type. Neither a model name nor an XML element
        // identifies scenery, and a rock can also be a movement obstacle.
        std::set<std::uint32_t> scenery;
        std::map<std::string, bool> eligible;
        for (const auto& unit : live_session->start_data()->units) {
            if (!unit.map_record || unit.role != eawr::battle::UnitRole::map_object || unit.victory_relevant
                || (unit.hull && unit.hull->raw() > 0)) continue;
            const auto [it, inserted] = eligible.try_emplace(unit.type, false);
            // A pad or scripted unit can still own map art. Leave every
            // session unit type on its existing path, even without health.
            if (inserted && !live_session->tables()->find(unit.type)) {
                if (auto object = catalog->resolve(unit.type, data::Category::game_object)) {
                    it->second = !live::map_prop_fog_bound(object.value().single_text("Behavior"),
                                                           object.value().single_text("LandBehavior"));
                }
            }
            if (it->second) scenery.insert(unit.record);
        }
        // One mesh material can serve several placements. A single strict
        // user keeps the exact mask for every use, in either record order.
        std::set<sim::AssetId> strict;
        for (const auto& placement : scene->placements) {
            if (!placement.drawable()) continue;
            if (placement.capture_point || !scenery.contains(placement.record_ordinal))
                strict.insert(placement.asset_id);
            else work.scenery_tints.emplace(placement.asset_id, *land_fog_rgb);
        }
        for (const auto asset : strict) work.scenery_tints.erase(asset);
    }
    work.capture_variants = &capture_variants;
    work.capture_checked = &capture_checked;
    collect_capture_variants(cache, work);
    if (fog) {
        for (const auto& placement : scene->placements) {
            if (placement.drawable()) continue;
            for (const auto& issue : placement.issues) {
                fog_uncomposed.push_back("placement " + std::to_string(placement.scene_ordinal)
                    + " " + placement.object_id + ": " + std::string(scene::to_string(issue.cause))
                    + " " + issue.detail);
            }
        }
    }

    // One renderer asset per (scene asset, supported surface, team colour),
    // in scene asset order, then surface order, then colour order, so
    // renderer ids are as stable as scene ids. Only a colorizing surface has
    // more than one colour: no colour (its authored Colorization) and each
    // distinct team colour of the placements that use the asset.
    using Colour = std::optional<std::array<std::uint8_t, 3>>;
    std::map<sim::AssetId, const scene::Placement*> first_use;
    std::map<sim::AssetId, std::set<Colour>> asset_colours;
    work.first_use = &first_use;
    work.asset_colours = &asset_colours;
    collect_placement_colours(work);
    const auto surface_colour = [](const scene::Placement& placement, const scene::Surface& surface) {
        return !surface.effect_missing && scene::colorizes(surface.shader) ? placement.team_colour : Colour{};
    };
    std::map<std::string, assets::Texture> textures;
    std::map<std::tuple<sim::AssetId, std::size_t, Colour, bool>, SurfaceUpload> uploads;
    // #147: each wind model's source-basis bend box, the tree sway's H.
    std::map<sim::AssetId, lighting::wind::Box> bend_boxes;
    const float wind_speed = wind ? std::abs(wind->speed) : 0.0F;
    work.textures = &textures;
    work.uploads = &uploads;
    work.bend_boxes = &bend_boxes;
    work.surface_colour = +surface_colour;
    upload_placement_surfaces(cache, work, next_asset, wind_speed);

    compose_placement_instances(cache, work, instances, next_entity);
    return true;
}

} // namespace eawr::presentation::godot_backend
