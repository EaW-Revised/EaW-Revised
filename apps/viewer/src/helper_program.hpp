#pragma once
// Which program the game starts for shaders and films (docs/behaviour/shader-helper.md, SHP-11).
#include "viewer_path.hpp"

namespace eawr::presentation::godot_backend {
struct HelperProgram final {
    std::filesystem::path path;
    std::string role_build; // not empty: `path` is EAWR.exe, asked to take the helper role of this build
};
// `own`: the resource name of the small program that a source tree and the graphics hosts have for it. Main thread only.
[[nodiscard]] HelperProgram helper_program(const char* own);
} // namespace eawr::presentation::godot_backend
