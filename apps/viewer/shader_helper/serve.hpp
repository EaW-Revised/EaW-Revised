#pragma once
// The work of the shader translator's own process. Two programs do it: eawr_shader_helper.exe (a source tree, the graphics hosts)
// and EAWR.exe in its helper role (an installed game).
namespace eawr::shader_helper {
// The three handles as decimal numbers and the package folder. Returns the exit code; it lets no exception out.
[[nodiscard]] int serve(const wchar_t* mapping, const wchar_t* request, const wchar_t* response, const wchar_t* package) noexcept;
} // namespace eawr::shader_helper
