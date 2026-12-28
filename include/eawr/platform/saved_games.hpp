#pragma once

// A session-free view of a save directory (#2942): the same repository the live session lists, deletes and
// loads through (src/platform/galactic/save_repository.cpp), for a front end that has no running game.
// Presentation uses it to list and delete saved games before a campaign exists; restoring one is still
// LiveGameSession::prepare_load.
//
// Each call takes the directory the live session was given (LiveSaveOptions::directory), as a path: the
// repository's string-typed directory is read through the ANSI code page on Windows, so a profile path
// outside it would not round-trip. The list is ordered by stored name, reads every file's header and reports
// an unreadable file as a slot with its diagnostic, exactly as LiveGameSession::save_slots does.

#include "eawr/platform/live_game_session.hpp"
#include "eawr/sim/tactical/replay.hpp"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::platform {

// A missing directory lists no saves; a directory that cannot be read, or more than 1024 saves, fails.
[[nodiscard]] core::Result<std::vector<LiveSaveSlot>> list_saved_games(const std::filesystem::path& directory);
// The stored names only, in the same order and with the same failures. It opens no save, so a caller that
// shows names does not pay for reading every file; a damaged save is listed like any other.
[[nodiscard]] core::Result<std::vector<std::string>> list_saved_game_names(const std::filesystem::path& directory);
// Extracts the recorded tick-zero skirmish setup without starting or re-simulating the battle. A save with a section of
// another version is refused here (checkpoint::check_skirmish_save_version), before a caller compares its data or settings.
[[nodiscard]] core::Result<sim::tactical::TacticalSetup> skirmish_save_setup(std::span<const std::uint8_t> bytes);
// #3989: writes a battle save (LiveSession::request_save's checkpoint) by its stored name as
// `<directory>/<name>.eawrsave` (created when missing), with `hints` as its presentation-hints section
// (0x8000) when not empty, as the live session's disk worker writes a campaign save: an unreadable
// checkpoint, an invalid name, a symbolic link and, without `overwrite`, an existing save are refused.
// `mod_list` (mods::encode_description) becomes the optional mod-list section the Load Game screen shows; empty: none.
// Blocking work: call it off the frame and simulation threads.
[[nodiscard]] core::Result<void> write_battle_save(const std::filesystem::path& directory, std::string_view name,
    std::span<const std::uint8_t> checkpoint, std::span<const std::uint8_t> hints, bool overwrite,
    std::span<const std::uint8_t> mod_list = {});
// Removes one save by its stored name. Refuses an invalid name and a symbolic link.
[[nodiscard]] core::Result<void> delete_saved_game(const std::filesystem::path& directory, std::string_view name);
// The save name rule: 1 to 64 of letters, digits, space, '-' and '_', with no space at either end.
[[nodiscard]] bool valid_saved_game_name(std::string_view name) noexcept;

} // namespace eawr::platform
