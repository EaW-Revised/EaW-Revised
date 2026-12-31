#include "tactical_hud_internal.hpp"
#include "eawr/presentation/ui/ping_arrow.hpp"
#include <limits>

#include "eawr/presentation/ui/interface_visibility.hpp"
#include "eawr/presentation/ui/movie_letterbox.hpp"

namespace eawr::presentation::godot_backend {
using tactical_hud_detail::text;
using tactical_hud_detail::rect2;

TacticalHud::State::State(Options value) : options(std::move(value)) {}

void TacticalHud::State::warn(std::string code, std::string message, std::string path) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::move(code);
        diagnostic.severity = core::Severity::warning;
        diagnostic.message = std::move(message);
        diagnostic.logical_path = std::move(path);
        diagnostics.push_back(std::move(diagnostic));
    }

void TacticalHud::world_input(const Ref<InputEvent>& event) {
    const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr());
    if (button != nullptr && button->is_pressed() && button->get_button_index() == MOUSE_BUTTON_LEFT) {
        ++state_->world_presses;
    }
}

TacticalHud::TacticalHud(Options options) : state_(std::make_unique<State>(std::move(options))) {}
TacticalHud::~TacticalHud() = default;

const std::string& TacticalHud::failure() const noexcept { return state_->failure; }

int TacticalHud::options_presses() const noexcept {
    return state_->options_button != nullptr ? state_->options_button->presses() : 0;
}
EawrTacticalHud* TacticalHud::hud() const noexcept { return state_->hud; }

void TacticalHud::prepare_command_bar_movie(const vfs::Vfs& filesystem, const std::string_view movie, BinkSourceFactory decoder_factory,
    std::function<void(std::string, std::string, std::string)> failure_sink) {
    if (state_->movie_bone && state_->hud) {
        state_->hud->set_meta("eawr_movie_ready", false);
        state_->command_bar_movie.prepare(filesystem, movie, *state_->movie_bone, *state_->hud, std::move(decoder_factory), std::move(failure_sink));
        state_->hud->set_movie_warmup([state = state_.get()] {
            if (!state->command_bar_movie.warmup()) return false;
            state->hud->set_meta("eawr_movie_ready", true);
            return true;
        });
    }
}
bool TacticalHud::play_command_bar_movie(const std::string_view speech) {
    return state_->hud && state_->command_bar_movie.start(*state_->hud, speech);
}
void TacticalHud::play_story_movie(const vfs::Vfs& filesystem, const std::string_view movie, const bool loop,
    BinkSourceFactory decoder_factory, std::function<void(std::string, std::string, std::string)> failure_sink) {
    if (state_->movie_bone && state_->hud)
        state_->command_bar_movie.play(filesystem, movie, loop, *state_->movie_bone, *state_->hud, std::move(decoder_factory),
            std::move(failure_sink));
}
void TacticalHud::advisor_message(const std::string_view key) { state_->advisor.urgent(localized_text(key, key)); }
bool TacticalHud::service_advisor(const double seconds, const double seconds_per_character) {
    auto& state = *state_;
    if (!state.hud) return false;
    // WGUI-68/70: no popup while the HUD is away or a cinematic holds the screen; an open encyclopedia covers it.
    const bool open = state.hud->is_visible_in_tree() && !state.bands.wanted();
    return state.advisor.service(seconds, seconds_per_character, open, state.cards && state.cards->encyclopedia_open(),
        state.hud->space(), state.hud->placement());
}
void TacticalHud::stop_story_movie() { state_->command_bar_movie.stop(); }
void TacticalHud::service_command_bar_movie(const bool speech_present, const bool paused) {
    if (state_->hud) state_->command_bar_movie.service(speech_present, paused, state_->hud->placement());
}
bool TacticalHud::command_bar_movie_playing() const { return state_->command_bar_movie.playing(); }
bool TacticalHud::command_bar_movie_active() const { return state_->command_bar_movie.active(); }
std::string_view TacticalHud::command_bar_movie_speech() const { return state_->command_bar_movie.speech(); }
void TacticalHud::write_command_bar_movie_report(std::ostream& output) const { state_->command_bar_movie.write_report(output); }

std::string TacticalHud::localized_text(std::string_view key, std::string_view fallback) const {
    if (state_->text_database)
        if (const auto* entry = state_->text_database->find(key)) return data::ui::to_utf8(entry->value);
    return std::string(fallback);
}

void TacticalHud::set_time_handlers(TimeHandlers handlers) { state_->time_handlers = std::move(handlers); }
void TacticalHud::set_click_listener(std::function<void(const std::string&)> listener) { state_->click_listener = std::move(listener); }
void TacticalHud::set_movie_handler(std::function<void()> handler) { state_->movie_handler = std::move(handler); }
void TacticalHud::set_options_handler(std::function<void()> handler) { state_->options_handler = std::move(handler); }
void TacticalHud::set_beacon_handler(std::function<void()> handler) { state_->beacon_handler = std::move(handler); }
void TacticalHud::set_gift_handler(std::function<void(sim::SeatId)> handler) { state_->gift_handler = std::move(handler); }

void TacticalHud::set_gift(const bool policy, const bool enabled, const std::vector<model::ObserverOwner>& recipients) {
    auto& state = *state_;
    state.gift_policy = policy;
    const bool changed = state.gift_recipients != recipients;
    state.gift_enabled = policy && enabled && !recipients.empty();
    if (state.gift_open && (recipients.size() != state.gift_recipients.size()
        || !std::equal(recipients.begin(), recipients.end(), state.gift_recipients.begin(),
            [](const auto& a, const auto& b) { return a.seat == b.seat; }))) state.gift_open = false;
    if (changed) state.gift_recipients = recipients;
    if (!state.gift_enabled) state.gift_open = false;
    const auto definition = state.project_hud.find("gift");
    if (!policy || state.view_only || !state.hud || definition == state.project_hud.end() || !definition->second.enabled) { // #8182: a spectator view has no gift control
        if (state.gift_button) state.gift_button->hide();
        if (state.gift_scroll) state.gift_scroll->hide();
        for (auto& cell : state.gift_cells) cell.button->hide();
        state.gift_viewport = Vector2(-1, -1);
        return;
    }
    const auto& look = definition->second;
    // #9260: the stock Gift control draws as the active mod's kit push button (Button_Left/Middle/Right and the Push_Button
    // font role, the set the dialog buttons use). Authored EawrHud.xml art stays the mod's own override. A mod without the
    // kit skin falls back to the command-bar blank, with one EAWR-UI-0791.
    const auto kit_ready = [&](const Vector2 size) {
        if (!look.stock_art || !state.kit_theme) return false;
        if (state.gift_theme.is_null() || state.gift_theme_size != size) {
            state.gift_theme = state.kit_theme(size);
            state.gift_theme_size = size;
            if (state.gift_button) state.gift_button->set_theme(state.gift_theme);
            if (state.gift_scroll) state.gift_scroll->set_theme(state.gift_theme);
        }
        return state.gift_theme.is_valid() && state.gift_theme->has_icon("Button_Middle", "EawrUi");
    };
    if (!state.gift_button) {
        const bool kit = kit_ready(state.hud->get_size());
        if (look.stock_art && !kit && !state.gift_kit_warning) {
            state.warn("EAWR-UI-0791", "gift control: the mod has no kit push-button art; using the command-bar blank");
            state.gift_kit_warning = true;
        }
        state.gift_look = kit ? "kit" : look.stock_art ? "stock" : "authored";
    } else if (std::string_view(state.gift_look) == "kit") kit_ready(state.hud->get_size());
    const bool kit_look = std::string_view(state.gift_look) == "kit";
    if (!kit_look && look.stock_art && state.shell.order_buttons.empty()) {
        if (!state.gift_dock_warning) state.warn("EAWR-UI-0790", "gift control stock art is unavailable");
        state.gift_dock_warning = true;
        if (state.gift_button) state.gift_button->hide();
        if (state.gift_scroll) state.gift_scroll->hide();
        return;
    }
    const auto& normal_name = look.stock_art ? (state.shell.order_buttons.empty() ? look.normal : state.shell.order_buttons.front().blank) : look.normal;
    if (!kit_look && state.command_texture(normal_name, "gift normal", true).is_null()) {
        if (!state.gift_dock_warning) state.warn("EAWR-UI-0790", "gift control normal texture is unavailable", normal_name);
        state.gift_dock_warning = true;
        state.gift_open = false;
        if (state.gift_button) state.gift_button->hide();
        if (state.gift_scroll) state.gift_scroll->hide();
        return;
    }
    const auto previous_viewport = state.gift_viewport;
    const bool previous_enabled = state.gift_drawn_enabled;
    const bool previous_open = state.gift_drawn_open;
    state.gift_viewport = state.hud->get_size();
    const auto make_button = [&](Control* parent) {
        auto* button = memnew(EawrHudButton);
        if (kit_look) {
            button->set_kit_face(memnew(EawrUiButton));
            parent->add_child(button);
            return State::GiftCell{button, nullptr, {}};
        }
        if (look.stock_art && !state.shell.order_buttons.empty()) {
            const auto& stock = state.shell.order_buttons.front();
            const auto blank = state.command_texture(stock.blank, "gift command blank");
            button->setup_art({.normal = blank, .hover = {}, .pressed = {}, .disabled = blank,
                .portrait = {}, .overlays = HudButtonArt::Overlays{state.command_texture(stock.mouse_over, "gift command hover"),
                    state.command_texture(stock.pressed, "gift command pressed"), {}, !stock.selected_alpha}});
        } else {
            button->setup_art({.normal = state.command_texture(look.normal, "gift normal"),
                .hover = state.command_texture(look.hover, "gift hover"),
                .pressed = state.command_texture(look.pressed, "gift pressed"),
                .disabled = state.command_texture(look.disabled, "gift disabled"), .portrait = {}, .overlays = {}});
        }
        parent->add_child(button);
        auto* label = memnew(Label);
        label->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        label->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
        label->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_CENTER);
        label->set_vertical_alignment(VERTICAL_ALIGNMENT_CENTER);
        label->set_clip_text(true);
        // The kit's push-button text style (font, size, colour, outline) when the hud carries the skin; no colour of our own.
        const auto style = kit_text_style(*state.hud, "Push_Button");
        if (style.font.is_valid()) {
            label->add_theme_font_override("font", style.font);
            if (style.size > 0) label->add_theme_font_size_override("font_size", style.size);
            label->add_theme_color_override("font_color", style.top);
            label->add_theme_constant_override("outline_size", style.outline ? static_cast<int>(style.outline_pixels) : 0);
        } else if (state.fonts) label->add_theme_font_override("font", state.fonts->font(state.card_face));
        button->add_child(label);
        return State::GiftCell{button, label, {}};
    };
    const auto set_caption = [](State::GiftCell& cell, const String& value) {
        if (cell.label) { if (cell.label->get_text() != value) cell.label->set_text(value); }
        else cell.button->set_kit_text(value);
    };
    if (!state.gift_button) {
        auto cell = make_button(state.hud);
        state.gift_button = cell.button;
        state.gift_button->set_name("gift");
        const data::ui::TextDatabase empty;
        data::ui::TextLookup lookup(state.text_database ? *state.text_database : empty);
        set_caption(cell, text(data::ui::to_utf8(lookup.text(look.caption))));
        if (kit_look) state.gift_button->set_theme(state.gift_theme);
        state.gift_button->set_tooltip_text(text(data::ui::to_utf8(lookup.text(look.tooltip))));
        state.gift_button->set_action([this] {
            auto& current = *state_;
            if (!current.gift_enabled) return;
            ++current.gift_presses;
            current.gift_open = !current.gift_open;
            set_gift(true, current.gift_enabled, current.gift_recipients);
        });
        state.gift_scroll = memnew(ScrollContainer);
        state.gift_scroll->set_horizontal_scroll_mode(ScrollContainer::SCROLL_MODE_DISABLED);
        state.gift_scroll->set_z_index(1);
        if (kit_look) state.gift_scroll->set_theme(state.gift_theme);
        state.hud->add_child(state.gift_scroll);
        state.gift_list = memnew(Control);
        state.gift_list->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        state.gift_scroll->add_child(state.gift_list);
    }
    const float scale = static_cast<float>(state.hud->space().scale);
    std::map<std::string, model::PixelRect> anchors;
    std::vector<model::PixelRect> occupied;
    for (const auto& component : state.project_hud_anchors) {
        if (!component.visible) continue;
        const auto r = model::shell_to_screen(component.rect, state.hud->placement());
        anchors.emplace(component.name, r);
        occupied.push_back(r);
    }
    const Vector2 hud_origin = state.hud->get_global_position();
    const auto occupy_screen_rect = [&](const Rect2& r, const bool input_wrapper = false) {
        model::record_project_hud_occupancy(occupied,
            {r.position.x - hud_origin.x, r.position.y - hud_origin.y, r.size.x, r.size.y}, input_wrapper);
    };
    // Hero and production rects are already hud-local (shell_to_screen), unlike get_global_rect().
    const auto occupy_hud_rect = [&](const Rect2& r) {
        occupied.push_back({r.position.x, r.position.y, r.size.x, r.size.y});
    };
    if (state.heroes && state.heroes->is_visible_in_tree()) {
        for (const auto tray : {EawrHeroTray::Tray::friendly, EawrHeroTray::Tray::hostile}) {
            for (std::size_t slot = 0; slot < state.heroes->icons(tray).size(); ++slot) {
                if (const auto rect = state.heroes->slot_rect(tray, slot)) occupy_hud_rect(*rect);
            }
        }
    }
    if (state.production && state.production->is_visible_in_tree() && state.production->pane_open()) {
        if (const auto rect = state.production->control_rect("r_close")) occupy_hud_rect(*rect);
        for (std::size_t row = 0; row < model::pool_row_limit; ++row) {
            for (std::size_t column = 0; column < model::pool_columns; ++column) {
                const auto name = "r_0" + std::to_string(row) + "0" + std::to_string(column);
                if (const auto rect = state.production->control_rect(name)) occupy_hud_rect(*rect);
            }
        }
    }
    for (const auto& [name, button] : state.order_buttons) {
        if (!button->is_visible_in_tree()) continue;
        const auto r = button->get_global_rect();
        anchors[name] = {r.position.x - hud_origin.x, r.position.y - hud_origin.y, r.size.x, r.size.y};
    }
    const auto collect = [&](const auto& self, Node* node) -> void {
        if (node == state.gift_button || node == state.gift_scroll) return;
        // These custom controls span the viewport but handle input only over their drawn content.
        const bool input_wrapper = node == state.cards || node == state.heroes || node == state.abilities
            || node == state.production || node == state.minimap;
        if (auto* control = Object::cast_to<Control>(node); control && control != state.hud
            && control->is_visible_in_tree() && control->get_mouse_filter() == Control::MOUSE_FILTER_STOP) {
            occupy_screen_rect(control->get_global_rect(), input_wrapper);
        }
        for (int i = 0; i < node->get_child_count(); ++i) self(self, node->get_child(i));
    };
    collect(collect,state.hud);
    const auto placed = model::dock_project_hud(look, model::safe_area(state.hud->space()), scale,
        anchors, occupied, state.gift_recipients.size());
    if (!placed) {
        if (!state.gift_dock_warning) state.warn("EAWR-UI-0790", "gift control has no safe docking candidate");
        state.gift_dock_warning = true;
        state.gift_open = false;
        state.gift_button->hide(); state.gift_scroll->hide();
        for (auto& cell : state.gift_cells) cell.button->hide();
        return;
    }
    state.gift_dock_warning = false;
    const Vector2 size(static_cast<float>(placed->width), static_cast<float>(placed->height));
    const Vector2 position(static_cast<float>(placed->x), static_cast<float>(placed->y));
    if (!changed && previous_viewport == state.gift_viewport && previous_enabled == state.gift_enabled
        && previous_open == state.gift_open && state.gift_button->is_visible()
        && state.gift_button->get_position() == position && state.gift_button->get_size() == size) return;
    state.gift_drawn_enabled = state.gift_enabled;
    state.gift_drawn_open = state.gift_open;
    state.gift_button->set_position(position);
    state.gift_button->set_size(size);
    state.gift_button->set_hit_rect({{}, size});
    if (look.stock_art) state.gift_button->set_special_disabled(!state.gift_enabled);
    else state.gift_button->set_disabled(!state.gift_enabled);
    state.gift_button->sync_kit_face();
    // The kit's disabled art and caption already dim the button; the other looks darken it.
    state.gift_button->set_modulate(state.gift_enabled || kit_look ? Color(1, 1, 1) : Color(0.5F, 0.5F, 0.5F));
    state.gift_button->show();
    const Vector2 recipient_size(static_cast<float>(look.list_width) * scale, static_cast<float>(look.row_height) * scale);
    // The dock check guarantees the whole list (rows and gap) fits above the button, so it needs no height clamp.
    const float row_gap = static_cast<float>(look.row_gap) * scale;
    const float row_pitch = recipient_size.y + row_gap;
    const float rows_height = static_cast<float>(state.gift_recipients.size()) * row_pitch;
    const auto list = model::project_hud_list_rect(look, *placed, scale, state.gift_recipients.size());
    state.gift_scroll->set_position({static_cast<float>(list.x), static_cast<float>(list.y)});
    state.gift_scroll->set_size({static_cast<float>(list.width), static_cast<float>(list.height)});
    state.gift_list->set_custom_minimum_size({recipient_size.x, rows_height});
    state.gift_scroll->set_visible(state.gift_open);
    for (std::size_t i = 0; i < state.gift_recipients.size(); ++i) {
        if (i == state.gift_cells.size()) {
            auto cell = make_button(state.gift_list);
            cell.button->set_action([this, i] {
                auto& current = *state_;
                if (!current.gift_open || !current.gift_enabled || i >= current.gift_recipients.size()) return;
                const auto seat = current.gift_cells[i].seat;
                if (current.gift_recipients[i].seat != seat) return;
                current.gift_open = false;
                ++current.gift_submissions;
                current.gift_scroll->hide();
                for (auto& row : current.gift_cells) row.button->hide();
                if (current.gift_handler) current.gift_handler(seat);
            });
            state.gift_cells.push_back(cell);
        }
        auto& cell = state.gift_cells[i];
        cell.seat = state.gift_recipients[i].seat;
        const String name = text(state.gift_recipients[i].name);
        set_caption(cell, name);
        cell.button->set_tooltip_text(name);
        cell.button->set_name(String("gift_to_") + String::num_uint64(cell.seat.value));
        cell.button->set_position({0, static_cast<float>(i) * row_pitch});
        cell.button->set_size(recipient_size);
        cell.button->set_hit_rect({{}, recipient_size});
        cell.button->set_visible(state.gift_open);
    }
    for (std::size_t i = state.gift_recipients.size(); i < state.gift_cells.size(); ++i) state.gift_cells[i].button->hide();
}
void TacticalHud::refresh_gift_layout() {
    auto& state = *state_;
    if (!state.gift_policy || !state.hud) return;
    // Runs every frame: sample only the few values that move the docking result (no names, no
    // allocation once the buffers are warm) and re-dock when they change. The open production
    // pane's rectangles are fixed by the hud placement and the open flag.
    auto& watch = state.gift_layout;
    watch.begin();
    const auto size = state.hud->get_size();
    const auto placement = state.hud->placement();
    watch.add(size.x, size.y, placement.left, placement.bottom);
    watch.add(placement.scale);
    if (state.heroes && state.heroes->is_visible_in_tree()) {
        for (const auto tray : {EawrHeroTray::Tray::friendly, EawrHeroTray::Tray::hostile}) {
            const auto count = state.heroes->icons(tray).size();
            watch.add(static_cast<double>(count));
            for (std::size_t slot = 0; slot < count; ++slot) {
                if (const auto rect = state.heroes->slot_rect(tray, slot))
                    watch.add(rect->position.x, rect->position.y, rect->size.x, rect->size.y);
            }
        }
    }
    watch.add(state.production && state.production->is_visible_in_tree() && state.production->pane_open() ? 1.0 : 0.0);
    for (const auto& [name, button] : state.order_buttons) {
        if (!button->is_visible_in_tree()) continue;
        const auto r = button->get_global_rect();
        watch.add(r.position.x, r.position.y, r.size.x, r.size.y);
    }
    if (!watch.commit()) return;
    set_gift(state.gift_policy, state.gift_enabled, state.gift_recipients);
}
void TacticalHud::set_beacon(const bool enabled, const bool targeting, const double cooldown) {
    if (auto* button = state_->beacon_button) {
        button->set_special_disabled(!enabled);
        button->set_order_selected(targeting);
        button->set_cooldown(cooldown);
    }
}
void TacticalHud::set_movie_mode(const bool on, const bool immediate) {
    auto& state = *state_;
    state.bands.set_movie(on && state.movie_height.has_value(), immediate);
    refresh_cinematic();
    if (!state.bands.wanted() && immediate) advance_movie_bands(0.0);
}
// legacy #6634 (HCB-75): a tactical script's Letter_Box_In / Letter_Box_Out. The same bands and the same hidden game GUI as the
// battle camera (HCB-11c): they stay up while either the camera or the script asks for them. Without a readable authored height
// there are no bands (one diagnostic was kept when the HUD was built) and the GUI stays shown.
bool TacticalHud::letterbox_wanted() const noexcept { return state_->bands.wanted(); }
void TacticalHud::set_script_letterbox(const bool on, const double seconds) {
    auto& state = *state_;
    if (!state.movie_height) return;
    state.bands.request_script(on, seconds);
    refresh_cinematic();
    if (seconds == 0.0) advance_movie_bands(0.0); // at once: the anchors follow before the next frame
}
void TacticalHud::release_letterbox(const bool immediate) {
    auto& state = *state_;
    state.bands.release(immediate ? 0.0 : model::movie_letterbox_slide_seconds);
    refresh_cinematic();
    if (immediate) advance_movie_bands(0.0);
}
// TSC-11: a tactical script's screen fade over the whole battle picture (the HUD included, as the original's fade layer is a
// screen effect). The layer keeps its state until the next call; the opacity is a pure function of the calls and the frames.
void TacticalHud::set_script_fade(const std::string_view op, const double seconds) {
    auto& state = *state_;
    if (op == "out") state.script_fade.fade_out(seconds);
    else if (op == "in") state.script_fade.fade_in(seconds);
    else if (op == "on") state.script_fade.on();
    else if (op == "off") state.script_fade.off();
    else return;
    advance_script_fade(0.0); // a zero time (and the first frame of a timed one) shows before the next frame
}
void TacticalHud::set_story_cinematic(const bool on) {
    state_->story_gui_hidden = on;
    refresh_cinematic();
}
void TacticalHud::advance_script_fade(const double delta) {
    auto& state = *state_;
    state.script_fade.advance(delta);
    if (!state.fade_rect) return;
    state.fade_rect->set_modulate(Color(1, 1, 1, state.script_fade.opacity()));
    state.fade_rect->set_visible(state.script_fade.visible());
}
// The GUI follows the target at once; the bands follow the slide (advance_movie_bands).
void TacticalHud::refresh_cinematic() {
    auto& state = *state_;
    const bool cinematic = state.bands.wanted() || state.story_gui_hidden;
    apply_shell_visibility();
    if (state.movie_bands) {
        // CanvasLayer supplies no parent Control rectangle for full-rect anchors.
        // Keep the band's parent at the current viewport size, including resizes.
        state.movie_bands->set_position(Vector2{});
        state.movie_bands->set_size(state.movie_bands->get_viewport()->get_visible_rect().size);
        state.movie_bands->set_visible(state.bands.visible());
    }
    if (state.overlay) state.overlay->set_visible(!cinematic);
}
void TacticalHud::advance_movie_bands(const double delta) {
    auto& state = *state_;
    if (!state.movie_bands || !state.movie_height) return;
    state.bands.advance(delta);
    const float height = model::movie_letterbox_band_fraction(*state.movie_height, state.bands.progress());
    if (auto* top = Object::cast_to<Control>(state.movie_bands->get_child(0))) top->set_anchor(SIDE_BOTTOM, height, true);
    if (auto* bottom = Object::cast_to<Control>(state.movie_bands->get_child(1))) bottom->set_anchor(SIDE_TOP, 1.0F - height, true);
    state.movie_bands->set_visible(state.bands.visible());
}
void TacticalHud::set_view_only(const bool on) {
    auto& state = *state_;
    state.view_only = on;
    if (!on) return;
    for (const auto& entry : state.order_buttons) entry.second->hide();
    for (Control* control : std::initializer_list<Control*>{state.special_button, state.retreat_button, state.pb_button, state.pb_bar, state.sl_button,
            state.sl_card, state.ds_button, state.beacon_button, state.gift_button, state.gift_scroll,
            state.heroes, state.abilities, state.production, state.pause_button, state.fast_forward_button})
        if (control) control->hide();
    for (auto& cell : state.gift_cells) cell.button->hide();
    state.gift_open = false;
}
bool TacticalHud::view_only() const noexcept { return state_->view_only; }
void TacticalHud::set_order_handler(std::function<void(std::string_view)> handler) {
    state_->order_handler = std::move(handler);
}
void TacticalHud::set_order_mode(const std::string_view active, const bool enabled) {
    for (const auto& [name, button] : state_->order_buttons) {
        if (button->is_disabled() == enabled) button->set_special_disabled(!enabled);
        button->set_order_selected(enabled && name == active);
    }
}

void TacticalHud::set_order_shortcut(const std::string_view order, const std::string_view caption) {
    const auto found = state_->order_buttons.find(order);
    if (found == state_->order_buttons.end()) return;
    const String tooltip = String::utf8(caption.data(), static_cast<int64_t>(caption.size()));
    if (found->second->get_tooltip_text() != tooltip) found->second->set_tooltip_text(tooltip);
}

void TacticalHud::set_bombardment_handler(std::function<void()> handler) { state_->pb_handler = std::move(handler); }
void TacticalHud::set_bombardment(const model::SpecialWeaponButton& view) {
    auto& state = *state_;
    if (!state.pb_button) return;
    if (state.pb_view.enabled() != view.enabled()) {
        state.pb_button->set_special_disabled(!view.enabled());
        state.pb_button->set_icon_texture(view.enabled() ? state.pb_ready : state.pb_base);
    }
    state.pb_button->set_order_selected(view.targeting);
    state.pb_view = view;
    const auto charge = static_cast<double>(view.readiness.raw()) / sim::math::Fixed::scale;
    if (state.pb_bar && state.pb_bar->completion != charge) {
        state.pb_bar->completion = charge;
        state.pb_bar->queue_redraw();
    }
}

void TacticalHud::set_special_weapon_handler(std::function<void()> handler) { state_->special_handler = std::move(handler); }
void TacticalHud::set_special_weapon(const model::SpecialWeaponButton& view) {
    auto& state = *state_;
    state.special_view = view;
    if (!state.special_button) return;
    state.special_button->set_special_disabled(!view.enabled());
    state.special_button->set_order_selected(view.targeting);
    if (state.special_dial && state.special_dial->completion != view.dial()) {
        state.special_dial->completion = view.dial();
        state.special_dial->queue_redraw();
    }
}

void TacticalHud::set_retreat_handler(std::function<void()> handler) { state_->retreat_handler = std::move(handler); }
const model::RetreatButtonView& TacticalHud::retreat() const noexcept { return state_->retreat_view; }
void TacticalHud::set_retreat(const model::RetreatButtonView& view) {
    auto& state = *state_;
    if (state.retreat_view == view) return;
    state.retreat_view = view;
    if (!state.retreat_button) return;
    state.retreat_button->set_special_disabled(!view.enabled);
    state.retreat_button->set_flashing(view.flashing);
    // #8823: the reason a joiner cannot retreat, from the text table (a mod table may override the project caption).
    state.retreat_button->set_tooltip_text(view.joiner_barred
        ? String::utf8(localized_text("TEXT_EAWR_RETREAT_JOINER_BARRED", "Only the players of this side's own faction can order its retreat.").c_str())
        : String());
    if (state.retreat_dial && state.retreat_dial->completion != view.dial) {
        state.retreat_dial->completion = view.dial;
        state.retreat_dial->queue_redraw();
    }
}

void TacticalHud::set_superlaser_handler(std::function<void()> handler) { state_->sl_handler = std::move(handler); }
void TacticalHud::set_superlaser_switch(const model::SuperlaserSwitchView& view) {
    auto& state = *state_;
    if (state.sl_view == view) return;
    state.sl_view = view;
    if (state.sl_button) {
        state.sl_button->set_visible(view.visible && !view.card_slot);
        state.sl_button->set_special_soft_disabled(!view.enabled);
        state.sl_button->set_icon_texture(view.enabled ? state.sl_ready : state.sl_base);
    }
    if (state.sl_card) {
        state.sl_card->set_visible(view.visible && view.card_slot);
        state.sl_card->set_special_soft_disabled(!view.enabled);
    }
    if (state.sl_bar) {
        state.sl_bar->set_visible(view.visible && !view.card_slot);
        state.sl_bar->completion = view.recharge;
        state.sl_bar->queue_redraw();
    }
    if (state.sl_dial) {
        state.sl_dial->completion = view.recharge;
        state.sl_dial->queue_redraw();
    }
}

void TacticalHud::set_superweapon_handler(std::function<void()> handler) { state_->ds_handler = std::move(handler); }
void TacticalHud::note_superweapon_click(const model::SuperweaponSwitchFeedback feedback) {
    const auto index = static_cast<std::size_t>(feedback);
    if (index < state_->ds_feedback.size()) ++state_->ds_feedback[index];
}
void TacticalHud::probe_superweapon_switch() {
    if (state_->hud != nullptr) state_->hud->set_probe([state = state_.get()] { state->run_switch_probe(); });
}
const model::SuperweaponSwitchView& TacticalHud::superweapon_switch() const noexcept { return state_->ds_view; }
model::SuperweaponSwitchArt TacticalHud::superweapon_art() const noexcept {
    const auto& look = state_->shell.deathstar_switch;
    if (!look) return {};
    return {static_cast<std::uint32_t>(look->button.alternates.size()), static_cast<std::uint32_t>(std::max(1.0F, look->anim_fps))};
}
void TacticalHud::set_superweapon_switch(const model::SuperweaponSwitchView& view) {
    auto& state = *state_;
    if (state.ds_view == view) return;
    state.ds_view = view;
    if (state.ds_button) {
        state.ds_button->set_visible(view.visible);
        state.ds_button->set_special_soft_disabled(!view.enabled);
        const auto index = static_cast<std::size_t>(view.icon_frame + 1);
        if (index < state.ds_icons.size()) state.ds_button->set_icon_texture(state.ds_icons[index]);
        const auto& key = state.ds_tooltips[static_cast<std::size_t>(view.tooltip)];
        const data::ui::TextDatabase empty;
        data::ui::TextLookup lookup(state.text_database ? *state.text_database : empty);
        state.ds_button->set_tooltip_text(key.empty() ? String() : text(data::ui::to_utf8(lookup.text(key))));
    }
    if (state.ds_readout) {
        state.ds_readout->set_visible(view.countdown_visible);
        if (state.ds_label) {
            state.ds_label->set_text(text(view.countdown_text));
            const auto& c = view.countdown_colour;
            state.ds_label->set_colour(Color(c[0] / 255.0F, c[1] / 255.0F, c[2] / 255.0F, c[3] / 255.0F));
        }
    }
}

void TacticalHud::set_pause_notice(const std::string& text) {
    if (state_->overlay) state_->overlay->set_pause_notice(String::utf8(text.c_str()));
}

void TacticalHud::set_time_view(const TimeView& view) {
    State& state = *state_;
    state.time_view = view;
    state.time_view_set = true;
    const String network_help = "Any active human may pause or resume; these do not count against the speed budget (1 s double-press debounce). Shared speed: "
        + String::num_int64(view.speed_step) + ". Use = / - to request a change (two per 10 seconds).";
    if (state.pause_button != nullptr) {
        // TM-08: pausing starts an additive flash; it does not hold the selected state.
        state.pause_button->set_pressed_no_signal(false);
        state.pause_button->set_disabled(!view.pause_enabled);
        state.pause_button->set_tooltip_text(view.multiplayer ? network_help : String());
        state.pause_button->set_flashing(view.paused && view.pause_enabled);
    }
    if (state.fast_forward_button != nullptr) {
        state.fast_forward_button->set_pressed_no_signal(view.fast_forward);
        state.fast_forward_button->set_disabled(!view.fast_forward_enabled);
        // #5355 (TP-MP06): in multiplayer the button requests the shared 2x and back; it is a request, not a promise.
        state.fast_forward_button->set_tooltip_text(view.multiplayer
            ? "Shared speed: any active human may set 2x or back to 1x (two speed changes per 10 seconds per player). "
              "2x is a request: the slowest player's computer sets the real pace. " + network_help
            : String());
        // TM-08: tinted grey (128) while disabled.
        const float tint = view.fast_forward_enabled ? 1.0F : 128.0F / 255.0F;
        state.fast_forward_button->set_self_modulate(Color(tint, tint, tint, 1.0F));
    }
    apply_pause_visibility();
}

void TacticalHud::set_overview(const bool on) {
    State& state = *state_;
    if (state.overview == on) return;
    state.overview = on;
    // V-5b: the hit mask carries the shell and everything placed on it; hidden, it takes no input.
    apply_shell_visibility();
    apply_pause_visibility();
}

void TacticalHud::set_interface_hidden(const bool hidden) {
    State& state = *state_;
    if (state.interface_hidden == hidden) return;
    state.interface_hidden = hidden;
    apply_shell_visibility();
    apply_pause_visibility();
}

void TacticalHud::apply_pause_visibility() {
    State& state = *state_;
    if (state.overlay != nullptr) {
        state.overlay->show_paused(state.time_view.paused && !state.overview && !state.interface_hidden);
    }
}

// One place decides whether the shell draws: every reason that hides it is read here (ui/interface_visibility.hpp).
void TacticalHud::apply_shell_visibility() {
    State& state = *state_;
    if (state.mask == nullptr) return;
    state.mask->set_visible(model::command_shell_visible({state.overview, state.bands.wanted() || state.story_gui_hidden,
                                                          state.interface_hidden}));
}

bool TacticalHud::shell_shown() const { return state_->mask != nullptr && state_->mask->is_visible(); }

bool TacticalHud::pause_banner_shown() const { return state_->overlay != nullptr && state_->overlay->paused_shown(); }

void TacticalHud::set_battle(const std::optional<bool> won, const bool ended) {
    if (state_->overlay == nullptr) return;
    state_->overlay->show_message(won);
    state_->overlay->show_end(ended ? won : std::nullopt);
}

void TacticalHud::set_retreat_countdown(const std::string& line, const std::array<std::uint8_t, 4>& colour) {
    if (state_->overlay == nullptr) return;
    const auto& looks = state_->message_looks;
    state_->overlay->show_countdown(tactical_hud_detail::text(line), Color(colour[0] / 255.0F, colour[1] / 255.0F, colour[2] / 255.0F, colour[3] / 255.0F),
        looks.countdown_x, looks.countdown_y);
}

void TacticalHud::set_begin(const bool ready) {
    if (state_->overlay != nullptr) state_->overlay->show_begin(ready);
}

void TacticalHud::set_results(const presentation::ui::BattleResults& results) {
    if (state_->overlay != nullptr) state_->overlay->set_results(results);
}

void TacticalHud::set_replay_writer(const bool allowed, ReplayWriter writer, ReplayWriter session_writer) {
    state_->replay_writer = std::move(writer);
    state_->session_replay_writer = std::move(session_writer);
    if (state_->overlay) state_->overlay->allow_save_replay(allowed);
}

namespace {

// A control's own pointer shape: the HUD's shaped controls answer for themselves, the others are their rect.
bool takes_pointer_at(Control& control, const Vector2& local) {
    if (const auto* shaped = Object::cast_to<EawrUiHitMask>(&control)) return shaped->_has_point(local);
    if (const auto* shaped = Object::cast_to<EawrHudButton>(&control)) return shaped->_has_point(local);
    if (const auto* shaped = Object::cast_to<EawrUnitCards>(&control)) return shaped->_has_point(local);
    if (const auto* shaped = Object::cast_to<EawrHeroTray>(&control)) return shaped->_has_point(local);
    if (const auto* shaped = Object::cast_to<EawrAbilityButtons>(&control)) return shaped->_has_point(local);
    if (const auto* shaped = Object::cast_to<EawrProductionPanel>(&control)) return shaped->_has_point(local);
    if (const auto* shaped = Object::cast_to<EawrMinimap>(&control)) return shaped->_has_point(local);
    return Rect2(Vector2(), control.get_size()).has_point(local);
}

// WR-94: whether any shown pointer-taking control under `node` covers `point`. A drag's release goes to the control it
// began on, so the engine's own picking cannot answer for it.
bool hud_covers(Node& node, const Vector2& point) {
    if (auto* control = Object::cast_to<Control>(&node)) {
        if (!control->is_visible_in_tree()) return false;
        if (control->get_mouse_filter() != Control::MOUSE_FILTER_IGNORE
            && takes_pointer_at(*control, control->get_global_transform_with_canvas().affine_inverse().xform(point)))
            return true;
    }
    for (int index = 0; index < node.get_child_count(); ++index) {
        if (hud_covers(*node.get_child(index), point)) return true;
    }
    return false;
}

} // namespace

model::DropSurface TacticalHud::drop_surface(const Vector2& point) const {
    const State& state = *state_;
    Node* layer = state.mask != nullptr ? state.mask->get_parent() : nullptr;
    if (layer == nullptr) return model::DropSurface::world;
    if (EawrProductionPanel* panel = state.production; panel != nullptr && panel->is_visible_in_tree()
        && panel->returns_drag(panel->get_global_transform_with_canvas().affine_inverse().xform(point)))
        return model::DropSurface::pool_control;
    return hud_covers(*layer, point) ? model::DropSurface::hud : model::DropSurface::world;
}

std::optional<std::array<float, 2>> TacticalHud::control_point(const std::string& name) const {
    const State& state = *state_;
    const auto centre = [](const Rect2& rect) {
        const Vector2 point = rect.get_center();
        return std::array<float, 2>{point.x, point.y};
    };
    const auto button_centre = [&](const EawrHudButton* button) -> std::optional<std::array<float, 2>> {
        if (button == nullptr || !button->is_visible_in_tree()) return std::nullopt;
        return centre(Rect2(button->get_global_position() + button->hit_rect().position, button->hit_rect().size));
    };
    if (name == "pause") return button_centre(state.pause_button);
    if (name == "gift") return button_centre(state.gift_button);
    for (const auto& cell : state.gift_cells)
        if (name == "gift_to_" + std::to_string(cell.seat.value)) return button_centre(cell.button);
    if (name == "options" || name == "b_option_t") return button_centre(state.options_button);
    if (name == "movie_camera" || name == "b_camera_t") return button_centre(state.movie_button);
    if (name == "beacon" || name == "b_special_weapon2") return button_centre(state.beacon_button);
    if (name == "special_weapon" || name == "b_special_weapon") return button_centre(state.special_button);
    if (name == "bombardment" || name == "pb_switch") return button_centre(state.pb_button);
    if (name == "bombing_run" && state.options.land_radar) return button_centre(state.special_button);
    if (name == "sl_switch") return button_centre(state.sl_view.card_slot ? state.sl_card : state.sl_button);
    if (name == "deathstar_switch") return button_centre(state.ds_button);
    if (name == "retreat" || name == "b_retreat") return button_centre(state.retreat_button);
    if (const auto found = state.order_buttons.find(name); found != state.order_buttons.end()) return button_centre(found->second);
    if (state.production != nullptr) {
        if (const auto rect = state.production->control_rect(name)) return centre(*rect);
    }
    if (name == "fast_forward") return button_centre(state.fast_forward_button);
    if (state.overlay != nullptr) {
        if (const auto rect = state.overlay->control_rect(name)) return centre(*rect);
    }
    return std::nullopt;
}

EawrUnitCards* TacticalHud::unit_cards() const noexcept { return state_->cards; }

EawrHeroTray* TacticalHud::hero_tray() const noexcept { return state_->heroes; }

void TacticalHud::set_hero_tray(std::vector<EawrHeroTray::Icon> friendly, std::vector<EawrHeroTray::Icon> hostile) {
    if (state_->heroes != nullptr) state_->heroes->show(std::move(friendly), std::move(hostile));
}
Ref<Font> TacticalHud::world_group_font(const bool squadron) const { return state_->world_group_fonts[squadron ? 0 : 1]; }
const std::optional<TacticalHud::StoryTextLook>& TacticalHud::story_text_look() const noexcept { return state_->story_text_look; }
const std::optional<TacticalHud::ObjectivePanelLook>& TacticalHud::objective_panel_look() const noexcept { return state_->objective_panel_look; }
void TacticalHud::set_story_arc_handler(std::function<void()> handler) { state_->story_arc_handler = std::move(handler); }
void TacticalHud::set_story_arc_enabled(const bool enabled) {
    if (state_->story_arc_button != nullptr && state_->story_arc_button->is_disabled() == enabled) state_->story_arc_button->set_disabled(!enabled);
}

EawrProductionPanel* TacticalHud::production() const noexcept { return state_->production; }

EawrObjectivePanel* TacticalHud::objectives() const noexcept { return state_->objectives; }

void TacticalHud::set_objective(const std::string_view text_key) {
    if (state_->objectives == nullptr) return;
    if (text_key.empty()) {
        state_->objectives->show_objectives({}, {});
        return;
    }
    // The objective list: the localized header, then "<n>. <text>" for each objective (the primary one here).
    const std::string text = localized_text(text_key, "");
    if (text.empty()) {
        state_->objectives->show_objectives({}, {});
        return;
    }
    state_->objectives->show_objectives(localized_text(presentation::ui::objective_header_key, ""), {"1. " + text});
}

std::optional<std::int64_t> TacticalHud::listed_build_cost(const std::string& type) const {
    return model::unit_card_looks(type, state_->objects, nullptr).build_cost;
}

EawrMinimap* TacticalHud::minimap() const noexcept { return state_->minimap; }

EawrAbilityButtons* TacticalHud::ability_buttons() const noexcept { return state_->abilities; }

void TacticalHud::set_ability_bar(const model::AbilityBar& bar) {
    if (state_->abilities != nullptr) state_->abilities->show(bar);
}

presentation::ui::PixelRect TacticalHud::ping_free_view() const {
    const auto& state = *state_;
    if (!state.hud) return {};
    const auto size = state.hud->get_size();
    std::vector<model::PixelRect> occupied;
    const auto add = [&](const data::ui::ReferenceRect& rect) {
        occupied.push_back(model::shell_to_screen(rect, state.hud->placement()));
    };
    if (state.shell.minimap) add(*state.shell.minimap);
    for (const auto& mesh : state.shell.meshes) {
        float left = std::numeric_limits<float>::max(), right = std::numeric_limits<float>::lowest();
        float bottom = std::numeric_limits<float>::max(), top = std::numeric_limits<float>::lowest();
        for (const auto& triangle : mesh.triangles) for (const auto& vertex : triangle.vertices) {
            left = std::min(left, vertex.position.x); right = std::max(right, vertex.position.x);
            bottom = std::min(bottom, vertex.position.y); top = std::max(top, vertex.position.y);
        }
        if (right > left && top > bottom) add({left, bottom, right - left, top - bottom});
    }
    for (const auto& component : state.project_hud_anchors)
        if (component.visible) add(component.rect);
    return model::ping_free_view({0, 0, size.x, size.y}, occupied);
}

void TacticalHud::set_minimap(const MinimapView& view) {
    State& state = *state_;
    if (state.minimap == nullptr) return;
    state.minimap_extents = view.extents;
    const auto looks = [this](const std::string_view type) -> const model::MinimapTypeLooks& { return minimap_looks(type); };
    const auto [width, height] = state.minimap->pixel_size();
    const auto& settings = state.minimap_settings;
    if (!settings.land) state.minimap->set_hazards(view.hazards, view.extents, settings);
    state.minimap_fog.resize(width, height);
    bool advanced;
    if (settings.land) {
        advanced = state.minimap_fog.advance_land(view.extents, view.cells.value_or(model::MinimapFogCells{}), settings.fog, view.fog);
    } else {
        advanced = view.cells
            ? state.minimap_fog.advance(view.extents, *view.cells, settings.fog, view.fog)
            : state.minimap_fog.advance(view.extents, view.revealers, settings.fog, view.fog);
    }
    if (advanced) {
        state.minimap->set_fog(state.minimap_fog.texels(), state.minimap_fog.width(), state.minimap_fog.height(),
                               state.minimap_fog.passes());
    }
    EawrMinimap::Frame frame;
    frame.backgrounds = view.backgrounds;
    for (const auto& warning : view.warnings) {
        frame.warnings.push_back({model::minimap_point(view.extents, warning.x, warning.y), warning.age});
    }
    frame.blips = model::minimap_blips(view.units, looks, view.extents, state.minimap_settings, view.memories);
    if (view.ground) frame.guide = model::minimap_guide(*view.ground, view.extents, state.minimap_settings.guide_rectangle);
    state.minimap->show(std::move(frame));
}

void TacticalHud::set_minimap_handlers(std::function<void(double, double, bool)> look, std::function<void(double, double, bool)> move) {
    state_->minimap_look = std::move(look);
    state_->minimap_move = std::move(move);
}


std::optional<std::array<float, 2>> TacticalHud::minimap_point(const double x, const double y) const {
    const EawrMinimap* minimap = state_->minimap;
    if (minimap == nullptr || !minimap->is_visible_in_tree() || !minimap->minimap_rect().has_area()) return std::nullopt;
    const Vector2 at = minimap->to_screen({x, y});
    return std::array<float, 2>{at.x, at.y};
}

void TacticalHud::set_unit_cards(const model::CardLayout& layout, const std::span<const model::CardUnit> units) {
    if (state_->cards == nullptr) return;
    state_->cards->show_units(layout, units);
}


} // namespace eawr::presentation::godot_backend
