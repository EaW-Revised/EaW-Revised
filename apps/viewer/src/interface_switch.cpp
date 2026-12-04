#include "interface_switch.hpp"

#include <algorithm>
#include <vector>

namespace eawr::presentation::godot_backend {

namespace {

std::vector<InterfaceFollower*>& followers() {
    static auto* const value = new std::vector<InterfaceFollower*>; // never destroyed, like the switch
    return *value;
}

} // namespace

void InterfaceSwitch::Subscription::reset() {
    if (follower_ != nullptr) InterfaceSwitch::instance().remove(follower_);
    follower_ = nullptr;
}

InterfaceSwitch& InterfaceSwitch::instance() {
    static InterfaceSwitch* const value = new InterfaceSwitch;
    return *value;
}

bool InterfaceSwitch::press() {
    const bool hidden = state_.toggle();
    notify(hidden);
    return hidden;
}

void InterfaceSwitch::reset() {
    if (!state_.hidden()) return;
    state_.reset();
    notify(false);
}

InterfaceSwitch::Subscription InterfaceSwitch::subscribe(InterfaceFollower& follower) {
    followers().push_back(&follower);
    return Subscription(&follower);
}

void InterfaceSwitch::remove(InterfaceFollower* follower) {
    std::erase(followers(), follower);
}

void InterfaceSwitch::notify(const bool hidden) {
    // A follower may unsubscribe from its own callback: walk a copy and skip those removed meanwhile.
    const auto copy = followers();
    for (InterfaceFollower* follower : copy) {
        if (std::find(followers().begin(), followers().end(), follower) != followers().end()) follower->follow_interface(hidden);
    }
}

} // namespace eawr::presentation::godot_backend
