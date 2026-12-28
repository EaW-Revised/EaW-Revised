// #9031: the Options > Game mouse choices in the camera adapter (apps/viewer/src/camera_input.cpp), without Godot.
// Scroll speed (the profile scale, WGUI-140), absolute scrolling (WGUI-140/141: off is a push from the press with a dead
// region of 5 x Tactical_Edge_Scroll_Region), right-button scroll (WGUI-139) and both-buttons rotate. The fixture constants are
// synthetic (edge region 3, off-screen region 40), never retail data.

#include "camera_binding_test_support.hpp"
#include "galactic/galactic_mouse_drag.hpp"

#include <cmath>
#include <string>

namespace eawr_camera_binding_test {
namespace {

constexpr std::string_view mouse_bindings =
    R"({"id": "land.grab.middle", "action": "rotate_grab", "context": "land", "device": "mouse_button", "control": "middle", "trigger": "held", "scale": 1},
      {"id": "land.translate.x", "action": "translate_x", "context": "land", "device": "mouse_motion", "control": "x", "trigger": "delta", "scale": 4},
      {"id": "land.translate.y", "action": "translate_y", "context": "land", "device": "mouse_motion", "control": "y", "trigger": "delta", "scale": -4},
      {"id": "land.orbit-grab.ctrl-middle", "action": "rotate_grab", "context": "land", "device": "mouse_button", "control": "middle", "modifiers": ["ctrl"], "trigger": "held", "scale": 1},
      {"id": "land.orbit.ctrl-x", "action": "rotate", "context": "land", "device": "mouse_motion", "control": "x", "modifiers": ["ctrl"], "trigger": "delta", "scale": -1},
      {"id": "land.orbit.ctrl-y", "action": "orbit_pitch", "context": "land", "device": "mouse_motion", "control": "y", "modifiers": ["ctrl"], "trigger": "delta", "scale": -1})";

constexpr std::string_view mouse_head =
    R"("schema": "eawr-camera-bindings", "version": 1, "provenance": "project-authored",
       "notice": "test-only project-authored bindings", "edge_scroll": false, "click_reset": true,
       "screen_mouse_units": true)";

input::Adapter mouse_adapter(const input::MouseOptions& options) {
    input::Adapter adapter(input::Context::land, true);
    expect(adapter.activate(table_with(mouse_bindings, mouse_head)).has_value(), "mouse table activates");
    expect(adapter.set_viewport(1280.0F, 720.0F).has_value(), "mouse viewport publishes");
    adapter.set_mouse_options(options);
    return adapter;
}

} // namespace

void test_scroll_scale_is_floored() {
    // WGUI-140: the profile scroll-speed scale is floored at 0.1; the default is the retail 1.
    expect_close(input::MouseOptions{}.scroll_scale, 1.0F, "the default scroll scale is 1");
    input::Adapter adapter(input::Context::land, true);
    adapter.set_mouse_options(input::MouseOptions{.scroll_scale = 0.0F});
    expect_close(adapter.mouse_options().scroll_scale, input::min_scroll_scale, "stop 0 (scale 0) floors at 0.1");
    adapter.set_mouse_options(input::MouseOptions{.scroll_scale = 3.0F});
    expect_close(adapter.mouse_options().scroll_scale, 3.0F, "the top stop keeps its scale");
    adapter.set_mouse_options(input::MouseOptions{.scroll_scale = std::nanf("")});
    expect_close(adapter.mouse_options().scroll_scale, 1.0F, "a non-finite scale falls back to 1");
}

void test_right_button_scroll_option() {
    auto off = mouse_adapter({});
    send(off, button(input::mouse_code::right, true), "right press, option off");
    expect(!off.is_held(input::Action::rotate_grab), "off: the right button is not a camera control");
    send(off, motion(640.0F, 360.0F, 10.0F, 0.0F), "right drag, option off");
    expect(step(off).empty(), "off: a right drag moves nothing");
    send(off, button(input::mouse_code::right, false), "right release, option off");

    auto on = mouse_adapter({.right_button_scroll = true});
    send(on, button(input::mouse_code::right, true), "right press");
    expect(on.is_held(input::Action::rotate_grab), "on: the right button holds the scroll grab");
    send(on, motion(640.0F, 360.0F, 10.0F, 6.0F), "right drag");
    const auto dragged = step(on);
    expect_close(dragged.translate_x, 10.0F * 4.0F * 100.0F / 1280.0F, "the right drag translates like the middle drag");
    expect(dragged.rotate_units == 0.0F, "a right scroll does not rotate");
    send(on, button(input::mouse_code::right, false), "right release");
    expect(!on.is_held(input::Action::rotate_grab), "the release ends the grab");
    expect(step(on).view_reset_requests == 0U, "a right click is an order, never a view reset (only the middle click resets)");
    // A right click without any travel (an order) also resets nothing.
    send(on, button(input::mouse_code::right, true), "right click press");
    send(on, button(input::mouse_code::right, false), "right click release");
    expect(step(on).view_reset_requests == 0U, "a right click without travel resets nothing");
    send(on, button(input::mouse_code::middle, true), "middle click press");
    send(on, button(input::mouse_code::middle, false), "middle click release");
    expect(step(on).view_reset_requests == 1U, "the middle click still resets the view");
}

void test_both_buttons_rotate_option() {
    auto off = mouse_adapter({});
    send(off, button(input::mouse_code::left, true), "left press, option off");
    send(off, button(input::mouse_code::right, true), "right press, option off");
    expect(!off.is_held(input::Action::rotate_grab), "off: both buttons do not rotate");

    auto on = mouse_adapter({.both_buttons_rotate = true});
    send(on, button(input::mouse_code::left, true), "left press");
    expect(!on.is_held(input::Action::rotate_grab), "one button alone does not rotate");
    send(on, motion(640.0F, 360.0F, 10.0F, 6.0F), "left alone drag");
    expect(step(on).empty(), "a left drag alone moves nothing in the camera");
    send(on, button(input::mouse_code::right, true), "right press");
    expect(on.is_held(input::Action::rotate_grab), "left and right together hold the rotate grab");
    send(on, motion(640.0F, 360.0F, 10.0F, 6.0F), "both-buttons drag");
    const auto turned = step(on);
    expect_close(turned.rotate_units, -10.0F * 100.0F / 1280.0F, "the both-buttons drag turns like Ctrl plus the middle drag");
    expect_close(turned.orbit_pitch_units, -6.0F * 100.0F / 720.0F, "and tilts like it");
    expect(turned.translate_x == 0.0F && turned.translate_y == 0.0F, "a both-buttons drag does not translate");
    send(on, button(input::mouse_code::right, false), "right release");
    expect(!on.is_held(input::Action::rotate_grab), "releasing either button ends the turn");
    send(on, motion(640.0F, 360.0F, 10.0F, 6.0F), "left still down");
    expect(step(on).empty(), "the left button alone does not carry on turning or scrolling");
    send(on, button(input::mouse_code::left, false), "left release");

    // Right first, then left: the same turn.
    send(on, button(input::mouse_code::right, true), "right press first");
    send(on, button(input::mouse_code::left, true), "left press second");
    expect(on.is_held(input::Action::rotate_grab), "right then left also turns");
    send(on, button(input::mouse_code::left, false), "left release");
    expect(!on.is_held(input::Action::rotate_grab), "the left release ends it");
    send(on, button(input::mouse_code::right, false), "right release");

    // With right-button scroll also on, a right drag scrolls and adding the left button turns.
    auto both = mouse_adapter({.right_button_scroll = true, .both_buttons_rotate = true});
    send(both, button(input::mouse_code::right, true), "right scroll press");
    send(both, motion(640.0F, 360.0F, 10.0F, 0.0F), "right scroll drag");
    expect_close(step(both).translate_x, 10.0F * 4.0F * 100.0F / 1280.0F, "the right button alone scrolls");
    send(both, button(input::mouse_code::left, true), "left joins");
    send(both, motion(640.0F, 360.0F, 10.0F, 0.0F), "both drag");
    const auto joined = step(both);
    expect_close(joined.rotate_units, -10.0F * 100.0F / 1280.0F, "with the left button too it turns");
    expect(joined.translate_x == 0.0F, "and no longer scrolls");
    send(both, button(input::mouse_code::left, false), "left leaves");
    send(both, motion(640.0F, 360.0F, 10.0F, 0.0F), "right alone again");
    expect_close(step(both).translate_x, 10.0F * 4.0F * 100.0F / 1280.0F, "the right button scrolls again");
    send(both, button(input::mouse_code::right, false), "right release");
    expect(!both.is_held(input::Action::rotate_grab), "all buttons up: no grab");

    // The host's button mask corrects a stale left: a left press the UI consumed and never released.
    auto stale = mouse_adapter({.both_buttons_rotate = true});
    send(stale, button(input::mouse_code::left, true), "left press");
    auto right = button(input::mouse_code::right, true);
    right.has_buttons = true;
    right.buttons = input::button_bit_right; // the mask says left is no longer down
    send(stale, right, "right press with a mask without left");
    expect(!stale.is_held(input::Action::rotate_grab), "a mask without the left button does not start a turn");
}

void test_absolute_scrolling_option() {
    // On (retail default): the drag moves the map with the pointer.
    auto absolute = mouse_adapter({});
    send(absolute, button(input::mouse_code::middle, true), "middle press");
    send(absolute, motion(640.0F, 360.0F, 30.0F, 0.0F), "absolute drag");
    auto moved = absolute.take_step(fixture_constants()).value();
    expect_close(moved.translate_x, 30.0F * 4.0F * 100.0F / 1280.0F, "absolute: the drag translates");
    expect(moved.push_x == 0.0F && moved.push_y == 0.0F, "absolute: there is no push");

    // Off: a push from the press. Dead region 5 x 3 = 15 px, full push 40 px beyond it (fixture edge 3, off-screen 40).
    auto push = mouse_adapter({.absolute_scrolling = false});
    send(push, button(input::mouse_code::middle, true), "middle press");
    send(push, motion(640.0F, 360.0F, 10.0F, 0.0F), "inside the dead region");
    auto stepped = push.take_step(fixture_constants()).value();
    expect(stepped.translate_x == 0.0F && stepped.push_x == 0.0F && !stepped.push_scroll,
           "non-absolute: inside the dead region nothing moves");
    send(push, motion(640.0F, 360.0F, 15.0F, 0.0F), "to 25 px from the press");
    stepped = push.take_step(fixture_constants()).value();
    expect_close(stepped.push_x, (25.0F - 15.0F) / 40.0F, "non-absolute: the push grows past the dead region");
    expect(stepped.push_scroll && stepped.translate_x == 0.0F, "non-absolute: it is a push scroll, not a translate");
    send(push, motion(640.0F, 360.0F, 100.0F, 0.0F), "far past");
    stepped = push.take_step(fixture_constants()).value();
    expect_close(stepped.push_x, 1.0F, "non-absolute: the push is full at the off-screen region");
    send(push, motion(640.0F, 360.0F, 0.0F, 60.0F), "down the screen");
    stepped = push.take_step(fixture_constants()).value();
    expect_close(stepped.push_y, -1.0F, "non-absolute: a pointer below the press pushes the map back (up-positive pan)");
    // The push lasts while the grab does, with no further motion.
    stepped = push.take_step(fixture_constants()).value();
    expect_close(stepped.push_x, 1.0F, "non-absolute: the push holds while the grab is held");
    send(push, button(input::mouse_code::middle, false), "middle release");
    stepped = push.take_step(fixture_constants()).value();
    expect(stepped.push_x == 0.0F && stepped.push_y == 0.0F, "non-absolute: releasing ends the push");

    // Ctrl still rotates in either mode; a non-absolute grab does not push while turning.
    auto turning = mouse_adapter({.absolute_scrolling = false});
    auto ctrl_press = button(input::mouse_code::middle, true);
    ctrl_press.modifiers = input::modifier::ctrl;
    send(turning, ctrl_press, "Ctrl+middle press");
    auto ctrl_drag = motion(640.0F, 360.0F, 40.0F, 0.0F);
    ctrl_drag.modifiers = input::modifier::ctrl;
    send(turning, ctrl_drag, "Ctrl drag");
    stepped = turning.take_step(fixture_constants()).value();
    expect(stepped.rotate_units != 0.0F && stepped.push_x == 0.0F, "Ctrl rotates and does not push");
}

// #6022: absolute scrolling off leaves the pointer free on a plain drag; a drag that turns still holds it.
void test_absolute_scrolling_pointer_hold() {
    constexpr std::uint8_t ctrl = input::modifier::ctrl;
    const auto middle = [](const float x, const std::uint8_t modifiers, const bool pressed) {
        auto event = button(input::mouse_code::middle, pressed);
        event.modifiers = modifiers;
        event.has_position = true;
        event.position_x = x;
        event.position_y = 360.0F;
        return event;
    };
    const auto drag = [](const float x, const float relative, const std::uint8_t modifiers) {
        auto event = motion(x, 360.0F, relative, 0.0F);
        event.modifiers = modifiers;
        return event;
    };
    const auto holder = [](const bool absolute) {
        auto adapter = mouse_adapter({.absolute_scrolling = absolute});
        adapter.set_pointer_hold_supported(true);
        return adapter;
    };

    auto on = holder(true);
    send(on, middle(300.0F, 0U, true), "absolute press");
    expect(on.pointer_hold().has_value(), "absolute: a plain drag holds the pointer");
    send(on, drag(310.0F, 10.0F, ctrl), "absolute, Ctrl pressed");
    send(on, drag(320.0F, 10.0F, 0U), "absolute, Ctrl let go");
    expect(on.pointer_hold() && (*on.pointer_hold())[0] == 300.0F, "absolute: Ctrl during the drag keeps the first anchor");

    auto off = holder(false);
    send(off, middle(300.0F, 0U, true), "push press");
    send(off, drag(325.0F, 25.0F, 0U), "push drag");
    expect(!off.pointer_hold(), "not absolute: a plain drag leaves the pointer free");
    expect_close(off.take_step(fixture_constants()).value().push_x, (25.0F - 15.0F) / 40.0F, "not absolute: the free drag pushes");
    // Ctrl joins: the pointer is held where it is now, and nothing of the motion is lost or counted twice.
    static_cast<void>(step(off));
    send(off, drag(335.0F, 10.0F, ctrl), "Ctrl joins the drag");
    expect(off.pointer_hold() && (*off.pointer_hold())[0] == 335.0F, "not absolute: turning holds the pointer where Ctrl joined");
    static_cast<void>(off.take_pointer_hold_warp());
    send(off, drag(339.0F, -96.0F, ctrl), "held turn");
    expect_close(step(off).rotate_units, -(10.0F + 4.0F) * 100.0F / 1280.0F, "the turn takes both motions once");
    send(off, drag(341.0F, 2.0F, 0U), "Ctrl let go");
    expect(!off.pointer_hold(), "not absolute: without Ctrl the pointer is free again");
    send(off, middle(341.0F, 0U, false), "release");

    send(off, middle(400.0F, ctrl, true), "Ctrl press");
    expect(off.pointer_hold().has_value(), "not absolute: a Ctrl drag holds from its press");
    send(off, middle(400.0F, ctrl, false), "Ctrl release");
    expect(!off.pointer_hold(), "the release ends the hold");

    // Left and right together turn as Ctrl does.
    auto both = mouse_adapter({.absolute_scrolling = false, .both_buttons_rotate = true});
    both.set_pointer_hold_supported(true);
    auto left = middle(500.0F, 0U, true), right = left;
    left.code = input::mouse_code::left;
    right.code = input::mouse_code::right;
    send(both, left, "left press");
    send(both, right, "right press");
    send(both, drag(510.0F, 10.0F, 0U), "both-buttons drag");
    expect(both.pointer_hold().has_value(), "not absolute: a both-buttons turn holds the pointer");

    // The galaxy uses the same two rules; a host that cannot warp never starts a hold.
    using input::DragHold;
    expect(input::drag_hold_update(false, true, false, false) == DragHold::keep, "no warp, no hold");
    expect(input::drag_hold_update(true, true, false, true) == DragHold::keep, "absolute: only a press begins a hold");
}

// #9286: the galaxy right click orders at the release; the switches are inactive on the galaxy (the drag keeps scrolling as on main).
void test_galaxy_mouse_mapping() {
    namespace galaxy = eawr::viewer::galactic;
    expect(!galaxy::right_drag_scrolls(true, true, false, false), "default mapping: right drag does not pan");
    expect(galaxy::right_drag_scrolls(true, true, false, true), "right scroll enabled: right drag pans");
    expect(galaxy::right_drag_scrolls(true, true, true, false), "alternate mapping: right drag pans");
    expect(galaxy::right_drag_scrolls(true, true, true, true), "alternate mapping with right scroll enabled pans");
    expect(!galaxy::right_drag_scrolls(false, true, true, true), "release ends right scrolling");
    expect(!galaxy::right_drag_scrolls(true, false, true, true), "right drag does not pan the focused camera");
    // Right click orders at the release; a drag past the click threshold or a chord never orders.
    {
        galaxy::RightClick click;
        click.press(true);
        expect(click.release(), "a plain right click orders at its release");
        expect(!click.release(), "the release consumes the click");
        click.press(false);
        expect(!click.release(), "no fleet selected: nothing to order");
        click.press(true);
        click.moved(0.004F, 0.0F);
        expect(click.armed() && click.release(), "a jitter inside the threshold is still a click");
        click.press(true);
        click.moved(0.02F, 0.0F);
        expect(!click.release(), "a right drag never orders");
        click.press(true);
        click.moved(0.02F, 0.0F);
        click.moved(-0.02F, 0.0F);
        expect(!click.release(), "a drag that returns to the press stays a drag");
        click.press(true);
        click.cancel(); // another button pressed after the right one, or held when it went down
        expect(!click.release(), "a chord never orders");
    }
}

} // namespace eawr_camera_binding_test
