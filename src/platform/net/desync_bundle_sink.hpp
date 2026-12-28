#pragma once

#include "eawr/net/desync_monitor.hpp"
#include "eawr/platform/publish_files.hpp" // include-guard: keep (std::filesystem, as the API uses it)

#include <cstddef>
#include <cstdint>

namespace eawr::presentation::godot_backend {

// What one match may write. A bundle is at most about 100 MB (net::DesyncOptions), so a peer that keeps
// reporting another hash cannot fill the disk.
struct DesyncBundleLimits {
    std::size_t incidents{8};
    std::uint64_t bytes{512ULL * 1024 * 1024};
};

// Writes desync bundles as folders under `root`, for one match: make a new sink for the next one. A
// rebuilt bundle of the same incident replaces its own folder, a folder of another match stays, and a
// bundle over the limits is refused with a diagnostic. Calls from several threads are safe.
// The returned location is UTF-8.
[[nodiscard]] net::DiagnosticSink desync_bundle_sink(std::filesystem::path root, DesyncBundleLimits limits = {});

} // namespace eawr::presentation::godot_backend
