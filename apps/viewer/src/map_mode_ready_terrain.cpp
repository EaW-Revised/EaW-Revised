#include "frame_timer.hpp"
#include "startup_trace.hpp"
#include "battle_content.hpp"
#include "map_mode.hpp"
#include "map_mode_internal.hpp"
#include "eawr/presentation/camera/overview.hpp"
#include "render_profile_viewport.hpp"
#include "viewer_path.hpp"

#include <godot_cpp/classes/project_settings.hpp>

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>

#include "map_mode_ready_internal.hpp"

namespace eawr::presentation::godot_backend {

namespace {

// Clean-room Godot spatial adapters authored for this slice. They are the
// modern_spatial route, not a translation of the TERRAIN/SKYDOME effects: the
// legacy route's selector allowlist has no terrain or sky entry and fails
// closed, which is recorded per surface rather than worked around.
// The terrain surface blends every material layer per fragment
// (land_look::terrain_shader, P1-06 #27). Unshaded unless a lighting policy is
// requested; the lit variant is 2 * E(n) * blended diffuse, where E(n) = n4' M
// n4 is the scene irradiance bound as eawr_sph_r/g/b and the doubling is the
// MODULATE2X of the descriptor's live fixed TerrainRenderBump t3_p0 cascade.
// Receiving the directional shadow needs the lit pipeline, so ambient is
// disabled and light() contributes exactly mix(shadow_floor, 1, ATTENUATION)
// per channel.
const std::string terrain_surface_shader = land_look::terrain_shader(false);
const std::string terrain_lit_shader = land_look::terrain_shader(true);
const std::string terrain_relief_shader = land_look::terrain_shader(true, true);


[[nodiscard]] sim::math::Mat3x4 identity_transform() {
    using Fixed = sim::math::Fixed;
    const Fixed zero = Fixed::from_raw(0);
    const Fixed one = Fixed::from_raw(Fixed::scale);
    sim::math::Mat3x4 result{};
    result.rows[0] = {one, zero, zero, zero};
    result.rows[1] = {zero, one, zero, zero};
    result.rows[2] = {zero, zero, one, zero};
    return result;
}
} // namespace

std::string MapMode::State::terrain_material_program() const {
    auto program = land_look::ground_with_fogs(*renderer, policy == lighting::Policy::off ? terrain_surface_shader
            : draws_ground_relief() ? terrain_relief_shader : terrain_lit_shader,
        fog || land_fog, land_fog.has_value());
    return water_drawn == land_look::WaterLook::mirror ? land_look::ground_in_mirror(std::move(program)) : program;
}

void MapMode::State::record_terrain_slots(const terrain::Mesh& mesh) {
    State& state = *this;
    // Every declared slot is resolved and decoded for the report; the slots the
    // samples use become the blend's layer array (land_look.hpp).
    for (const terrain::MaterialSlot& slot : mesh.slots) {
        SlotRecord record;
        record.slot = slot.slot;
        record.cells = slot.cells;
        record.effect_program = effect_name(slot.effect);
        record.effect_technique = std::string(terrain::effect_technique(slot.effect));
        record.effect_pass = std::string(terrain::effect_pass(slot.effect));
        if (terrain::declared(slot.primary_texture)) record.declared_primary = *slot.primary_texture;
        if (terrain::declared(slot.secondary_texture)) {
            record.declared_secondary = *slot.secondary_texture;
        }
        if (terrain::declared(slot.primary_texture)) {
            if (const auto resolved = probe_reference(*state.filesystem, "data/art/textures/",
                    *slot.primary_texture, texture_suffixes)) {
                record.resolved_primary = *resolved;
                // Only the report asks for it, and the blend reads every file it draws itself.
                record.texture_resolved = !state.options.report_path.empty()
                    && assets::load_texture(*state.filesystem, *resolved).has_value();
            }
        }
        if (terrain::declared(slot.secondary_texture)) {
            if (const auto resolved = probe_reference(*state.filesystem, "data/art/textures/",
                    *slot.secondary_texture, texture_suffixes)) {
                record.resolved_secondary = *resolved;
            }
        }
        state.slots.push_back(std::move(record));
    }
}

bool MapMode::State::upload_terrain_surfaces(const terrain::Mesh& mesh, const MaterialDescription& terrain_material,
    const assets::Texture& unused_texture, std::vector<sim::RenderInstance>& instances,
    sim::AssetId& next_asset, sim::EntityId& next_entity) {
    State& state = *this;
    for (const terrain::Chunk& chunk : mesh.chunks) {
        for (const terrain::Surface& surface : chunk.surfaces) {
            if (!upload_terrain_surface(mesh, chunk, surface, terrain_material, unused_texture,
                                        instances, next_asset, next_entity)) return false;
        }
    }
    if (instances.empty()) return state.fail_ready("terrain produced no uploaded surface");

    return true;
}

bool MapMode::State::upload_terrain_surface(const terrain::Mesh& mesh, const terrain::Chunk& chunk,
    const terrain::Surface& surface, const MaterialDescription& terrain_material, const assets::Texture& unused_texture,
    std::vector<sim::RenderInstance>& instances, sim::AssetId& next_asset, sim::EntityId& next_entity) {
    const assets::Model model = terrain::surface_model(mesh, chunk, surface);
    const auto uploaded = renderer->upload(next_asset, model, unused_texture, terrain_material);
    if (!uploaded) return fail_ready(core::format_diagnostic(uploaded.error()));
    // The terrain receives shadows but does not cast them.
    renderer->set_casts_shadows(next_asset, false);
    if (fog || land_fog) {
        const auto declared = renderer->declare_fog_consumer(next_asset);
        if (!declared) return fail_ready("terrain fog consumer " + std::to_string(next_asset)
            + ": " + core::format_diagnostic(declared.error()));
    }
    renderer->set_mirrored(next_entity); // LWD-16; the water and the tracks have no part in their own mirror
    instances.push_back({next_entity++, next_asset++, identity_transform()});
    ++uploaded_surfaces;
    return true;
}

void MapMode::State::compose_skydome(const assets::Map& map, const assets::ObjectTypeCatalog& placement_catalog,
    const std::string& catalog_failure, const land_look::TextureLookup& lookup_texture,
    sim::AssetId& next_asset, sim::EntityId& next_entity, std::vector<sim::RenderInstance>& instances) {
    State& state = *this;
    // Skydome. The TED environment field names an XML object; resolving it is
    // catalog work, and every failure along the way is an explicit status
    // rather than a silent skip.
    if (map.environments.empty() || !map.environments[state.environment_record].primary_sky) {
        state.skydome_status = "absent";
    } else {
        state.skydome_object = *map.environments[state.environment_record].primary_sky;
        const assets::ObjectTypeRef* type = assets::find_object_type(placement_catalog, state.skydome_object);
        if (type == nullptr) {
            state.skydome_status = catalog_failure.empty()
                ? "object_not_in_catalog" : "catalog_unavailable";
            if (!catalog_failure.empty()) state.failure = catalog_failure;
        } else {
            const std::optional<std::string>& declared =
                map.kind == assets::MapKind::space && type->space_model_name
                    ? type->space_model_name
                    : (type->land_model_name ? type->land_model_name : type->model_name);
            if (!declared) {
                state.skydome_status = "object_declares_no_model";
            } else if (const auto resolved = probe_reference(*state.filesystem,
                           "data/art/models/", *declared, model_suffixes)) {
                state.skydome_model_path = *resolved;
                auto bytes = state.filesystem->open(*resolved);
                auto model = assets::load_model(*state.filesystem, *resolved);
                if (!bytes || !model) {
                    state.skydome_status = "model_failed_to_load";
                } else {
                    state.skydome_model_hash = hash_bytes(bytes.value());
                    const auto& light = state.environment.lights[0].direction;
                    land_look::SkyInputs sky_inputs;
                    sky_inputs.toward_sun = assets::Vec3f{-light.x, -light.y, -light.z};
                    const std::size_t sky_first = instances.size();
                    const auto sky = land_look::compose_sky(*state.renderer, model.value(),
                        lookup_texture, sky_inputs, next_asset, next_entity, instances);
                    if (!sky) {
                        state.skydome_status = "upload_rejected";
                        state.failure = core::format_diagnostic(sky.error());
                    } else {
                        state.skydome_casts_shadows = false;
                        state.skydome_drawn = sky.value().dome_surfaces != 0;
                        state.skydome_dome_surfaces = sky.value().dome_surfaces;
                        state.skydome_sun_surfaces = sky.value().sun_surfaces;
                        state.skydome_skipped = sky.value().skipped;
                        const auto& scrolling = sky.value().scrolling_assets;
                        state.skydome_scrolling_surfaces = scrolling.size();
                        state.effect_clock_assets.insert(state.effect_clock_assets.end(), scrolling.begin(), scrolling.end());
                        state.skydome_status = state.skydome_drawn ? "drawn" : "no_dome_surface";
                        for (std::size_t index = sky_first; index < instances.size(); ++index) {
                            state.skydome_entities.push_back(instances[index].entity_id);
                        }
                        if (!state.skydome_entities.empty()) state.sky_cube_status = "pending";
                    }
                }
            } else {
                state.skydome_status = "model_not_in_vfs";
                state.skydome_model_path = *declared;
            }
        }
    }

}

// #8643: the land sky dome and sun are drawn into the scene's sky cube once, after the first frames' submits have created
// their instances; the reflective hulls then reflect the background. A scene that never gets a drawable dome keeps the black cube.
void MapMode::State::ensure_sky_cube() {
    State& state = *this;
    const bool partial = state.sky_cube_status == "captured_partial";
    if ((state.sky_cube_status != "pending" && !partial) || state.renderer == nullptr) return;
    if (partial && state.sky_cube_attempts >= 300U) return;  // the partial cube stands; the rest of the dome never came
    // Wait for every dome instance for a while (a submit creates them), then accept a partial set; a partial cube is
    // replaced by the whole one when the rest of the dome appears. A draw failure is final (the cube stays as it is):
    // retrying costs a frame each time.
    constexpr std::uint32_t partial_after = 120U;
    constexpr std::uint32_t give_up_after = 300U;
    const auto result = state.renderer->capture_sky_cube(
        state.skydome_entities, !partial && state.sky_cube_attempts >= partial_after);
    if (result == GodotRenderer::SkyCubeCapture::failed) {
        if (!partial) state.sky_cube_status = "failed";
        state.sky_cube_attempts = give_up_after;
        return;
    }
    if (result != GodotRenderer::SkyCubeCapture::not_ready) {
        state.sky_cube_status = result == GodotRenderer::SkyCubeCapture::captured ? "captured" : "captured_partial";
        state.sky_cube_capture_ms = state.renderer->sky_cube_capture_milliseconds();
        if (const auto means = state.renderer->sky_cube_face_means()) state.sky_cube_means = *means;
        if (!state.options.report_path.empty()) {
            auto atlas = state.options.report_path;
            atlas.replace_extension(".sky-cube.png");
            if (const auto png = state.renderer->sky_cube_atlas_png(); !png.empty()) {
                std::ofstream out(atlas, std::ios::binary);
                out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
            }
        }
        return;
    }
    // The instances may not exist yet; give the submits a few hundred frames before settling on the black cube.
    if (++state.sky_cube_attempts >= give_up_after && !partial) state.sky_cube_status = "failed";
}

} // namespace eawr::presentation::godot_backend
