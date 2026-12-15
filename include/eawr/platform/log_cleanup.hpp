#pragma once

#include "eawr/platform/publish_files.hpp" // include-guard: keep (std::filesystem, as the API uses it)

#include <cstddef>
#include <cstdint>
#include <string>

namespace eawr::platform {

// The game's startup cleanup of its own old log, crash and GPU-memory journal files.
struct LogCleanupRequest {
    std::filesystem::path user_data;   // the game's user-data folder (Godot's user://)
    std::filesystem::path current_log; // this session's log; never removed
    std::uint64_t process_id{};        // this session's journals are named after it; never removed
    std::filesystem::file_time_type now{std::filesystem::file_time_type::clock::now()};
};

struct LogCleanupReport {
    std::size_t removed{};
    std::uintmax_t removed_bytes{};
    std::size_t failed{};
    std::string first_failure; // empty when nothing failed
};

// Removes the files with our own names that were last written more than 7 days before `request.now`, in these folders
// only (no recursion): <user_data>/logs, <user_data>/launcher and, for each extra instance <n>, <user_data>/instances/<n>/
// launcher and that instance's own logs folder. Links and junctions are neither followed nor removed. Replays (also the
// failure replays beside the log and their companions), saves, profiles and settings match no name here. A failure is
// counted in the report and never stops the rest.
[[nodiscard]] LogCleanupReport remove_old_logs(const LogCleanupRequest& request);

} // namespace eawr::platform
