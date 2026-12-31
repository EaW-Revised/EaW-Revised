#pragma once

#include <cstdint>
#include <optional>

namespace eawr::core::host {

// Questions about the machine the process runs on, for load-time tuning and diagnostics only. The answers never feed
// simulation state, hashes or replay bytes. They live here, outside the simulation-boundary directories, because they
// read the clock and the operating system.

// A monotonic clock in nanoseconds: only differences of two reads mean anything.
[[nodiscard]] std::int64_t monotonic_ns() noexcept;

// Physical memory in bytes; 0 when the host cannot say.
[[nodiscard]] std::uint64_t physical_memory_bytes() noexcept;
// What a program can still take without the system swapping, now; 0 when unknown.
[[nodiscard]] std::uint64_t available_memory_bytes() noexcept;

// This process's resident bytes (Windows: working set; Linux: resident set) and private bytes (Windows: committed private usage;
// Linux: anonymous resident pages, RssAnon); each 0 when the host cannot say. For diagnostics that bracket a
// piece of work (what one script engine costs), never for a decision.
struct ProcessMemory final { std::uint64_t resident_bytes{}, private_bytes{}; };
[[nodiscard]] ProcessMemory process_memory_bytes() noexcept;

// Prefer the drive letter's own seek penalty. If unavailable, check every disk backing
// the volume. An incomplete answer or a non-Windows host leaves the result unknown.
[[nodiscard]] std::optional<bool> volume_seek_penalty(wchar_t drive_letter) noexcept;

} // namespace eawr::core::host
