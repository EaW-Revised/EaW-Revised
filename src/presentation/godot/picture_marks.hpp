#pragma once
// Pictures by the id of their render target: marked on the render thread, read on the main thread. A view that is drawn
// only once and then kept (a galaxy layer, the sky picture for reflections) looks here whether that one frame was good.
// No engine types, so it is unit tested on the CPU.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_set>

namespace eawr::presentation::godot_backend {

class PictureMarks final {
public:
    // Every drawn frame reports its picture, so the usual case (no marks at all) is one load.
    void set(const std::uint64_t picture, const bool marked) {
        if (!marked && !any()) return;
        const std::scoped_lock lock(mutex_);
        if (marked) pictures_.insert(picture);
        else pictures_.erase(picture);
        count_.store(pictures_.size(), std::memory_order_release);
    }

    void clear() {
        const std::scoped_lock lock(mutex_);
        pictures_.clear();
        count_.store(0, std::memory_order_release);
    }

    [[nodiscard]] bool any() const noexcept { return count_.load(std::memory_order_acquire) != 0; }

    [[nodiscard]] bool contains(const std::uint64_t picture) const {
        if (!any()) return false;
        const std::scoped_lock lock(mutex_);
        return pictures_.contains(picture);
    }

private:
    mutable std::mutex mutex_;
    std::unordered_set<std::uint64_t> pictures_;
    std::atomic<std::size_t> count_{};
};

// The pictures whose latest frame is not to be kept (stored_output.hpp): it could not be decoded, or not be drawn.
[[nodiscard]] inline PictureMarks& undecoded_pictures() {
    static PictureMarks value;
    return value;
}

// The pictures the engine could not make: scene buffers by their render target, a viewport's own picture by its texture.
// It makes them again only for a new size, so the main thread asks for that (apps/viewer/src/picture_retry.hpp).
[[nodiscard]] inline PictureMarks& lost_pictures() {
    static PictureMarks value;
    return value;
}

} // namespace eawr::presentation::godot_backend
