#include "revised_layer.hpp"
#include "viewer_profile_arguments.hpp"
#include "eawr/core/json_text.hpp"
#include "attract_runner.hpp"

#include "texture_volumes.hpp"
#include "viewer_path.hpp"
#include "viewer_load_notes.hpp"
#include "menu_timeline.hpp"
#include "gpu_memory_trace.hpp"
#include "viewer_log_path.hpp"

#include "eawr/core/diagnostic.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/mods/game_layout.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/vfs/vfs.hpp"

#include <godot_cpp/classes/audio_server.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cmath>
#include <charconv>
#include <fstream>
#include <sstream>
#include <system_error>

namespace eawr::presentation::godot_backend {
using namespace godot;

namespace {

// Frames the standalone run lets pass before it samples frame times and the battle's first
// positions: the battle's own warm-up (shader and asset upload) is not the menu's steady state.
constexpr std::uint32_t warmup_frames = 30;
constexpr std::uint32_t baseline_frame = 31;
// MAT-21 deviation: reveal the completed scene behind the live menu using
// the shell's MNU-01 fade interval.
constexpr double reveal_seconds = 2.0;
// Presentation-only selection survives runner destruction for the process lifetime.
std::int64_t process_attract_index = -1;
constexpr std::size_t attract_note_limit = 64;

[[nodiscard]] std::string utf8(const String& value) {
    const CharString converted = value.utf8();
    return std::string(converted.get_data(), static_cast<std::size_t>(converted.length()));
}

[[nodiscard]] std::string vector3(const std::array<float, 3>& value) {
    std::ostringstream output;
    output.precision(9);
    output << '[' << value[0] << ", " << value[1] << ", " << value[2] << ']';
    return output.str();
}

[[nodiscard]] std::string json(const std::string_view value) {
    return eawr::core::json_quote(value);
}

[[nodiscard]] std::uint64_t now_ms() {
    return Time::get_singleton()->get_ticks_msec();
}

// The installation's mounted layers and effective catalog, as MapMode mounts them for a map run.
[[nodiscard]] std::shared_ptr<const BattleContent> mount_content(const AttractRunner::Options& options,
                                                                  std::string& failure) {
    const auto folders = mods::game_folders(options.game_root);
    const std::filesystem::path expansion = folders.expansion / "Data";
    const std::filesystem::path base = folders.base / "Data";
    if (!std::filesystem::is_directory(base)) {
        failure = "the attract requires an installation with GameData/Data";
        return nullptr;
    }
    const std::string profile = options.profile.empty() ? (!options.mod_root.empty()
        ? "remake" : std::filesystem::is_directory(expansion) ? "foc" : "eaw")
        : options.profile;
    if (profile != "eaw" && profile != "foc" && profile != "remake") {
        failure = "--eawr-profile must be eaw, foc or remake";
        return nullptr;
    }
    std::vector<std::pair<std::string, std::filesystem::path>> roots;
    if (profile == "remake") {
        if (options.mod_root.empty()) { failure = "the Remake profile requires --eawr-mod-root"; return nullptr; }
        if (!std::filesystem::is_directory(expansion)) {
            failure = "the Remake profile requires corruption/Data";
            return nullptr;
        }
        for (const auto& layer : vfs::mod_chain_roots(options.mod_root)) roots.push_back(layer);
        roots.emplace_back("expansion", expansion);
        roots.emplace_back("base", base);
    } else {
        if (profile == "foc") {
            if (!std::filesystem::is_directory(expansion)) {
                failure = "the FoC profile requires corruption/Data";
                return nullptr;
            }
            roots.emplace_back("expansion", expansion);
        }
        roots.emplace_back("base", base);
    }
    mount_revised_layer(roots);
    auto chain = vfs::resolve_manifest_chain(roots);
    if (!chain) { failure = core::format_diagnostic(chain.error()); return nullptr; }
    auto content = std::make_shared<BattleContent>();
    std::vector<vfs::MountSpec> specs;
    for (auto& manifest : chain.value()) {
        content->layers.push_back(manifest.mount.layer_id);
        specs.push_back(std::move(manifest.mount));
    }
    auto filesystem = vfs::Vfs::mount(specs);
    if (!filesystem) { failure = core::format_diagnostic(filesystem.error()); return nullptr; }
    content->filesystem = std::make_shared<const vfs::Vfs>(std::move(filesystem.value()));
    content->profile = profile;
    const data::Profile data_profile = profile == "remake" ? data::Profile::remake
        : profile == "foc" ? data::Profile::foc : data::Profile::eaw;
    data::LoadOptions load_options;
    load_options.parse_unregistered_xml = false;
    load_options.parallel_reads = game_data_volumes_solid_state(ViewerPath::utf8(options.game_root),
        ViewerPath::utf8(options.mod_root));
    auto loaded = data::load_catalog(*content->filesystem, data_profile, load_options);
    if (loaded) publish_viewer_load_notes(std::move(loaded.value().notes), content->layers);
    if (!loaded) { failure = core::format_diagnostic(loaded.error()); return nullptr; }
    content->catalog = std::make_shared<const data::Catalog>(std::move(loaded.value().catalog));
    return content;
}

struct Step final {
    std::uint32_t frame{};
    std::string verb;
    std::string argument;
};

[[nodiscard]] std::optional<Step> parse_step(const std::string& text) {
    const auto first = text.find(':');
    if (first == std::string::npos) return std::nullopt;
    Step step;
    const auto parsed = std::from_chars(text.data(), text.data() + first, step.frame);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + first) return std::nullopt;
    const std::string rest = text.substr(first + 1);
    const auto second = rest.find(':');
    step.verb = rest.substr(0, second);
    if (second != std::string::npos) step.argument = rest.substr(second + 1);
    return step;
}

[[nodiscard]] std::optional<skirmish::AttractKey> key_named(const std::string& name) {
    using skirmish::AttractKey;
    if (name == "backspace") return AttractKey::backspace;
    if (name == "enter") return AttractKey::enter;
    if (name == "escape") return AttractKey::escape;
    if (name == "minus") return AttractKey::minus;
    if (name == "other") return AttractKey::other;
    return std::nullopt;
}

[[nodiscard]] skirmish::AttractKey key_of(const Key code) {
    switch (code) {
    case KEY_BACKSPACE: return skirmish::AttractKey::backspace;
    case KEY_ENTER:
    case KEY_KP_ENTER: return skirmish::AttractKey::enter;
    case KEY_ESCAPE: return skirmish::AttractKey::escape;
    case KEY_MINUS:
    case KEY_KP_SUBTRACT: return skirmish::AttractKey::minus;
    default: return skirmish::AttractKey::other;
    }
}

} // namespace

struct AttractRunner::State final {
    explicit State(Options value) : options(std::move(value)) {}

    Options options;
    std::shared_ptr<const BattleContent> content;
    std::optional<skirmish::AttractManager> manager;
    Node* parent{};
    Node3D* host{};
    std::uint64_t host_id{};
    std::unique_ptr<MapMode> map;
    bool loading{};
    bool held{};
    skirmish::AttractCandidates candidates;
    std::vector<core::LoadNote> pending_notes;
    std::vector<std::pair<std::string, std::string>> pending_failure_keys;
    bool notes_suppressed{};
    double reveal_elapsed{};
    std::string failure;
    // The map the battle shows: the settings' entry and its logical path.
    std::optional<std::size_t> map_index;
    std::string map_path;
    // Standalone run.
    std::uint32_t frame{};
    std::vector<Step> steps;
    bool steps_parsed{};
    bool dialog{};
    bool main_menu{};
    bool started_once{};
    bool completed{};
    double frame_ms_sum{};
    double frame_ms_max{};
    std::uint32_t frame_samples{};
    std::uint64_t starts{};
    std::uint64_t stops{};
    std::uint64_t advances{};
    std::uint64_t keys_consumed{};
    std::uint64_t keys_passed{};
    std::uint64_t world_events{};
    std::uint64_t failed_starts{};
    // Input seen while the battle loads: no load callback starts within this window of it (the callbacks are
    // indivisible and a started one holds the main thread, so the click that follows would wait for it).
    static constexpr std::uint64_t input_quiet_ms = 250;
    std::optional<std::uint64_t> last_input_ms;
    std::string stop_reason;
    MapMode::AttractStatus last_status;
    std::optional<MapMode::AttractStatus> final_status;
    bool session_freed_at_end{};
    // MAT-18: each audio bus's mute state while the battle runs and after stop(); none is muted.
    std::string buses_during = "{}";
    std::string buses_after = "{}";

    [[nodiscard]] static std::string bus_mutes() {
        AudioServer* server = AudioServer::get_singleton();
        std::string text = "{";
        bool first = true;
        for (const char* name : {"Master", "EAWR_SFX", "EAWR_Voice", "EAWR_Music", "EAWR_Mix"}) {
            const int32_t index = server->get_bus_index(String(name));
            if (index < 0) continue;
            text += std::string(first ? "" : ", ") + "\"" + name + "\": " + (server->is_bus_mute(index) ? "true" : "false");
            first = false;
        }
        return text + "}";
    }

    // MAT-08: frees the battle and its session (the host node last, after the mode's own nodes).
    void free_battle() {
        map.reset();
        loading = false;
        reveal_elapsed = 0.0;
        if (host != nullptr) {
            if (UtilityFunctions::is_instance_id_valid(static_cast<int64_t>(host_id))) {
                if (Node* owner = host->get_parent()) owner->remove_child(host);
                memdelete(host);
            }
            host = nullptr;
            host_id = 0;
        }
        map_index.reset();
        map_path.clear();
    }

    void note_failed_candidate(const std::string& path, const std::string& authored, const std::string& reason) {
        const auto key = std::make_pair(authored, reason);
        if (std::find(pending_failure_keys.begin(), pending_failure_keys.end(), key)
            != pending_failure_keys.end()) return;
        if (pending_failure_keys.size() >= attract_note_limit) {
            if (notes_suppressed) return;
            notes_suppressed = true;
            core::LoadNote note;
            note.code = "EAWR-LOAD-1235";
            note.tag = "Demo_Attract_Maps";
            note.action = core::LoadAction::skipped_object;
            note.message = "Further attract scenario failure notes suppressed";
            pending_notes.push_back(std::move(note));
            return;
        }
        pending_failure_keys.push_back(key);
        core::LoadNote note;
        note.code = "EAWR-LOAD-1235";
        note.file = path;
        note.tag = "Demo_Attract_Maps";
        note.authored_value = authored;
        note.action = core::LoadAction::skipped_object;
        note.message = "Attract scenario skipped: " + reason;
        pending_notes.push_back(std::move(note));
    }

    void flush_notes() {
        if (pending_notes.empty() || !content) return;
        publish_viewer_load_notes(std::move(pending_notes), content->layers, true);
        pending_notes.clear();
        pending_failure_keys.clear();
        notes_suppressed = false;
    }

    [[nodiscard]] bool launch(const std::uint64_t now, const bool retry = false) {
        free_battle();
        if (!manager || parent == nullptr) return false;
        if (!retry) candidates.reset(manager->settings().maps.size());
        const auto& settings = manager->settings();
        std::optional<std::size_t> index;
        std::string path;
        for (;;) {
            index = candidates.next(*manager, now);
            if (!index) break;
            ++advances;
            process_attract_index = static_cast<std::int64_t>(*index);
            path = skirmish::attract_map_path(settings.maps[*index]);
            if (!path.empty()) break;
            failure = "Demo_Attract_Maps entry " + std::to_string(*index) + " names no map under data/art/maps";
            ++failed_starts;
            note_failed_candidate({}, settings.maps[*index], failure);
        }
        if (!index) {
            // Exhaustion leaves no battle and stops future frame retries.
            manager->shutdown();
            return false;
        }
        host = memnew(Node3D);
        host->hide();
        host->set_name("EawrAttractBattle");
        parent->add_child(host);
        host_id = static_cast<std::uint64_t>(host->get_instance_id());
        MapMode::Options map_options;
        map_options.game_root = options.game_root;
        map_options.mod_root = options.mod_root;
        map_options.profile = options.profile;
        map_options.map_path = path;
        map_options.populate = true;
        map_options.lighting = "sh";
        map_options.shadows = "on";
        map_options.environment = "map";
        map_options.interactive = true;
        map_options.content = content;
        map_options.shaders = options.shaders;
        map_options.attract = MapMode::Options::Attract{skirmish::attract_ai_players()};
        map = std::make_unique<MapMode>(std::move(map_options));
        map->begin_ready(*host);
        loading = true;
        failure.clear();
        map_index = *index;
        map_path = path;
        return true;
    }

    [[nodiscard]] skirmish::AttractFrame frame_at(const std::uint64_t now, const bool dialog_active,
                                                   const bool main_menu_active, const bool foreground) const {
        skirmish::AttractFrame result;
        result.now_ms = now;
        result.dialog_active = dialog_active;
        result.main_menu_active = main_menu_active;
        result.foreground = foreground;
        return result;
    }

    void write_report(const bool freed) {
        const std::string text = report_json(freed);
        if (options.report_path.empty()) return;
        std::error_code error;
        if (const auto parent_directory = options.report_path.parent_path(); !parent_directory.empty()) {
            std::filesystem::create_directories(parent_directory, error);
        }
        std::ofstream output(options.report_path, std::ios::binary | std::ios::trunc);
        output << text;
    }

    [[nodiscard]] std::string report_json(const bool freed) const {
        const auto& status = final_status ? *final_status : last_status;
        std::ostringstream out;
        out << "{\n  \"schema\": \"eawr-attract-v1\",\n"
            << "  \"enabled\": " << (manager ? "true" : "false") << ",\n"
            << "  \"forced_off\": " << (options.forced_off ? "true" : "false") << ",\n"
            << "  \"started\": " << (started_once ? "true" : "false") << ",\n"
            << "  \"map_index\": " << (map_index ? std::to_string(*map_index) : std::string("null")) << ",\n"
            << "  \"map\": " << json(map_path) << ",\n"
            << "  \"maps\": " << (manager ? manager->settings().maps.size() : 0U) << ",\n"
            << "  \"frames\": " << frame << ",\n"
            << "  \"frame_samples\": " << frame_samples << ",\n"
            << "  \"frame_ms_mean\": " << (frame_samples ? frame_ms_sum / frame_samples : 0.0) << ",\n"
            << "  \"frame_ms_max\": " << frame_ms_max << ",\n"
            << "  \"starts\": " << starts << ",\n"
            << "  \"stops\": " << stops << ",\n"
            << "  \"advances\": " << advances << ",\n"
            << "  \"failed_starts\": " << failed_starts << ",\n"
            << "  \"keys_consumed\": " << keys_consumed << ",\n"
            << "  \"keys_passed\": " << keys_passed << ",\n"
            << "  \"world_events\": " << world_events << ",\n"
            << "  \"stop_reason\": " << json(stop_reason) << ",\n"
            << "  \"battle\": {\"live\": " << (status.live ? "true" : "false")
            << ", \"paused\": " << (status.paused ? "true" : "false")
            << ", \"hud\": " << (status.hud ? "true" : "false")
            << ", \"battle_input\": " << (status.battle_input ? "true" : "false")
            << ", \"latest_tick\": " << status.latest_tick
            << ", \"units\": " << status.units
            << ", \"moved\": " << status.moved
            << ", \"damaged\": " << status.damaged
            << ", \"lost\": " << status.lost
            << ", \"alive\": " << status.alive
            << ", \"joined\": " << status.joined << "},\n"
            << "  \"camera\": {\"updates\": " << status.camera_updates
            << ", \"first_eye\": " << vector3(status.camera_first_eye)
            << ", \"eye\": " << vector3(status.camera_eye) << "},\n"
            << "  \"speech\": {\"refused\": " << status.speech_refused
            << ", \"queued\": " << status.speech_queued
            << ", \"started\": " << status.speech_started << "},\n"
            << "  \"sfx_3d\": {\"refused\": " << status.sfx_3d_refused
            << ", \"started\": " << status.sfx_3d_started << "},\n"
            << "  \"audio_events\": {\"refused\": " << status.audio_events_refused
            << ", \"admitted\": " << status.audio_events_admitted
            << ", \"started\": " << status.audio_events_started
            << ", \"deaths_2d_refused\": " << status.audio_deaths_2d_refused
            << ", \"sample_loads\": " << status.audio_sample_loads << "},\n"
            << "  \"buses_muted\": {\"during\": " << buses_during << ", \"after\": " << buses_after << "},\n"
            << "  \"session_freed\": " << (freed ? "true" : "false") << ",\n"
            << "  \"failure\": " << json(failure) << "\n}\n";
        return out.str();
    }
};

bool AttractRunner::requested() {
    const PackedStringArray arguments = OS::get_singleton()->get_cmdline_user_args();
    for (int64_t index = 0; index < arguments.size(); ++index) {
        if (utf8(arguments[index]) == "--eawr-attract") return true;
    }
    return false;
}

AttractRunner::Options AttractRunner::from_command_line() {
    Options options;
    const PackedStringArray arguments = viewer_profile_arguments();
    for (int64_t index = 0; index < arguments.size(); ++index) {
        const std::string argument = utf8(arguments[index]);
        const bool has_value = index + 1 < arguments.size();
        const std::string value = has_value ? utf8(arguments[index + 1]) : std::string{};
        bool consumed = has_value;
        if (argument == "--eawr-attract") {
            // An optional on|off follows.
            if (has_value && (value == "on" || value == "off")) options.forced_off = value == "off";
            else consumed = false;
        } else if (argument == "--eawr-attract-hold") {
            options.hold_disabled = value == "off";
        } else if (!has_value) {
            consumed = false;
        } else if (argument == "--eawr-game-root") options.game_root = ViewerPath{value}.native();
        else if (argument == "--eawr-mod-root") options.mod_root = ViewerPath{value}.native();
        else if (argument == "--eawr-profile") options.profile = value;
        else if (argument == "--eawr-report") options.report_path = ViewerPath{value}.native();
        else if (argument == "--eawr-capture") options.capture_path = ViewerPath{value}.native();
        else if (argument == "--eawr-attract-frames") {
            std::uint32_t frames{};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), frames);
            if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) options.frames = frames;
        } else if (argument == "--eawr-attract-do") options.steps.push_back(value);
        else consumed = false;
        if (consumed) ++index;
    }
    return options;
}

AttractRunner::AttractRunner(Options options) : state_(std::make_unique<State>(std::move(options))) {}

AttractRunner::~AttractRunner() {
    // The owner must call stop() first; engine services may already be shutting down here.
    if (state_->manager) state_->manager->shutdown();
    state_->free_battle();
}

bool AttractRunner::start(Node& parent) {
    State& state = *state_;
    // MAT-01: an attract that already runs is not restarted.
    if (state.manager && state.manager->active() && state.map) return true;
    state.flush_notes();
    state.failure.clear();
    if (!state.content) {
        state.content = state.options.content;
        if (!state.content) state.content = mount_content(state.options, state.failure);
        if (!state.content) return false;
    }
    if (!state.options.shaders) state.options.shaders = std::make_shared<GodotShaderCache>();
    auto settings = skirmish::read_attract_settings(*state.content->filesystem);
    if (!settings) {
        state.failure = core::format_diagnostic(settings.error());
        return false;
    }
    if (state.options.forced_off) settings.value().menu_attract = false;
    // Attract off, or no map to show: the plain backdrop (no manager, nothing running).
    if (!settings.value().menu_attract || settings.value().maps.empty()) {
        state.manager.reset();
        return false;
    }
    state.manager.emplace(std::move(settings).value(), process_attract_index);
    state.parent = &parent;
    const std::uint64_t now = now_ms();
    state.manager->init(now); // MAT-02
    ++state.starts;
    state.started_once = true;
    const bool launched = state.launch(now);
    if (!launched) state.flush_notes();
    return launched;
}

void AttractRunner::stop() {
    State& state = *state_;
    if (state.manager) {
        state.manager->shutdown();
        state.manager.reset();
        ++state.stops;
    }
    state.held = false; // a restart under a covering screen is held again by the next set_held()
    state.free_battle();
    state.flush_notes();
    state.parent = nullptr;
}

bool AttractRunner::running() const noexcept {
    return state_->map != nullptr;
}

bool AttractRunner::visible() const noexcept {
    return state_->map != nullptr && !state_->loading;
}

float AttractRunner::reveal_fraction() const noexcept {
    return visible() ? static_cast<float>(std::clamp(state_->reveal_elapsed / reveal_seconds, 0.0, 1.0)) : 0.0F;
}

const std::string& AttractRunner::failure() const noexcept {
    return state_->failure;
}

bool AttractRunner::held() const noexcept {
    return state_->held;
}

void AttractRunner::set_held(const bool held) {
    State& state = *state_;
    if (state.options.hold_disabled) return;
    if (state.held == held) return;
    state.held = held;
    const std::uint64_t now = now_ms();
    if (held) {
        if (state.manager) state.manager->hold(now);
        if (state.map) state.map->set_attract_paused(true);
        if (state.host != nullptr) {
            state.host->hide();
            state.host->set_process_mode(Node::PROCESS_MODE_DISABLED);
        }
        return;
    }
    if (state.manager) state.manager->release(now);
    if (state.host != nullptr) {
        state.host->set_process_mode(Node::PROCESS_MODE_INHERIT);
        if (!state.loading) state.host->show();
    }
    // The next process() lifts the battle's pause from the manager's own flag.
}

void AttractRunner::preload() {
    State& state = *state_;
    if (!state.manager || !state.manager->initialized() || !state.loading || !state.map) return;
    // A failure stays the map's answer: process() meets it on its first call and starts the next candidate.
    static_cast<void>(state.map->advance_ready(false));
}

void AttractRunner::process(const double delta, const bool dialog_active, const bool main_menu_active,
                            const bool foreground) {
    State& state = *state_;
    if (!state.manager || !state.manager->initialized()) return;
    // Test-visible sim tick on the host (read by the credits runtime probe); read before the held return so a
    // held battle that still advanced would show.
    if (state.host != nullptr && state.map) state.host->set_meta("eawr_sim_tick", state.map->attract_presented_tick());
    if (state.held) return; // MAT-22: covered, nothing runs
    if (state.loading && state.map) {
        const std::uint64_t now = now_ms();
        const bool input_pending = state.last_input_ms && now - *state.last_input_ms < State::input_quiet_ms;
        const auto ready = state.map->advance_ready(input_pending);
        if (ready == MapMode::ReadyStatus::pending) return;
        if (ready == MapMode::ReadyStatus::failed) {
            state.failure = state.map->failure().empty() ? "the attract battle could not start" : state.map->failure();
            UtilityFunctions::printerr(viewer_log_text("EAWR attract: " + state.failure));
            ++state.failed_starts;
            state.note_failed_candidate(state.map_path, state.manager->settings().maps[*state.map_index], state.failure);
            static_cast<void>(state.launch(now_ms(), true));
            return;
        }
        // Publish the complete initial snapshot before revealing the host. A zero
        // delta keeps the load frames out of the battle's first admitted frame.
        if (const auto code = state.map->process(0.0)) {
            state.failure = state.map->failure().empty() ? "the attract battle could not publish its first frame"
                                                        : state.map->failure();
            ++state.failed_starts;
            state.note_failed_candidate(state.map_path, state.manager->settings().maps[*state.map_index], state.failure);
            static_cast<void>(state.launch(now_ms(), true));
            return;
        }
        state.loading = false;
        state.reveal_elapsed = 0.0;
        state.host->show();
        MenuTimeline::mark("attract_visible");
        MenuTimeline::report("attract_visible");
        // The texture upload phase counts pool lookups too. Record actual uploads and
        // reuse after the visibility mark, only when collecting the menu timeline.
        if (MenuTimeline::enabled()) gpu_memory_trace.sample("attract_visible");
        return;
    }
    if (std::isfinite(delta)) state.reveal_elapsed += std::max(0.0, delta);
    const std::uint64_t now = now_ms();
    const auto service = state.manager->service(state.frame_at(now, dialog_active, main_menu_active, foreground));
    if (state.map) {
        // MAT-05: after the start timeout without input the battle holds still.
        state.map->set_attract_paused(service.paused);
        if (const std::optional<int> code = state.map->process(delta)) {
            // The battle ended on its own (a failure of the session); the next advance restarts it.
            if (*code != 0) {
                state.failure = state.map->failure().empty()
                    ? "the attract battle ended with exit code " + std::to_string(*code) : state.map->failure();
            }
            state.free_battle();
        }
    }
    if (service.action == skirmish::AttractAction::advance) static_cast<void>(state.launch(now));
}

bool AttractRunner::key(const skirmish::AttractKey pressed, const bool dialog_active) {
    State& state = *state_;
    state.last_input_ms = now_ms();
    if (!state.manager) return false;
    const auto result = state.manager->key(pressed, state.frame_at(now_ms(), dialog_active, false, true));
    if (result.action == skirmish::AttractAction::advance) static_cast<void>(state.launch(now_ms()));
    if (result.action == skirmish::AttractAction::stop) stop(); // MAT-07: Escape ends the attract
    if (result.consumed) ++state.keys_consumed;
    else ++state.keys_passed;
    return result.consumed;
}

void AttractRunner::pointer_moved(const bool main_menu_active) {
    State& state = *state_;
    state.last_input_ms = now_ms();
    if (state.manager) state.manager->pointer_moved(now_ms(), main_menu_active);
}

void AttractRunner::set_front_end(const bool dialog_active, const bool main_menu_active) noexcept {
    state_->dialog = dialog_active;
    state_->main_menu = main_menu_active;
}

void AttractRunner::window_activated() {
    State& state = *state_;
    if (state.manager) state.manager->window_activated(now_ms());
}

void AttractRunner::input(const Ref<InputEvent>& event) {
    State& state = *state_;
    if (event.is_null()) return;
    state.last_input_ms = now_ms(); // clicks and wheel too, not only motion and keys
    if (const auto* pressed = Object::cast_to<InputEventKey>(event.ptr());
        pressed != nullptr && pressed->is_pressed() && !pressed->is_echo()) {
        const Key code = pressed->get_physical_keycode() != KEY_NONE ? pressed->get_physical_keycode()
                                                                     : pressed->get_keycode();
        if (key(key_of(code), state.dialog)) return;
    } else if (Object::cast_to<InputEventMouseMotion>(event.ptr()) != nullptr) {
        pointer_moved(state.main_menu);
    }
    // MAT-10, WGUI-76: the world rejects what reaches it.
    ++state.world_events;
    if (state.map && !state.held) state.map->input(event);
}

MapMode::AttractStatus AttractRunner::status() {
    State& state = *state_;
    if (!state.map) return {};
    state.last_status = state.map->attract_status();
    return state.last_status;
}

std::optional<int> AttractRunner::standalone_frame(const double delta, Node& parent) {
    State& state = *state_;
    if (state.completed) return 0;
    if (!state.steps_parsed) {
        state.steps_parsed = true;
        for (const std::string& text : state.options.steps) {
            if (const auto step = parse_step(text)) state.steps.push_back(*step);
            else {
                state.failure = "--eawr-attract-do expects <frame>:<step>, not " + text;
                state.write_report(true);
                return 2;
            }
        }
    }
    if (state.frame == 0) {
        if (!start(parent) && !state.failure.empty()) {
            state.write_report(true);
            return 2;
        }
    }
    // The standalone evidence script counts presented battle frames, as it did
    // when ready() blocked before frame zero. Front-end frames remain interactive.
    if (state.loading) {
        process(delta, state.dialog, state.main_menu, true);
        if (!state.map && !state.failure.empty()) {
            state.write_report(true);
            return 2;
        }
        return std::nullopt;
    }
    for (const Step& step : state.steps) {
        if (step.frame != state.frame) continue;
        if (step.verb == "key") {
            const auto named = key_named(step.argument);
            if (!named) {
                state.failure = "--eawr-attract-do key: expects backspace, enter, escape, minus or other";
                state.write_report(true);
                return 2;
            }
            static_cast<void>(key(*named, state.dialog));
        } else if (step.verb == "click") {
            Ref<InputEventMouseButton> click;
            click.instantiate();
            click->set_button_index(MOUSE_BUTTON_LEFT);
            click->set_pressed(true);
            click->set_position(Vector2(640.0F, 360.0F));
            input(click);
        } else if (step.verb == "stop") {
            stop();
            state.stop_reason = "scripted stop at frame " + std::to_string(state.frame);
        } else if (step.verb == "start") {
            static_cast<void>(start(parent));
        } else if (step.verb == "dialog") {
            state.dialog = step.argument == "on";
            state.main_menu = state.dialog;
        } else {
            state.failure = "--eawr-attract-do: unknown step " + step.verb;
            state.write_report(true);
            return 2;
        }
    }
    process(delta, state.dialog, state.main_menu, true);
    if (state.frame >= warmup_frames) {
        const double milliseconds = delta * 1000.0;
        state.frame_ms_sum += milliseconds;
        state.frame_ms_max = std::max(state.frame_ms_max, milliseconds);
        ++state.frame_samples;
    }
    if (state.frame == baseline_frame || (state.frame > baseline_frame && state.frame % 30U == 0U)) {
        static_cast<void>(status());
    }
    ++state.frame;
    if (state.options.frames != 0 && state.frame >= state.options.frames) {
        // The last frame: the battle's state and a picture, then the teardown MAT-13 asks for.
        state.final_status = status();
        state.buses_during = State::bus_mutes();
        if (!state.options.capture_path.empty() && parent.get_viewport() != nullptr) {
            const Ref<Image> image = parent.get_viewport()->get_texture()->get_image();
            if (image.is_valid()) {
                std::error_code error;
                if (const auto directory = state.options.capture_path.parent_path(); !directory.empty()) {
                    std::filesystem::create_directories(directory, error);
                }
                image->save_png(String::utf8(ViewerPath::utf8(state.options.capture_path).c_str()));
            }
        }
        stop();
        state.buses_after = State::bus_mutes();
        if (state.stop_reason.empty()) state.stop_reason = "frame budget reached";
        // Frames after the teardown must be harmless.
        process(delta, false, false, true);
        const bool freed = !running() && state.host == nullptr;
        state.session_freed_at_end = freed;
        state.completed = true;
        state.write_report(freed);
        return freed && state.failure.empty() ? 0 : 2;
    }
    return std::nullopt;
}

} // namespace eawr::presentation::godot_backend
