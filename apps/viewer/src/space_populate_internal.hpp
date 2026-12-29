#pragma once

#include "space_populate.hpp"
#include "render_profile.hpp"
#include "land_point_models.hpp"
#include "shader_activation_owner.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/scene/scene.hpp"

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <string_view>
#include <utility>

// Private asset lookup helpers shared by the space population files.
namespace eawr::presentation::godot_backend {

// The documented conversion (x, y, z) -> (x, z, -y) is a signed permutation,
// so conjugating the source matrix by it moves raw Q24 values exactly (the
// same conversion the land populate path applies).
[[nodiscard]] inline sim::math::Mat3x4 source_to_render(const sim::math::Mat3x4& source) {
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


struct SpacePopulation::SurfaceUpload final {
    sim::AssetId renderer_asset{};
    std::shared_ptr<const std::vector<animation::BonePose>> pose;
    // Source-basis bounds of the posed surface in model space.
    std::array<float, 3> minimum{1e30F, 1e30F, 1e30F};
    std::array<float, 3> maximum{-1e30F, -1e30F, -1e30F};
};

struct SpacePopulation::ComposeContext final {
    GodotRenderer& renderer;
    const assets::Map& map;
    const vfs::Vfs& filesystem;
    const FixedCamera& camera;
    std::span<const std::uint32_t> environment_records;
    scene::VfsAssetCache& cache;
    const scene::BuildInput& input;
    const scene::ObjectResolver& resolve;
};

// Initial-load storage owns everything the reference-bearing context borrows.
// Arrival composition retains its existing synchronous stack context.
struct SpacePopulation::ComposeOwner final {
    FixedCamera camera;
    std::vector<std::uint32_t> records;
    scene::VfsAssetCache cache;
    scene::BuildInput input;
    std::vector<assets::Placement> replacement_props; // WGT-57/101; input.extra_placements points here
    scene::ObjectResolver resolve;
    ComposeContext context;

    ComposeOwner(GodotRenderer& renderer, const assets::Map& map, const vfs::Vfs& filesystem,
                 const FixedCamera& view, std::span<const std::uint32_t> environment_records,
                 const data::Catalog& catalog, const std::string& map_hash)
        : camera(view), records(environment_records.begin(), environment_records.end()), cache(filesystem),
          resolve([types = &catalog](const std::string_view id, const data::Category category)
              -> std::optional<data::EffectiveObject> {
              auto resolved = types->resolve(id, category);
              if (!resolved) return std::nullopt;
              return std::move(resolved.value());
          }), context{renderer, map, filesystem, camera, records, cache, input, resolve} {
        input.map = &map;
        input.map_sha256 = map_hash;
        input.catalog = &catalog;
        admit_scene_shaders(cache, renderer);
        input.access = cache.access();
    }
};

// Shared by the initial debug ship and every prepared or appended live slot.
[[nodiscard]] inline scene::SpacePlacementDecision classify_composed_unit(const scene::Placement& placement,
    const data::EffectiveObject& object, const scene::ObjectResolver& resolve, const bool ability_proxy_owner = false,
    const float mesh_detail = 1.0F, const assets::MapKind kind = assets::MapKind::space) {
    auto tags = scene::live_unit_tags(object, resolve);
    if (kind == assets::MapKind::land) tags = land_model_tags(placement, std::move(tags));
    return scene::classify_live_unit(placement, std::move(tags), ability_proxy_owner, mesh_detail);
}

// Only the labelled debug view fits its ship. Tactical reach stays fixed as the camera moves.
[[nodiscard]] constexpr float space_shadow_reach(RenderProfile profile, float debug_farthest, float far_plane) {
    const float reach = debug_farthest > 0.0F ? std::max(debug_farthest * 1.1F, 1.0F)
                                              : shadow_settings(profile, true).max_distance;
    return std::min(reach, far_plane);
}

[[nodiscard]] inline GodotRenderer::LightingState space_shadow_settings(RenderProfile profile, float max_distance) {
    GodotRenderer::LightingState state;
    state.shadow_max_distance = max_distance;
    const auto quality = shadow_settings(profile, true);
    state.shadow_atlas_size = quality.atlas_size;
    state.shadow_filter = quality.high_filter ? GodotRenderer::ShadowFilter::soft_high
                                            : GodotRenderer::ShadowFilter::soft_medium;
    // Four blended cascades keep the profile's near split depths while the
    // last cascade covers space's longer reach (#231). Godot scales the PCF
    // kernel and depth bias by blur: its RenderingServer default of zero
    // disables both (#667). Use the land path's small effective depth bias
    // so lit hulls clear self-shadow acne without detaching contact shadows.
    state.shadow_layout = GodotRenderer::ShadowLayout::parallel_4_splits;
    state.shadow_split_offsets = quality.split_offsets;
    state.shadow_blend_splits = true;
    state.shadow_blur = 1.0F;
    state.shadow_bias = 0.05F;
    state.shadow_normal_bias = 5.0F;
    return state;
}

namespace space_populate_detail {
[[nodiscard]] GodotRenderer::LightingState lighting_state(const SpacePopulation::Options& options, float max_distance);
} // namespace space_populate_detail

constexpr std::array<std::string_view, 2> texture_suffixes{".tga", ".dds"};
constexpr std::array<std::string_view, 1> model_suffixes{".alo"};

[[nodiscard]] bool ieq(std::string_view left, std::string_view right);
[[nodiscard]] std::string probe(scene::VfsAssetCache& cache, std::string_view root, std::string_view name,
                                std::span<const std::string_view> suffixes);

} // namespace eawr::presentation::godot_backend
