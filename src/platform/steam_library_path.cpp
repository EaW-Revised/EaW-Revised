#include "eawr/platform/steam_library_path.hpp"

#include <filesystem>
#include <system_error>

namespace eawr::platform::steam_launch {

namespace {

bool same_text(const std::wstring& left, const std::wstring& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        wchar_t a = left[index];
        wchar_t b = right[index];
#ifdef _WIN32
        // Windows names ignore ASCII letter case.
        if (a >= L'A' && a <= L'Z') a = static_cast<wchar_t>(a - L'A' + L'a');
        if (b >= L'A' && b <= L'Z') b = static_cast<wchar_t>(b - L'A' + L'a');
#endif
        if (a != b) return false;
    }
    return true;
}

} // namespace

std::wstring trusted_library(std::wstring_view library, std::wstring_view game_root) {
    namespace fs = std::filesystem;
    const fs::path named{std::wstring(library)};
    const fs::path folder{std::wstring(game_root)};
    if (!named.is_absolute() || !folder.is_absolute()) return {};
    std::error_code error;
    const fs::path root = fs::canonical(folder, error);
    if (error) return {};
    const fs::path resolved = fs::canonical(named, error);
    if (error) return {};
    const std::wstring own = (root / L"corruption" / L"steam_api64.dll").wstring();
    return same_text(resolved.wstring(), own) ? resolved.wstring() : std::wstring{};
}

} // namespace eawr::platform::steam_launch
