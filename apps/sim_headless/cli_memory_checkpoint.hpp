#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <thread>

namespace sim_headless::cli {

// The EAWR_GC_MEMORY_DIR handshake: the run stands still at `tick` until the external sampler writes <tick>.release. Returns
// what to report when it does not within `timeout`, nothing when it did. Diagnostic only, never simulation state.
[[nodiscard]] inline std::optional<std::string> await_memory_release(const std::filesystem::path& directory,
    const std::uint64_t tick, const std::chrono::milliseconds timeout,
    const std::chrono::milliseconds poll = std::chrono::milliseconds(50)) {
    const auto release = directory / (std::to_string(tick) + ".release");
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::error_code error;
    while (!std::filesystem::exists(release, error)) {
        if (std::chrono::steady_clock::now() >= deadline)
            return "the memory sampler never released tick " + std::to_string(tick) + " (no " + release.string()
                + "); unset EAWR_GC_MEMORY_DIR for a run without a sampler";
        std::this_thread::sleep_for(poll);
    }
    return std::nullopt;
}

} // namespace sim_headless::cli
