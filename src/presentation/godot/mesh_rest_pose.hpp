#pragma once

#include "eawr/presentation/animation/animation.hpp"

#include <memory>
#include <optional>

namespace eawr::presentation::godot_backend::detail {

// A ModelUpload often draws one surface at a time. Reuse only the last
// immutable snapshot's validated bind pose, without pinning its geometry.
class RigidRestCache final {
public:
    [[nodiscard]] std::optional<animation::Pose>& select(const assets::Model& source,
        const std::shared_ptr<const assets::Model>& snapshot, std::optional<animation::Pose>& scratch) noexcept {
        // Derived views, reloads and large rigs keep the upload-local path.
        if (snapshot.get() != &source || source.bones.size() > 4096) return scratch;
        if (owner_.lock() != snapshot) {
            rest_.reset();
            owner_ = snapshot;
        }
        return rest_;
    }

private:
    std::weak_ptr<const assets::Model> owner_;
    std::optional<animation::Pose> rest_;
};

// GM-05: validate the rigid bind pose before choosing eager or dormant upload.
inline bool prepare_rigid_rest_pose(const assets::Model& source, const bool rigid,
    std::optional<animation::Pose>& rest) {
    if (!rigid || rest) return true;
    auto player = animation::Player::create(source);
    if (!player) return false;
    auto sampled = player.value().sample({});
    if (!sampled) return false;
    rest = std::move(sampled.value());
    return true;
}

} // namespace eawr::presentation::godot_backend::detail
