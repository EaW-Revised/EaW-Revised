#pragma once
// EAWR.exe as the shader translator's or the film player's helper (docs/behaviour/shader-helper.md, SHP-10): Windows only.
#include <array>
#include <optional>
#include <string_view>

namespace eawr::launcher {

inline constexpr int kExitHelperRefused = 2;

struct HelperCall {
    enum class Kind { launcher, refused, shader, film, crash } kind = Kind::launcher;
    std::array<const wchar_t*, 4> values{};   // shader and film: the three handles, and the package folder or the film library
};
// What a start asks for. `marked`: the variable that only the game gives its helper is set. `line`: the whole command line, for a
// start whose arguments could not be read (`arguments` null). One sign without the other, or anything but the exact form, is
// refused: such a process must never go on as the launcher.
[[nodiscard]] HelperCall helper_call(int count, const wchar_t* const* arguments, bool marked, std::wstring_view line) noexcept;

// The first statement of wWinMain: the exit code of a start that is a helper's, or nullopt for the launcher's own start.
[[nodiscard]] std::optional<int> run_as_helper() noexcept;

} // namespace eawr::launcher
