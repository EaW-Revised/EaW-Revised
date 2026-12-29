#pragma once

// DC-2 (#8371): the console overlay's key routing, engine free so the rules are testable headless. The viewer
// translates an engine key event into a KeyPress (comparing the engine's physical keycode with the console key's
// cached code, nothing else) and acts on the KeyRoute. A closed console costs this one call per key event: no node,
// no allocation, no lookup.

namespace eawr::presentation::console {

enum class Key : unsigned char { other, toggle, escape, enter, tab, up, down, page_up, page_down, letter_l };

struct KeyPress {
    Key key{Key::other};
    bool pressed{}; // false for a release
    bool echo{};    // an auto-repeat of a held key
    bool ctrl{};
    bool shift{};
    bool alt{};
    bool meta{};
};

enum class KeyAction : unsigned char {
    none,
    open,
    close,
    submit,
    complete,
    complete_back,
    history_previous,
    history_next,
    scroll_up,
    scroll_down,
    clear,
};

struct KeyRoute {
    KeyAction action{KeyAction::none};
    // The event must not reach anything else: the toggle press never lands in the input line, and the Escape that
    // closes the console never also opens the game menu.
    bool consume{};
};

struct KeyState {
    bool enabled{true};              // false only in a run started with --eawr-debug-console=off
    bool open{};
    bool text_focus_elsewhere{};     // another edit box (a save name, a chat line) has keyboard focus
};

[[nodiscard]] KeyRoute route_key(const KeyState& state, const KeyPress& press) noexcept;

// The polled Escape state the menus read every frame (they ask the engine, not the event queue, so consuming the key
// event alone would not stop them). While the console is open, and while the Escape press that closed it is still
// held, a mode sees "not down".
class EscapeGate final {
public:
    void opened() noexcept { open_ = true; }
    void closed(const bool by_escape) noexcept {
        open_ = false;
        held_ = by_escape;
    }
    [[nodiscard]] bool open() const noexcept { return open_; }
    [[nodiscard]] bool filter(const bool raw_down) noexcept {
        if (open_) return false;
        if (held_) {
            if (raw_down) return false;
            held_ = false;
        }
        return raw_down;
    }

private:
    bool open_{};
    bool held_{};
};

} // namespace eawr::presentation::console
