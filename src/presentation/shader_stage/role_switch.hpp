#pragma once
// How the game asks EAWR.exe to be a helper, the shader translator's or the film player's, instead of the launcher
// (docs/behaviour/shader-helper.md, SHP-10). Both signs are needed: the first argument and a variable that only the child's environment gets.
#include <string_view>

namespace eawr::presentation::shader_runtime::helper {
inline constexpr std::wstring_view role_switch = L"--eawr-helper", role_number = L"2", role_shader = L"shader", role_film = L"film",
    role_crash = L"crash";
inline constexpr const wchar_t* role_variable = L"EAWR_HELPER_ROLE"; // any value
} // namespace eawr::presentation::shader_runtime::helper
