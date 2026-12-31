#pragma once

#include "viewer_path.hpp"

#include <string>
#include <system_error>

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>

namespace eawr::presentation::godot_backend {
// The folder of the running version, where Revised\ and shader-runtime\ lie: <folder>/godot/<engine> and <folder>/project.
// On Windows EAWR.exe starts the engine from one fixed place per user (apps/launcher/src/engine_home.hpp), so a player's
// folder is the one whose EAWR.exe lies beside the project this viewer was loaded from. Everywhere else (a lab lane, a
// developer's start, Linux) the engine says where the folder is.
[[nodiscard]] inline std::filesystem::path player_folder() {
    const auto native = [](const godot::String& text) {
        const auto utf8 = text.utf8();
        return ViewerPath{std::string(utf8.get_data(), static_cast<std::size_t>(utf8.length()))}.native();
    };
#ifdef _WIN32
    auto project = native(godot::ProjectSettings::get_singleton()->globalize_path("res://"));
    if (!project.has_filename()) project = project.parent_path(); // the trailing separator
    std::error_code error;
    if (project.is_absolute() && std::filesystem::is_regular_file(project.parent_path() / "EAWR.exe", error)) return project.parent_path();
#endif
    return native(godot::OS::get_singleton()->get_executable_path()).parent_path().parent_path();
}
} // namespace eawr::presentation::godot_backend
