#pragma once

#include "eawr/presentation/camera/controller.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace eawr::presentation::godot_backend {

// The drawn camera queried by battle input, independent of the map renderer.
class BattleCamera {
public:
    virtual ~BattleCamera() = default;
    [[nodiscard]] virtual bool live_camera_free() const { return false; }
    // A cinematic or battlecam shot owns the drawn camera: the pointer's ground ray means nothing then.
    [[nodiscard]] virtual bool live_camera_movie() const { return false; }
    // TT-9: how many camera steps consumed scroll input; the tether camera ends when it moves (#9832).
    [[nodiscard]] virtual std::uint64_t live_camera_scroll_serial() const { return 0; }
    [[nodiscard]] virtual std::optional<camera::TacticalFrame> live_camera_frame() const = 0;
    [[nodiscard]] virtual std::optional<camera::SourceTargetBounds> live_camera_bounds() const = 0;
    [[nodiscard]] virtual std::pair<bool, bool> live_camera_pointer_mode(bool ctrl) const = 0;
    virtual void live_camera_focus(float source_x, float source_y) = 0;
    virtual void live_camera_overview_key() = 0;
    [[nodiscard]] virtual std::string live_camera_overview() const = 0;
};

} // namespace eawr::presentation::godot_backend
