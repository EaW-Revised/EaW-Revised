#include "console_overlay.hpp"
#include "console_layout.hpp"

#include "viewer_path.hpp"
#include "settings_store.hpp"
#include "viewer_log_path.hpp"

#include "eawr/presentation/ui/text_file.hpp"

#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/panel_container.hpp>
#include <godot_cpp/classes/style_box_flat.hpp>
#include <godot_cpp/classes/text_server.hpp>
#include <godot_cpp/classes/v_box_container.hpp>
#include <godot_cpp/classes/v_scroll_bar.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <utility>

namespace eawr::presentation::godot_backend {
using namespace godot;

console::EscapeGate& console_escape_gate() noexcept {
    static console::EscapeGate gate;
    return gate;
}

bool console_escape_down(const bool raw_down) noexcept { return console_escape_gate().filter(raw_down); }

console::KeyPress console_key_press(const InputEventKey& event, const std::int64_t toggle_code) {
    console::KeyPress press;
    press.pressed = event.is_pressed();
    press.echo = event.is_echo();
    press.ctrl = event.is_ctrl_pressed();
    press.shift = event.is_shift_pressed();
    press.alt = event.is_alt_pressed();
    press.meta = event.is_meta_pressed();
    const godot::Key physical = event.get_physical_keycode();
    const godot::Key logical = event.get_keycode();
    const std::int64_t code = static_cast<std::int64_t>(physical != godot::KEY_NONE ? physical : logical);
    if (toggle_code != 0 && code == toggle_code) {
        press.key = console::Key::toggle;
        return press;
    }
    switch (logical) {
    case godot::KEY_ESCAPE: press.key = console::Key::escape; break;
    case godot::KEY_ENTER:
    case godot::KEY_KP_ENTER: press.key = console::Key::enter; break;
    case godot::KEY_TAB: press.key = console::Key::tab; break;
    case godot::KEY_UP: press.key = console::Key::up; break;
    case godot::KEY_DOWN: press.key = console::Key::down; break;
    case godot::KEY_PAGEUP: press.key = console::Key::page_up; break;
    case godot::KEY_PAGEDOWN: press.key = console::Key::page_down; break;
    case godot::KEY_L: press.key = console::Key::letter_l; break;
    default: break;
    }
    return press;
}

namespace {

String godot_text(const std::string& text) { return String::utf8(text.c_str(), static_cast<int64_t>(text.size())); }

std::string std_text(const String& text) {
    const CharString converted = text.utf8();
    return std::string(converted.get_data(), static_cast<std::size_t>(converted.length()));
}

Color level_colour(const console::Level level) {
    switch (level) {
    case console::Level::log: return Color(0.62F, 0.66F, 0.72F);
    case console::Level::warning: return Color(1.0F, 0.85F, 0.30F);
    case console::Level::error: return Color(1.0F, 0.42F, 0.42F);
    case console::Level::debug: return Color(0.50F, 0.54F, 0.60F);
    case console::Level::info:
    case console::Level::count: break;
    }
    return Color(0.92F, 0.94F, 0.96F);
}

} // namespace

void EawrConsoleOverlay::setup(console::ConsoleHost& host, std::string history_file_utf8, std::string settings_file_utf8) {
    settings_file_ = std::move(settings_file_utf8);
    if (const auto* settings = ActiveSettings::get()) height_fraction_ = console_height_fraction(settings->gameplay.developer_console_height_permille / 1000.0F);
    host_ = &host;
    history_file_ = std::move(history_file_utf8);
    if (!history_file_.empty()) {
        if (const auto text = presentation::ui::read_text_file(ViewerPath(history_file_).native())) session_.restore_history(console::parse_history(*text));
    }

    set_name("EawrConsoleOverlay");
    set_layer(layer_index);
    auto* root = memnew(Control);
    root->set_name("ConsoleRoot");
    root->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    root->set_mouse_filter(Control::MOUSE_FILTER_IGNORE); // the world below keeps the mouse outside the panel
    add_child(root);

    auto* panel = memnew(PanelContainer);
    panel->set_name("ConsolePanel");
    panel->set_anchor(SIDE_LEFT, 0.0F);
    panel->set_anchor(SIDE_TOP, 0.0F);
    panel->set_anchor(SIDE_RIGHT, 0.0F);
    panel->set_anchor(SIDE_BOTTOM, height_fraction_, true);
    panel->set_offset(SIDE_LEFT, 0.0F);
    panel->set_offset(SIDE_TOP, 0.0F);
    panel->set_offset(SIDE_RIGHT, 0.0F);
    panel->set_offset(SIDE_BOTTOM, 0.0F);
    panel->set_mouse_filter(Control::MOUSE_FILTER_STOP);
    Ref<StyleBoxFlat> style;
    style.instantiate();
    style->set_bg_color(Color(0.02F, 0.03F, 0.05F, 0.84F));
    style->set_border_color(Color(0.30F, 0.45F, 0.65F, 0.9F));
    style->set_border_width(SIDE_BOTTOM, 2);
    style->set_content_margin_all(8.0F);
    panel->add_theme_stylebox_override("panel", style);
    root->add_child(panel);
    root_ = root;
    panel_ = panel;
    grip_ = memnew(Control);
    grip_->set_name("ConsoleHeightGrip");
    grip_->set_mouse_filter(Control::MOUSE_FILTER_STOP);
    grip_->set_default_cursor_shape(Control::CURSOR_VSIZE);
    root->add_child(grip_);
    root->connect("resized", callable_mp(this, &EawrConsoleOverlay::update_panel_width));
    update_panel_width();

    auto* box = memnew(VBoxContainer);
    box->set_name("ConsoleBox");
    panel->add_child(box);

    output_ = memnew(RichTextLabel);
    output_->set_name("ConsoleOutput");
    output_->set_v_size_flags(Control::SIZE_EXPAND_FILL);
    output_->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    output_->set_scroll_follow(true);
    output_->set_selection_enabled(true);
    output_->set_focus_mode(Control::FOCUS_NONE);
    box->add_child(output_);

    strip_ = memnew(Label);
    strip_->set_name("ConsoleSuggestions");
    strip_->set_clip_text(true);
    strip_->set_text(" ");
    strip_->add_theme_color_override("font_color", Color(0.55F, 0.80F, 1.0F));
    box->add_child(strip_);

    line_ = memnew(LineEdit);
    line_->set_name("ConsoleInput");
    line_->set_context_menu_enabled(false);
    line_->set_keep_editing_on_text_submit(true);
    line_->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    line_->add_theme_color_override("font_color", Color(1.0F, 1.0F, 1.0F));
    Ref<StyleBoxFlat> field;
    field.instantiate();
    field->set_bg_color(Color(0.0F, 0.0F, 0.0F, 0.55F));
    field->set_border_color(Color(0.30F, 0.45F, 0.65F, 0.9F));
    field->set_border_width_all(1);
    field->set_content_margin_all(4.0F);
    line_->add_theme_stylebox_override("normal", field);
    line_->add_theme_stylebox_override("focus", field);
    line_->connect("text_changed", callable_mp(this, &EawrConsoleOverlay::on_text_changed));
    box->add_child(line_);

    set_visible(false);
    set_process_input(false);
    // TOGGLE_INTERFACE: the console follows the switch (the same call also covers an interface hidden before the first open).
    interface_hidden_ = InterfaceSwitch::instance().hidden();
    interface_follow_ = InterfaceSwitch::instance().subscribe(follower_);
}

void EawrConsoleOverlay::follow_interface(const bool hidden) {
    if (interface_hidden_ == hidden) return;
    interface_hidden_ = hidden;
    if (!open_) return;
    // Hidden: the surface goes, and with it its hold on the keyboard (the world gets the keys, Escape included).
    set_visible(shown());
    set_process_input(shown());
    if (hidden) {
        if (line_ != nullptr) line_->release_focus();
        console_escape_gate().closed(false);
        return;
    }
    console_escape_gate().opened();
    if (line_ != nullptr) line_->grab_focus();
}

void EawrConsoleOverlay::_bind_methods() {
    ClassDB::bind_method(D_METHOD("test_press_interface"), &EawrConsoleOverlay::test_press_interface);
    ClassDB::bind_method(D_METHOD("test_state"), &EawrConsoleOverlay::test_state);
    ClassDB::bind_method(D_METHOD("test_escape_down", "raw_down"), &EawrConsoleOverlay::test_escape_down);
}

bool EawrConsoleOverlay::test_press_interface() { return InterfaceSwitch::instance().press(); }

Dictionary EawrConsoleOverlay::test_state() const {
    Dictionary state;
    state["open"] = open_;
    state["interface_hidden"] = interface_hidden_;
    state["visible"] = is_visible();
    state["processing_input"] = is_processing_input();
    state["line_focus"] = line_ != nullptr && line_->has_focus();
    state["escape_gate_open"] = console_escape_gate().open();
    return state;
}

// A copy of the gate: asks what a menu polling Escape would see, without consuming its held-key memory.
bool EawrConsoleOverlay::test_escape_down(const bool raw_down) const {
    console::EscapeGate gate = console_escape_gate();
    return gate.filter(raw_down);
}

void EawrConsoleOverlay::update_panel_width() {
    const Vector2 size = root_->get_size();
    panel_->set_offset(SIDE_RIGHT, console_width(size.x, size.y));
    height_fraction_ = console_height_fraction(height_fraction_);
    panel_->set_anchor(SIDE_BOTTOM, height_fraction_, true);
    grip_->set_position(Vector2(0, console_height(size.y, height_fraction_) - 5.0F));
    grip_->set_size(Vector2(console_width(size.x, size.y), 10.0F));
}

void EawrConsoleOverlay::configure(const std::int64_t toggle_code, const bool enabled) {
    toggle_code_ = toggle_code;
    enabled_ = enabled;
}

void EawrConsoleOverlay::open() {
    // A hidden interface hides the console too: it does not open until the interface is back.
    if (open_ || host_ == nullptr || interface_hidden_) return;
    open_ = true;
    ++opens_;
    session_.welcome(*host_);
    // A modal screen that was added after the console must not see the keys first: the console is the last child.
    if (Node* parent = get_parent(); parent != nullptr) parent->move_child(this, -1);
    set_visible(true);
    set_process_input(true);
    console_escape_gate().opened();
    refresh_output();
    refresh_strip();
    line_->grab_focus();
}

void EawrConsoleOverlay::close(const bool by_escape) {
    if (!open_) return;
    open_ = false;
    if (dragging_) { dragging_ = false; save_height(); }
    if (line_ != nullptr) line_->release_focus();
    set_process_input(false);
    set_visible(false);
    console_escape_gate().closed(by_escape);
}

void EawrConsoleOverlay::_input(const Ref<InputEvent>& event) {
    if (!open_ || event.is_null()) return;
    if (const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr())) {
        if (button->get_button_index() == MOUSE_BUTTON_LEFT) {
            if (button->is_pressed() && grip_->get_rect().has_point(button->get_position())) dragging_ = true;
            else if (!button->is_pressed() && dragging_) { dragging_ = false; save_height(); }
            else return;
            if (Viewport* viewport = get_viewport()) viewport->set_input_as_handled();
            return;
        }
    }
    if (const auto* motion = Object::cast_to<InputEventMouseMotion>(event.ptr()); motion != nullptr && dragging_) {
        if ((static_cast<std::int64_t>(motion->get_button_mask()) & MOUSE_BUTTON_MASK_LEFT) == 0) {
            dragging_ = false;
            save_height();
            return;
        }
        if (root_->get_size().y > 0.0F) height_fraction_ = console_height_fraction(motion->get_position().y / root_->get_size().y);
        update_panel_width();
        if (Viewport* viewport = get_viewport()) viewport->set_input_as_handled();
        return;
    }
    const auto* key = Object::cast_to<InputEventKey>(event.ptr());
    if (key == nullptr) return;
    const console::KeyPress press = console_key_press(*key, toggle_code_);
    const console::KeyRoute route = console::route_key({enabled_, true, false}, press);
    if (route.action == console::KeyAction::close) close(press.key == console::Key::escape);
    else if (route.action != console::KeyAction::none) apply(route.action);
    else if (press.pressed && !route.consume && line_ != nullptr && !line_->has_focus()) line_->grab_focus(); // the keyboard belongs to the console while it is open
    if (route.consume) {
        if (Viewport* viewport = get_viewport()) viewport->set_input_as_handled();
    }
}

void EawrConsoleOverlay::apply(const console::KeyAction action) {
    if (!open_ || line_ == nullptr || host_ == nullptr) return;
    switch (action) {
    case console::KeyAction::submit: submit(); break;
    case console::KeyAction::complete:
    case console::KeyAction::complete_back: {
        const std::string completed = session_.complete(std_text(line_->get_text()), *host_, action == console::KeyAction::complete_back);
        line_->set_text(godot_text(completed));
        line_->set_caret_column(static_cast<int32_t>(line_->get_text().length()));
        refresh_strip();
        break;
    }
    case console::KeyAction::history_previous:
    case console::KeyAction::history_next: {
        const auto recalled = action == console::KeyAction::history_previous ? session_.history().previous() : session_.history().next();
        if (recalled) {
            line_->set_text(godot_text(*recalled));
            line_->set_caret_column(static_cast<int32_t>(line_->get_text().length()));
            session_.reset_completion();
            refresh_strip();
        }
        break;
    }
    case console::KeyAction::scroll_up:
    case console::KeyAction::scroll_down:
        if (VScrollBar* bar = output_->get_v_scroll_bar()) {
            const double page = std::max(1.0, bar->get_page());
            bar->set_value(bar->get_value() + (action == console::KeyAction::scroll_up ? -page : page));
        }
        break;
    case console::KeyAction::clear:
        session_.output().clear();
        refresh_output();
        break;
    case console::KeyAction::none:
    case console::KeyAction::open:
    case console::KeyAction::close: break;
    }
}

void EawrConsoleOverlay::submit() {
    const std::string text = std_text(line_->get_text());
    line_->set_text("");
    run_line(text);
}

void EawrConsoleOverlay::run_line(const std::string& line) {
    if (host_ == nullptr) return;
    session_.execute(line, *host_);
    if (!line.empty()) ++commands_;
    refresh_output();
    refresh_strip();
    save_history();
}

void EawrConsoleOverlay::on_text_changed(String text) {
    session_.reset_completion();
    static_cast<void>(text);
    refresh_strip();
}

bool EawrConsoleOverlay::poll_notices() {
    if (host_ == nullptr || !session_.poll(*host_)) return false;
    if (open_) refresh_output();
    return true;
}

void EawrConsoleOverlay::refresh_output() {
    if (output_ == nullptr) return;
    output_->clear();
    for (const console::OutputLine& line : session_.output().lines()) {
        String text = godot_text(line.text);
        if (line.repeats > 1) text += String(" (x") + String::num_int64(static_cast<int64_t>(line.repeats)) + ")";
        output_->push_color(level_colour(line.level));
        output_->add_text(text);
        output_->pop();
        output_->newline();
    }
}

void EawrConsoleOverlay::refresh_strip() {
    if (strip_ == nullptr || line_ == nullptr || host_ == nullptr) return;
    const std::string typed = std_text(line_->get_text());
    const console::Completion found = session_.completion(typed, *host_);
    std::string text;
    const bool faction_row = !found.matches.empty() && found.matches.front().faction_hint;
    strip_->set_clip_text(!faction_row);
    strip_->set_autowrap_mode(faction_row ? TextServer::AUTOWRAP_WORD_SMART : TextServer::AUTOWRAP_OFF);
    const std::size_t shown = faction_row ? found.matches.size() : std::min<std::size_t>(found.matches.size(), 8);
    for (std::size_t at = 0; at < shown; ++at) {
        const console::Name& name = found.matches[at];
        if (!text.empty()) text += "   ";
        if (name.faction_hint) { text += name.display; continue; }
        text += name.name;
        if (found.word_start != 0 && !name.display.empty() && name.display != name.name)
            // A unit row reads `id Name (Faction)`; a display that already ends in a bracket follows the id as it is.
            text += name.display.back() == ')' ? " " + name.display : " (" + name.display + ")";
    }
    strip_->set_text(text.empty() ? String(" ") : godot_text(text));
}

void EawrConsoleOverlay::save_height() {
    presentation::ui::PlayerSettings settings = ActiveSettings::stored() != nullptr ? *ActiveSettings::stored() : presentation::ui::PlayerSettings{};
    settings.gameplay.developer_console_height_permille = static_cast<int>(height_fraction_ * 1000.0F + 0.5F);
    std::string error;
    if (!SettingsStore{ViewerPath(settings_file_).native()}.save(settings, error))
        UtilityFunctions::push_warning(String("[console] the height was not saved: ") + viewer_log_text(error));
    ActiveSettings::set(std::move(settings));
}

void EawrConsoleOverlay::save_history() {
    if (history_file_.empty()) return;
    std::string error;
    if (!presentation::ui::write_text_file_atomic(ViewerPath(history_file_).native(), console::serialize_history(session_.history()), error))
        UtilityFunctions::push_warning(String("[console] the history file was not written: ") + viewer_log_text(error));
}

std::string EawrConsoleOverlay::report_json() const {
    return std::string("{\"created\": true, \"open\": ") + (open_ ? "true" : "false") + ", \"opens\": " + std::to_string(opens_)
        + ", \"commands\": " + std::to_string(commands_) + ", \"output_lines\": " + std::to_string(session_.output().lines().size()) + "}";
}

} // namespace eawr::presentation::godot_backend
