#pragma once

#include "eawr/presentation/animation/animation.hpp"

#include <memory>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

// Adjacent model surfaces need the same unanimated pose for their bounds
// and initial skin. Only the composed uploads own it. A dropped model or
// the end of the batch must not leave a geometry or pose pin behind.
class SurfaceBindPoses final {
public:
    using Bones = std::vector<animation::BonePose>;

    [[nodiscard]] static std::shared_ptr<const Bones> sample(const assets::Model& model) {
        auto player = animation::Player::create(model);
        if (!player) return {};
        auto pose = player.value().sample({});
        if (!pose) return {};
        return std::make_shared<const Bones>(std::move(pose.value().bones));
    }

    [[nodiscard]] std::shared_ptr<const Bones> get(const std::shared_ptr<const assets::Model>& model) {
        if (!model) return {};
        if (owner_.lock() == model) {
            if (auto pose = last_.lock()) return pose;
        }
        auto pose = sample(*model);
        owner_ = model;
        last_ = pose;
        return pose;
    }

private:
    std::weak_ptr<const assets::Model> owner_;
    std::weak_ptr<const Bones> last_;
};

} // namespace eawr::presentation::godot_backend
