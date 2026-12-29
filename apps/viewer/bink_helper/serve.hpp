#pragma once
// The work of the film player's own process. Two programs do it: eawr_bink_helper.exe (a source tree, the graphics hosts) and EAWR.exe
// in its helper role (an installed game).
namespace eawr::bink_helper {
// The three handles as decimal numbers and the film library of the player's game. Returns the exit code; it lets no exception out.
[[nodiscard]] int serve(const wchar_t* mapping, const wchar_t* request, const wchar_t* response, const wchar_t* library) noexcept;
} // namespace eawr::bink_helper
