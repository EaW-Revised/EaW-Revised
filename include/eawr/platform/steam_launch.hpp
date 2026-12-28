#pragma once

// Starting EAWR from the Steam library (opt-in, off by default): the names shared by the stand-in program that takes the
// place of the game's Forces of Corruption entry and by the viewer, and the two decisions they make. Nothing here ships a
// Steam file: the viewer loads the player's own installed Steam library, and only when Steam started the game.

#include <string_view>

namespace eawr::platform::steam_launch {

// The files the stand-in and the launcher keep beside the Forces of Corruption entry at the install root.
inline constexpr wchar_t kKeptOriginal[] = L"runme2.eawr-original.exe";
inline constexpr wchar_t kSettingsFile[] = L"runme2.eawr.json";
// Set by the stand-in for the processes it starts: the full path of the installed Steam library.
inline constexpr wchar_t kLibraryVariable[] = L"EAWR_STEAM_API";
// Set by Steam in every process it starts for a game.
inline constexpr wchar_t kAppIdVariable[] = L"SteamAppId";
inline constexpr wchar_t kGameAppId[] = L"32470";

[[nodiscard]] inline bool ends_with_ascii_nocase(std::wstring_view text, std::wstring_view suffix) {
    if (suffix.size() > text.size()) return false;
    text.remove_prefix(text.size() - suffix.size());
    for (std::size_t index = 0; index < suffix.size(); ++index) {
        wchar_t left = text[index];
        wchar_t right = suffix[index];
        if (left >= L'A' && left <= L'Z') left = static_cast<wchar_t>(left - L'A' + L'a');
        if (right >= L'A' && right <= L'Z') right = static_cast<wchar_t>(right - L'A' + L'a');
        if (left != right) return false;
    }
    return true;
}

// The viewer looks at a named library only for a game Steam started as this app.
[[nodiscard]] inline bool library_requested(std::wstring_view app_id, std::wstring_view library) {
    return app_id == kGameAppId && !library.empty();
}

// A mod launch argument of the original game: STEAMMOD=<Workshop id> or MODPATH=<folder>, the name in any case. A start
// that carries some opens Revised Launcher all the same, which picks or makes the mod profile with those mods.
[[nodiscard]] inline bool is_mod_argument(std::wstring_view argument) {
    for (const std::wstring_view key : {std::wstring_view{L"steammod="}, std::wstring_view{L"modpath="}}) {
        const auto head = argument.substr(0, key.size());
        if (head.size() == key.size() && ends_with_ascii_nocase(head, key)) return true;
    }
    return false;
}

enum class Route { eawr, original, nothing };

// EAWR when it is still where the launcher said, whatever the start's arguments are; else the kept original game, so
// Steam keeps working after EAWR was deleted.
[[nodiscard]] inline Route choose_route(bool eawr_present, bool original_present) {
    if (eawr_present) return Route::eawr;
    return original_present ? Route::original : Route::nothing;
}

} // namespace eawr::platform::steam_launch
