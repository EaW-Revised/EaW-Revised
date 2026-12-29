#include "map_mode_internal.hpp"
#include "eawr/assets/texture_chain.hpp"
#include "render_profile_viewport.hpp"
#include "battle_audio.hpp"
#include "viewer_light_scale.hpp"
#include "eawr/skirmish/land_start.hpp"

#include "family_textures.hpp"
#include "missing_texture.hpp"
#include "legacy/registry.hpp"

namespace eawr::presentation::godot_backend {

void MapMode::State::pose_units(const std::uint32_t sample) {
    // FD-74: the surface effects of a battle run on its admitted frames, so they stop in pause and follow the game speed.
    const std::uint32_t effect_tick = live_session && !options.attract ? live_session->render_clock().sample() : sample;
    if (renderer && (!effect_clock_assets.empty() || renderer->shader_translation_enabled()) && effect_sample != effect_tick) {
        effect_sample = effect_tick;
        const float time = space::environment_effect_time(static_cast<std::uint64_t>(effect_tick) + idle_offset.value_or(0U));
        // S-36: the same clock for the translated surfaces. The units of a battle own it where there are any.
        if (!land_population) renderer->set_effect_clock(this, time);
        for (const sim::AssetId asset : effect_clock_assets) {
            if (auto set = renderer->set_material_scalar(asset, "eawr_effect_time", time); !set
                && first_surface_failure.empty()) first_surface_failure = core::format_diagnostic(set.error());
        }
    }
    if (idle_placements.empty() || unit_sample == sample) return;
    unit_sample = sample;
    const std::uint64_t tick = static_cast<std::uint64_t>(sample) + idle_offset.value_or(0U);
    std::vector<std::optional<animation::Pose>> poses(idle_placements.size());
    for (std::size_t index = 0; index < idle_placements.size(); ++index) {
        const IdlePlacement& idle = idle_placements[index];
        auto pose = animation::sample_idle(*unit_clips[idle.clip], idle.playback, idle.start_frame, tick,
                                           particles::map_owner_ticks_per_second);
        if (pose) poses[index] = std::move(pose.value());
        else ++idle_sample_failures;
    }
    for (const AnimatedInstance& instance : animated_instances) {
        if (!poses[instance.idle]) continue;
        const auto posed = renderer->set_skin_pose(instance.entity, instance.asset, poses[instance.idle]->bones);
        if (!posed && first_surface_failure.empty()) first_surface_failure = core::format_diagnostic(posed.error());
    }
}

void MapMode::State::set_up_cloud_layer(const land_look::TextureLookup& lookup) {
    cloud_texture_lookup = lookup;
    if (!cloud_layer) return;
    // A name that is empty or does not resolve draws no clouds (what the original binds then is unknown), nor does a size of 0.
    const bool usable = !cloud_layer->texture.empty() && cloud_layer->scale != 0.0F;
    auto texture = usable ? lookup(cloud_layer->texture) : std::nullopt;
    if (!texture) {
        cloud_layer.reset();
        return;
    }
    assets::extend_mip_chain(*texture, assets::ChainKind::colour); // MT-02, like the water
    auto readers = lighting::EffectCloudReaders::read(*filesystem);
    if (const auto set = renderer->set_cloud_layer(*texture, readers); !set) {
        if (first_surface_failure.empty()) first_surface_failure = core::format_diagnostic(set.error());
        cloud_layer.reset();
        return;
    }
    cloud_readers = std::move(readers);
}

// R-SEL-03. A capture and every other run by arguments keeps record 0 or the one it names, so its picture stays the same.
void MapMode::State::choose_start_light(const assets::Map& map) {
    land_lights = map.environments;
    if (environment_record_argument) battle_light = false;
    else if (options.setup && options.interactive) battle_light = true;
    if (battle_light) {
        const auto lights = skirmish::land_lights(map);
        drawn_light = sim::tactical::land_start_light(live_options.skirmish.seed.value_or(0), lights);
        environment_record = drawn_light;
    }
    // A record whose lights cannot be read must not end the load: the next one that can takes its place, on every computer
    // the same one. A record named by the argument is an error instead.
    if (!environment_record_argument) {
        for (std::size_t step = 0; step < land_lights.size(); ++step) {
            const std::size_t record = (environment_record + step) % land_lights.size();
            std::vector<lighting::RawField> fields;
            for (const auto& field : land_lights[record].fields) fields.push_back({field.id, field.bytes});
            if (!lighting::candidate_environment(fields)) continue;
            environment_record = static_cast<std::uint32_t>(record);
            break;
        }
    }
    std::vector<std::string> names;
    names.reserve(land_lights.size());
    for (const auto& light : land_lights) names.push_back(light.name.value_or(""));
    light_change = lighting::LightChange(std::move(names), environment_record);
}

bool MapMode::State::read_light(const assets::EnvironmentDescriptor& record, const bool with_sky_motion) {
    std::vector<lighting::RawField> fields;
    fields.reserve(record.fields.size());
    for (const auto& field : record.fields) fields.push_back({field.id, field.bytes});
    const auto candidate = lighting::candidate_environment(fields);
    if (!candidate) return false;
    environment = *candidate;
    lighting::apply_light_scale(environment, viewer_light_scale(*filesystem));
    if (with_sky_motion) {
        wind = lighting::wind::environment_wind(record);
        change_cloud_layer(lighting::environment_cloud_layer(record));
    }
    // The record's distance fog, applied to the fogged legacy adapters (R-FOG-01).
    renderer->set_distance_fog(space::environment_fog(record));
    return true;
}

// R-SEL-08: everything the record sets, at once. The sky keeps the light the battle began in: its domes and the cube that
// water mirrors are made when the map is loaded.
void MapMode::State::change_light(const std::uint32_t record, const bool with_sky_motion) {
    if (environment_choice != "map" || !renderer || record >= land_lights.size()) return;
    if (!read_light(land_lights[record], with_sky_motion)) {
        UtilityFunctions::printerr("EAWR light change: environment ", static_cast<int64_t>(record), " cannot be read, the light stays");
        return;
    }
    ++light_changes;
    environment_record = record;
    environment_record_name = land_lights[record].name.value_or("");
    if (policy != lighting::Policy::off) {
        // The camera chose the shadow layout and reach; a light does not change them.
        const auto relight = [this](GodotRenderer::LightingState& state, const lighting::Policy which) {
            const auto layout = state.shadow_layout;
            state = lighting_state(which, state.shadow_max_distance);
            state.shadow_layout = layout;
        };
        relight(configured_lighting, policy);
        relight(other_lighting, policy == lighting::Policy::sh ? lighting::Policy::hemisphere : lighting::Policy::sh);
        renderer->set_lighting(configured_lighting);
    }
    if (scene_bloom) {
        scene_bloom = lighting::bloom::environment_bloom(land_lights[record]);
        if (scene_bloom_applied) renderer->set_scene_bloom(scene_bloom);
    }
    if (battle_audio) battle_audio->change_land_light(record);
}

// Before the first upload the layer is only noted: set_up_cloud_layer gives it its texture. Later it replaces the drawn one.
void MapMode::State::change_cloud_layer(lighting::CloudLayer next) {
    if (!cloud_texture_lookup) {
        cloud_layer = std::move(next);
        return;
    }
    // A battle whose first light had no clouds made its ground without them: it stays that way.
    if (!cloud_readers) return;
    const bool usable = !next.texture.empty() && next.scale != 0.0F;
    if (usable && cloud_layer) next = lighting::continued(std::move(next), *cloud_layer, cloud_clock_seconds);
    if (usable && cloud_layer && cloud_layer->texture == next.texture) {
        cloud_layer = std::move(next);
        return;
    }
    auto texture = usable ? cloud_texture_lookup(next.texture) : std::nullopt;
    const bool drawn = texture.has_value();
    if (drawn) {
        assets::extend_mip_chain(*texture, assets::ChainKind::colour);
    } else {
        texture = untextured_texel(); // no clouds: white, which darkens nothing
        for (auto& byte : texture->mips.front().bytes) byte = std::byte{255};
        texture->source.logical_path = "none";
    }
    if (const auto set = renderer->set_cloud_layer(*texture, *cloud_readers); !set) {
        if (first_surface_failure.empty()) first_surface_failure = core::format_diagnostic(set.error());
        return;
    }
    if (drawn) cloud_layer = std::move(next);
    else cloud_layer.reset();
}

void MapMode::State::advance_wind(const std::uint32_t sample) {
    if (!renderer) return;
    // W-09: grass and trees read the clock of every other effect (pose_units), so they stop in pause and follow the game speed.
    const std::uint32_t tick = live_session && !options.attract ? live_session->render_clock().sample() : sample;
    wind_clock_seconds = space::environment_effect_time(static_cast<std::uint64_t>(tick) + idle_offset.value_or(0U));
    // Source (x, y, z) -> render (x, z, -y).
    const assets::Vec3f source = wind ? wind->vector : assets::Vec3f{};
    renderer->set_wind({.wind = {source.x, source.z, -source.y}, .scene_time = wind_clock_seconds});
    advance_clouds();
}

void MapMode::State::advance_clouds() {
    if (!cloud_layer && !water.clock_asset && water.track_clock_assets.empty()) return;
    if (live_session && !options.attract) {
        // MCL-11: a battle's admitted frames (FD-74), so the clouds stand still in pause; at most 1 s per drawn frame.
        const std::uint64_t admitted = live_session->render_clock().admitted_frames();
        cloud_clock_seconds = lighting::wind::advance_clock(
            cloud_clock_seconds, space::environment_effect_time(admitted - cloud_clock_frames));
        cloud_clock_frames = admitted;
    } else {
        cloud_clock_seconds = wind_clock_seconds;
    }
    if (cloud_layer) renderer->set_cloud_coordinates(lighting::cloud_coordinates(*cloud_layer, cloud_clock_seconds));
    // LWD-08, TT-10: the open water, rivers, moving roads and shore waves move by the same clock.
    const float water_time = water_capture_time + cloud_clock_seconds;
    if (water.clock_asset) (void)renderer->set_material_scalar(*water.clock_asset, "eawr_water_time", water_time);
    for (const sim::AssetId track : water.track_clock_assets) (void)renderer->set_material_scalar(track, "eawr_track_time", water_time);
}

} // namespace eawr::presentation::godot_backend
