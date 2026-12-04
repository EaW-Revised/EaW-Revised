#pragma once

// Which .ico the running viewer shows in its title bar and on the taskbar (owner request 12-02; NOT a retail
// behaviour: the original game never reads a mod's .ico, mods ship them for desktop shortcuts). Engine-free;
// paths are UTF-8 strings (the listing itself is in src/mods/window_icon.cpp).
//
// The active mod chain is walked from the highest-priority folder down (the order the VFS mounts it). A folder
// supplies the icon when its root holds .ico files, else when its Data/ folder does; then the next folder is tried.
// Inside one folder (non-recursive): a file named icon.ico (any case) wins, else the only .ico, else the first
// by case-insensitive name. With no mod icon the Revised layer's revised.ico is used.

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace eawr::mods::window_icon {

inline constexpr std::string_view revised_icon_name = "revised.ico";
// Logged once when neither a mod icon nor the Revised layer's file exists (the engine's own icon stays).
inline constexpr std::string_view missing_code = "EAWR-UI-0911";

struct Choice {
    std::string path;     // UTF-8
    bool from_mod{false}; // false: the Revised layer's own icon
};

// The pick inside one folder (its own files only); nullopt when the folder has no .ico file.
[[nodiscard]] std::optional<std::string> pick_in_folder(std::string_view folder);
// The mod folder's root first, then its Data/ folder.
[[nodiscard]] std::optional<std::string> pick_in_mod(std::string_view mod_folder);
// `mod_folders` run highest priority first; `revised_root` is the Revised layer's folder (empty when it is off).
[[nodiscard]] std::optional<Choice> choose(std::span<const std::string> mod_folders, std::string_view revised_root);

} // namespace eawr::mods::window_icon
