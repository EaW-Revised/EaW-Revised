#pragma once

#include "eawr/presentation/renderer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace eawr::viewer::galactic {

// WGP-01a: each layer can have its own depth range and, during resize, projection.
// Compare exactly so even the smallest camera motion reaches the billboards.
[[nodiscard]] inline bool change_camera(std::optional<presentation::FixedCamera>& applied,
                                        const presentation::FixedCamera& camera) noexcept {
    if (applied && applied->width == camera.width && applied->height == camera.height
        && applied->vertical_fov_degrees == camera.vertical_fov_degrees
        && applied->near_plane == camera.near_plane && applied->far_plane == camera.far_plane
        && applied->eye == camera.eye && applied->target == camera.target && applied->up == camera.up) return false;
    applied = camera;
    return true;
}

// WGUI-05/60/62: a new observer publication can change discovery at the same
// tick. The camera can change the chosen surface without a publication.
struct SurfaceSelection final {
    std::uint64_t publication{}, orders_built{}, transforms_sent{}, target{};
    int alternate{};
    friend bool operator==(const SurfaceSelection&, const SurfaceSelection&) = default;
};

// The world (0) stays live. Each nonworld pass consumes its predecessor's
// filtered colour, so changing an upstream pass also changes every successor.
class SceneRefresh final {
public:
    void invalidate(const std::size_t layer) noexcept {
        if (layer == 0 || layer >= dirty_.size()) return;
        for (std::size_t index = layer; index < dirty_.size(); ++index) dirty_[index] = true;
    }
    void invalidate_all() noexcept { invalidate(1); }

    // A removed owner still contributes pixels to the retained texture until
    // its layer is redrawn. Cover both live work and the first frame after any
    // teardown (including an in-game load), without dirtying upstream passes.
    void observe_dynamic_owners(const std::array<bool, 4>& owners) noexcept {
        for (std::size_t layer = 1; layer < owners.size(); ++layer)
            if (owners[layer] || dynamic_owners_[layer]) invalidate(layer);
        dynamic_owners_ = owners;
    }

    // A layer whose latest picture could not be decoded is dark. It is drawn again, for a kept picture has no other frame
    // to put it right: at once, then every half second, so a driver that keeps refusing does not cost a redraw of the
    // chain on every frame. Once per visible frame with a monotonic millisecond clock. A bypassed layer shows nothing and
    // waits until it is drawn.
    void observe_undecoded(const std::array<bool, 4>& undecoded, const std::array<bool, 4>& bypassed,
                           const std::uint64_t now_ms) noexcept {
        for (std::size_t layer = 1; layer < undecoded.size(); ++layer) {
            if (!undecoded[layer] || bypassed[layer]) {
                undecoded_[layer] = false;
                continue;
            }
            if (undecoded_[layer] && now_ms < retry_ms_[layer]) continue;
            undecoded_[layer] = true;
            retry_ms_[layer] = now_ms + undecoded_pause_ms;
            invalidate(layer);
        }
    }
    static constexpr std::uint64_t undecoded_pause_ms = 500;

    // Called once just before a rendered frame. Hidden owners retain pending
    // work; returning to the galaxy refreshes every cached texture before use.
    // A bypassed layer holds nothing and its successor reads its predecessor's picture directly (#10790): it is
    // never drawn and its picture is current by construction. Its work stays pending, so it is drawn the frame it
    // leaves the bypass.
    [[nodiscard]] std::array<bool, 4> begin_frame(const bool visible, const std::array<bool, 4>& bypassed = {}) noexcept {
        if (!visible) {
            visible_ = false;
            return {};
        }
        if (!visible_) invalidate_all();
        visible_ = true;
        std::array<bool, 4> refresh{true, false, false, false};
        for (std::size_t index = 1; index < dirty_.size(); ++index) {
            if (bypassed[index]) {
                valid_[index] = true;
                continue;
            }
            refresh[index] = dirty_[index];
            if (refresh[index]) {
                ++requests_[index];
                valid_[index] = true;
                dirty_[index] = false;
            }
        }
        return refresh;
    }

    [[nodiscard]] bool valid(const std::size_t layer) const noexcept { return valid_[layer]; }
    [[nodiscard]] std::uint64_t requests(const std::size_t layer) const noexcept { return requests_[layer]; }

private:
    bool visible_{};
    std::array<bool, 4> dirty_{false, true, true, true};
    std::array<bool, 4> valid_{};
    std::array<std::uint64_t, 4> requests_{};
    std::array<bool, 4> dynamic_owners_{};
    std::array<bool, 4> undecoded_{};
    std::array<std::uint64_t, 4> retry_ms_{};
};

} // namespace eawr::viewer::galactic
