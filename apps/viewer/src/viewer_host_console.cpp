#include "viewer_host_internal.hpp"

#include "console_overlay.hpp"
#include "debug_console_option.hpp"
#include "interface_switch.hpp"
#include "settings_store.hpp"
#include "viewer_profile_arguments.hpp"

#include "eawr/presentation/ui/settings.hpp"
#include "ui/input_routing.hpp"

// DC-2 (#8371): the viewer host's side of the developer console. The overlay itself is console_overlay.cpp; this file
// only decides when it comes to exist and tells it which mode is running.

namespace eawr::presentation::godot_backend {

void ViewerHost::refresh_console_settings() {
    console_settings_generation_ = ActiveSettings::generation();
    static const presentation::ui::PlayerSettings defaults{};
    const presentation::ui::PlayerSettings* saved = ActiveSettings::get();
    const presentation::ui::PlayerSettings& settings = saved != nullptr ? *saved : defaults;
    // DC-11: the launcher's switch can take the console away for this run; it never turns it on over Options > Tweaks.
    console_enabled_ = viewer::debug_console_available(viewer_profile_options().arguments, settings.gameplay.developer_console);
    const std::string key(presentation::ui::console_key(settings));
    console_key_code_ = static_cast<std::int64_t>(OS::get_singleton()->find_keycode_from_string(String::utf8(key.c_str())));
    if (console_ != nullptr) console_->configure(console_key_code_, console_enabled_);
}

bool ViewerHost::console_toggle_pressed(const Ref<InputEvent>& event) {
    const auto* key = Object::cast_to<InputEventKey>(event.ptr());
    if (key == nullptr) return false;
    if (ActiveSettings::generation() != console_settings_generation_) refresh_console_settings();
    if (!console_enabled_ || console_key_code_ == 0) return false;
    const godot::Key physical = key->get_physical_keycode();
    const std::int64_t code = static_cast<std::int64_t>(physical != KEY_NONE ? physical : key->get_keycode());
    if (code != console_key_code_) return false;
    // TOGGLE_INTERFACE (owner 12-02): the console follows the hidden interface; its key does nothing meanwhile.
    if (InterfaceSwitch::instance().hidden()) return false;
    // An open console took the key in its own _input, which runs first.
    if (console_ != nullptr && console_->is_open()) return false;
    console::KeyState state;
    state.enabled = true;
    state.text_focus_elsewhere = input_focus(*get_viewport()).text_focus;
    const console::KeyRoute route = console::route_key(state, console_key_press(*key, console_key_code_));
    if (route.action == console::KeyAction::open) open_console();
    if (route.consume) get_viewport()->set_input_as_handled();
    return route.consume;
}

void ViewerHost::open_console() {
    if (console_ == nullptr) {
        console_bridge_ = std::make_unique<ConsoleBridge>(*this);
        auto* overlay = memnew(EawrConsoleOverlay);
        const std::filesystem::path settings_file = options_ ? options_->settings_file : std::filesystem::path{};
        overlay->setup(*console_bridge_, ViewerPath::utf8(SettingsStore{settings_file}.file().parent_path() / "console_history.txt"),
                       ViewerPath::utf8(SettingsStore{settings_file}.file()));
        add_child(overlay);
        console_ = overlay;
    }
    console_->configure(console_key_code_, console_enabled_);
    console_->open();
}

} // namespace eawr::presentation::godot_backend
