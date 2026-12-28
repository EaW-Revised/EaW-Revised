#pragma once

// Which icon the running viewer shows in its title bar and on the taskbar (owner request 12-02 and 12-10; NOT a
// retail behaviour: the original game never reads a mod's .ico, mods ship them for desktop shortcuts). Engine-free;
// paths are UTF-8 strings.
//
// The active mod chain is walked from the highest-priority folder down (the order the VFS mounts it). A folder
// offers its root's .ico files, then its Data/ folder's; inside one folder (non-recursive) a file named icon.ico
// (any case) comes first, then the others by case-insensitive name. A file is read by what its bytes ARE, not by
// its name (a mod may ship a bitmap or a PNG renamed to .ico): ICO, BMP, PNG, JPEG and WebP. A file that is none
// of these, is damaged or is too large is skipped. With no usable mod icon the caller's fallbacks are used.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::mods::window_icon {

inline constexpr std::string_view revised_icon_name = "revised.ico";
// Logged once when no mod icon and no Revised icon can be read (the window keeps the icon it started with).
inline constexpr std::string_view missing_code = "EAWR-UI-0911";
// Our own limits for a picture offered as a window icon, checked before anything is decoded.
inline constexpr std::uintmax_t max_file_bytes = 8U * 1024U * 1024U;
inline constexpr std::uint32_t max_side = 4096;
// The most pictures an ICO file may list; a longer list is refused. Every entry is decoded (`native` needs all of
// them sound) and entries may share bytes, so the file size alone does not bound the work.
inline constexpr std::uint32_t max_ico_entries = 256;

enum class Format { png, jpeg, bmp, webp };

struct Icon {
    std::string path;       // UTF-8
    bool from_mod{false};   // false: one of the caller's fallbacks (the Revised logo)
    bool native{false};     // a sound ICO file: Windows takes the file itself, with all its sizes
    // The picture, one of two ways. `encoded`: PNG, JPEG or WebP bytes (`format`) for the engine's decoder, with the
    // header's size already checked. Else `rgba`: top-down pixels decoded here (BMP files, ICO bitmap entries).
    // For an ICO file this is its largest, deepest entry.
    Format format{Format::png};
    std::vector<std::uint8_t> encoded;
    std::uint32_t width{0};
    std::uint32_t height{0};
    std::vector<std::uint8_t> rgba;
};

// The folder's own .ico files in the order they are tried; empty for a missing folder.
[[nodiscard]] std::vector<std::string> files_in_folder(std::string_view folder);
// The mod folder's root files first, then its Data/ folder's.
[[nodiscard]] std::vector<std::string> files_in_mod(std::string_view mod_folder);
// The file's picture by content; nullopt when it is missing, unknown, damaged or over a limit.
[[nodiscard]] std::optional<Icon> read_icon(std::string_view path);

// The host's last word on a readable picture: false refuses it (the engine could not decode it) and the walk goes on.
using Accept = bool (*)(const Icon& icon, void* context);

// The first usable icon: the mods' files (`mod_folders` run highest priority first), then `fallbacks` in order
// (empty entries are ignored). `skipped` collects the files that were tried and not used.
[[nodiscard]] std::optional<Icon> choose(std::span<const std::string> mod_folders, std::span<const std::string> fallbacks,
                                         Accept accept = nullptr, void* context = nullptr,
                                         std::vector<std::string>* skipped = nullptr);

} // namespace eawr::mods::window_icon
