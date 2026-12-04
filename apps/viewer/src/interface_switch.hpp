#pragma once

// TOGGLE_INTERFACE (owner 12-02): the one process-wide "interface hidden" switch of a battle
// (eawr/presentation/ui/interface_visibility.hpp). The battle input presses it, the battle's map mode applies it to the command
// shell, and every other surface that must follow it (the developer console today; the multiplayer roster and the chat window
// when they exist) implements InterfaceFollower and subscribes here, showing or hiding itself in follow_interface:
//
//   struct Follower final : InterfaceFollower { void follow_interface(bool hidden) override { ... } } follower;
//   InterfaceSwitch::Subscription follow = InterfaceSwitch::instance().subscribe(follower);
//
// follow_interface runs on the main thread at once on every change and never on a subscribe (read hidden() then). The state is
// presentation only: no command, replay, hash or save reads it. The battle's end resets it (MapMode::State::~State).

#include "eawr/presentation/ui/interface_visibility.hpp"

namespace eawr::presentation::godot_backend {

class InterfaceFollower {
public:
    virtual ~InterfaceFollower() = default;
    virtual void follow_interface(bool hidden) = 0;
};

class InterfaceSwitch final {
public:
    // Removes its follower when destroyed; move only. The follower must outlive it.
    class Subscription final {
    public:
        Subscription() = default;
        Subscription(const Subscription&) = delete;
        Subscription& operator=(const Subscription&) = delete;
        Subscription(Subscription&& other) noexcept : follower_(other.follower_) { other.follower_ = nullptr; }
        Subscription& operator=(Subscription&& other) noexcept {
            if (this != &other) {
                reset();
                follower_ = other.follower_;
                other.follower_ = nullptr;
            }
            return *this;
        }
        ~Subscription() { reset(); }
        void reset();

    private:
        friend class InterfaceSwitch;
        explicit Subscription(InterfaceFollower* follower) : follower_(follower) {}
        InterfaceFollower* follower_{};
    };

    // Never destroyed: a node freed at exit may still unsubscribe.
    [[nodiscard]] static InterfaceSwitch& instance();

    [[nodiscard]] bool hidden() const noexcept { return state_.hidden(); }
    [[nodiscard]] unsigned toggles() const noexcept { return state_.toggles(); }

    // A press of the bound key (BattleInput). Returns the state after it.
    bool press();
    // The battle ended: the interface is shown again.
    void reset();

    [[nodiscard]] Subscription subscribe(InterfaceFollower& follower);

private:
    InterfaceSwitch() = default;
    void remove(InterfaceFollower* follower);
    void notify(bool hidden);

    presentation::ui::InterfaceToggle state_;
    friend class Subscription;
};

} // namespace eawr::presentation::godot_backend
