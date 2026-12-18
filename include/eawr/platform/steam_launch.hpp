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

// Mod launch arguments of the original game. EAWR does not read them, so such a start stays the original game.
[[nodiscard]] inline bool has_mod_arguments(std::wstring_view arguments) {
    for (std::size_t start = 0; start < arguments.size(); ++start) {
        // A token starts the line, or follows a space or an opening quote.
        if (start != 0 && arguments[start - 1] != L' ' && arguments[start - 1] != L'\t' && arguments[start - 1] != L'"') continue;
        for (const std::wstring_view key : {std::wstring_view{L"steammod="}, std::wstring_view{L"modpath="}}) {
            const auto head = arguments.substr(start, key.size());
            if (head.size() == key.size() && ends_with_ascii_nocase(head, key)) return true;
        }
    }
    return false;
}

enum class Route { eawr, original, nothing };

// EAWR when it is still where the launcher said and the start carries no mod arguments; else the kept original game, so
// Steam keeps working after EAWR was deleted.
[[nodiscard]] inline Route choose_route(std::wstring_view arguments, bool eawr_present, bool original_present) {
    if (eawr_present && !has_mod_arguments(arguments)) return Route::eawr;
    return original_present ? Route::original : Route::nothing;
}

} // namespace eawr::platform::steam_launch
