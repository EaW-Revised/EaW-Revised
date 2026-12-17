#pragma once

#include "eawr/sim/tactical/types.hpp"

#include <cstdint>
#include <optional>
#include <span>

// TETHER_CAMERA (retail key map index 77, default ScrollLock): the tactical camera follows one unit
// (docs/behaviour/tactical-camera-tether.md, rows TT-1..TT-13; debug build, #9832). One local presentation state; it reaches no
// command, replay, hash or save. The model is engine free: the viewer reads the selection, the unit's presented position and the
// camera's scroll input, and applies the look-at point this model asks for.
namespace eawr::presentation::ui {

// Why a tether ended, for the viewer's trace and the tests.
enum class TetherEnd : std::uint8_t {
    none,
    key,                  // TT-6: the key pressed again
    scrolled,             // TT-9: the player scrolled the camera
    minimap_double_click, // TT-10
    object_gone,          // TT-12: the object no longer resolves
    selection_empty,      // TT-7: nothing selected
    selection_changed,    // TT-11: another unit leads the selection
};

class TetherCamera final {
public:
    [[nodiscard]] bool active() const noexcept { return object_.has_value(); }
    [[nodiscard]] std::optional<sim::EntityId> object() const noexcept { return object_; }
    [[nodiscard]] TetherEnd last_end() const noexcept { return last_end_; }

    // TT-6: the key. Off with a selection: the first selected unit becomes the tracked object. Off with no selection: not
    // consumed (the key does nothing). On: tracking ends. `scroll_serial` is the camera's count of scroll input steps.
    // Returns whether the key was consumed.
    bool toggle(const std::span<const sim::EntityId> selection, const std::uint64_t scroll_serial) noexcept {
        if (object_ && !scripted_) {
            end(TetherEnd::key);
            return true;
        }
        if (selection.empty()) return false;
        object_ = selection.front();
        scripted_ = false;
        scroll_serial_ = scroll_serial;
        return true;
    }

    // OPC-20: a script scroll arrived on its object. The camera follows it like a tethered one (TT-7), but scrolling does not
    // end it: that rule belongs to the key's tether (TT-9).
    void follow(const sim::EntityId object) noexcept {
        object_ = object;
        scripted_ = true;
    }

    // TT-10: a double left click on the minimap ends the tether (a single click does not).
    void minimap_click(const bool double_click) noexcept {
        if (object_ && double_click) end(TetherEnd::minimap_double_click);
    }

    // TT-7: once per rendered frame while no cinematic plays (TT-13: a cinematic leaves the state as it is). Ends the
    // tether when the player scrolled since the last frame (TT-9), the object is gone (TT-12), the selection is empty or its
    // first entry is another unit (TT-11). Returns the object to look at, or nothing when no tether holds.
    [[nodiscard]] std::optional<sim::EntityId> frame(const std::span<const sim::EntityId> selection, const bool object_alive,
                                                     const std::uint64_t scroll_serial) noexcept {
        if (!object_) return std::nullopt;
        if (!scripted_ && scroll_serial != scroll_serial_) {
            end(TetherEnd::scrolled);
            return std::nullopt;
        }
        if (!object_alive) {
            end(TetherEnd::object_gone);
            return std::nullopt;
        }
        if (selection.empty()) {
            end(TetherEnd::selection_empty);
            return std::nullopt;
        }
        if (selection.front() != *object_) {
            end(TetherEnd::selection_changed);
            return std::nullopt;
        }
        return object_;
    }

    // The battle ended or restarted.
    void reset() noexcept {
        object_.reset();
        last_end_ = TetherEnd::none;
    }

private:
    void end(const TetherEnd why) noexcept {
        object_.reset();
        last_end_ = why;
    }

    std::optional<sim::EntityId> object_;
    bool scripted_{}; // set by follow(): no key tether
    std::uint64_t scroll_serial_{};
    TetherEnd last_end_{TetherEnd::none};
};

} // namespace eawr::presentation::ui
