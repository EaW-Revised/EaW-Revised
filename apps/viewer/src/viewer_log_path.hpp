#pragma once

// #6483: log_path.hpp with the folders of this process. Every path the viewer prints to godot.log goes through here. The
// reports (--eawr-report) keep the full text.
#include "eawr/vfs/vfs.hpp"
#include "log_path.hpp"
#include "viewer_path.hpp"
#include "viewer_profile_arguments.hpp"

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/variant/string.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::godot_backend {

// The user-data and project folders only: usable before the command line's mod profile is read.
[[nodiscard]] inline std::vector<LogFolder> viewer_own_log_folders() {
    std::vector<LogFolder> folders;
    if (const auto* os = godot::OS::get_singleton(); os != nullptr)
        folders.push_back({"user://", os->get_user_data_dir().utf8().get_data()});
    if (const auto* settings = godot::ProjectSettings::get_singleton(); settings != nullptr)
        folders.push_back({"res://", settings->globalize_path("res://").utf8().get_data()});
    return folders;
}

[[nodiscard]] inline std::vector<LogFolder> viewer_log_folders() {
    auto folders = viewer_own_log_folders();
    add_argument_log_folders(folders,
        []() -> const std::vector<std::string>& { return viewer_profile_options().arguments; },
        [](const std::string& value) {
            std::vector<std::string> paths;
            for (const auto& folder : vfs::mod_chain_folders(ViewerPath{value}.native())) paths.push_back(ViewerPath::utf8(folder));
            return paths;
        });
    return folders;
}

// `path` is UTF-8; a native path comes through ViewerPath::utf8.
[[nodiscard]] inline godot::String viewer_log_path(const std::string_view path) {
    return godot::String::utf8(log_path(path, viewer_log_folders()).c_str());
}
[[nodiscard]] inline godot::String viewer_log_text(const std::string_view text) {
    return godot::String::utf8(log_text(text, viewer_log_folders()).c_str());
}

} // namespace eawr::presentation::godot_backend
