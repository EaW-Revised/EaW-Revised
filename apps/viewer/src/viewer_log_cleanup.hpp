#pragma once

// Once per process start: removes the game's own log, crash and GPU-memory journal files older than 7 days
// (eawr/platform/log_cleanup.hpp). A failure prints one line and never stops the start.
#include "crash_log_path.hpp"
#include "eawr/platform/log_cleanup.hpp"
#include "viewer_path.hpp"
#include "viewer_log_path.hpp"

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <exception>
#include <string>

namespace eawr::presentation::godot_backend {

inline void remove_old_viewer_logs() try {
    auto* os = godot::OS::get_singleton();
    auto* settings = godot::ProjectSettings::get_singleton();
    const godot::String default_log = settings->get_setting("debug/file_logging/log_path", godot::String("user://logs/godot.log"));
    const auto arguments = os->get_cmdline_user_args();
    const std::string log = resolve_crash_log_path(default_log.utf8().get_data(),
        static_cast<std::size_t>(arguments.size()), [&](const std::size_t index) {
            return std::string(arguments[static_cast<int64_t>(index)].utf8().get_data());
        });
    platform::LogCleanupRequest request;
    request.user_data = ViewerPath(std::string(os->get_user_data_dir().utf8().get_data())).native();
    request.current_log = ViewerPath(std::string(settings->globalize_path(godot::String::utf8(log.c_str())).utf8().get_data())).native();
    request.process_id = static_cast<std::uint64_t>(os->get_process_id());
    const auto report = platform::remove_old_logs(request);
    if (report.removed > 0)
        godot::UtilityFunctions::print(godot::String::utf8(("EAWR log cleanup: removed " + std::to_string(report.removed)
            + " files older than 7 days (" + std::to_string(report.removed_bytes) + " bytes)").c_str()));
    if (report.failed > 0)
        godot::UtilityFunctions::printerr(godot::String::utf8(("EAWR log cleanup: " + std::to_string(report.failed)
            + " items skipped; first: " + report.first_failure).c_str()));
} catch (const std::exception& error) {
    godot::UtilityFunctions::printerr("EAWR log cleanup failed: ",
        godot::String::utf8(log_text(error.what(), viewer_own_log_folders()).c_str()));
}

} // namespace eawr::presentation::godot_backend
