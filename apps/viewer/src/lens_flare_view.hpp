#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/presentation/space/lens_flare.hpp"

#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/variant/rid.hpp>

#include <string>

namespace eawr::presentation::godot_backend {

// The sun's lens flare (docs/behaviour/sun-lens-flare.md): all its parts in one mesh, one material and one draw. The vertex stage
// places them from the camera that draws the frame, so nothing is written while the camera moves but the strength, and nothing is
// drawn with the sun out of view.
class LensFlareView final {
public:
    // `toward_sun` in the render basis. A flare that can not be drawn says why in failure().
    LensFlareView(godot::Node3D& host, const space::LensFlare& flare, const assets::Texture& texture, const assets::Vec3f& toward_sun);
    ~LensFlareView();
    LensFlareView(const LensFlareView&) = delete;
    LensFlareView& operator=(const LensFlareView&) = delete;

    void frame(const FixedCamera& camera, double seconds);
    [[nodiscard]] const std::string& failure() const noexcept { return failure_; }
    [[nodiscard]] float strength() const noexcept { return strength_; }

private:
    godot::Ref<godot::ImageTexture> texture_;
    godot::RID shader_, material_, mesh_, instance_;
    assets::Vec3f toward_sun_;
    std::string failure_;
    float strength_{};
};

} // namespace eawr::presentation::godot_backend
