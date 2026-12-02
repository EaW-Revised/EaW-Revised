#pragma once

// DC-2 (#8371): the developer console's overlay (docs/debug-console.md, out/specs/debug-console-design-1124.md). One
// top CanvasLayer owned by the ViewerHost, built on the first open and not before: closed, the console is one
// physical-keycode compare in ViewerHost::_input. The overlay is a view over console::Session (engine free); the game
// keeps running underneath, the mouse still reaches the world outside the panel, and no command here touches the
// simulation (the L commands are presentation only).

#include "console_gate.hpp"

#include "eawr/presentation/console/keys.hpp"
#include "eawr/presentation/console/session.hpp"

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/line_edit.hpp>
#include <godot_cpp/classes/panel_container.hpp>
#include <godot_cpp/classes/rich_text_label.hpp>
#include <godot_cpp/variant/string.hpp>

#include <cstdint>
#include <string>

namespace eawr::presentation::godot_backend {

// The one EscapeGate of the process; the menus' polled Escape reads go through console_escape_down (console_gate.hpp).
[[nodiscard]] console::EscapeGate& console_escape_gate() noexcept;

// An engine key event as the router sees it. `toggle_code` is the engine keycode of the console key (0 = none); the
// physical keycode is compared the way GalacticMode matches its own keys, so a superscript 2, ^, a section sign and `
// all work.
[[nodiscard]] console::KeyPress console_key_press(const godot::InputEventKey& event, std::int64_t toggle_code);

class EawrConsoleOverlay final : public godot::CanvasLayer {
    GDCLASS(EawrConsoleOverlay, godot::CanvasLayer)

public:
    // Above the loading screen (the skirmish start layer is 1000) and every dialog.
    static constexpr int layer_index = 1100;

    EawrConsoleOverlay() = default;

    // First open only: builds the panel and restores the history file. `host` outlives the overlay.
    void setup(console::ConsoleHost& host, std::string history_file_utf8, std::string settings_file_utf8);
    // `toggle_code` and `enabled` follow Options; the host calls this when the settings change and at every open.
    void configure(std::int64_t toggle_code, bool enabled);
    void open();
    void close(bool by_escape);
    [[nodiscard]] bool is_open() const noexcept { return open_; }
    [[nodiscard]] std::uint64_t opens() const noexcept { return opens_; }
    [[nodiscard]] std::uint64_t commands() const noexcept { return commands_; }
    // The report's "console" object.
    [[nodiscard]] std::string report_json() const;
    // Scripted use (tests): runs a line as if typed and submitted.
    void run_line(const std::string& line);
    [[nodiscard]] console::Session& session() noexcept { return session_; }

    void _input(const godot::Ref<godot::InputEvent>& event) override;

protected:
    static void _bind_methods() {}

private:
    void update_panel_width();
    void apply(console::KeyAction action);
    void submit();
    void on_text_changed(godot::String text);
    void refresh_output();
    void refresh_strip();
    void save_history();
    void save_height();

    console::Session session_;
    console::ConsoleHost* host_{};
    std::string settings_file_;
    float height_fraction_{0.25F};
    bool dragging_{};
    std::string history_file_; // UTF-8; empty keeps no history file
    godot::Control* root_{};
    godot::PanelContainer* panel_{};
    godot::Control* grip_{};
    godot::RichTextLabel* output_{};
    godot::Label* strip_{};
    godot::LineEdit* line_{};
    std::int64_t toggle_code_{};
    bool enabled_{true};
    bool open_{};
    std::uint64_t opens_{};
    std::uint64_t commands_{};
};

} // namespace eawr::presentation::godot_backend
