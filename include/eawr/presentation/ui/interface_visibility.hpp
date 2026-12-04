#pragma once

// TOGGLE_INTERFACE (retail key map index 88, default I; owner 12-02): the battle's "hide the interface" switch
// (docs/behaviour/hud-command-bar.md HCB-I1..I7, retail evidence out/pw/hide-ui-hotkey/findings.md Phase 2b). One local presentation
// flag, composed with the other reasons the command shell is hidden (the tactical overview, a movie or story letterbox). It
// reaches no command, replay or hash. The model is engine free; the viewer applies it (map_mode_hud.cpp, tactical_hud.cpp,
// console_overlay.cpp).

namespace eawr::presentation::ui {

// Why the command shell (the command bar with its tray, and the radar inside it) is not drawn. The shell shows only when no
// reason hides it, so a toggle never un-hides something another reason hides, and leaving a reason restores correctly.
struct ShellHideReasons final {
    bool overview{};         // V-5b: the tactical overview levels
    bool cinematic{};        // HCB-11a / HCB-75 / TSC: a movie shot, a script letterbox or a story cinematic
    bool interface_hidden{}; // TOGGLE_INTERFACE
};

[[nodiscard]] constexpr bool command_shell_visible(const ShellHideReasons reasons) noexcept {
    return !reasons.overview && !reasons.cinematic && !reasons.interface_hidden;
}

// The developer console is a surface of its own (a top layer over every mode). It follows the switch: hidden while the
// interface is hidden, back when it returns. Its open state is kept meanwhile so it returns as it was.
[[nodiscard]] constexpr bool console_visible(const bool open, const bool interface_hidden) noexcept {
    return open && !interface_hidden;
}
// One toggle per press of the bound key. Lifetime: kept across the pause menu and a resume (the battle stays), reset when the
// battle ends. Retail beyond that (save/reload, another mode) is unverified, so the state is never saved.
class InterfaceToggle final {
public:
    // The press of the bound key. Returns the state after it.
    bool toggle() noexcept {
        hidden_ = !hidden_;
        ++toggles_;
        return hidden_;
    }
    [[nodiscard]] bool hidden() const noexcept { return hidden_; }
    // The battle ended (or a new one started): the interface is shown again.
    void reset() noexcept { hidden_ = false; }
    [[nodiscard]] unsigned toggles() const noexcept { return toggles_; }

private:
    bool hidden_{};
    unsigned toggles_{};
};

} // namespace eawr::presentation::ui
