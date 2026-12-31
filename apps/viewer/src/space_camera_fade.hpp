#pragma once

#include "eawr/presentation/camera/camera.hpp"
#include "eawr/presentation/camera/retreat_flight.hpp"

#include <array>
#include <cmath>

namespace eawr::viewer {

// RC-02. Only a free camera visits the population, plus one pass to restore it on exit.
class SpaceCameraFade final {
public:
    SpaceCameraFade() = default;
    explicit SpaceCameraFade(const presentation::camera::Constants& unlocked)
        : begin_(unlocked.object_fade_begin), end_(unlocked.object_fade_end) {}

    template<class Draw>
    void update(const bool unlocked, const std::array<float, 3>& eye, Draw&& draw) {
        const bool enabled = unlocked && end_ > 0 && begin_ >= 0 && end_ >= begin_;
        if (!enabled && !active_) return;
        active_ = enabled;
        // The camera is in render coordinates, the object roots in map coordinates.
        eye_ = {eye[0], -eye[2], eye[1]};
        draw(*this);
    }

    [[nodiscard]] float opacity(const std::array<float, 3>& at, const bool background) const noexcept {
        if (!active_ || background) return 1.0F;
        const float dx = at[0] - eye_[0], dy = at[1] - eye_[1], dz = at[2] - eye_[2];
        return presentation::camera::retreat_object_fade(std::sqrt(dx * dx + dy * dy + dz * dz), begin_, end_);
    }

private:
    float begin_{}, end_{};
    bool active_{};
    std::array<float, 3> eye_{};
};

} // namespace eawr::viewer
