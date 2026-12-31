#include "viewer_host_internal.hpp"
#include "gpu_memory_trace.hpp"
#include "audio_output.hpp"
#include "startup_trace.hpp"
#include "eawr/mods/game_layout.hpp"
#include "eawr/script/program_identity.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/vfs/patches.hpp"
#include <charconv>
#include <godot_cpp/classes/rendering_server.hpp>

namespace eawr::presentation::godot_backend {
namespace {

[[nodiscard]] std::optional<Vector2i> parse_window_size(const std::string_view text) {
    const std::size_t separator = text.find('x');
    if (separator == std::string_view::npos) return std::nullopt;
    const auto dimension = [](const std::string_view part) -> std::optional<int32_t> {
        int32_t value{};
        const auto [end, error] = std::from_chars(part.data(), part.data() + part.size(), value);
        if (error != std::errc{} || end != part.data() + part.size() || value < 1 || value > 16384) {
            return std::nullopt;
        }
        return value;
    };
    const auto width = dimension(text.substr(0, separator));
    const auto height = dimension(text.substr(separator + 1));
    if (!width || !height) return std::nullopt;
    return Vector2i(*width, *height);
}
} // namespace

void ViewerHost::read_host_options(const PackedStringArray& arguments) {
    ViewerPath live_replay;
    std::string live_mode;
    std::vector<std::string> skipped_patches;
    vfs::refuse_unfit_patches(script::compile_problem);
    for (int64_t index = 0; index < arguments.size(); ++index) {
        const std::string argument = utf8(arguments[index]);
        const auto take_path = [&](std::filesystem::path& target) {
            if (index + 1 >= arguments.size()) return false;
            target = ViewerPath{utf8(arguments[++index])}.native();
            return true;
        };
        const auto take_input = [&](ViewerPath& target) {
            if (index + 1 >= arguments.size()) return false;
            target = ViewerPath{utf8(arguments[++index])};
            return true;
        };
        if (argument == "--eawr-game-root") {
            if (!take_path(options_->game_root)) break;
        } else if (argument == "--eawr-base-root") {
            std::filesystem::path base;
            if (!take_path(base)) break;
            mods::set_split_base(std::move(base));
        } else if (argument == "--eawr-steam-patches") {
            std::filesystem::path steam;
            if (!take_path(steam)) break;
            const auto folders = mods::game_folders(steam);
            const auto set = vfs::use_steam_patches(folders.expansion / "Data", folders.base / "Data");
            if (!set) options_->profile_error = "--eawr-steam-patches: " + core::format_diagnostic(set.error());
        } else if (argument == "--eawr-skip-patch") {
            // A submod feature to leave out; may be given more than once (docs/submod-patches.md).
            if (index + 1 >= arguments.size()) {
                options_->profile_error = "missing value for --eawr-skip-patch (the name of a submod feature)";
                break;
            }
            skipped_patches.push_back(utf8(arguments[++index]));
            vfs::skip_patch_features(skipped_patches);
        } else if (argument == "--eawr-shared-files") {
            if (const auto set = vfs::use_shared_files(true); !set)
                options_->profile_error = "--eawr-shared-files: " + core::format_diagnostic(set.error());
        } else if (argument == "--eawr-mod-root") {
            if (!take_path(options_->mod_root)) break;
        } else if (argument == "--eawr-profile") {
            if (index + 1 >= arguments.size()) {
                options_->profile_error = "missing value for --eawr-profile (expected eaw, foc or remake)";
                break;
            }
            options_->profile = utf8(arguments[++index]);
        } else if (argument == "--eawr-render-profile") {
            if (index + 1 >= arguments.size()) {
                options_->render_profile_missing = true;
                break;
            }
            options_->render_profile = utf8(arguments[++index]);
        } else if (argument == "--eawr-aa") {
            if (index + 1 >= arguments.size() || utf8(arguments[index + 1]).starts_with("--")) {
                options_->aa_flag_missing = true;
                break;
            }
            options_->aa_switch = utf8(arguments[++index]);
        } else if (argument == "--eawr-msaa" || argument == "--eawr-smaa") {
            if (index + 1 >= arguments.size()) {
                options_->aa_flag_missing = true;
                break;
            }
            (argument == "--eawr-msaa" ? options_->aa_msaa : options_->aa_smaa) = utf8(arguments[++index]);
        } else if (argument == "--eawr-settings-file") {
            if (!take_path(options_->settings_file)) break;
        } else if (argument == "--eawr-scene") {
            if (!take_input(options_->scene_path)) break;
        } else if (argument == "--eawr-replay") {
            if (!take_input(options_->replay_path)) break;
        } else if (argument == "--eawr-model") {
            if (index + 1 >= arguments.size()) break;
            options_->model_path = utf8(arguments[++index]);
        } else if (argument == "--eawr-mesh") {
            if (index + 1 >= arguments.size()) break;
            options_->mesh_name = utf8(arguments[++index]);
        } else if (argument == "--eawr-texture") {
            if (index + 1 >= arguments.size()) break;
            options_->texture_path = utf8(arguments[++index]);
        } else if (argument == "--eawr-animation") {
            if (index + 1 >= arguments.size()) break;
            options_->animation_path = utf8(arguments[++index]);
        } else if (argument == "--eawr-animation-time") {
            if (index + 1 >= arguments.size()) break;
            try {
                options_->animation_time_seconds = std::stof(utf8(arguments[++index]));
            } catch (const std::exception&) {
                options_->animation_time_seconds = std::numeric_limits<float>::quiet_NaN();
            }
        } else if (argument == "--eawr-skirmish-setup") {
            options_->skirmish_setup = true;
        } else if (argument == "--eawr-front-end") {
            options_->front_end = true;
        } else if (argument == "--eawr-allow-unknown-build") {
            options_->allow_unknown_build = true;
        } else if (argument == "--eawr-setup-test") {
            options_->skirmish_setup_test = true;
        } else if (argument == "--eawr-live-begin") {
            if (index + 1 < arguments.size()) options_->live_begin = utf8(arguments[++index]);
        } else if (argument == "--eawr-content-cache") {
            const auto value = index + 1 < arguments.size() ? utf8(arguments[++index]) : std::string{};
            if (value != "on" && value != "off") options_->profile_error = "--eawr-content-cache expects on or off";
            else options_->cache_content = value == "on";
        } else if (argument == "--eawr-texture-census") {
            // Opt-in texture owner census; set before any upload so shared and particle textures are noted.
            GodotRenderer::set_texture_census(true);
        } else if (argument == "--eawr-texture-stream") {
            const auto value = index + 1 < arguments.size() ? utf8(arguments[++index]) : std::string{};
            if (value != "on" && value != "off") options_->profile_error = "--eawr-texture-stream expects on or off";
            else GodotRenderer::set_texture_stream(value == "on");
        } else if (argument == "--eawr-texture-share") {
            const auto value = index + 1 < arguments.size() ? utf8(arguments[++index]) : std::string{};
            if (value != "on" && value != "off") options_->profile_error = "--eawr-texture-share expects on or off";
            else GodotRenderer::set_texture_sharing(value == "on");
        } else if (argument == "--eawr-vram-budget") {
            // GM-04: budget textures as if the device had this many MiB (0: the device's own;
            // off: no budget at all, for measurement).
            const auto value = index + 1 < arguments.size() ? utf8(arguments[++index]) : std::string{};
            std::uint64_t mebibytes{};
            if (value == "off") {
                GodotRenderer::disable_texture_budget();
                continue;
            }
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), mebibytes);
            if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()
                || mebibytes > (1ULL << 24U)) {
                options_->profile_error = "--eawr-vram-budget expects whole MiB or off";
            } else {
                GodotRenderer::set_device_memory_override(mebibytes << 20U);
            }
        } else if (argument == "--eawr-battle-memory") {
            // #13663: less detail only before a battle loads, nothing made smaller while it runs. On by default; off for comparisons.
            const auto value = index + 1 < arguments.size() ? utf8(arguments[++index]) : std::string{};
            if (value != "on" && value != "off") options_->profile_error = "--eawr-battle-memory expects on or off";
            else {
                GodotRenderer::set_memory_rule(value == "on");
                rest_battle_memory();
            }
        } else if (argument == "--eawr-battle-memory-overflow") {
            const auto value = index + 1 < arguments.size() ? utf8(arguments[++index]) : std::string{};
            std::uint64_t mebibytes{};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), mebibytes);
            if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || mebibytes > (1U << 20U))
                options_->profile_error = "--eawr-battle-memory-overflow expects whole MiB";
            else {
                battle_overflow_switch() = mebibytes << 20U;
                rest_battle_memory();
            }
        } else if (argument == "--eawr-battle-memory-estimate") {
            const auto value = index + 1 < arguments.size() ? utf8(arguments[++index]) : std::string{};
            std::uint64_t percent{};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), percent);
            if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || percent > 1000)
                options_->profile_error = "--eawr-battle-memory-estimate expects 0 to 1000 percent";
            else battle_estimate_percent() = percent;
        } else if (argument == "--eawr-texture-mip-drop") {
            // GM-04: the texture detail setting, top mips left out of every texture.
            const auto value = index + 1 < arguments.size() ? utf8(arguments[++index]) : std::string{};
            if (value.size() != 1 || value[0] < '0' || value[0] > '4') {
                options_->profile_error = "--eawr-texture-mip-drop expects 0 to 4";
            } else {
                GodotRenderer::set_texture_mip_drop(static_cast<std::uint32_t>(value[0] - '0'));
                options_->texture_mip_drop_explicit = true;
            }
        } else if (argument == "--eawr-shader-cache") {
            const auto value = index + 1 < arguments.size() ? utf8(arguments[++index]) : std::string{};
            if (value != "on" && value != "off") options_->profile_error = "--eawr-shader-cache expects on or off";
            else options_->cache_shaders = value == "on";
        } else if (argument == "--eawr-load-bench-starts") {
            if (index + 1 < arguments.size()) {
                const auto count = utf8(arguments[++index]);
                std::uint32_t value{};
                const auto parsed = std::from_chars(count.data(), count.data() + count.size(), value);
                if (parsed.ec == std::errc{} && parsed.ptr == count.data() + count.size() && value >= 1 && value <= 8)
                    options_->load_bench_starts = value;
            }
        } else if (argument == "--eawr-map" || argument == "--eawr-skirmish-map") {
            if (index + 1 >= arguments.size()) break;
            options_->map_path = utf8(arguments[++index]);
        } else if (argument == "--eawr-live-session") {
            if (index + 1 >= arguments.size()) break;
            live_mode = utf8(arguments[++index]);
            if (options_->map_path.empty() && (live_mode == "skirmish" || live_mode == "m2")) {
                options_->map_path = "data/art/maps/_mp_space_coruscant.ted";
            }
        } else if (argument == "--eawr-live-replay") {
            if (!take_input(live_replay)) break;
        } else if (argument == "--eawr-atlas") {
            if (index + 1 >= arguments.size()) break;
            options_->atlas_path = utf8(arguments[++index]);
        } else if (argument == "--eawr-icon") {
            if (index + 1 >= arguments.size()) break;
            options_->icon_name = utf8(arguments[++index]);
        } else if (argument == "--eawr-camera-mode") {
            if (index + 1 >= arguments.size()) break;
            options_->camera_mode = utf8(arguments[++index]);
        } else if (argument == "--eawr-camera-zoom") {
            if (index + 1 >= arguments.size()) break;
            options_->camera_zoom_requested = true;
            options_->camera_zoom = std::numeric_limits<float>::quiet_NaN();
            if (auto zoom = tactical_camera::parse_scalar(utf8(arguments[++index]))) {
                options_->camera_zoom = zoom.value();
            }
        } else if (argument == "--eawr-camera-interactive") {
            options_->camera_interactive = true;
        } else if (argument == "--eawr-camera-input-selftest") {
            options_->camera_interactive = true;
            options_->camera_input_selftest = true;
        } else if (argument == "--eawr-camera-bindings") {
            if (index + 1 >= arguments.size()) break;
            options_->camera_bindings_path = utf8(arguments[++index]);
        } else if (argument == "--eawr-capture") {
            if (!take_path(options_->capture_path)) break;
        } else if (argument == "--eawr-report") {
            if (!take_path(options_->report_path)) break;
        } else if (argument == "--eawr-telemetry") {
            if (!take_path(options_->telemetry_dir)) break;
        } else if (argument == "--eawr-perf-trace") {
            options_->startup_metrics = true;
        } else if (argument == "--eawr-window-resize-test") {
            const std::string value = index + 1 < arguments.size() ? utf8(arguments[++index]) : std::string{};
            options_->window_resize_test = parse_window_size(value);
            options_->window_resize_invalid = !options_->window_resize_test;
            options_->window_resize_pending = options_->window_resize_test.has_value();
        } else if (argument == "--eawr-headless-probe") {
            options_->headless_probe = true;
        } else if (argument == "--eawr-benchmark") {
            options_->benchmark = true;
        } else if (argument == "--eawr-renderer-runtime-test") {
            options_->renderer_runtime_test = true;
        }
    }
    if (live_mode == "replay" && !live_replay.value().empty()) {
        if (!live_replay.is_godot_resource()) {
            std::error_code error;
            const auto size = std::filesystem::file_size(live_replay.native(), error);
            if (!error && size > sim::tactical::replay_max_bytes) {
                options_->profile_error = "--eawr-live-replay exceeds the 256 MiB input limit";
                return;
            }
        }
        const auto bytes = read_bytes(live_replay);
        if (bytes) {
            const auto replay = sim::tactical::parse_replay(std::span(
                reinterpret_cast<const std::uint8_t*>(bytes->data()), bytes->size()));
            if (!replay) {
                options_->profile_error = "--eawr-live-replay: " + core::format_diagnostic(replay.error());
                return;
            }
            if (replay.value().setup.skirmish) {
                // Select the recording's map before the viewer prepares its scene or fog plane.
                options_->map_path = replay.value().setup.skirmish->map;
            }
        } else {
            options_->profile_error = "--eawr-live-replay: cannot read " + live_replay.value();
        }
    }
}

} // namespace eawr::presentation::godot_backend
