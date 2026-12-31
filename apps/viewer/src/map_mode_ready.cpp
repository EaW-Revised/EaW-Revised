#include "setup_start_inputs.hpp"
#include "revised_layer.hpp"
#include "eawr/vfs/vfs.hpp"
#include "viewer_profile_arguments.hpp"
#include "frame_timer.hpp"
#include "startup_trace.hpp"
#include "texture_census_journal.hpp"
#include "emitter_asset_inputs.hpp"
#include "texture_prefetch_policy.hpp"
#include "battle_content.hpp"
#include "shader_activation_owner.hpp"
#include "environment_texture.hpp"
#include "eawr/assets/texture_chain.hpp"
#include "cloud_layer_source.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/mods/game_layout.hpp"
#include "map_mode.hpp"
#include "map_mode_internal.hpp"
#include "match_chat_overlay.hpp"
#include "mesh_detail_setting.hpp"
#include "missing_texture.hpp"
#include "frame_diag.hpp"
#include "eawr/presentation/camera/overview.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "render_profile_viewport.hpp"
#include "settings_store.hpp"
#include "texture_volumes.hpp"
#include "viewer_path.hpp"
#include "viewer_load_notes.hpp"
#include "load_job.hpp"
#include "menu_timeline.hpp"
#include "model_cache_budget.hpp"
#include "no_fog_option.hpp"
#include "render_thread_notice.hpp"
#include "viewer_light_scale.hpp"
#include "viewer_log_path.hpp"

#include <godot_cpp/classes/project_settings.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <future>
#include <limits>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "map_mode_ready_internal.hpp"

namespace eawr::presentation::godot_backend {

namespace {
// Installed physical RAM in bytes; 0 when the platform does not say.
std::uint64_t total_physical_memory_bytes() {
#if defined(_WIN32)
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    return GlobalMemoryStatusEx(&status) ? static_cast<std::uint64_t>(status.ullTotalPhys) : 0ULL;
#else
    const long pages = sysconf(_SC_PHYS_PAGES);
    const long page_size = sysconf(_SC_PAGE_SIZE);
    return pages > 0 && page_size > 0 ? static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(page_size) : 0ULL;
#endif
}

// The open water of a land map is drawn by a cheaper step than wanted; the map loads all the same.
void publish_water_note(std::string message) {
    core::LoadNote note;
    note.code = "EAWR-LOAD-1243";
    note.classification = core::LoadCategory::unknown_degrade;
    note.action = core::LoadAction::runtime_degraded;
    note.phase = core::LoadPhase::runtime;
    note.object = "water plane";
    note.message = std::move(message);
    publish_viewer_load_notes({std::move(note)}, {}, true);
}
} // namespace
} // namespace eawr::presentation::godot_backend

namespace eawr::viewer {
std::uint64_t battle_model_load_budget(const std::optional<std::uint64_t> override_bytes) {
    return override_bytes.value_or(model_cache_load_budget(presentation::godot_backend::total_physical_memory_bytes()));
}
} // namespace eawr::viewer

namespace eawr::presentation::godot_backend {

bool MapMode::State::fail_ready(std::string message) {
    State& state = *this;

        state.failure = std::move(message);
        state.status = "failed";
        // A load that fails after the audio preload started stops its readers and drops their buffers.
        if (state.battle_audio) state.battle_audio->cancel_loading();
        // #1923: a battle that cannot start never leaves its loading screen over the window.
        if (state.loading) state.loading->dismiss();
        UtilityFunctions::printerr(viewer_log_text(state.failure));
        state.release_particles();
        static_cast<void>(state.write_report());
        return false;
    }

void MapMode::State::parse_ready_arguments(std::string& lighting_argument, std::string& shadows_argument, std::string& environment_argument, std::string& bloom_argument, std::string& fog_argument_error) {
    State& state = *this;
    // The environment switch reaches a battle that the front end starts; the option wins over it.
    state.ground_relief = OS::get_singleton()->get_environment("EAWR_GROUND_RELIEF") != String("off");
    if (OS::get_singleton()->get_environment("EAWR_GROUND_COLOURS") == String("unpacked"))
        state.ground_colours = GodotRenderer::TextureArrayStorage::unpacked;
    if (const auto look = land_look::parse_water_look(OS::get_singleton()->get_environment("EAWR_LAND_WATER").utf8().get_data())) {
        state.water_look = *look;
    }
    // For measuring only: the size of the mirror picture instead of the game's.
    state.water_mirror_edge = static_cast<std::uint32_t>(std::max<int64_t>(
        OS::get_singleton()->get_environment("EAWR_LAND_WATER_MIRROR").to_int(), 0));
    {
        const PackedStringArray arguments = viewer_profile_arguments();
        for (int64_t index = 0; index < arguments.size(); ++index) {
            const String argument = arguments[index];
            if (argument == "--eawr-skirmish-setup" || argument == "--eawr-setup-test"
                || argument == "--eawr-front-end" || argument == "--eawr-front-end-test") continue;
            const bool has_value = index + 1 < arguments.size();
            {
                // --eawr-live-* (#80): the live tactical session.
                const std::optional<std::string> value = has_value
                    ? std::optional<std::string>(String(arguments[index + 1]).utf8().get_data()) : std::nullopt;
                bool value_used = false;
                std::string live_error;
                if (LiveSessionView::parse_argument(argument.utf8().get_data(), value, state.live_options, value_used,
                                                    live_error)) {
                    if (!live_error.empty()) fog_argument_error = live_error;
                    if (value_used) ++index;
                    continue;
                }
            }
            if (argument == String("--eawr-save-dir") || argument == String("--eawr-galactic-save-dir")) {
                // #3989: the folder the in-game menu's Save writes, as the front end's Load list reads it.
                if (!has_value) fog_argument_error = "missing value for " + std::string(argument.utf8().get_data());
                else state.save_directory = ViewerPath{std::string(String(arguments[++index]).utf8().get_data())}.native();
                continue;
            }
            if (argument == String("--eawr-audio")) {
                if (!has_value) fog_argument_error = "missing value for --eawr-audio";
                else state.audio_argument = std::string(String(arguments[++index]).utf8().get_data());
                continue;
            }
            if (argument == String("--eawr-populate") && !state.options.populate) state.populate = true;
            if (argument == String("--eawr-map-camera-config")) {
                if (!has_value) fog_argument_error = "missing value for --eawr-map-camera-config";
                else state.map_camera_config_path =
                    ViewerPath{std::string(String(arguments[++index]).utf8().get_data())}.native();
                continue;
            }
            if (argument == String("--eawr-space-place-object")) {
                if (!has_value) {
                    fog_argument_error = "missing value for --eawr-space-place-object";
                } else {
                    const std::string specification = String(arguments[++index]).utf8().get_data();
                    const std::size_t separator = specification.find('@');
                    const std::string object_id = specification.substr(0, separator);
                    const auto valid_id = [](const std::string& id) {
                        return !id.empty() && std::all_of(id.begin(), id.end(), [](const unsigned char c) {
                            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                                || (c >= '0' && c <= '9') || c == '_';
                        });
                    };
                    auto ship = SpacePopulation::Options::DebugShip{.object_id = object_id};
                    bool valid = valid_id(object_id);
                    if (separator != std::string::npos) {
                        const auto record = parse_unsigned<std::uint32_t>(
                            std::string_view(specification).substr(separator + 1));
                        valid = valid && specification.find('@', separator + 1) == std::string::npos
                            && record.has_value();
                        if (record) ship.spawn_record = *record;
                    }
                    if (!valid) {
                        fog_argument_error = "--eawr-space-place-object expects <SpaceUnit or StarBase XML id>[@<marker record index>]";
                    } else state.space_place_object = std::move(ship);
                }
                continue;
            }
            if (argument == String("--eawr-space-place-at")) {
                // <FoC SpaceUnit XML id>@<x>,<y>,<z>,<yaw degrees> in TED source units.
                constexpr const char* usage = "--eawr-space-place-at expects <SpaceUnit XML id>@<x>,<y>,<z>,<yaw>";
                if (!has_value) {
                    fog_argument_error = "missing value for --eawr-space-place-at";
                    continue;
                }
                const std::string specification = String(arguments[++index]).utf8().get_data();
                const std::size_t separator = specification.find('@');
                SpacePopulation::Options::PlacedShip ship;
                ship.object_id = specification.substr(0, separator);
                std::vector<float> values;
                bool valid = separator != std::string::npos && !ship.object_id.empty()
                    && std::all_of(ship.object_id.begin(), ship.object_id.end(), [](const unsigned char c) {
                           return std::isalnum(c) != 0 || c == '_' || c == '-';
                       });
                std::size_t start = separator == std::string::npos ? specification.size() : separator + 1;
                while (valid && start <= specification.size()) {
                    const std::size_t comma = specification.find(',', start);
                    const std::string item = specification.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                    char* end = nullptr;
                    const double value = std::strtod(item.c_str(), &end);
                    valid = !item.empty() && end == item.c_str() + item.size() && std::isfinite(value);
                    values.push_back(static_cast<float>(value));
                    if (comma == std::string::npos) break;
                    start = comma + 1;
                }
                if (!valid || values.size() != 4 || state.space_place_at.size() >= 256) {
                    fog_argument_error = usage;
                } else {
                    ship.position = {values[0], values[1], values[2]};
                    ship.yaw_degrees = values[3];
                    state.space_place_at.push_back(std::move(ship));
                }
                continue;
            }
            if (argument == String("--eawr-space-hardpoint-state")) {
                if (!has_value) {
                    fog_argument_error = "missing value for --eawr-space-hardpoint-state";
                } else {
                    const std::string specification = String(arguments[++index]).utf8().get_data();
                    const std::size_t separator = specification.find('=');
                    const auto parsed = separator == std::string::npos ? std::nullopt
                        : scene::parse_hardpoint_state(std::string_view(specification).substr(separator + 1));
                    if (separator == 0 || !parsed) {
                        fog_argument_error = "--eawr-space-hardpoint-state expects <HardPoint id>=<intact|damaged|destroyed> (damaged looks intact; destroyed removes the model and shows damage art)";
                    } else {
                        state.space_hardpoint_states.emplace_back(specification.substr(0, separator), *parsed);
                    }
                }
                continue;
            }
            if (argument == String("--eawr-map-water")) {
                const String value = has_value ? arguments[++index] : String();
                const auto look = land_look::parse_water_look(value.utf8().get_data());
                state.water_refusal = land_look::parse_water_refusal(value.utf8().get_data());
                if (look) state.water_look = *look;
                else if (state.water_refusal != land_look::WaterRefusal::none) state.water_look = land_look::WaterLook::mirror;
                else fog_argument_error = "--eawr-map-water expects standard, stand-in, none, 0, 1, 2, refused, refused-tile or refused-setup";
                continue;
            }
            if (argument == String("--eawr-map-water-time")) {
                if (!has_value) {
                    fog_argument_error = "missing value for --eawr-map-water-time";
                } else {
                    const std::string value(String(arguments[++index]).utf8().get_data());
                    char* end = nullptr;
                    const float parsed = std::strtof(value.c_str(), &end);
                    if (end != value.c_str() + value.size() || !std::isfinite(parsed)) {
                        fog_argument_error = "--eawr-map-water-time expects a finite number of seconds";
                    } else {
                        state.water_capture_time = parsed;
                    }
                }
                continue;
            }
            if (argument == String("--eawr-map-camera-selftest")) {
                state.map_camera_selftest = true;
                continue;
            }
            // P1-06 #27 framing and frame-time options (land_look.hpp).
            if (argument == String("--eawr-benchmark")) {
                state.benchmark = true;
                continue;
            }
            if (argument == String("--eawr-map-view") || argument == String("--eawr-map-zoom")
                || argument == String("--eawr-map-yaw") || argument == String("--eawr-map-target")) {
                const std::string name(argument.utf8().get_data());
                if (!has_value) {
                    fog_argument_error = "missing value for " + name;
                    continue;
                }
                const std::string value(String(arguments[++index]).utf8().get_data());
                const auto number = [](const std::string& text) -> std::optional<float> {
                    if (text.empty()) return std::nullopt;
                    char* end = nullptr;
                    const float parsed = std::strtof(text.c_str(), &end);
                    if (end != text.c_str() + text.size() || !std::isfinite(parsed)) return std::nullopt;
                    return parsed;
                };
                if (name == "--eawr-map-view") {
                    if (value != "tactical" && value != "overview") {
                        fog_argument_error = "--eawr-map-view expects tactical or overview";
                    } else {
                        state.requested_view = value;
                    }
                } else if (name == "--eawr-map-target") {
                    const std::size_t comma = value.find(',');
                    const auto x = comma == std::string::npos ? std::nullopt : number(value.substr(0, comma));
                    const auto y = comma == std::string::npos ? std::nullopt : number(value.substr(comma + 1));
                    if (!x || !y) fog_argument_error = "--eawr-map-target expects <x>,<y> in source units";
                    else state.requested_target = std::array<float, 2>{*x, *y};
                } else if (const auto parsed = number(value)) {
                    if (name == "--eawr-map-zoom") state.requested_zoom = *parsed;
                    else state.requested_yaw = *parsed;
                } else {
                    fog_argument_error = name + " expects a finite number";
                }
                continue;
            }
            if (argument == String("--eawr-map-free-selftest")) {
                state.map_free_selftest = true;
                continue;
            }
            if (argument == String("--eawr-map-camera-terminal-hold-test")) {
                state.map_camera_terminal_hold_test = true;
                continue;
            }
            if (argument == String("--eawr-map-camera-terminal-baseline-test")) {
                state.map_camera_terminal_baseline_test = true;
                continue;
            }
            if (argument == String("--eawr-map-camera-terminal-release-test")) {
                state.map_camera_terminal_release_test = true;
                continue;
            }
            if (argument == String("--eawr-map-free-terminal-hold-test")) {
                state.map_free_terminal_hold_test = true;
                continue;
            }
            if (argument == String("--eawr-map-free-terminal-release-test")) {
                state.map_free_terminal_release_test = true;
                continue;
            }
            if (argument == String("--eawr-map-camera-unlocked-capture")) {
                if (!has_value) fog_argument_error = "missing value for --eawr-map-camera-unlocked-capture";
                else state.map_camera_unlocked_capture_path =
                    ViewerPath{std::string(String(arguments[++index]).utf8().get_data())}.native();
                continue;
            }
            if (argument == String("--eawr-ground-relief")) {
                const String value = has_value ? arguments[++index] : String();
                state.ground_relief_refusal = value == String("refused") ? GodotRenderer::PairRefusal::array
                    : value == String("refused-normals") ? GodotRenderer::PairRefusal::texture : GodotRenderer::PairRefusal::none;
                state.ground_relief_unpacked = value == String("unpacked");
                state.ground_relief = value == String("on") || state.ground_relief_unpacked
                    || state.ground_relief_refusal != GodotRenderer::PairRefusal::none;
                if (!state.ground_relief && value != String("off"))
                    fog_argument_error = "--eawr-ground-relief expects on, off, unpacked, refused or refused-normals";
                continue;
            }
            if (argument == String("--eawr-ground-colours")) {
                const String value = has_value ? arguments[++index] : String();
                state.ground_colours = value == String("compressed") ? GodotRenderer::TextureArrayStorage::blocks
                    : GodotRenderer::TextureArrayStorage::unpacked;
                if (value != String("compressed") && value != String("unpacked"))
                    fog_argument_error = "--eawr-ground-colours expects compressed or unpacked";
                continue;
            }
            if (argument == String("--eawr-map-effects") && has_value) {
                if (arguments[index + 1] == String("off")) state.options.map_effects = false;
                else if (arguments[index + 1] == String("on")) state.options.map_effects = true;
                else fog_argument_error = "--eawr-map-effects expects on or off";
                ++index;
                continue;
            }
            if (argument == String("--eawr-map-effects") && !has_value) {
                fog_argument_error = "missing value for --eawr-map-effects";
            }
            if (argument == String("--eawr-map-effect-animation")) {
                if (!has_value) {
                    fog_argument_error = "missing value for --eawr-map-effect-animation";
                } else {
                    const String value = arguments[++index];
                    if (value == String("none")) {
                        state.options.effect_animation = Options::EffectAnimation::none;
                    } else if (value == String("idle")) {
                        state.options.effect_animation = Options::EffectAnimation::idle;
                    } else {
                        fog_argument_error = "--eawr-map-effect-animation expects none or idle";
                    }
                }
                continue;
            }
            if (argument == String("--eawr-map-particle-seed")
                || argument == String("--eawr-map-particle-frames")
                || argument == String("--eawr-map-particle-capacity")
                || argument == String("--eawr-map-effect-alt")
                || argument == String("--eawr-map-effect-lod")
                || argument == String("--eawr-map-attached-capacity")
                || argument == String("--eawr-map-idle-offset")
                || argument == String("--eawr-map-timed-frames")) {
                if (!has_value) {
                    fog_argument_error = "missing value for " + std::string(argument.utf8().get_data());
                } else {
                    const auto parsed = parse_unsigned<std::uint32_t>(
                        std::string_view(String(arguments[index + 1]).utf8().get_data()));
                    if (!parsed) fog_argument_error = "map particle option requires a uint32";
                    else if (argument == String("--eawr-map-particle-seed")) state.options.particle_seed = *parsed;
                    else if (argument == String("--eawr-map-particle-frames")) state.options.particle_frames = *parsed;
                    else if (argument == String("--eawr-map-particle-capacity")) {
                        state.options.particle_capacity = *parsed;
                        state.options.particle_capacity_explicit = true;
                    }
                    else if (argument == String("--eawr-map-effect-alt")) state.options.effect_alt = *parsed;
                    else if (argument == String("--eawr-map-effect-lod")) state.options.effect_lod = *parsed;
                    else if (argument == String("--eawr-map-idle-offset")) state.idle_offset = *parsed;
                    else if (argument == String("--eawr-map-timed-frames")) state.options.timed_frames = *parsed;
                    else {
                        state.options.attached_capacity = *parsed;
                        state.options.attached_capacity_explicit = true;
                    }
                    ++index;
                }
                continue;
            }
            if (argument == String("--eawr-environment-record")) {
                if (!has_value) {
                    fog_argument_error = "missing value for --eawr-environment-record";
                } else {
                    const std::string value(String(arguments[++index]).utf8().get_data());
                    state.battle_light = value == "battle";
                    state.environment_record_argument = state.battle_light ? std::nullopt
                        : parse_unsigned<std::uint32_t>(std::string_view(value));
                    if (!state.battle_light && !state.environment_record_argument) {
                        fog_argument_error = "--eawr-environment-record requires a uint32 or battle";
                    }
                }
                continue;
            }
            if (argument == String("--eawr-environment-change")) {
                const std::string value = has_value ? String(arguments[++index]).utf8().get_data() : std::string();
                const auto colon = value.find(':');
                const auto tick = parse_unsigned<std::uint64_t>(std::string_view(value).substr(0, colon));
                const auto record = colon == std::string::npos ? std::nullopt
                    : parse_unsigned<std::uint32_t>(std::string_view(value).substr(colon + 1));
                if (tick && record) state.light_change_test = std::pair{*tick, *record};
                else fog_argument_error = "--eawr-environment-change expects <tick>:<record>";
                continue;
            }
            if (argument == String("--eawr-model-cache-load-budget")) {
                if (!has_value) {
                    fog_argument_error = "missing value for --eawr-model-cache-load-budget";
                } else {
                    state.model_cache_load_budget_override = eawr::viewer::parse_model_cache_load_budget(
                        std::string_view(String(arguments[++index]).utf8().get_data()));
                    if (!state.model_cache_load_budget_override) {
                        fog_argument_error = "--eawr-model-cache-load-budget expects <MiB|off>";
                    }
                }
                continue;
            }
            if (argument == String("--eawr-fog-paint")) state.fog_paint_requested = true;
            if (argument == String("--eawr-fog-inject-input")) state.fog_inject_input = true;
            if (argument == String("--eawr-fog-conflict-test")) state.fog_conflict_test = true;
            if (argument == String("--eawr-space-populate-reject-upload-test"))
                state.space_populate_reject_upload_test = true;
            if (argument == String("--eawr-map-particle-reject-resource-test"))
                state.particle_reject_resource_test = true;
            if (!has_value) {
                if (argument == String("--eawr-fog-grid") || argument == String("--eawr-fog-sha256")
                    || argument == String("--eawr-fog-team") || argument == String("--eawr-fog-revision")
                    || argument == String("--eawr-fog-tick")
                    || argument == String("--eawr-fog-paint-evidence")
                    || argument == String("--eawr-space-fog-admit")
                    || argument == String("--eawr-space-populate-reject-upload-model")) {
                    fog_argument_error = "missing value for " + std::string(argument.utf8().get_data());
                }
                continue;
            }
            const CharString value = String(arguments[index + 1]).utf8();
            if (argument == String("--eawr-fog-grid")) {
                state.fog_paths.push_back(ViewerPath{std::string(value.get_data())}.native());
                ++index;
                continue;
            }
            if (argument == String("--eawr-fog-sha256")) {
                state.fog_expected_hashes.emplace_back(value.get_data());
                ++index;
                continue;
            }
            if (argument == String("--eawr-fog-paint-evidence")) {
                state.fog_paint_evidence = ViewerPath{std::string(value.get_data())}.native();
                ++index;
                continue;
            }
            if (argument == String("--eawr-space-fog-admit")) {
                state.space_fog_admit.emplace_back(value.get_data());
                ++index;
                continue;
            }
            if (argument == String("--eawr-space-populate-reject-upload-model")) {
                state.space_populate_reject_upload_model = value.get_data();
                ++index;
                continue;
            }
            if (argument == String("--eawr-fog-team")) {
                state.fog_team = parse_unsigned<std::uint32_t>(value.get_data());
                if (!state.fog_team) fog_argument_error = "--eawr-fog-team requires a uint32";
                ++index;
                continue;
            }
            if (argument == String("--eawr-fog-tick")) {
                state.fog_tick = parse_unsigned<std::uint64_t>(value.get_data());
                if (!state.fog_tick) fog_argument_error = "--eawr-fog-tick requires a uint64";
                ++index;
                continue;
            }
            if (argument == String("--eawr-fog-revision")) {
                state.fog_revision = parse_unsigned<std::uint64_t>(value.get_data());
                if (!state.fog_revision) fog_argument_error = "--eawr-fog-revision requires a uint64";
                ++index;
                continue;
            }
            if (argument == String("--eawr-lighting") && lighting_argument.empty()) lighting_argument = value.get_data();
            if (argument == String("--eawr-shadows") && shadows_argument.empty()) shadows_argument = value.get_data();
            if (argument == String("--eawr-environment") && environment_argument.empty()) {
                environment_argument = value.get_data();
            }
            if (argument == String("--eawr-bloom") && bloom_argument.empty()) bloom_argument = value.get_data();
            if (argument == String("--eawr-space-camera")) state.space_camera = value.get_data();
            if (argument == String("--eawr-space-sweep")) state.space_sweep = value.get_data();
            if (argument == String("--eawr-space-control")) state.space_control = value.get_data();
        }
    }
}

bool MapMode::State::configure_ready_options(std::string& lighting_argument, std::string& shadows_argument, std::string& environment_argument, std::string& bloom_argument, std::string& fog_argument_error) {
    State& state = *this;
    if (state.options.populate) state.populate = *state.options.populate;
    // The Separate render thread is the only mode we run (the project's thread model, 2). The attract load worker
    // (stages 1-3 off the main thread) and the texture read-ahead of the initial compose run there. An older launcher
    // (0.1.37) can still pass the removed Safe request as `--render-thread safe` or `--safe-render-thread`: it is
    // tolerated for 0.3.9 and ignored here (one registered log line, EAWR-RENDER-0010).
    bool separate = static_cast<int>(ProjectSettings::get_singleton()->get_setting(String("rendering/driver/threads/thread_model"), 2)) == 2;
    {
        // An older launcher's removed Safe request: ignored and logged once under its registered code.
        const auto strings = [](const auto& list) {
            std::vector<std::string> out;
            for (int i = 0; i < list.size(); ++i) out.emplace_back(list[i].utf8().get_data());
            return out;
        };
        const auto engine_list = strings(OS::get_singleton()->get_cmdline_args());
        const auto user_list = strings(OS::get_singleton()->get_cmdline_user_args());
        const auto safe_request = presentation::render_thread_request::find_safe_request(engine_list, user_list);
        if (safe_request.any) note_safe_render_thread_request(safe_request); // once per process
        if (safe_request.engine_flag) separate = false;
        // The texture read-ahead of the initial compose of every live session (a skirmish, a replay, an attract demo),
        // which also builds the mip chains of #5989 on its reader threads.
        const auto user_args = OS::get_singleton()->get_cmdline_user_args();
        std::vector<std::string> prefetch_args;
        for (int i = 0; i < user_args.size(); ++i) prefetch_args.emplace_back(user_args[i].utf8().get_data());
        state.live_options.emitters_ahead = choose_emitters_ahead(separate, state.options.attract.has_value(), prefetch_args);
        const TexturePrefetchChoice prefetch = choose_texture_prefetch(separate, prefetch_args);
        state.live_options.texture_prefetch = prefetch.enabled;
        state.live_options.texture_prefetch_readers = prefetch.readers;
        const ShipBuildsChoice builds = choose_ship_builds(prefetch_args);
        state.live_options.share_ship_builds = builds.share;
        state.live_options.compose_digest = builds.digest;
        state.live_options.ship_models_ahead = choose_ship_models_ahead(separate, state.options.attract.has_value(), prefetch_args);
    }
    if (state.options.attract || state.options.setup) {
        // The slowest volume sets the read-ahead policy. Include parent mods on other drives.
        state.live_options.model_volumes = {state.options.game_root};
        for (const auto& layer : vfs::mod_chain_folders(state.options.mod_root))
            state.live_options.model_volumes.push_back(layer);
    }
    if (state.options.attract) {
        gpu_memory_trace.forget_picture();
        // MAT-08, MAT-09: a demo map starts at once, spectated, with every unit drawn.
        state.live_options.fixture = live_session::attract_fixture;
        state.live_options.attract_ai = state.options.attract->ai;
        state.live_options.load_offload = separate;
        state.live_options.begin_barrier = false;
        state.live_options.reveal = true;
        state.live_options.verify = false;
        state.live_options.deploy_overlay = false;
    }
    if (state.options.setup) {
        apply_setup_start(state.live_options, *state.options.setup, state.options.lan, state.options.early_skirmish);
        // The asynchronous loader owns its preparation until the worker joins.
        // Saved preparations and LAN have separately shared state and stay on their existing route.
        state.live_options.load_offload = separate && !state.options.lan && !state.options.saved_preparation;
        // #9181: a LAN or online battle gets the match chat window; it is started once the content is mounted (mount_ready_content).
        state.live_options.player = state.options.lan ? state.options.lan->local_player() : 1U;
        if (state.options.lan) { state.live_options.begin_barrier = false; state.live_options.reveal = false; }
    }
    // --eawr-no-fog (owner convenience, not retail): the draw-only tactical reveal, space and land alike. A LAN
    // battle refuses it instead of dropping it, so nobody plays a match believing the fog is off.
    if (eawr::viewer::no_fog_requested(viewer_profile_options().arguments)) {
        if (const auto* refusal = eawr::viewer::no_fog_refusal(true, state.options.lan != nullptr))
            return state.fail_ready(refusal);
        state.live_options.reveal = true;
    }
    for (const auto& identity : state.options.observer_names) {
        const auto found = std::find_if(state.live_options.observer_names.begin(), state.live_options.observer_names.end(),
            [&](const auto& supplied) { return supplied.first == identity.first; });
        if (found == state.live_options.observer_names.end()) state.live_options.observer_names.push_back(identity);
    }
    state.live_options.observer_multiplayer = state.options.observer_multiplayer;
    state.live_options.movement_host = state.options.movement_host;
    state.live_options.story_faction_names = state.options.story_faction_names;
    if (state.options.controller_seat.value != 0) state.live_options.controller_seat = state.options.controller_seat;
    if (!state.options.controller_names.empty()) state.live_options.controller_names = state.options.controller_names;
    state.live_options.colour_seats = state.options.colour_seats;
    state.live_options.colour_teams = state.options.colour_teams;
    state.live_options.colour_looks = state.options.colour_looks;
    if (state.options.borrowed_battle && state.options.borrowed_feed) {
        state.live_options.fixture = "replay";
        state.live_options.borrowed_battle = state.options.borrowed_battle;
        state.live_options.borrowed_feed = state.options.borrowed_feed;
        state.live_options.tactical_production = false;
        state.live_options.player = state.options.borrowed_player;
        state.live_options.view_only = state.options.borrowed_view_only;
        // A GC spectator sees the whole battle without changing the borrowed simulation's fog.
        if (state.options.borrowed_view_only) state.live_options.reveal = true;
        state.live_options.begin_barrier = false;
    }
    // #2927: a player's view paces the battle at the saved tactical speed unless a flag chose one.
    // Pacing is presentation state (TP-02), so the replay and the hashes do not change with it.
    if (const auto* saved = ActiveSettings::get(); saved != nullptr && !state.live_options.speed_step_given) {
        state.live_options.speed_step = static_cast<std::uint32_t>(presentation::ui::session_values(*saved).speed_step);
    }

    // #6560: the Advanced video page's particle detail and heat distortions apply at this battle's start
    // (no mid-battle change). A launch argument that was given wins. Presentation only: no sim or replay effect.
    if (const auto* saved = ActiveSettings::get()) {
        const presentation::ui::ParticleSettingValues particles = presentation::ui::resolve_particle_values(
            saved->video,
            state.live_options.particle_global_given ? std::optional<float>{state.live_options.particle_detail.global} : std::nullopt,
            state.live_options.particle_heat_given ? std::optional<bool>{state.live_options.particle_detail.heat} : std::nullopt);
        state.live_options.particle_detail.global = particles.global;
        state.live_options.particle_detail.heat = particles.heat;
    }

    if (!state.options.replay_input.empty()) {
        state.live_options.fixture = "replay";
        state.live_options.replay_input = state.options.replay_input;
    }
    if (!state.options.battle_save_input.empty()) {
        state.live_options.fixture = "skirmish";
        state.live_options.skirmish.map = state.options.map_path;
        state.live_options.load_path = state.options.battle_save_input;
        state.live_options.saved_preparation = state.options.saved_preparation;
        if (!state.options.battle_save_keep_inputs) state.live_options.inputs.clear(); // gestures belonged to the battle that opened the menu
    }
    if (!fog_argument_error.empty()) return state.fail_ready(fog_argument_error);
    if (state.live_options.fixture != "skirmish" && (state.live_options.skirmish.map
        || state.live_options.skirmish.slots || state.live_options.skirmish.seed)) {
        return state.fail_ready("--eawr-skirmish-* options require --eawr-live-session skirmish");
    }
    if (!state.audio_argument.empty() && state.audio_argument != "on" && state.audio_argument != "off") {
        return state.fail_ready("--eawr-audio expects on or off");
    }
    if (!state.audio_argument.empty() && state.live_options.fixture.empty()) {
        return state.fail_ready("--eawr-audio requires --eawr-live-session");
    }
    if (const std::string perf_error =
            parse_perf_overlay_argument(OS::get_singleton()->get_cmdline_user_args(), state.perf_requested);
        !perf_error.empty()) {
        return state.fail_ready(perf_error);
    }
    {
        std::string trace_error;
        const auto trace = PerfTrace::parse(OS::get_singleton()->get_cmdline_user_args(), trace_error);
        if (!trace_error.empty()) return state.fail_ready(trace_error);
        if (trace && state.live_options.fixture.empty()) return state.fail_ready("--eawr-perf-trace requires --eawr-live-session");
        if (trace && !state.perf_trace.emplace().open(*trace, trace_error)) return state.fail_ready(trace_error);
    }
    FrameDiag::instance().parse(OS::get_singleton()->get_cmdline_user_args());
    if (const std::string hud_error = parse_hud_arguments(OS::get_singleton()->get_cmdline_user_args(),
                                                          !state.live_options.fixture.empty(), state.hud_options,
                                                          state.hud_faction_given);
        !hud_error.empty()) {
        return state.fail_ready(hud_error);
    }
    if (state.options.attract) state.hud_options.reset(); // MAT-19: no HUD or overlay
    if (state.live_options.fixture.empty()
        && (state.live_options.player || !state.live_options.orders.empty() || !state.live_options.capture_ticks.empty()
            || !state.live_options.follow_groups.empty()
            || state.live_options.end_tick || state.live_options.workers || !state.live_options.hashes_path.empty()
            || !state.live_options.replay_path.empty() || state.live_options.save_tick
            || !state.live_options.load_path.empty())) {
        return state.fail_ready("--eawr-live-* options require --eawr-live-session");
    }
    // Resolve saved choices on the main thread before the battle preparation is queued.
    if (const auto* saved = ActiveSettings::get()) {
        state.live_options.workers = presentation::ui::resolve_thread_override(
            state.live_options.workers, saved->video.simulation_threads);
        state.live_options.particle_workers = presentation::ui::resolve_thread_override(
            state.live_options.particle_workers, saved->video.particle_threads);
    }
    if (state.benchmark) {
        // The recorded frame time is not capped by the display refresh.
        if (auto* display = DisplayServer::get_singleton()) {
            display->window_set_vsync_mode(DisplayServer::VSYNC_DISABLED);
        }
    }
    if ((state.map_camera_selftest || state.map_free_selftest) && state.map_camera_config_path.empty()) {
        return state.fail_ready("map camera selftest requires --eawr-map-camera-config");
    }
    if (state.map_camera_terminal_baseline_test && (state.map_camera_config_path.empty()
        || state.map_camera_selftest || !state.options.capture_path.empty()
        || state.map_camera_terminal_hold_test || state.map_camera_terminal_release_test)) {
        return state.fail_ready("map camera terminal baseline test requires one unlocked camera config and no selftest");
    }
    if (state.map_camera_terminal_hold_test && (state.map_camera_config_path.empty()
        || state.map_camera_selftest || !state.options.capture_path.empty())) {
        return state.fail_ready("map camera terminal hold test requires an unlocked camera without selftest");
    }
    if (state.map_camera_terminal_release_test && (state.map_camera_config_path.empty()
        || state.map_camera_selftest || !state.options.capture_path.empty()
        || state.map_camera_terminal_hold_test || state.map_camera_terminal_baseline_test)) {
        return state.fail_ready("map camera terminal release test requires one unlocked camera config and no selftest");
    }
    if ((state.map_free_terminal_hold_test || state.map_free_terminal_release_test)
        && (state.map_camera_config_path.empty() || !state.options.capture_path.empty()
            || state.map_free_selftest || state.map_camera_selftest
            || (state.map_free_terminal_hold_test && state.map_free_terminal_release_test))) {
        return state.fail_ready("map free terminal test requires one unlocked camera config and no selftest");
    }
    if (!state.map_camera_unlocked_capture_path.empty()
        && (state.map_camera_config_path.empty() || !state.options.capture_path.empty())) {
        return state.fail_ready("unlocked camera capture requires an unlocked map camera");
    }
    if (state.options.camera_zoom && ((state.map_camera_config_path.empty() && state.live_options.fixture.empty())
            || !std::isfinite(*state.options.camera_zoom)
            || *state.options.camera_zoom < 0.0F || *state.options.camera_zoom > 1.0F)) {
        return state.fail_ready("--eawr-camera-zoom with a map needs --eawr-map-camera-config and a zoom in [0, 1]");
    }
    if (state.options.interactive) {
        if ((state.map_camera_config_path.empty() && state.live_options.fixture.empty()) || !state.options.capture_path.empty()
            || !state.map_camera_unlocked_capture_path.empty() || state.map_camera_selftest
            || state.map_free_selftest || state.map_camera_terminal_baseline_test
            || state.map_camera_terminal_hold_test
            || state.map_camera_terminal_release_test || state.map_free_terminal_hold_test
            || state.map_free_terminal_release_test) {
            return state.fail_ready("--eawr-camera-interactive with a map needs --eawr-map-camera-config "
                           "and no capture or camera test");
        }
        // Never reached in practice (about 19 days at 60 frames per second):
        // the owner closes the window. Land and space loops both read it.
        state.options.timed_frames = 100'000'000U;
    }
    // --eawr-map-timed-frames (CI uses fewer on software Vulkan). The bound
    // keeps warmup plus timed frames inside uint32 frame counters.
    if (state.options.timed_frames == 0 || state.options.timed_frames > 100'000'000U) {
        return state.fail_ready("map timed frames must be in [1, 100000000]");
    }
    if (state.options.particle_frames == 0 || state.options.particle_capacity == 0) {
        return state.fail_ready("particle frames and capacity must be positive");
    }
    const bool fog_requested = !state.fog_paths.empty() || !state.fog_expected_hashes.empty()
        || state.fog_team || state.fog_revision || state.fog_tick
        || state.fog_paint_requested || state.fog_inject_input || !state.fog_paint_evidence.empty();
    if (state.fog_conflict_test && (!fog_requested || !state.populate || state.options.capture_path.empty())) {
        return state.fail_ready("--eawr-fog-conflict-test requires a populated fixed fog capture");
    }
    if (!state.space_fog_admit.empty() && !fog_requested) {
        return state.fail_ready("--eawr-space-fog-admit requires the fog grid arguments");
    }
    if (state.effect_animation_idle() && fog_requested) {
        // Fog evidence binds one resource per emitter; generations and drains
        // of an owner would need per-generation evidence, which is not built.
        return state.fail_ready("--eawr-map-effect-animation idle is not supported with fog");
    }
    if (state.effect_animation_idle() && !state.populate) {
        return state.fail_ready("--eawr-map-effect-animation idle requires --eawr-populate");
    }
    if (state.effect_animation_idle() && !state.options.map_effects) {
        // Nothing would be spawned or verified: refuse instead of reporting
        // owners that never ran.
        return state.fail_ready("--eawr-map-effect-animation idle requires --eawr-map-effects on");
    }
    if (fog_requested) {
        if (state.fog_paths.empty() || !state.fog_team || !state.fog_revision || !state.fog_tick
            || state.fog_expected_hashes.size() != state.fog_paths.size()) {
            return state.fail_ready("fog requires each --eawr-fog-grid with --eawr-fog-sha256, plus --eawr-fog-team, --eawr-fog-revision and --eawr-fog-tick");
        }
        if (state.fog_paint_requested && !state.options.capture_path.empty()) {
            return state.fail_ready("--eawr-fog-paint contradicts fixed --eawr-capture");
        }
        if (!state.fog_paint_evidence.empty()
            && (!state.options.capture_path.empty() || state.fog_paint_requested)) {
            return state.fail_ready("--eawr-fog-paint-evidence manages painting and requires no fixed capture");
        }
        std::string fog_error;
        state.fog = FogMode::load(state.fog_paths, *state.fog_team, *state.fog_tick, fog_error);
        if (!state.fog) return state.fail_ready(fog_error);
        for (std::size_t i = 0; i < state.fog_expected_hashes.size(); ++i) {
            if (state.fog_expected_hashes[i] != state.fog->sources()[i].sha256) {
                return state.fail_ready("fog source SHA-256 mismatch: " + ViewerPath::utf8(state.fog_paths[i]));
            }
        }
        if (state.fog->source().find(*state.fog_team)->revision() != *state.fog_revision) {
            return state.fail_ready("selected fog grid revision does not match --eawr-fog-revision");
        }
        if (!state.options.capture_path.empty()) state.fog->lock_capture();
        else if (state.fog_paint_requested) static_cast<void>(state.fog->set_painting(true));
    }
    if (!lighting_argument.empty()) {
        const auto parsed = lighting::parse_policy(lighting_argument);
        if (!parsed) return state.fail_ready("--eawr-lighting must be sh, hemisphere or off");
        state.policy = *parsed;
    }
    if (!shadows_argument.empty()) {
        if (shadows_argument != "on" && shadows_argument != "off") return state.fail_ready("--eawr-shadows must be on or off");
        state.shadows = shadows_argument == "on";
    }
    if (!bloom_argument.empty()) {
        if (bloom_argument != "on" && bloom_argument != "off") return state.fail_ready("--eawr-bloom must be on or off");
        state.bloom = bloom_argument == "on";
    }
    if (!environment_argument.empty()) {
        if (environment_argument != "default" && environment_argument != "map") {
            return state.fail_ready("--eawr-environment must be default or map");
        }
        state.environment_choice = environment_argument;
    }
    if (state.shadows && state.policy == lighting::Policy::off) {
        return state.fail_ready("--eawr-shadows on needs a lighting policy: shadows are received by the lit adapters");
    }
    // #307: bloom on an unlit debug image (full-bright textures) means nothing,
    // so without a lighting policy the default is no bloom.
    if (state.policy == lighting::Policy::off) {
        if (bloom_argument == "on") return state.fail_ready("--eawr-bloom on needs a lighting policy: an unlit image does not bloom");
        state.bloom_skipped_unlit = state.bloom;
        state.bloom = false;
    }

    return true;
}

bool MapMode::State::mount_ready_content(Node3D& host, assets::ObjectTypeCatalog& placement_catalog, std::string& catalog_failure,
                                         const bool defer_placement_catalog) {
    State& state = *this;
    std::vector<vfs::LayerRoot> roots;
    if (state.options.content) {
        const auto& content = *state.options.content;
        state.filesystem = content.filesystem;
        state.catalog = content.catalog;
        state.profile = content.profile;
        state.layers = content.layers;
        state.shader_generation = content.shader_generation;
        state.shader_receipt = content.shader_receipt;
        if (!defer_placement_catalog) placement_catalog = assets::object_type_catalog(*state.catalog);
    } else {
        // The installed layers select the default; an explicit profile keeps the
        // base-game corpus available for regression fixtures.
        const auto folders = mods::game_folders(state.options.game_root);
        const std::filesystem::path expansion = folders.expansion / "Data";
        const std::filesystem::path base = folders.base / "Data";
        if (!std::filesystem::is_directory(base)) {
            return state.fail_ready("map mode requires an installation with GameData/Data");
        }
        state.profile = state.options.profile.empty() ? (!state.options.mod_root.empty()
            ? "remake" : std::filesystem::is_directory(expansion) ? "foc" : "eaw")
            : state.options.profile;
        if (state.profile != "eaw" && state.profile != "foc" && state.profile != "remake") {
            return state.fail_ready("--eawr-profile must be eaw, foc or remake");
        }
        if (state.profile == "remake") {
            if (state.options.mod_root.empty()) return state.fail_ready("the Remake profile requires --eawr-mod-root");
            if (!std::filesystem::is_directory(expansion)) {
                return state.fail_ready("the Remake profile requires corruption/Data");
            }
            for (const auto& layer : eawr::vfs::mod_chain_roots(state.options.mod_root)) roots.push_back(layer);
            roots.emplace_back("expansion", expansion);
            roots.emplace_back("base", base);
        } else {
            if (state.profile == "foc") {
                if (!std::filesystem::is_directory(expansion)) return state.fail_ready("the FoC profile requires corruption/Data");
                roots.emplace_back("expansion", expansion);
            }
            roots.emplace_back("base", base);
        }
        std::vector<vfs::MountSpec> specs;
        mount_revised_layer(roots);
        auto chain = vfs::resolve_manifest_chain(roots);
        if (!chain) return state.fail_ready(core::format_diagnostic(chain.error()));
        for (auto& manifest : chain.value()) {
            state.layers.push_back(manifest.mount.layer_id);
            specs.push_back(std::move(manifest.mount));
        }
        auto mounted_filesystem = vfs::Vfs::mount(specs);
        if (!mounted_filesystem) return state.fail_ready(core::format_diagnostic(mounted_filesystem.error()));
        state.filesystem = std::make_shared<const vfs::Vfs>(std::move(mounted_filesystem.value()));

        // The catalog is needed because a TED skydome field names an XML object,
        // not an art file. A catalog that cannot load is a recorded diagnostic, not
        // a silently skipped skydome.
        const data::Profile catalog_profile = state.profile == "remake" ? data::Profile::remake
            : state.profile == "foc" ? data::Profile::foc : data::Profile::eaw;
        data::LoadOptions load_options;
        load_options.parse_unregistered_xml = false;
        load_options.parallel_reads = game_data_volumes_solid_state(ViewerPath::utf8(state.options.game_root),
            ViewerPath::utf8(state.options.mod_root));
        if (auto loaded = data::load_catalog(*state.filesystem, catalog_profile, load_options)) {
            publish_viewer_load_notes(std::move(loaded.value().notes), state.layers);
            // Map mode also runs on partial synthetic trees, so a failed registry does not stop it, but it is
            // never silent (R-10, R-13, C-06).
            if (!loaded.value().health.clean()) {
                UtilityFunctions::printerr(String::utf8((std::string(loaded.value().health.failed() ? "EAWR catalog load FAILED: " : "EAWR catalog load: ")
                    + data::describe_load_health(loaded.value().health)).c_str()));
            }
            placement_catalog = assets::object_type_catalog(loaded.value().catalog);
            state.catalog = std::make_shared<const data::Catalog>(std::move(loaded.value().catalog));
        } else {
            catalog_failure = core::format_diagnostic(loaded.error());
        }
    }
    const bool shaders_settled = state.options.content && (state.shader_generation || state.options.content->shaders_settled);
    if (const auto policy = shaders_settled ? scene::TranslationPolicy::off : requested_shader_policy(); policy != scene::TranslationPolicy::off) {
        if (roots.empty()) {
            // Reused catalog content can originate outside the setup screen.
            // Reconstruct only contributor metadata; the effective VFS stays pinned.
            const auto& content = *state.options.content;
            const auto& game_root = content.game_root.empty() ? state.options.game_root : content.game_root;
            const auto& mod_root = content.mod_root.empty() ? state.options.mod_root : content.mod_root;
            if (state.profile == "remake") roots = vfs::mod_chain_roots(mod_root);
            const auto folders = mods::game_folders(game_root);
            if (state.profile != "eaw") roots.emplace_back("expansion", folders.expansion / "Data");
            roots.emplace_back("base", folders.base / "Data");
            mount_revised_layer(roots);
        }
        if (!state.options.shaders) state.options.shaders = std::make_shared<GodotShaderCache>();
        ShaderActivationOwner owner;
        auto started = begin_mod_shaders(owner, *state.filesystem, roots, state.profile, host, state.options.shaders,
            select_mod_shaders(policy, *state.filesystem));
        if (!started) UtilityFunctions::printerr(String::utf8(core::format_diagnostic(started.error()).c_str()));
        else {
            while (!owner.step(1U)) {}
            state.shader_generation = owner.generation();
            state.shader_receipt = owner.receipt();
            if (const auto& report = owner.report(); report && report->note)
                UtilityFunctions::printerr(String::utf8(report->note->text.c_str()));
        }
    }

    const auto* saved_mesh_settings = ActiveSettings::get();
    const auto mesh_detail = eawr::viewer::mesh_detail_setting(*state.filesystem,
        saved_mesh_settings ? saved_mesh_settings->video.detail_level : 3);
    apply_texture_detail(eawr::viewer::texture_mip_levels(*state.filesystem));
    if (mesh_detail) state.mesh_detail = *mesh_detail;
    else UtilityFunctions::printerr("EAWR load note: MeshDetail unavailable; project fallback uses the most detailed level");
    if (MemoryAttribution::enabled()) scene::VfsAssetCache::enable_owner_census(*state.filesystem, !state.options.content);
    startup_trace.model_cache(state.filesystem);
    return true;
}

bool MapMode::State::activate_land_camera(Node3D& host, const assets::Map& map, eawr::viewer::MapCameraSource source) {
    State& state = *this;
    state.map_camera_config_sha256 = source.config_sha256;
    state.map_camera_bindings_sha256 = source.bindings_sha256;
    state.map_camera_tactical_xml_sha256 = source.tactical_xml_sha256;
    state.map_camera_gameconstants_xml_sha256 = source.gameconstants_xml_sha256;
    state.map_camera_constant_sources = std::move(source.provenance);
    state.map_camera_constant_overrides = std::move(source.overrides);
    const auto viewport = host.get_viewport()->get_visible_rect().size;
    const std::uint32_t width = state.options.capture_path.empty()
        ? static_cast<std::uint32_t>(eawr::viewer::camera_input::whole_viewport_extent(viewport.x))
        : state.camera.width;
    const std::uint32_t height = state.options.capture_path.empty()
        ? static_cast<std::uint32_t>(eawr::viewer::camera_input::whole_viewport_extent(viewport.y))
        : state.camera.height;
    auto* display = DisplayServer::get_singleton();
    auto bridge = std::make_unique<eawr::viewer::MapCameraBridge>(
        display && display->window_is_focused());
    if (map.terrain) {
        // Location_Follows_Terrain: the same samples terrain::build meshes.
        eawr::viewer::TerrainGround ground{map.terrain->width, map.terrain->height,
            map.terrain->cell_spacing, {}};
        ground.heights.reserve(map.terrain->samples.size());
        for (const auto& sample : map.terrain->samples) {
            ground.heights.push_back(static_cast<float>(
                static_cast<double>(sample.height_sample) * map.terrain->height_scale));
        }
        bridge->set_ground(std::move(ground));
    }
    const std::optional<camera::TacticalFrame> fixed = state.options.capture_path.empty()
        ? std::nullopt : std::optional<camera::TacticalFrame>(camera_frame(state.camera));
    if (auto active = bridge->activate(std::move(source.config),
            std::move(source.constants), source.bindings_json, width, height, fixed);
        !active) {
        return state.fail_ready(core::format_diagnostic(active.error()));
    }
    state.camera = render_camera(bridge->frame());
    state.map_camera_initial_frame = state.camera;
    state.map_camera = std::move(bridge);
    state.map_camera_host = &host;
    if (fixed || !(state.options.interactive || state.map_camera_selftest || state.map_free_selftest)) {
        // Keep the render target at the capture identity while the real
        // host window is resized: by the locked graphical probe, or by a
        // window manager (FancyZones snaps a new window into its zone)
        // under an unlocked probe, which then never sees a resize. Only an
        // interactive run and an unlocked self-test, whose subject is
        // following real resizes, draw at the window size.
        pin_capture_viewport(*host.get_window(), width, height);
    }
    host.set_process_input(true);
    host.set_process_unhandled_input(true);
    return true;
}

bool MapMode::State::configure_ready_camera(Node3D& host, const assets::Map& map, const terrain::Mesh& mesh, const assets::Vec3f& minimum, const assets::Vec3f& maximum) {
    State& state = *this;
    if (!state.options.capture_path.empty()) {
        // The host pinned this viewport at startup, before a window manager can resize it.
        const Vector2 viewport = host.get_viewport()->get_visible_rect().size;
        state.camera.width = static_cast<std::uint32_t>(eawr::viewer::camera_input::whole_viewport_extent(viewport.x));
        state.camera.height = static_cast<std::uint32_t>(eawr::viewer::camera_input::whole_viewport_extent(viewport.y));
    }
    const float centre_x = (minimum.x + maximum.x) * 0.5F;
    const float centre_z = (minimum.z + maximum.z) * 0.5F;
    const float extent_x = std::abs(maximum.x - minimum.x);
    const float extent_z = std::abs(maximum.z - minimum.z);
    const float aspect = static_cast<float>(state.camera.width)
        / static_cast<float>(state.camera.height);
    // Fit the larger extent into 70% of the frame so the whole map, and a
    // margin of background, are both inside the capture.
    constexpr float fill = 0.70F;
    const float half_height_world = std::max(
        extent_z * 0.5F / fill, (extent_x * 0.5F / fill) / aspect);
    const float half_fov = state.camera.vertical_fov_degrees * 0.5F * 3.14159265F / 180.0F;
    const float distance = half_height_world / std::tan(half_fov);
    state.camera.target = {centre_x, 0.0F, centre_z};
    state.camera.eye = {centre_x, distance, centre_z};
    // Looking straight down needs an up vector that is not the view direction.
    state.camera.up = {0.0F, 0.0F, -1.0F};
    state.camera.near_plane = std::max(1.0F, distance * 0.01F);
    state.camera.far_plane = distance * 8.0F;
    state.footprint_half_height = (extent_z * 0.5F) / half_height_world;
    state.footprint_half_width = (extent_x * 0.5F) / (half_height_world * aspect);

    // P1-06 #27 default framing: the Land_Mode tactical view at the skirmish
    // start when the effective VFS carries the XML camera constants. The
    // top-down overview above stays for `--eawr-map-view overview`, for a map
    // camera config (which frames itself) and when the constants are absent.
    if (state.requested_view == "overview") {
        state.camera_view_cause = "requested";
    } else if (!state.map_camera_config_path.empty() && state.options.capture_path.empty()) {
        state.camera_view_cause = "a map camera config frames the view";
    } else {
        auto tactical_view = land_look::tactical_default(*state.filesystem, map, mesh,
            state.camera.width, state.camera.height,
            {state.requested_zoom, state.requested_yaw, state.requested_target});
        if (tactical_view) {
            state.camera = tactical_view.value().camera;
            state.tactical = std::move(tactical_view.value());
            state.camera_view = "tactical";
            state.camera_view_cause = "default";
            // No single terrain footprint: the whole frame is the view.
            state.footprint_half_width = 1.0F / 0.85F;
            state.footprint_half_height = 1.0F / 0.85F;
        } else if (state.requested_view == "tactical") {
            return state.fail_ready("--eawr-map-view tactical: " + core::format_diagnostic(tactical_view.error()));
        } else {
            state.camera_view_cause = "tactical constants unavailable: "
                + core::format_diagnostic(tactical_view.error());
        }
    }

    if (!state.map_camera_config_path.empty()) {
        std::string camera_failure;
        auto source = state.load_map_camera(camera::Mode::land, camera_failure);
        if (!source) return state.fail_ready(camera_failure);
        if (!state.activate_land_camera(host, map, std::move(*source))) return false;
    } else if (!state.options.interactive || state.live_options.fixture.empty()) {
        // Fixed map probes retain their capture identity. An interactive land battle
        // activates its camera after the local player's starting roster is prepared.
        pin_capture_viewport(*host.get_window(), state.camera.width, state.camera.height);
    }

    // The renderer reads back the last drawn frame, so the capture camera has
    // to be live before the timed window rather than only at capture time;
    // otherwise the image returned was drawn with the previous camera.
    state.renderer->set_camera(state.camera);

    return true;
}

bool MapMode::State::prepare_ready_particles(Node3D& host, const assets::Map& map) {
    State& state = *this;
    const bool has_admitted_attached = std::any_of(state.attached_plan.records.begin(),
        state.attached_plan.records.end(), [](const particles::MapEffectRecord& record) {
            return record.status == particles::MapEffectStatus::admitted;
        });
    if (state.populate && state.options.map_effects && state.scene
        && (state.scene->count(scene::Cause::model_particle_system) != 0
            || state.scene->count(scene::Cause::model_not_in_vfs) != 0 || has_admitted_attached)) {
        if ((state.scene->count(scene::Cause::model_particle_system) != 0 || has_admitted_attached)
            && static_cast<std::uint64_t>(state.options.particle_frames)
                >= static_cast<std::uint64_t>(state.options.warmup_frames)
                    + state.options.timed_frames) {
            return state.fail_ready("map particle frames must be less than warmup plus timed frames "
                "to leave a rendered frame before capture");
        }
        if (!state.attached_animation_failure.empty()) return state.fail_ready(state.attached_animation_failure);
        state.particles = std::make_unique<MapParticleProvider>(host, *state.filesystem,
            state.fog ? state.renderer.get() : nullptr, state.fog ? &*state.fog : nullptr);
        // A player's battle goes on without an effect its mod cannot supply; a capture stays strict (#12302: every point is
        // admitted now, so one broken effect far down the map would otherwise end the load).
        const bool live_battle = !state.live_options.fixture.empty();
        state.particles->set_drop_unpreparable(live_battle);
        state.particles->set_live(live_battle && !state.fog);
        state.particles->set_real_time(state.options.interactive);
        // Under an explicit total, ordinary placements get what the attached allocation and its drain headroom leave; the
        // headroom is 0 unless idle owners exist. Otherwise they share their own reserve, and each may grow to what its
        // data asks for while the map's protection limit has room.
        const std::size_t attached_total = state.attached_plan.allocated_capacity + state.attached_drain_headroom;
        std::size_t ordinary = state.options.particle_capacity;
        std::size_t growth = 0;
        if (state.options.particle_capacity_explicit) {
            ordinary -= attached_total;
        } else {
            ordinary = std::max<std::size_t>(ordinary, state.scene->count(scene::Cause::model_particle_system));
            growth = particles::land_map_particles_left(ordinary + attached_total);
        }
        const bool prepared = state.particles->prepare(map, *state.scene, state.options.particle_seed,
            static_cast<std::uint32_t>(ordinary), growth);
        const bool attached_prepared = state.particles->prepare_attached(state.attached_plan, *state.scene,
            state.effect_animation_idle() ? &state.attached_owners : nullptr);
        if (!prepared || !attached_prepared) {
            return state.fail_ready("one or more map particle placements failed; identities and causes are in map_particles");
        }
        std::vector<core::LoadNote> notes;
        const std::string layer = state.map_layer_id();
        for (const particles::MapEffectPointsLoss& loss : state.particles->losses())
            if (auto note = particles::map_effect_points_note(state.options.map_path, layer, loss))
                notes.push_back(std::move(*note));
        if (!notes.empty()) publish_viewer_load_notes(std::move(notes), {}, true);
    }

    return true;
}

namespace {
// The threads one load step's mip-chain re-encode may use on the main thread (assets::ChainParallelism), and the terrain
// layers made at once on the worker that prepares them: half the logical cores, at most four, because the loader's own
// read-ahead readers run beside them.
[[nodiscard]] unsigned main_thread_chain_threads() noexcept {
    static const unsigned threads = std::clamp(std::thread::hardware_concurrency() / 2U, 1U, 4U);
    return threads;
}
} // namespace

struct MapMode::State::ReadyLoad final {
    struct PreparedMap final {
        std::vector<std::byte> bytes;
        std::optional<assets::Map> map;
        std::string hash;
        std::string failure;
    };
    // This context is shared by the ordered callbacks, never by gameplay frames.
    // Keep the model-load scope before the map so it outlives all parsed inputs.
    struct ReadyContext final {
        MapMode& mode;
        Node3D& host;
        State& state;
        std::string lighting_argument;
        std::string shadows_argument;
        std::string environment_argument;
        std::string bloom_argument;
        std::string fog_argument_error;
        assets::ObjectTypeCatalog catalog;
        std::string catalog_failure;
        std::unique_ptr<scene::VfsAssetCache::ModelLoadScope> model_load;
        std::vector<std::byte> map_bytes;
        std::optional<assets::Map> map;
        std::future<PreparedMap> map_job;
        std::unique_ptr<LiveSessionView> land_session;
        std::future<std::pair<bool, std::string>> land_bindings_job;
        std::future<std::pair<bool, std::string>> land_session_job;
        std::future<core::Result<terrain::Mesh>> terrain_job;
        std::optional<terrain::Mesh> terrain_mesh;
        land_look::TextureLookup land_texture;
        land_look::TextureLookup sky_texture;
        // The terrain blend map and the worker that prepares its textures (declared after what the worker reads).
        std::optional<terrain::BlendMap> land_blend;
        std::future<core::Result<land_look::PreparedTerrainBlend>> land_blend_job;
        std::optional<MaterialDescription> land_material;
        std::optional<assets::Vec3f> land_fog_rgb;
        std::optional<assets::Texture> land_unused_texture;
        std::vector<sim::RenderInstance> land_instances;
        sim::AssetId land_next_asset{1};
        sim::EntityId land_next_entity{1};
        EnqueueLoadStep enqueue;
        bool incremental{};
        // The object type catalog is built by the map worker (mount_ready_content left it empty).
        bool catalog_deferred{};

        ReadyContext(MapMode& owner, Node3D& node, State& value, EnqueueLoadStep queue, bool sliced)
            : mode(owner), host(node), state(value), lighting_argument(value.options.lighting),
              shadows_argument(value.options.shadows), environment_argument(value.options.environment),
              enqueue(std::move(queue)), incremental(sliced) {}
    };
    using Job = LoadJob<ReadyContext>;
    static bool poll_map(ReadyContext& context) {
        if (context.map_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            context.enqueue([&context] { return poll_map(context); });
            wait_load_worker();
            return true;
        }
        try {
            auto prepared = context.map_job.get();
            if (!prepared.map) return context.state.fail_ready(std::move(prepared.failure));
            context.map_bytes = std::move(prepared.bytes);
            context.map = std::move(prepared.map);
            context.state.map_hash = std::move(prepared.hash);
            if (context.state.options.attract) MenuTimeline::mark("attract_load_map");
            return true;
        } catch (const std::exception& error) {
            return context.state.fail_ready(std::string("map preparation failed: ") + error.what());
        }
    }
    static bool poll_terrain(ReadyContext& context) {
        if (context.terrain_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            context.enqueue([&context] { return poll_terrain(context); });
            wait_load_worker();
            return true;
        }
        try {
            auto built = context.terrain_job.get();
            if (!built) return context.state.fail_ready(core::format_diagnostic(built.error()));
            context.terrain_mesh.emplace(std::move(built.value()));
            return true;
        } catch (const std::exception& error) {
            return context.state.fail_ready(std::string("terrain preparation failed: ") + error.what());
        }
    }
    // A map whose relief textures were refused draws its ground without them, before the material is chosen.
    static void note_ground_relief(State& state) {
        const auto& blend = state.terrain_blend;
        const bool refused = !blend.relief_refused.empty();
        if (!refused && (blend.reliefs == 0 || blend.relief_blocks || state.ground_relief_unpacked)) return;
        core::LoadNote note;
        note.code = refused ? "EAWR-LOAD-1250" : "EAWR-LOAD-1251";
        note.classification = core::LoadCategory::unknown_degrade;
        note.action = core::LoadAction::runtime_degraded;
        note.phase = core::LoadPhase::runtime;
        note.object = "ground relief";
        note.message = refused ? "the relief textures were refused, the ground is drawn without relief: " + blend.relief_refused
            : "too many of the " + std::to_string(blend.reliefs) + " relief textures would have to be compressed while the map loads; "
                "they stay unpacked and take four times the graphics memory";
        publish_viewer_load_notes({std::move(note)}, {}, true);
        if (refused) state.ground_relief = false;
    }
    // The terrain material and its surface steps, once the blend's bindings exist: the rest of the composition step that makes them.
    static bool finish_terrain_blend(ReadyContext& context, std::vector<MaterialBinding> bindings) {
        auto& state = context.state;
        const terrain::Mesh& mesh = *context.terrain_mesh;
        note_ground_relief(state);
        if (state.land_fog) {
            context.land_fog_rgb = land_look::land_fog_colour(*state.filesystem);
            if (!context.land_fog_rgb) {
                UtilityFunctions::printerr("EAWR load note: missing or invalid LandFOWColor, retaining black fog");
                context.land_fog_rgb = assets::Vec3f{};
            }
            bindings.push_back({"eawr_land_fog_rgb", *context.land_fog_rgb});
        }
        if (state.cloud_readers && state.cloud_readers->reads("TerrainRenderBump.fx"))
            bindings.push_back({std::string(cloud_layer_source::switch_name), 1.0F});
        MaterialDescription terrain_material{
            .schema_version = MaterialDescription::current_schema_version,
            .route = MaterialRoute::modern_spatial,
            .pass = RenderPass::opaque,
            .program = state.terrain_material_program(),
            .technique = {},
            .pass_name = {},
            .bindings = std::move(bindings),
        };
        // Every surface draws the same blended material; its own texture is unused.
        context.land_material.emplace(std::move(terrain_material));
        context.land_unused_texture.emplace(untextured_texel());
        if (context.incremental) {
            for (std::size_t chunk = 0; chunk < mesh.chunks.size(); ++chunk) {
                for (std::size_t surface = 0; surface < mesh.chunks[chunk].surfaces.size(); ++surface) {
                    context.enqueue([&context, chunk, surface] {
                        const auto& terrain = *context.terrain_mesh;
                        return context.state.upload_terrain_surface(terrain, terrain.chunks[chunk],
                            terrain.chunks[chunk].surfaces[surface], *context.land_material,
                            *context.land_unused_texture, context.land_instances,
                            context.land_next_asset, context.land_next_entity);
                    });
                }
            }
            context.enqueue([&context] {
                return !context.land_instances.empty() || context.state.fail_ready("terrain produced no uploaded surface");
            });
            return true;
        }
        return state.upload_terrain_surfaces(mesh, *context.land_material, *context.land_unused_texture,
            context.land_instances, context.land_next_asset, context.land_next_entity);
    }
    static bool poll_land_blend(ReadyContext& context) {
        if (context.land_blend_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            context.enqueue([&context] { return poll_land_blend(context); });
            wait_load_worker();
            return true;
        }
        try {
            auto prepared = context.land_blend_job.get();
            if (!prepared) return context.state.fail_ready(core::format_diagnostic(prepared.error()));
            auto bindings = land_look::register_prepared_terrain_blend(*context.state.renderer, prepared.value(),
                context.state.terrain_blend, context.state.ground_relief_refusal);
            if (!bindings) return context.state.fail_ready(core::format_diagnostic(bindings.error()));
            return finish_terrain_blend(context, std::move(bindings.value()));
        } catch (const std::exception& error) {
            return context.state.fail_ready(std::string("terrain blend preparation failed: ") + error.what());
        }
    }
    static bool poll_land_session(ReadyContext& context) {
        if (context.land_session_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            context.enqueue([&context] { return poll_land_session(context); });
            wait_load_worker();
            return true;
        }
        try {
            auto [prepared, error] = context.land_session_job.get();
            if (!prepared || !context.land_session->start(error)) return context.state.fail_ready(std::move(error));
            context.state.live_session = std::move(context.land_session);
            context.state.load_report(presentation::ui::load_stage_session, 1, 1);
            return true;
        } catch (const std::exception& error) {
            return context.state.fail_ready(std::string("land session preparation failed: ") + error.what());
        }
    }
    static bool launch_land_session(ReadyContext& context) {
        try {
            auto* session = context.land_session.get();
            auto filesystem = context.state.filesystem;
            const auto* catalog = &*context.state.catalog;
            const auto path = context.state.options.map_path;
            context.land_session_job = std::async(std::launch::async, [session, filesystem, catalog, path] {
                std::string error;
                const bool ready = session->prepare(*filesystem, *catalog, path, error);
                return std::make_pair(ready, std::move(error));
            });
        } catch (const std::exception& error) {
            return context.state.fail_ready(std::string("land session worker failed: ") + error.what());
        }
        context.enqueue([&context] { return poll_land_session(context); });
        return true;
    }
    static bool poll_land_bindings(ReadyContext& context) {
        if (context.land_bindings_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            context.enqueue([&context] { return poll_land_bindings(context); });
            wait_load_worker();
            return true;
        }
        try {
            auto [read_ok, text] = context.land_bindings_job.get();
            context.land_session->stage_land_bindings(read_ok, std::move(text));
            return launch_land_session(context);
        } catch (const std::exception& error) {
            return context.state.fail_ready(std::string("land bindings preparation failed: ") + error.what());
        }
    }
    Job job;
    ReadyLoad(MapMode& owner, Node3D& node, State& value, bool incremental)
        : job(std::make_unique<ReadyContext>(owner, node, value, [this](LoadStep step) {
              job.append([step = std::move(step)](ReadyContext&) { return step(); });
          }, incremental), {
        [](ReadyContext& context) {
            auto& state = context.state;
            TextureCensusJournal::snapshot("battle_load_start");
            startup_trace.report_path(state.options.report_path);
            state.parse_ready_arguments(context.lighting_argument, context.shadows_argument,
                context.environment_argument, context.bloom_argument, context.fog_argument_error);
            const bool ready = state.configure_ready_options(context.lighting_argument, context.shadows_argument,
                context.environment_argument, context.bloom_argument, context.fog_argument_error);
            if (ready && state.options.attract) MenuTimeline::mark("attract_load_options");
            return ready;
        },
        [](ReadyContext& context) {
            auto& state = context.state;
            // The sliced load builds the object type catalog on the map worker (it is only read after that worker is joined).
            if (!state.mount_ready_content(context.host, context.catalog, context.catalog_failure, context.incremental)) return false;
            context.catalog_deferred = context.incremental && state.options.content;
            // The chat window shows lines in the match's own content (its dialog, fonts, colours), so it takes the mounted filesystem:
            // handed over before this step it held none and never built (owner 12-03, skirmish MP). It builds nothing until the
            // match's chat hub exists.
            // DC-7 #8374: a watched replay shows the cheat announcements in the same window (its hub is local-only).
            if ((state.options.setup && state.options.lan) || !state.options.replay_input.empty()) EawrMatchChat::ensure(state.filesystem, {});
            context.model_load = std::make_unique<scene::VfsAssetCache::ModelLoadScope>(*state.filesystem);
            // Bound the strong cache from the first decode instead of only at the end of load. A galactic battle load
            // keeps the cache unbounded: the call is ignored while the load scope above is open.
            scene::VfsAssetCache(*state.filesystem).begin_model_load(
                eawr::viewer::battle_model_load_budget(state.model_cache_load_budget_override));
            if (state.options.attract) MenuTimeline::mark("attract_load_content");
            return true;
        },
        [](ReadyContext& context) {
            auto& state = context.state;
            if (context.incremental) {
                try {
                    auto filesystem = state.filesystem;
                    const auto path = state.options.map_path;
                    auto* catalog = &context.catalog;
                    auto source = context.catalog_deferred ? state.catalog : std::shared_ptr<const data::Catalog>{};
                    context.map_job = std::async(std::launch::async, [filesystem, path, catalog, source] {
                        PreparedMap prepared;
                        if (source) *catalog = assets::object_type_catalog(*source);
                        auto bytes = filesystem->open(path);
                        if (!bytes) { prepared.failure = core::format_diagnostic(bytes.error()); return prepared; }
                        prepared.bytes = std::move(bytes.value());
                        prepared.hash = hash_bytes(prepared.bytes);
                        auto map = assets::load_map(*filesystem, path, *catalog);
                        if (!map) { prepared.failure = core::format_diagnostic(map.error()); return prepared; }
                        prepared.map.emplace(std::move(map.value()));
                        return prepared;
                    });
                } catch (const std::exception& error) {
                    return state.fail_ready(std::string("map worker failed: ") + error.what());
                }
                context.enqueue([&context] { return poll_map(context); });
                return true;
            }
            auto map_bytes = state.filesystem->open(state.options.map_path);
            if (!map_bytes) return state.fail_ready(core::format_diagnostic(map_bytes.error()));
            context.map_bytes = std::move(map_bytes.value());
            state.map_hash = hash_bytes(context.map_bytes);
            auto loaded_map = assets::load_map(*state.filesystem, state.options.map_path, context.catalog);
            if (!loaded_map) return state.fail_ready(core::format_diagnostic(loaded_map.error()));
            context.map.emplace(std::move(loaded_map.value()));
            if (state.options.attract) MenuTimeline::mark("attract_load_map");
            return true;
        },
        [](ReadyContext& context) {
            auto& state = context.state;
            const auto& map = *context.map;
            state.semantic_complete = map.semantic_complete;
            state.map_kind = !map.kind ? "unknown"
                : (*map.kind == assets::MapKind::land ? "land" : "space");
            state.environment_records = map.environments.size();
            if (state.environment_record_argument) {
                if (*state.environment_record_argument >= map.environments.size()) {
                    return state.fail_ready("--eawr-environment-record " + std::to_string(*state.environment_record_argument)
                        + ": the map declares " + std::to_string(map.environments.size()) + " environment records");
                }
                // The space view composes its sky, light and backdrop from record 0.
                if (map.kind == assets::MapKind::space && *state.environment_record_argument != 0) {
                    return state.fail_ready("--eawr-environment-record applies to land maps; the space view shows environment 0");
                }
                state.environment_record = *state.environment_record_argument;
            }
            if (map.kind == assets::MapKind::land) state.choose_start_light(map);
            if (state.environment_record < map.environments.size()) {
                state.environment_record_name = map.environments[state.environment_record].name.value_or("");
            }
            state.water_records = map.water_records.size();
            // #201: retail land and space battles bloom with the current environment's
            // parameters; the viewer's current environment is the selected record
            // (--eawr-environment-record, else the battle's pick, else 0).
            if (state.bloom) {
                state.scene_bloom = map.environments.empty()
                    ? lighting::bloom::SceneBloom{} : lighting::bloom::environment_bloom(map.environments[state.environment_record]);
            }

            // Water is composed with the terrain below (land_look::compose_water): an
            // approximate plane and river ribbons, never a TerrainWater technique.
            state.water_status = "absent";
            state.water_cause = "water is composed only for a land map";
            state.nebula_status = state.map_kind == "space"
                ? "classified_not_rendered" : "not_applicable";
            if (state.options.attract) MenuTimeline::mark("attract_load_environment");
            return true;
        },
        [](ReadyContext& context) {
            if (!context.incremental || context.map->kind == assets::MapKind::space) return true;
            const auto& state = context.state;
            // Leave invalid land options to the ordered validation below, before any terrain work.
            if (!state.space_camera.empty() || !state.space_control.empty() || state.space_place_object
                || !state.space_hardpoint_states.empty() || !state.space_place_at.empty()
                || (state.idle_offset && !state.populate) || !state.space_fog_admit.empty()
                || state.map_camera_terminal_release_test || state.map_camera_terminal_baseline_test) return true;
            try {
                context.terrain_job = std::async(std::launch::async, [&context] { return terrain::build(*context.map); });
            } catch (const std::exception& error) {
                return context.state.fail_ready(std::string("terrain worker failed: ") + error.what());
            }
            context.enqueue([&context] { return poll_terrain(context); });
            return true;
        },
        [](ReadyContext& context) {
            auto& state = context.state;
            auto& host = context.host;
            const auto& map = *context.map;
            const auto& catalog = context.catalog;
            const auto& catalog_failure = context.catalog_failure;
            // A kind-2 map has no terrain, and terrain::build rightly rejects it, so
            // composition branches on the validated kind instead: only the land path
            // below builds terrain, and a land map without terrain still fails there.
            if (map.kind == assets::MapKind::space) {
                if (state.options.attract) {
                    // Same first CRC candidate as read_start_inputs. Keep only the names, never a
                    // reference into the ready context, when the session moves to the load worker.
                    auto& names = state.live_options.attract_placement_names;
                    names.clear();
                    for (const auto& placement : map.placements) {
                        if (!placement.type_candidates.empty()) names.push_back(placement.type_candidates.front().logical_name);
                    }
                }
                const bool ready = state.ready_space(host, map, catalog, catalog_failure,
                    state.options.attract || context.incremental ? context.enqueue : EnqueueLoadStep{});
                return ready;
            }
            if (!state.space_camera.empty() || !state.space_control.empty()) {
                return state.fail_ready("--eawr-space-camera and --eawr-space-control apply only to a kind-2 (space) map");
            }
            if (state.space_place_object || !state.space_hardpoint_states.empty())
                return state.fail_ready("--eawr-space-place-object applies only to a kind-2 (space) map");
            if (!state.space_place_at.empty()) return state.fail_ready("--eawr-space-place-at applies only to a kind-2 (space) map");
            if (state.idle_offset && !state.populate) return state.fail_ready("--eawr-map-idle-offset requires --eawr-populate");
            if (!state.space_fog_admit.empty()) {
                return state.fail_ready("--eawr-space-fog-admit applies only to a kind-2 (space) map");
            }
            if (!state.live_options.fixture.empty() && !state.live_options.reveal) {
                if (state.fog) return state.fail_ready("live land fog cannot use a synthetic map grid");
                state.land_fog.emplace();
            }
            if (state.map_camera_terminal_release_test) {
                return state.fail_ready("--eawr-map-camera-terminal-release-test applies only to a space map");
            }
            if (state.map_camera_terminal_baseline_test) {
                return state.fail_ready("--eawr-map-camera-terminal-baseline-test applies only to a space map");
            }

            if (!context.terrain_mesh) {
                auto built = terrain::build(map);
                if (!built) return state.fail_ready(core::format_diagnostic(built.error()));
                context.terrain_mesh.emplace(std::move(built.value()));
            }
            const terrain::Mesh& mesh = *context.terrain_mesh;
            state.chunk_count = static_cast<std::uint32_t>(mesh.chunks.size());
            state.vertex_count = mesh.vertex_count;
            state.triangle_count = mesh.triangle_count;

            auto split_mark = std::chrono::steady_clock::now();
            const auto split = [&split_mark](const char* name) { // diagnostics: where this one step's time goes
                const auto now = std::chrono::steady_clock::now();
                if (MenuTimeline::enabled()) MenuTimeline::detail_add(std::string(name) + "="
                    + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - split_mark).count()) + "ms");
                split_mark = now;
            };
            state.renderer = std::make_unique<GodotRenderer>(host, state.options.shaders);
            // The staged load holds its next step while the identity pool is backed up (the job's gate, begin_ready).
            if (context.incremental) state.renderer->set_external_upload_backpressure(true);
            split("renderer");
            if (state.shader_receipt) state.renderer->set_battle_filters(state.shader_receipt->filters);
            install_mod_shaders(*state.renderer, state.shader_generation, state.filesystem);
            std::vector<std::string_view> ground_effects{"TerrainRenderBump.fx", "TerrainFogOfWar.fx"};
            if (const auto plane = terrain::water_plane(map)) ground_effects.push_back(land_look::water_effect(plane->family));
            install_fog_curves(*state.renderer, *state.filesystem, ground_effects);
            state.renderer->set_texture_loader([filesystem = state.filesystem](const assets::Source& source) -> std::optional<assets::Texture> {
                auto loaded = reload_land_texture(*filesystem, source);
                if (!loaded) return std::nullopt;
                return std::move(loaded.value());
            });
            state.renderer->set_model_loader([filesystem = state.filesystem](const assets::Source& source) -> std::optional<assets::Model> {
                auto loaded = assets::load_model(*filesystem, source.logical_path);
                if (!loaded) return std::nullopt;
                return std::move(loaded.value());
            });
            split("shaders_loaders");
            startup_trace.renderer_probe(state.renderer->recipe_memory_probe());
            startup_trace.texture_census_probe(state.renderer->texture_census_probe());
            state.renderer->set_scene_bloom(state.scene_bloom);
            state.scene_bloom_applied = state.renderer->scene_bloom_active();
            state.water_drawn = land_look::drawn_water_look(state.water_look, terrain::water_plane(map));
            if (state.water_drawn == land_look::WaterLook::mirror) {
                auto mirror = land_look::mirror_for(*state.filesystem, map, catalog, state.water_mirror_edge);
                state.water_mirror_made = mirror ? std::clamp<std::uint32_t>(mirror->edge, 256U, 1024U) : 0; // LWD-14
                bool refused = mirror && !state.renderer->set_mirror(std::move(*mirror));
                if (mirror && state.water_refusal == land_look::WaterRefusal::picture) {
                    state.renderer->drop_mirror();
                    refused = true;
                }
                if (refused) {
                    // Water keeps its waves and ice its own rules, both without the picture.
                    state.water_drawn = land_look::cheaper_water_look(state.water_drawn, terrain::water_plane(map)->family);
                    state.water_mirror_made = 0;
                    publish_water_note("the graphics card refused the mirror picture, the plane is drawn without it (step "
                        + std::string(land_look::water_look_name(state.water_drawn)) + ")");
                }
            }
            if (state.fog) {
                // Land units use every accepted legacy family, so each gets a derived
                // fog stage (#28); the BatchMesh passes keep their fixed variants.
                const auto enabled = state.renderer->enable_fog({
                    .selection = {state.fog->stream(), state.fog->team()}, .derive_legacy_stages = true});
                if (!enabled) return state.fail_ready(core::format_diagnostic(enabled.error()));
                state.fog_renderer_stream = state.fog->stream();
                host.set_process_input(true);
                host.set_process_unhandled_input(true);
            }

            if (state.environment_choice == "map") {
                const bool read = state.environment_record < map.environments.size()
                    && state.read_light(map.environments[state.environment_record], true);
                if (!read) {
                    if (state.environment_record_argument) {
                        return state.fail_ready("--eawr-environment map: environment " + std::to_string(state.environment_record)
                            + " does not decode under the candidate mapping");
                    }
                    // No light of the map can be read: the battle still starts, under the default light (R-SEL-09).
                    UtilityFunctions::printerr("EAWR load note: the map has no environment record that can be read, using the default light");
                    state.environment_choice = "default";
                }
            }
            if (state.environment_choice != "map") {
                state.renderer->set_distance_fog(std::nullopt); // a default environment has no fog (never the last scene's)
                lighting::apply_light_scale(state.environment, viewer_light_scale(*state.filesystem));
            }
            if (state.policy != lighting::Policy::off) {
                // Set before any upload so legacy materials compile in the
                // shadow-receiving variant; the shadow distance is refined once the
                // capture camera is known.
                const lighting::Policy other = state.policy == lighting::Policy::sh
                    ? lighting::Policy::hemisphere : lighting::Policy::sh;
                state.configured_lighting = state.lighting_state(state.policy, 4096.0F);
                state.other_lighting = state.lighting_state(other, 4096.0F);
                state.renderer->set_lighting(state.configured_lighting);
            }

            split("environment_lighting");
            state.record_terrain_slots(mesh);
            split("terrain_slots");
            const auto land_texture_lookup = [&state](const bool environment) {
                return [&state, environment](const std::string_view declared) -> std::optional<assets::Texture> {
                    const auto resolved = probe_reference(*state.filesystem, "data/art/textures/", declared, texture_suffixes);
                    if (!resolved) return std::nullopt;
                    // LAND-6722: the sky dome and its clouds are environment textures; a single-level mod
                    // sky must get the same completed chain as the space sky (environment_texture.hpp).
                    auto decoded = environment ? load_environment_texture(*state.filesystem, *resolved)
                                               : assets::load_texture(*state.filesystem, *resolved);
                    if (!decoded) return std::nullopt;
                    // RGBA rows top-left where the decoder kept BGRA or bottom-left rows.
                    if (auto normal = space::normalize_texture(decoded.value())) return std::move(normal.value());
                    return std::move(decoded.value());
                };
            };
            context.land_texture = land_texture_lookup(false);
            context.sky_texture = land_texture_lookup(true);
            // Before the first upload: a material takes its cloud term when it is made.
            state.set_up_cloud_layer(context.land_texture);
            split("cloud_layer");
            auto blend = terrain::blend_map(map);
            split("blend_map");
            if (!blend) return state.fail_ready(core::format_diagnostic(blend.error()));
            if (context.incremental) {
                // The layer lookups, the cell and parameter textures and the layers' decompress, resize and mip chain
                // (seconds on a mod with large terrain layers) run on a worker; the step that follows registers them.
                context.land_blend.emplace(std::move(blend.value()));
                try {
                    context.land_blend_job = std::async(std::launch::async, [&context, relief = state.draws_ground_relief(),
                                                                               storage = state.relief_storage(), colours = state.ground_colours] {
                        const auto normals = relief ? terrain::corner_normals(*context.map) : std::vector<assets::Vec3f>{};
                        return land_look::prepare_terrain_blend(*context.land_blend, context.map->terrain->materials,
                            context.land_texture, main_thread_chain_threads(), normals, storage, colours);
                    });
                } catch (const std::exception& error) {
                    return state.fail_ready(std::string("terrain blend worker failed: ") + error.what());
                }
                context.enqueue([&context] { return poll_land_blend(context); });
                return true;
            }
            auto blend_bindings = land_look::register_terrain_blend(*state.renderer, blend.value(),
                map.terrain->materials, context.land_texture, main_thread_chain_threads(), state.terrain_blend,
                state.draws_ground_relief() ? terrain::corner_normals(map) : std::vector<assets::Vec3f>{}, state.relief_storage(),
                state.ground_relief_refusal, state.ground_colours);
            split("register_blend");
            if (!blend_bindings) return state.fail_ready(core::format_diagnostic(blend_bindings.error()));
            return finish_terrain_blend(context, std::move(blend_bindings.value()));
        },
        [](ReadyContext& context) {
            const auto& map = *context.map;
            if (map.kind == assets::MapKind::space) return true;
            auto& state = context.state;
            const auto& mesh = *context.terrain_mesh;
            auto& instances = context.land_instances;
            auto& next_asset = context.land_next_asset;
            auto& next_entity = context.land_next_entity;

            // MT-02 (docs/behaviour/texture-mip-upload.md), land water (legacy #6764): the water plane and the river, track and water-decoration
            // textures are sampled with linear mip filtering, so a single-level mod texture gets its chain completed
            // here, on the loading thread, once per water texture, while the map composes; never during the battle.
            // Plain box chain (the same kind as the environment textures); a complete chain or a format the generator
            // does not handle comes back as decoded. The terrain blend layers need nothing: the renderer keeps their top
            // level and regenerates the chain after resizing them to one edge.
            const land_look::TextureLookup water_lookup_texture = [&context](const std::string_view declared)
                -> std::optional<assets::Texture> {
                auto texture = context.land_texture(declared);
                if (texture) {
                    core::load_profile::Scope scope(core::load_profile::Phase::texture_chain_water);
                    assets::extend_mip_chain(*texture, assets::ChainKind::colour);
                }
                return texture;
            };
            // The header's approximate water plane and every authored terrain track.
            if (auto water = land_look::compose_water(*state.renderer, map, mesh, water_lookup_texture,
                    next_asset, next_entity, instances, state.policy != lighting::Policy::off,
                    state.water_capture_time,
                    state.fog.has_value(), context.land_fog_rgb,
                    state.cloud_readers ? &*state.cloud_readers : nullptr, state.water_drawn,
                    state.environment_record < map.environments.size()
                        ? land_look::sky_background(map.environments[state.environment_record]) : assets::Vec3f{0.3F, 0.3F, 1.0F},
                    state.water_refusal)) {
                state.water = std::move(water.value());
                if (!state.water.refused.empty()) {
                    publish_water_note("a program of the plane was refused, " + (state.water.look == land_look::WaterLook::stand_in
                        ? std::string("one even sheet is drawn") : "step " + std::string(land_look::water_look_name(state.water.look)) + " is drawn")
                        + " instead: " + state.water.refused);
                }
                // A cheaper step does not read the picture: its camera pass goes.
                if (state.water_drawn == land_look::WaterLook::mirror && state.water.look != land_look::WaterLook::mirror) {
                    state.renderer->drop_mirror();
                    state.water_mirror_made = 0;
                }
                state.water_drawn = state.water.look;
                state.water_status = state.water.status;
                state.water_cause = state.water.cause;
            } else {
                return state.fail_ready("water: " + core::format_diagnostic(water.error()));
            }

            state.compose_skydome(map, context.catalog, context.catalog_failure, context.sky_texture,
                                  next_asset, next_entity, instances);
            return true;
        },
        [](ReadyContext& context) {
            const auto& map = *context.map;
            auto& state = context.state;
            if (!context.incremental || map.kind == assets::MapKind::space || state.live_options.fixture.empty()) return true;
            if (!state.begin_land_session(context.host, map)) return false;
            context.land_session = std::make_unique<LiveSessionView>(state.live_options);
            if (state.live_options.land_bindings.empty()) return launch_land_session(context);
            try {
                const auto path = state.live_options.land_bindings;
                context.land_bindings_job = std::async(std::launch::async, [path] {
                    return LiveSessionView::read_land_bindings_text(path);
                });
            } catch (const std::exception& error) {
                return state.fail_ready(std::string("land bindings worker failed: ") + error.what());
            }
            context.enqueue([&context] { return poll_land_bindings(context); });
            return true;
        },
        [](ReadyContext& context) {
            const auto& map = *context.map;
            if (map.kind == assets::MapKind::space) return true;
            auto& state = context.state;
            auto& host = context.host;
            auto& instances = context.land_instances;
            auto& next_asset = context.land_next_asset;
            auto& next_entity = context.land_next_entity;

            // #6144: the land session first, so the static composition sees the start's removed records.
            if (!state.live_options.fixture.empty() && !state.ready_land_session(host, map)) return false;
            // A loaded battle holds the light it was saved with, whatever this start's seed draws.
            if (state.battle_light && state.live_session && !state.land_lights.empty()
                && state.live_session->land_light() != state.drawn_light) {
                state.drawn_light = state.live_session->land_light();
                if (const auto record = state.light_change.select(state.drawn_light)) state.change_light(*record, true);
            }
            if (state.land_fog) {
                const auto enabled = state.renderer->enable_fog({
                    .selection = {0, state.live_session->local_player()}, .derive_legacy_stages = true});
                if (!enabled) return state.fail_ready(core::format_diagnostic(enabled.error()));
            }
            if (!state.ready_land_population(map, instances, next_asset, next_entity, context.land_fog_rgb)) return false;
            if (context.incremental && state.live_session && !state.options.attract && !state.menu_handler) {
                state.plan_game_menu_prewarm(host);
            }
            return true;
        },
        [](ReadyContext& context) {
            const auto& map = *context.map;
            if (map.kind == assets::MapKind::space) return true;
            auto& state = context.state;
            auto& host = context.host;
            const auto& mesh = *context.terrain_mesh;
            auto& instances = context.land_instances;
            auto& next_asset = context.land_next_asset;
            auto& next_entity = context.land_next_entity;

            // A top-down camera makes the terrain footprint a known central rectangle,
            // so the evidence check tests where terrain drew rather than only that
            // something drew.
            const assets::Vec3f minimum = terrain::asset_to_render(mesh.bounds_min);
            const assets::Vec3f maximum = terrain::asset_to_render(mesh.bounds_max);
            if (!state.configure_ready_camera(host, map, mesh, minimum, maximum)) return false;
            if (state.shadows && state.live_options.fixture.empty()) state.shadow_ground = terrain::ground_heights(map);
            if (!state.prepare_ready_particles(host, map)) return false;
            if (!state.live_options.fixture.empty() && !state.ready_land_live(host, map, instances, next_asset, next_entity,
                    context.incremental ? &context.enqueue : nullptr)) return false;
            return true;
        },
        [](ReadyContext& context) {
            const auto& map = *context.map;
            auto& state = context.state;
            if (map.kind == assets::MapKind::space) {
                if (!state.space_finalize_pending) return true;
                state.space_finalize_pending = false;
                return state.finish_ready_space(true);
            }
            auto& host = context.host;
            const auto& mesh = *context.terrain_mesh;
            auto& instances = context.land_instances;
            const assets::Vec3f minimum = terrain::asset_to_render(mesh.bounds_min);
            const assets::Vec3f maximum = terrain::asset_to_render(mesh.bounds_max);
            if (state.policy != lighting::Policy::off) {
                // The shadow range covers the farthest terrain corner seen by the
                // capture camera. Cascades split by view depth: the tactical and live
                // cameras keep the land splits, while a top-down overview sees the
                // whole map at nearly one depth and gets one orthogonal map instead.
                const bool live_camera = state.map_camera && !state.map_camera->controller().capture_locked();
                if (state.camera_view != "tactical" && !live_camera) {
                    state.configured_lighting.shadow_layout = GodotRenderer::ShadowLayout::orthogonal;
                    state.other_lighting.shadow_layout = GodotRenderer::ShadowLayout::orthogonal;
                }
                float farthest = 0.0F;
                for (const float x : {minimum.x, maximum.x}) {
                    for (const float y : {minimum.y, maximum.y}) {
                        for (const float z : {minimum.z, maximum.z}) {
                            const float dx = x - state.camera.eye[0];
                            const float dy = y - state.camera.eye[1];
                            const float dz = z - state.camera.eye[2];
                            farthest = std::max(farthest, std::sqrt(dx * dx + dy * dy + dz * dz));
                        }
                    }
                }
                // Only the overview fits the scene. Tactical views keep a fixed reach
                // across pan/orbit, so Godot's snapped sphere has an invariant radius.
                const float shadow_reach = state.configured_lighting.shadow_layout == GodotRenderer::ShadowLayout::orthogonal
                    ? farthest * 1.1F : shadow_settings(active_render_profile(), false).max_distance;
                state.configured_lighting.shadow_max_distance = shadow_reach;
                state.other_lighting.shadow_max_distance = shadow_reach;
                // The overview shows the whole map and keeps every shadow.
                if (state.configured_lighting.shadow_layout != GodotRenderer::ShadowLayout::orthogonal) {
                    state.caster_ground = lighting::caster_reach::Ground{
                        .low = {std::min(minimum.x, maximum.x), std::min(minimum.y, maximum.y), std::min(minimum.z, maximum.z)},
                        .high = {std::max(minimum.x, maximum.x), std::max(minimum.y, maximum.y), std::max(minimum.z, maximum.z)}};
                    state.configured_lighting.caster_reach = lighting::caster_reach::Reach{.ground = *state.caster_ground};
                    state.other_lighting.caster_reach = state.configured_lighting.caster_reach;
                }
                state.renderer->set_lighting(state.configured_lighting);
            }

            if (state.fog && !state.fog_unsupported.empty()) {
                return state.fail_ready("fog-enabled populated capture has unsupported required consumer: "
                    + state.fog_unsupported.front());
            }
            state.snapshot = state.fog ? state.fog->snapshot(std::move(instances))
                : std::make_shared<const sim::RenderSnapshot>(0, std::move(instances));
            if (state.fog_conflict_test && state.fog) {
                // Same selection, revision, tick, instances and bytes. Only the origin changes.
                const auto* source = state.fog->source().find(state.fog->team());
                auto desc = source->desc();
                if (desc.origin_x_raw > std::numeric_limits<std::int64_t>::max() - desc.cell_x_raw) {
                    return state.fail_ready("fog conflict test origin would overflow");
                }
                desc.origin_x_raw += desc.cell_x_raw;
                auto shifted = sim::fog::FogGrid::create(desc, source->cells());
                if (!shifted) return state.fail_ready("cannot shift fog conflict test grid");
                auto grids = sim::fog::FogGridSet::create({shifted.value()});
                if (!grids) return state.fail_ready("cannot create fog conflict test set");
                const auto drawn = state.snapshot->instances();
                state.fog_conflict_snapshot = std::make_shared<const sim::RenderSnapshot>(state.fog->tick(),
                    std::vector<sim::RenderInstance>(drawn.begin(), drawn.end()), std::move(grids.value()));
            }
            if (state.fog && state.terrain_snapshot) {
                std::vector<sim::RenderInstance> terrain(
                    state.terrain_snapshot->instances().begin(), state.terrain_snapshot->instances().end());
                state.terrain_snapshot = state.fog->snapshot(std::move(terrain));
            }
            if (state.fog_inject_input) {
                // Deterministic synthetic input enters through the same map event
                // handler as keyboard events, before the first submitted frame.
                for (const Key code : {KEY_F, KEY_P, KEY_T}) {
                    Ref<InputEventKey> event;
                    event.instantiate();
                    event->set_physical_keycode(code);
                    event->set_pressed(true);
                    context.mode.input(event);
                }
            }
            if (!state.live_session && !state.build_hud(host, map.context_name)) return state.fail_ready(state.failure);
            // This bounds cache ownership; renderer and simulation owners remain valid.
            scene::VfsAssetCache(*state.filesystem).end_model_load(scene::default_model_cache_budget_bytes);
            if (state.options.attract) MenuTimeline::mark("attract_load_composition");
            if (state.renderer) {
                // In a synchronous load the render thread can have answered
                // the budget query before the host's first process callback.
                refresh_render_viewport_sizes();
                state.renderer->prepare_battle_pipelines(context.enqueue, battle_aa);
            }
            return true;
        },
        [](ReadyContext& context) {
            if (context.map->kind == assets::MapKind::space) return true;
            auto& state = context.state;
            if (context.incremental && state.live_session) state.complete_land_loading();
            if (state.live_session) state.release_resolved_xml();
            return true;
        },
    }) {}
};

bool MapMode::ready(Node3D& node) {
    core::load_profile::Scope ready_scope(core::load_profile::Phase::scene);
    auto& state = *state_;
    state.pointer_host = &node;
    state.ready_load = std::make_shared<State::ReadyLoad>(*this, node, state, false);
    if (MenuTimeline::enabled()) {
        state.ready_load->job.observe_steps([](const std::size_t ordinal, const std::chrono::steady_clock::duration took) {
            MenuTimeline::step(ordinal, std::chrono::duration<double, std::milli>(took).count());
        });
    }
    state.live_population_prepared = false;
    const bool ready = state.ready_load->job.run_to_completion();
    if (!ready && state.failure.empty()) {
        std::string failure = state.space_population ? state.space_population->failure() : std::string{};
        if (failure.empty() && state.space) failure = state.space->failure();
        static_cast<void>(state.fail_ready(failure.empty() ? "map loading failed" : std::move(failure)));
    }
    state.ready_status = ready ? ReadyStatus::complete : ReadyStatus::failed;
    state.ready_load.reset();
    if (MemoryAttribution::enabled() && state.filesystem) {
        // The ready job's ModelLoadScope ended with the reset: the budget is back to the gameplay value and trimmed.
        const auto stats = scene::VfsAssetCache(*state.filesystem).model_stats();
        MemoryAttribution::load_mark("battle.scope_exit", stats.cache_retained_bytes, stats.capacity.total_bytes());
    }
    return ready;
}

void MapMode::begin_ready(Node3D& node) {
    auto& state = *state_;
    state.pointer_host = &node;
    state.ready_load = std::make_shared<State::ReadyLoad>(*this, node, state, true);
    // Identity hashing and verification of the uploads run on a worker pool; while it is backed up the next step waits
    // (inside the pump's budget) instead of the upload waiting for the pool on the main thread.
    state.ready_load->job.set_gate(GodotRenderer::upload_backlogged, std::chrono::seconds(20),
                                   GodotRenderer::wait_for_upload_space);
    if (MenuTimeline::enabled()) {
        state.ready_load->job.observe_steps([](const std::size_t ordinal, const std::chrono::steady_clock::duration took) {
            MenuTimeline::step(ordinal, std::chrono::duration<double, std::milli>(took).count());
        });
    }
    state.live_population_prepared = false;
    state.ready_status = ReadyStatus::pending;
}

MapMode::ReadyStatus MapMode::advance_ready(const bool input_pending) {
    auto& state = *state_;
    if (!state.ready_load) return state.ready_status;
    core::load_profile::Scope ready_scope(core::load_profile::Phase::scene);
    const assets::ChainParallelism chain_parallelism(main_thread_chain_threads());
    using Job = State::ReadyLoad::Job;
    const auto status = state.ready_load->job.run_for(std::chrono::milliseconds(8), input_pending);
    if (status == Job::Status::pending) return ReadyStatus::pending;
    if (status == Job::Status::failed && state.failure.empty()) {
        std::string failure = state.space_population ? state.space_population->failure() : std::string{};
        if (failure.empty() && state.space) failure = state.space->failure();
        static_cast<void>(state.fail_ready(failure.empty() ? "map loading failed" : std::move(failure)));
    }
    state.ready_status = status == Job::Status::complete ? ReadyStatus::complete : ReadyStatus::failed;
    state.ready_load.reset();
    if (MemoryAttribution::enabled() && state.filesystem) {
        // The ready job's ModelLoadScope ended with the reset: the budget is back to the gameplay value and trimmed.
        const auto stats = scene::VfsAssetCache(*state.filesystem).model_stats();
        MemoryAttribution::load_mark("battle.scope_exit", stats.cache_retained_bytes, stats.capacity.total_bytes());
    }
    return state.ready_status;
}

} // namespace eawr::presentation::godot_backend
