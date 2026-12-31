#include "eawr/core/abandoned_work.hpp"
#include "viewer_exit_watchdog.hpp"
#include "lan_lobby_screen.hpp"
#include "lan_match.hpp"
#include "console_overlay.hpp"
#include "match_chat_overlay.hpp"
#include "loading_screen.hpp"
#include "options_screen.hpp"
#include "particle_workers.hpp"
#include "startup_trace.hpp"
#include "steam_library.hpp"
#include "startup_window.hpp"
#include "crash_handler.hpp"
#include "crash_log_path.hpp"
#include "depth_prepass_option.hpp"
#include "model_facts_setup.hpp"
#include "viewer_path.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/platform/game_heap.hpp"
#include "gpu_memory_trace.hpp"
#include "viewer_host.hpp"
#include "viewer_log_cleanup.hpp"
#include "galactic/radar_hud.hpp"
#include "galactic/fleet_drag.hpp"
#include "galactic/ground_hud.hpp"

#include "ui/credits_view.hpp"
#include "ui/input_routing.hpp"
#include "ui/kit.hpp"
#include "ui/load_game_view.hpp"
#include "ui/message_box_view.hpp"
#include "ui/tactical_hud.hpp"
#include "ui/build_queue_dial.hpp"

#include <gdextension_interface.h>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/godot.hpp>

#include "gpu_reset.hpp"
#include <godot_cpp/classes/logger.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/script_backtrace.hpp>

#include <atomic>
#include <mutex>

// Keep Windows macros out of the UI and binding headers.
#ifdef _WIN32
#include "helper_program.hpp"
#include "../../../src/presentation/shader_stage/child_start.hpp"
#include "../../../src/presentation/shader_stage/role_switch.hpp"
#include "crash_writer.hpp"

namespace eawr::crash {
namespace helper = presentation::shader_runtime::helper;
namespace {
helper::Child writer;
}
Channel start_writer(ULONGLONG deadline) noexcept {
    try {
        const auto program = presentation::godot_backend::helper_program("res://common/eawr_shader_helper.exe");
        helper::ChildPlan plan;
        plan.program = program.path.native();
        plan.role_build = program.role_build;
        plan.role = helper::role_crash;
        plan.argument = plan.role;
        plan.shared_bytes = sizeof(Request);
        plan.memory_bytes = 512U * 1024U * 1024U;
        plan.head.resize(sizeof(Request));
        if (helper::start_child(plan, std::chrono::milliseconds(remaining_ms(deadline)), nullptr, writer).outcome == helper::ChildStart::Outcome::started)
            return {writer.process.get(), writer.request.get(), writer.response.get(), static_cast<Request*>(writer.shared)};
    } catch (...) {
        // Use the viewer's in-process dump worker.
    }
    return {};
}
void stop_writer() noexcept {
    // The job kills the child. Skip the optional reap wait after the startup deadline.
    writer.process.reset();
    writer.stop();
}
} // namespace eawr::crash
#endif

using namespace godot;

namespace eawr::presentation::godot_backend {

class EawrGpuResetLogger final : public Logger {
    GDCLASS(EawrGpuResetLogger, Logger)

    std::atomic_flag exiting{};
    std::mutex breadcrumb_lock;
    String last_pass;

protected:
    static void _bind_methods() {}

public:
    String device;

    void _log_message(const String& message, bool error) override {
        // Vulkan dumps these newest first via OS::printerr before CRASH_NOW_MSG.
        if (!error) return;
        const String marker = "Last known breadcrumb: ";
        const auto pos = message.find(marker);
        if (pos < 0) return;
        std::lock_guard lock(breadcrumb_lock);
        if (last_pass.is_empty()) last_pass = message.substr(pos + marker.length()).strip_edges();
    }

    void _log_error(const String& function, const String& file, int32_t, const String& code,
                    const String& rationale, bool, int32_t, const TypedArray<Ref<ScriptBacktrace>>&) override {
        const auto source = file.utf8();
        if (!lost_gpu_device(source.get_data(), rationale.utf8().get_data()) &&
            !lost_gpu_device(source.get_data(), code.utf8().get_data())) return;
        if (exiting.test_and_set()) return;

        String pass;
        {
            std::lock_guard lock(breadcrumb_lock);
            pass = last_pass.is_empty() ? String("unknown") : last_pass;
        }
        // No RenderingServer calls or orderly teardown on a dead device.
        // printerr flushes Godot's file logger before we terminate the process.
        UtilityFunctions::printerr("EAWR GPU reset (exit 74) ", device, " last_pass=", pass, " detected_at=", function);
        end_process_now(gpu_reset_exit_code);
    }
};

static Ref<EawrGpuResetLogger> reset_logger;

void install_gpu_reset_logger() {
    auto* server = RenderingServer::get_singleton();
    if (!server || reset_logger.is_valid()) return;
    auto* os = OS::get_singleton();
    reset_logger.instantiate();
    const auto driver = os->get_video_adapter_driver_info();
    reset_logger->device = String("api=") + server->get_current_rendering_driver_name() +
        " adapter=" + server->get_video_adapter_name() + " driver=" +
        (driver.is_empty() ? String("unknown") : String(" ").join(driver));
    os->add_logger(reset_logger);
    if (os->get_environment("EAWR_TEST_GPU_RESET") == "d3d12")
        reset_logger->_log_error("buffer_create", "drivers/d3d12/rendering_device_driver_d3d12.cpp", 0,
            "", "Can't create buffer of size: 8064, error 0x887a0005.", false, 0, {});
}

} // namespace eawr::presentation::godot_backend

namespace {

// Runs once at SERVERS initialization, before the engine creates the renderer, which reads the setting a single
// time: the opt-in `--eawr-depth-prepass on|off` user argument overrides the project's
// rendering/driver/depth_prepass/enable. No per-frame work.
void apply_depth_prepass_option() {
    const auto arguments = OS::get_singleton()->get_cmdline_user_args();
    const auto selected = eawr::presentation::godot_backend::select_depth_prepass(
        static_cast<std::size_t>(arguments.size()), [&](const std::size_t index) {
            return std::string(arguments[static_cast<int64_t>(index)].utf8().get_data());
        });
    if (!selected.error.empty()) {
        // Loud, like the other --eawr-* options: the value is not applied and the project setting stays in charge.
        UtilityFunctions::printerr(String::utf8(("EAWR: " + selected.error + "; the project setting is used").c_str()));
        UtilityFunctions::push_error(String::utf8(selected.error.c_str()));
    }
    if (selected.value.has_value())
        ProjectSettings::get_singleton()->set_setting("rendering/driver/depth_prepass/enable", *selected.value);
}

void initialize_eawr_viewer(const ModuleInitializationLevel level) {
    if (level == MODULE_INITIALIZATION_LEVEL_SERVERS) {
        apply_depth_prepass_option();
        // Before the renderer, as Steam asks of a game that initialises its library itself.
        eawr::presentation::godot_backend::load_player_steam_library();
    }
    if (level == MODULE_INITIALIZATION_LEVEL_SCENE) {
        using namespace eawr::presentation::godot_backend;
#if defined(_WIN32) || defined(__linux__)
        // No startup message pump here: at SCENE level the engine has not created the display server or the
        // game window yet (kit ddcf crashed in release builds on that path).
        auto* settings = ProjectSettings::get_singleton();
        const String default_log = settings->get_setting("debug/file_logging/log_path", String("user://logs/godot.log"));
        const auto arguments = OS::get_singleton()->get_cmdline_user_args();
        const std::string log = resolve_crash_log_path(default_log.utf8().get_data(),
            static_cast<std::size_t>(arguments.size()), [&](const std::size_t index) {
                return std::string(arguments[static_cast<int64_t>(index)].utf8().get_data());
            });
        const auto path = ViewerPath(std::string(settings->globalize_path(String::utf8(log.c_str())).utf8().get_data())).native();
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        if (!install_crash_handler(path.c_str(), eawr::core::build_identity().data())) {
            const auto fallback = ViewerPath(std::string(settings->globalize_path("user://logs/godot.log").utf8().get_data())).native();
            std::filesystem::create_directories(fallback.parent_path(), error);
            if (!install_crash_handler(fallback.c_str(), eawr::core::build_identity().data()))
                UtilityFunctions::printerr("EAWR crash handler could not initialize; crash files unavailable");
            else UtilityFunctions::printerr("EAWR crash files will use user://logs (custom log path unavailable)");
        }
#ifdef _WIN32
        UtilityFunctions::print("EAWR crash writer: ", crash_writer_name());
#endif
        for (int64_t index = 0; index < arguments.size(); ++index)
            if (arguments[index] == "--eawr-test-crash") deliberate_test_crash();
#endif
        remove_old_viewer_logs();
        UtilityFunctions::print("EAWR game heap: ", eawr::platform::game_heap::name());
        GDREGISTER_INTERNAL_CLASS(EawrGpuResetLogger);
        configure_model_facts_store();
        GDREGISTER_CLASS(eawr::presentation::godot_backend::ViewerHost);
        GDREGISTER_CLASS(eawr::presentation::godot_backend::EawrLoadingScreen);
        GDREGISTER_CLASS(eawr::presentation::godot_backend::EawrGalacticRadar);
        GDREGISTER_CLASS(eawr::presentation::godot_backend::EawrFleetDrag);
        GDREGISTER_CLASS(eawr::presentation::godot_backend::EawrGroundInput);
        GDREGISTER_CLASS(eawr::presentation::godot_backend::EawrOptionsScreen);
        GDREGISTER_CLASS(eawr::presentation::godot_backend::EawrConsoleOverlay);
        GDREGISTER_CLASS(eawr::presentation::godot_backend::EawrMatchChat);
        eawr::presentation::godot_backend::register_ui_kit_classes();
        eawr::presentation::godot_backend::register_ui_input_classes();
        eawr::presentation::godot_backend::register_message_box_classes();
        eawr::presentation::godot_backend::register_lan_lobby_classes();
        eawr::presentation::godot_backend::register_load_game_classes();
        eawr::presentation::godot_backend::register_credits_classes();
        eawr::presentation::godot_backend::register_tactical_hud_classes();
        GDREGISTER_CLASS(eawr::presentation::godot_backend::EawrBuildQueueDial);
    }
}

void uninitialize_eawr_viewer(const ModuleInitializationLevel level) {
    if (level == MODULE_INITIALIZATION_LEVEL_SCENE) {
        using namespace eawr::presentation::godot_backend;
        if (reset_logger.is_valid()) {
            OS::get_singleton()->remove_logger(reset_logger);
            reset_logger.unref();
        }
        // L1.3: every particle lane thread was joined by MapMode::State::~State; a thread still alive here would end the
        // process with a non-zero exit code (std::terminate on a joinable thread). Report it, never abort.
        if (const int leaked = eawr::presentation::godot_backend::ParticleWorkers::live_lane_threads(); leaked != 0) {
            UtilityFunctions::printerr("EAWR-VIEWER-LANE-LEAK ", leaked);
            UtilityFunctions::print("EAWR-VIEWER-LANE-LEAK ", leaked);
        }
        if (const auto facts_line = eawr::platform::model_facts_stats_line(); !facts_line.empty())
            UtilityFunctions::print(String::utf8(facts_line.c_str()));
        // #10067: each of these joins or flushes something; the trace names the one a stalled quit is in.
        namespace shutdown_trace = eawr::presentation::godot_backend::shutdown_trace;
        shutdown_trace::mark("extension shutdown: flushing the model cache");
        eawr::platform::shutdown_model_facts_cache();
        shutdown_trace::mark("extension shutdown: closing the GPU memory journal");
        eawr::presentation::godot_backend::gpu_memory_trace.shutdown_journal();
        shutdown_trace::mark("extension shutdown: stopping the LAN drains");
        eawr::presentation::godot_backend::shutdown_lan_drains();
        shutdown_trace::mark("extension shutdown: done");
        // #10067: unfinished background work was left running. End here, before the library unloads under its threads. The
        // error stream flushes the log first.
        if (eawr::core::AbandonedWork::any()) {
            UtilityFunctions::printerr("EAWR quit: ending with background work unfinished");
            eawr::presentation::godot_backend::end_process_now(
                eawr::presentation::godot_backend::exit_watchdog_exit_code().load());
        }
        eawr::presentation::godot_backend::unload_player_steam_library();
        eawr::presentation::godot_backend::uninstall_crash_handler();
    }
}

} // namespace

extern "C" GDExtensionBool GDE_EXPORT eawr_viewer_library_init(
    GDExtensionInterfaceGetProcAddress get_proc_address,
    GDExtensionClassLibraryPtr library,
    GDExtensionInitialization* initialization) {
#ifdef _WIN32
    FILETIME created{}, exited{}, kernel{}, user{}, now{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        GetSystemTimePreciseAsFileTime(&now);
        ULARGE_INTEGER creation{}, current{};
        creation.LowPart = created.dwLowDateTime; creation.HighPart = created.dwHighDateTime;
        current.LowPart = now.dwLowDateTime; current.HighPart = now.dwHighDateTime;
        if (current.QuadPart >= creation.QuadPart) {
            eawr::presentation::godot_backend::direct_start_origin = "process_start";
            using Trace = eawr::presentation::godot_backend::StartupTrace;
            eawr::presentation::godot_backend::process_start = Trace::Clock::now()
                - std::chrono::duration_cast<Trace::Clock::duration>(
                    std::chrono::duration<double>(static_cast<double>(current.QuadPart - creation.QuadPart) / 1.0e7));
        }
    }
#endif
    GDExtensionBinding::InitObject init(get_proc_address, library, initialization);
    init.register_initializer(initialize_eawr_viewer);
    init.register_terminator(uninitialize_eawr_viewer);
    // SERVERS: the depth pre-pass option must land before the renderer is created.
    init.set_minimum_library_initialization_level(MODULE_INITIALIZATION_LEVEL_SERVERS);
    return init.init();
}
