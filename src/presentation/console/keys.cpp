#include "eawr/presentation/console/keys.hpp"

namespace eawr::presentation::console {

KeyRoute route_key(const KeyState& state, const KeyPress& press) noexcept {
    // Switched off in Options: an open console closes on the next event and nothing is ever consumed.
    if (!state.enabled) return state.open ? KeyRoute{KeyAction::close, false} : KeyRoute{};
    if (press.key == Key::toggle) {
        if (press.ctrl || press.alt || press.meta) return {};
        // The key types a character in an edit box that is not ours: let it.
        if (!state.open && state.text_focus_elsewhere) return {};
        if (press.pressed && !press.echo) return {state.open ? KeyAction::close : KeyAction::open, true};
        return {KeyAction::none, true}; // a repeat or the release of the toggle key is swallowed with its press
    }
    if (!state.open) return {};
    if (!press.pressed) return {KeyAction::none, press.key == Key::escape};
    switch (press.key) {
    case Key::escape:
        return press.echo ? KeyRoute{KeyAction::none, true} : KeyRoute{KeyAction::close, true};
    case Key::enter: return {press.echo ? KeyAction::none : KeyAction::submit, true};
    case Key::tab: return {press.shift ? KeyAction::complete_back : KeyAction::complete, true};
    case Key::up: return {KeyAction::history_previous, true};
    case Key::down: return {KeyAction::history_next, true};
    case Key::page_up: return {KeyAction::scroll_up, true};
    case Key::page_down: return {KeyAction::scroll_down, true};
    case Key::letter_l:
        if (press.ctrl && !press.alt && !press.meta) return {KeyAction::clear, true};
        return {};
    case Key::toggle:
    case Key::other: break;
    }
    return {};
}

} // namespace eawr::presentation::console
