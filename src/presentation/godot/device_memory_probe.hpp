#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace eawr::presentation::godot_backend::detail {

struct DeviceMemory final {
    std::uint64_t bytes{};
    std::string source;
    std::uint64_t device_local_bytes{};
    // What this process has taken from the driver, on the card and in main memory (the memory budget's own figures).
    std::uint64_t taken{}, taken_system{};
};

// What the engine uses of the memory blocks it took. It takes a block of up to 256 MiB for a few textures more, and Windows
// counts a block as memory of the process, so the two figures explain a jump that no upload explains.
struct DeviceBlocks final {
    std::uint64_t used{}, taken{}, taken_system{};
};
// The figures of the last finished sample, and a request for the next one on the render thread. It never waits, unless asked to:
// then the figures are those of now, with everything that was sent to the card before.
[[nodiscard]] DeviceBlocks sample_device_blocks(bool wait = false);

// A cached process-wide sample, refreshed explicitly before live target changes.
// Pending is distinct from a completed, unsupported probe:
// callers must not disable the adaptive budget while the render thread is sampling.
class DeviceMemoryProbe final {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto pending_warning_delay = std::chrono::seconds{1};

    [[nodiscard]] bool begin(const Clock::time_point now = Clock::now(), const bool refresh = false) {
        std::lock_guard lock(mutex_);
        if (requested_ && (!refresh || !memory_)) return false;
        requested_ = true;
        memory_.reset();
        pending_warned_ = false;
        requested_at_ = now;
        return true;
    }
    void publish(DeviceMemory memory) {
        std::lock_guard lock(mutex_);
        memory_ = std::move(memory);
    }
    [[nodiscard]] bool warn_pending_once(const Clock::time_point now = Clock::now()) {
        std::lock_guard lock(mutex_);
        if (!requested_ || memory_ || pending_warned_ || now - requested_at_ < pending_warning_delay) return false;
        pending_warned_ = true;
        return true;
    }
    [[nodiscard]] std::optional<DeviceMemory> memory() const {
        std::lock_guard lock(mutex_);
        return memory_;
    }

private:
    mutable std::mutex mutex_;
    bool requested_{}, pending_warned_{};
    Clock::time_point requested_at_{};
    std::optional<DeviceMemory> memory_;
};

// The engine dispatcher executes inline in Safe mode and queues in Separate mode.
// Keep that dispatch outside the cache lock, including an immediate publication.
template<class Dispatch, class Warn>
[[nodiscard]] std::optional<DeviceMemory> request_device_memory(DeviceMemoryProbe& probe,
    Dispatch&& dispatch, Warn&& warn,
    const DeviceMemoryProbe::Clock::time_point now = DeviceMemoryProbe::Clock::now(), const bool refresh = false) {
    if (probe.begin(now, refresh)) std::forward<Dispatch>(dispatch)();
    else if (probe.warn_pending_once(now)) std::forward<Warn>(warn)();
    return probe.memory();
}

} // namespace eawr::presentation::godot_backend::detail
