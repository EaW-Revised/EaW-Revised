#include "galactic_mode_internal.hpp"
#include "galactic_lan_hud.hpp"
#include "../match_chat_overlay.hpp"
#include "ui/tactical_hud_internal.hpp"
#include "ui/battle_overlay.hpp"
#include "ui/kit.hpp"
#include "eawr/presentation/ui/minimap.hpp"
#include "eawr/presentation/ui/compact_player_roster.hpp"
#include "eawr/core/text.hpp"
#include "eawr/skirmish/start.hpp"
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/line_edit.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <cmath>

namespace eawr::presentation::godot_backend {

void GalacticMode::State::service_lan_hud() {
    if (!host) return;
    if (!options.lan_match) { service_lan_roster_fixture(); return; }
    const auto view = options.lan_match->view();
    if (auto* chat = EawrMatchChat::active(); chat && displayed_snapshot && galaxy && battle_text) {
        if (!lan_roster.words_loaded) {
            lan_roster.words = galactic_view::lan_roster_words(battle_text);
            lan_roster.words_loaded = true;
        }
        const auto signature = galactic_view::lan_roster_signature(displayed_snapshot->seats(), view,
            sim::SeatId{galaxy->local.seat});
        const auto hub = net::ActiveMatchChat::current();
        const bool in_battle = static_cast<bool>(tactical);
        if (chat != lan_roster.chat_colour_target || hub.get() != lan_roster.chat_colour_hub
            || signature != lan_roster.chat_colour_signature || in_battle != lan_roster.chat_colour_in_battle) {
            const auto rows = lan_roster_view(view);
            std::vector<EawrMatchChat::SeatColour> colours(options.lan_players.size());
            for (const auto& identity : options.lan_players) {
                const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& item) { return item.seat == identity.seat; });
                if (row != rows.end() && identity.peer < colours.size()) colours[identity.peer] = row->colour;
            }
            chat->set_seat_colours(std::move(colours));
            lan_roster.chat_colour_target = chat;
            lan_roster.chat_colour_hub = hub.get();
            lan_roster.chat_colour_signature = signature;
            lan_roster.chat_colour_in_battle = in_battle;
        }
    }
    lan_clock_refusals.release(view, options.lan_match->local_seat(), pause_guard, speed_guard);
    if (galactic_lan_gameplay_enabled(view) && game && !game->frame(sim::SeatId{galaxy->local.seat}).battle
        && galactic_view::lan_releases_departed_pause(view, options.lan_players, options.lan_match->local_seat())) request_pause(false);
    if (displayed_snapshot)
        speed_guard.observe(displayed_snapshot->clock().strategic_speed.raw(), sim::SeatId{galaxy->local.seat}, snapshot_events,
            view.completed_tick);
    const std::uint64_t now_ms = godot::Time::get_singleton()->get_ticks_msec();
    // #11147: while the disconnect dialog says who the match waits for, the notice line does not repeat it.
    if (!lan_disconnect.words_loaded && battle_text) {
        lan_disconnect.words = galactic_view::lan_disconnect_words(battle_text);
        lan_disconnect.words_loaded = true;
        lan_notice_model.removal_words = {lan_disconnect.words.removed, lan_disconnect.words.you_removed};
    }
    const auto disconnect = lan_disconnect.words_loaded
        ? lan_disconnect_model.update(view, options.lan_players, lan_disconnect.words, now_ms) : galactic_view::LanDisconnectDialog{};
    auto notice_view = view;
    if (disconnect.shown) notice_view.phase = GalacticLanPhase::running;
    auto text = lan_notice_model.notice(notice_view, options.lan_players, now_ms);
    if (speed_guard.target()) text += std::string(text.empty() ? "" : "\n") + "Waiting for the shared clock.";
    // #5355: while the shared galactic speed is not 1x, say what really runs (lockstep follows the slowest seat).
    const auto* clock = displayed_snapshot ? &displayed_snapshot->clock() : nullptr;
    const auto requested = clock ? clock->strategic_speed.raw() : sim::math::Fixed::scale;
    const bool galaxy_running = clock && clock->pause_depth == 0 && view.phase == GalacticLanPhase::running
        && game && !game->frame(sim::SeatId{galaxy->local.seat}).battle;
    lan_pace_meter.sample(view.completed_tick, now_ms, requested, galaxy_running);
    if (galaxy_running) if (const auto line = galactic_view::lan_speed_line(requested, lan_pace_meter.ticks_per_second()); !line.empty())
        text += (text.empty() ? "" : "\n") + line;
    if (!lan_notice_label) {
        auto* layer = memnew(godot::CanvasLayer);
        layer->set_layer(90);
        layer->set_name("GalacticLanNoticeLayer");
        lan_notice_label = memnew(godot::Label);
        lan_notice_label->set_name("GalacticLanNotice");
        lan_notice_label->set_position({20, 80});
        lan_notice_label->add_theme_color_override("font_shadow_color", godot::Color(0, 0, 0, 1));
        lan_notice_label->add_theme_constant_override("shadow_offset_x", 1);
        lan_notice_label->add_theme_constant_override("shadow_offset_y", 1);
        lan_notice_label->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
        layer->add_child(lan_notice_label);
        host->add_child(layer);
    }
    if (lan_notice_label) {
        if (text != lan_notice_text) {
            lan_notice_text = text;
            lan_notice_label->set_text(godot::String::utf8(text.c_str()));
        }
        lan_notice_label->set_visible(!text.empty());
    }
    service_lan_rejoin(view, now_ms);
    service_lan_disconnect(disconnect);
    service_lan_roster(view);
}

godot::Control* GalacticMode::State::lan_dialog_root(const char* name) {
    if (!lan_dialog_layer) {
        lan_dialog_layer = memnew(godot::CanvasLayer);
        lan_dialog_layer->set_layer(45); // over the battle HUD, under the Escape menu and its dialogs (layer 50)
        lan_dialog_layer->set_name("GalacticLanDialogLayer");
        host->add_child(lan_dialog_layer);
    }
    auto* root = memnew(godot::Control);
    root->set_name(name);
    root->set_theme_type_variation("EawrUi");
    root->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
    lan_dialog_layer->add_child(root);
    return root;
}

// #11147: the disconnect dialog (lan_disconnect_model decides what it says): the waited players, a connection bar per remote
// player, the time waited and the countdown, the players' chat, and Keep the seat open / Kick (host only) / Quit.
void GalacticMode::State::service_lan_disconnect(const galactic_view::LanDisconnectDialog& dialog) {
    auto& ui = lan_disconnect;
    if (!host || !hud || !options.lan_match || !kit_theme_builder) return;
    if (!dialog.shown) {
        if (ui.root && ui.root->is_visible()) {
            ui.root->set_visible(false);
            ui.edit->release_focus();
            ui.edit->clear();
        }
        return;
    }
    using godot::String;
    const auto size = hud->get_size();
    if (size.x < 64 || size.y < 64) return;
    const float scale = std::clamp(size.y / 720.0F, 0.75F, 3.0F);
    const auto px = [scale](const float value) { return std::round(value * scale); };
    if (!ui.root) ui.root = lan_dialog_root("GalacticLanDisconnect");
    if (ui.hud_size != size || !ui.theme.is_valid()) {
        ui.theme = kit_theme_builder(size);
        ui.root->set_theme(ui.theme);
    }
    if (!ui.panel || ui.hud_size != size || ui.players.size() != dialog.players.size()) {
        if (ui.panel) {
            ui.root->remove_child(ui.panel);
            ui.panel->queue_free();
        }
        ui.hud_size = size;
        ui.players.assign(dialog.players.size(), {});
        ui.shown_title.clear(); ui.shown_detail.clear(); ui.shown_timing.clear(); ui.shown_countdown.clear(); ui.shown_chat.clear(); ui.shown_kick.clear();
        ui.chat_revision = 0;
        const float panel_w = px(620), pad = px(18), line_h = px(24), inner = panel_w - 2 * pad;
        auto* panel = memnew(EawrUiFrame);
        panel->set_name("GalacticLanDisconnectPanel");
        panel->set_mouse_filter(godot::Control::MOUSE_FILTER_STOP);
        float y = pad;
        const auto label = [&](const char* name, const float height) {
            auto* item = memnew(EawrUiLabel);
            item->set_name(name);
            item->set_role("Global_Default");
            item->set_wrap(true);
            item->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
            item->set_position({pad, y}); item->set_size({inner, height});
            panel->add_child(item);
            y += height + px(6);
            return item;
        };
        ui.title = label("GalacticLanDisconnectTitle", line_h * 2);
        ui.detail = label("GalacticLanDisconnectDetail", line_h * static_cast<float>(std::max<std::size_t>(2, ui.players.size())));
        for (std::size_t row = 0; row < ui.players.size(); ++row) {
            auto* name = memnew(EawrUiLabel);
            name->set_name(String("GalacticLanDisconnectPlayer") + String::num_int64(static_cast<int64_t>(row)));
            name->set_role("Global_Default");
            name->set_wrap(false);
            name->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
            name->set_position({pad, y}); name->set_size({inner / 2, line_h});
            panel->add_child(name);
            auto* back = memnew(godot::ColorRect);
            back->set_color(godot::Color(0.05F, 0.07F, 0.10F, 0.9F));
            back->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
            back->set_position({pad + inner / 2 + px(8), y + px(5)}); back->set_size({inner / 2 - px(8), px(12)});
            panel->add_child(back);
            auto* fill = memnew(godot::ColorRect);
            fill->set_name(String("GalacticLanDisconnectBar") + String::num_int64(static_cast<int64_t>(row)));
            fill->set_color(godot::Color(0.35F, 0.75F, 1.0F, 1.0F));
            fill->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
            back->add_child(fill);
            ui.players[row] = {name, fill, inner / 2 - px(8), {}, -1};
            y += line_h;
        }
        y += px(6);
        ui.timing = label("GalacticLanDisconnectTiming", line_h);
        ui.countdown = label("GalacticLanDisconnectCountdown", line_h);
        ui.chat = label("GalacticLanDisconnectChat", line_h * 4);
        ui.edit = memnew(godot::LineEdit);
        ui.edit->set_name("GalacticLanDisconnectChatEdit");
        ui.edit->set_placeholder(String::utf8(ui.words.chat.c_str()));
        ui.edit->set_max_length(static_cast<int32_t>(net::match_chat_max_characters));
        ui.edit->set_position({pad, y}); ui.edit->set_size({inner, px(30)});
        panel->add_child(ui.edit);
        y += px(30) + px(12);
        const float button_w = (inner - 2 * px(10)) / 3, button_h = px(36);
        const auto button = [&](const char* name, const std::string& caption, const int slot) {
            auto* item = memnew(EawrUiButton);
            item->set_name(name);
            item->set_fit_to_rect(true);
            item->set_toggle_mode(true);
            item->set_text(String::utf8(caption.c_str()));
            item->set_position({pad + static_cast<float>(slot) * (button_w + px(10)), y});
            item->set_size({button_w, button_h});
            panel->add_child(item);
            return item;
        };
        ui.keep = button("GalacticLanDisconnectKeep", ui.words.keep_open, 0);
        ui.kick = button("GalacticLanDisconnectKick", ui.words.kick, 1);
        ui.quit = button("GalacticLanDisconnectQuit", ui.words.quit, 2);
        y += button_h + pad;
        panel->set_position({std::round((size.x - panel_w) / 2), std::round(std::max(0.0F, (size.y - y) / 2))});
        panel->set_size({panel_w, y});
        ui.root->add_child(panel);
        ui.panel = panel;
    }
    ui.root->set_position({0, 0});
    ui.root->set_size(size);
    ui.root->set_visible(true);
    const auto set_text = [](godot::Control* item, std::string& shown, const std::string& text) {
        if (shown == text) return;
        shown = text;
        static_cast<EawrUiLabel*>(item)->set_text(String::utf8(text.c_str()));
    };
    set_text(ui.title, ui.shown_title, dialog.title);
    set_text(ui.detail, ui.shown_detail, dialog.detail);
    set_text(ui.timing, ui.shown_timing, dialog.timing);
    set_text(ui.countdown, ui.shown_countdown, dialog.countdown);
    for (std::size_t row = 0; row < ui.players.size(); ++row) {
        auto& widget = ui.players[row];
        const auto& player = dialog.players[row];
        set_text(widget.name, widget.shown, player.name);
        // WGUI-154: the waited player in bright red.
        if (widget.waited != static_cast<int>(player.waited)) {
            widget.waited = static_cast<int>(player.waited);
            static_cast<EawrUiLabel*>(widget.name)->set_ink(player.waited ? godot::Color(1.0F, 0.15F, 0.15F, 1.0F)
                : godot::Color(1.0F, 1.0F, 1.0F, 1.0F));
            widget.name->queue_redraw();
        }
        widget.fill->set_size({widget.width * static_cast<float>(std::clamp(player.bar, 0.0, 1.0)), px(12)});
    }
    if (const auto hub = options.lan_match->chat_hub()) {
        if (hub->revision() != ui.chat_revision) {
            if (const auto snapshot = hub->snapshot()) {
                ui.chat_revision = hub->revision();
                set_text(ui.chat, ui.shown_chat, galactic_view::lan_disconnect_chat(*snapshot, 4, ui.words.player));
            }
        }
        // WGUI-157: Enter in the dialog's box says it to everyone.
        const auto* input = godot::Input::get_singleton();
        const bool enter = input->is_key_pressed(godot::KEY_ENTER) || input->is_key_pressed(godot::KEY_KP_ENTER);
        if (enter && !ui.enter_down && ui.edit->has_focus() && !ui.edit->get_text().is_empty()
            && hub->submit(std::string(ui.edit->get_text().utf8().get_data()), net::ChatChannel::all))
            ui.edit->clear();
        ui.enter_down = enter;
    }
    const auto pressed = [](godot::Control* item, const bool shown, const bool enabled) {
        auto* button = static_cast<EawrUiButton*>(item);
        button->set_visible(shown);
        button->set_disabled(!enabled);
        if (!button->is_pressed()) return false;
        button->set_pressed_no_signal(false);
        return shown && enabled;
    };
    if (pressed(ui.keep, dialog.keep_open_shown, dialog.keep_open_enabled)) options.lan_match->keep_seats_open();
    if (ui.shown_kick != dialog.kick_caption && dialog.kick_peer) {
        ui.shown_kick = dialog.kick_caption;
        static_cast<EawrUiButton*>(ui.kick)->set_text(String::utf8(dialog.kick_caption.c_str()));
    }
    if (pressed(ui.kick, dialog.kick_peer.has_value(), dialog.kick_enabled))
        for (const auto& player : options.lan_players)
            if (player.peer == *dialog.kick_peer) options.lan_match->remove_player(player.seat);
    if (pressed(ui.quit, true, dialog.quit_enabled)) leave_requested = true; // the in-game menu's Quit: the seat leaves
}

// Hot join PR A: the Rejoin entry of a player who lost the connection and its progress screen. The press goes through
// GalacticLanMatch::request_rejoin, the same call the acceptance run makes; the screen text is lan_rejoin_screen (pure, tested).
void GalacticMode::State::service_lan_rejoin(const GalacticLanView& view, const std::uint64_t now_ms) {
    if (!host || !hud || !options.lan_match || !kit_theme_builder) return;
    if (view.rejoin.synced_count > lan_rejoin.synced_seen) {
        lan_rejoin.synced_seen = view.rejoin.synced_count;
        lan_rejoin.synced_until_ms = now_ms + 8000;
    }
    if (!lan_disconnect.words_loaded) return; // the words come from the text table, loaded in service_lan_hud
    const auto screen = galactic_view::lan_rejoin_screen(view, options.lan_players, now_ms < lan_rejoin.synced_until_ms);
    if (!screen.shown && !lan_rejoin.panel) return;
    using godot::String;
    const auto size = hud->get_size();
    if (size.x < 64 || size.y < 64) return;
    const float scale = std::clamp(size.y / 720.0F, 0.75F, 3.0F);
    const auto px = [scale](const float value) { return std::round(value * scale); };
    if (!lan_rejoin.root) lan_rejoin.root = lan_dialog_root("GalacticLanRejoin");
    if (!lan_rejoin.theme.is_valid() || lan_rejoin.hud_size != size) {
        lan_rejoin.theme = kit_theme_builder(size);
        lan_rejoin.root->set_theme(lan_rejoin.theme);
    }
    const float panel_w = px(620), panel_h = px(210), pad = px(18), line_h = px(26);
    const bool layout_changed = !lan_rejoin.panel || lan_rejoin.hud_size != size;
    lan_rejoin.root->set_position({0, 0});
    lan_rejoin.root->set_size(size);
    if (!lan_rejoin.panel) {
        auto* panel = memnew(EawrUiFrame);
        panel->set_name("GalacticLanRejoinPanel");
        panel->set_mouse_filter(godot::Control::MOUSE_FILTER_STOP);
        const auto label = [&](const char* name) {
            auto* item = memnew(EawrUiLabel);
            item->set_name(name);
            item->set_role("Global_Default");
            item->set_wrap(true);
            item->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
            panel->add_child(item);
            return item;
        };
        lan_rejoin.title = label("GalacticLanRejoinTitle");
        lan_rejoin.detail = label("GalacticLanRejoinDetail");
        lan_rejoin.timing = label("GalacticLanRejoinTiming");
        auto* back = memnew(godot::ColorRect);
        back->set_name("GalacticLanRejoinBar");
        back->set_color(godot::Color(0.05F, 0.07F, 0.10F, 0.9F));
        back->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
        panel->add_child(back);
        auto* fill = memnew(godot::ColorRect);
        fill->set_name("GalacticLanRejoinBarFill");
        fill->set_color(godot::Color(0.35F, 0.75F, 1.0F, 1.0F));
        fill->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
        back->add_child(fill);
        lan_rejoin.bar_back = back; lan_rejoin.bar_fill = fill;
        auto* button = memnew(EawrUiButton);
        button->set_name("GalacticLanRejoinButton");
        button->set_fit_to_rect(true);
        button->set_toggle_mode(true);
        button->set_text(String::utf8(lan_disconnect.words.rejoin.c_str()));
        panel->add_child(button);
        lan_rejoin.button = button;
        auto* quit = memnew(EawrUiButton);
        quit->set_name("GalacticLanRejoinQuit");
        quit->set_fit_to_rect(true);
        quit->set_toggle_mode(true);
        quit->set_text(String::utf8(lan_disconnect.words.quit.c_str()));
        panel->add_child(quit);
        lan_rejoin.quit = quit;
        auto* alone = memnew(EawrUiButton);
        alone->set_name("GalacticLanRejoinAlone");
        alone->set_fit_to_rect(true);
        alone->set_toggle_mode(true);
        alone->set_text(String::utf8(lan_disconnect.words.continue_alone.c_str()));
        panel->add_child(alone);
        lan_rejoin.alone = alone;
        lan_rejoin.root->add_child(panel);
        lan_rejoin.panel = panel;
    }
    if (layout_changed) {
        lan_rejoin.hud_size = size;
        lan_rejoin.panel->set_position({std::round((size.x - panel_w) / 2), std::round(size.y * 0.30F)});
        lan_rejoin.panel->set_size({panel_w, panel_h});
        const auto place = [&](godot::Control* item, const float y, const float h) {
            item->set_position({pad, y}); item->set_size({panel_w - 2 * pad, h});
        };
        place(lan_rejoin.title, pad, line_h);
        place(lan_rejoin.detail, pad + line_h + px(6), line_h * 2);
        place(lan_rejoin.bar_back, pad + line_h * 3 + px(14), px(14));
        place(lan_rejoin.timing, pad + line_h * 3 + px(34), line_h * 2);
        lan_rejoin.button->set_position({panel_w - pad - 2 * px(200) - px(10), panel_h - pad - px(36)});
        lan_rejoin.button->set_size({px(200), px(36)});
        lan_rejoin.quit->set_position({panel_w - pad - px(200), panel_h - pad - px(36)});
        lan_rejoin.quit->set_size({px(200), px(36)});
        lan_rejoin.alone->set_position({pad, panel_h - pad - px(36)}); // left of Rejoin: two buttons of 200 and two gaps of 10 are taken
        lan_rejoin.alone->set_size({panel_w - 2 * pad - 2 * px(200) - 2 * px(10), px(36)});
    }
    lan_rejoin.root->set_visible(screen.shown);
    if (!screen.shown) return;
    const auto set_text = [](godot::Control* item, std::string& shown, const std::string& text) {
        if (shown == text) return;
        shown = text;
        static_cast<EawrUiLabel*>(item)->set_text(String::utf8(text.c_str()));
    };
    set_text(lan_rejoin.title, lan_rejoin.shown_title, screen.lost ? lan_disconnect.words.you_lost : screen.title);
    set_text(lan_rejoin.detail, lan_rejoin.shown_detail, screen.detail);
    set_text(lan_rejoin.timing, lan_rejoin.shown_timing, screen.timing);
    lan_rejoin.bar_back->set_visible(screen.progress.has_value());
    if (screen.progress) {
        const float width = std::max(0.0F, panel_w - 2 * pad);
        lan_rejoin.bar_fill->set_position({0, 0});
        lan_rejoin.bar_fill->set_size({width * static_cast<float>(std::clamp(*screen.progress, 0.0, 1.0)), px(14)});
    }
    auto* button = static_cast<EawrUiButton*>(lan_rejoin.button);
    button->set_visible(screen.button);
    if (button->is_pressed()) {
        button->set_pressed_no_signal(false);
        if (screen.button) {
            ++lan_rejoin.pressed_count;
            static_cast<void>(options.lan_match->request_rejoin());
        }
    }
    auto* alone = static_cast<EawrUiButton*>(lan_rejoin.alone);
    alone->set_visible(screen.alone);
    if (alone->is_pressed()) {
        alone->set_pressed_no_signal(false);
        if (screen.alone) options.lan_match->continue_alone();
    }
    auto* quit = static_cast<EawrUiButton*>(lan_rejoin.quit);
    quit->set_visible(screen.quit);
    if (quit->is_pressed()) {
        quit->set_pressed_no_signal(false);
        if (screen.quit) leave_requested = true;
    }
}

// The data behind the colours of several humans on one faction: Factions.xml's colours (the faction's `Color`,
// `No_Colorization_Color`, `Coop_Player_Colours`) and the lobby palette, the same data the battle reads.
struct LanRosterColourSource {
    presentation::ui::MinimapSettings factions;
    std::vector<presentation::ui::BattleRgb> palette;
};

const LanRosterColourSource* GalacticMode::State::colour_source() const {
    if (!lan_roster.colour_source && filesystem) {
        auto source = std::make_shared<LanRosterColourSource>();
        source->factions = presentation::ui::minimap_settings(*filesystem);
        if (const auto palette = skirmish::read_lobby_colours(*filesystem))
            for (const auto& entry : palette.value()) source->palette.push_back(entry.rgb);
        lan_roster.colour_source = std::move(source);
    }
    return lan_roster.colour_source.get();
}

// The look (`Color`, `No_Colorization_Color`, co-op list) of every player the seats name, by the faction the map gives that player.
std::map<sim::galactic::PlayerId, presentation::ui::GcSideLook> GalacticMode::State::match_colour_looks(
        const std::span<const sim::galactic::Seat> seats) const {
    std::map<sim::galactic::PlayerId, presentation::ui::GcSideLook> looks;
    const auto* source = colour_source();
    if (!source || !content) return looks;
    for (const auto& seat : seats) {
        if (seat.player == 0 || looks.contains(seat.player)) continue;
        const auto* affiliation = galactic_view::affiliation_for_owner(*content, seat.player);
        if (!affiliation || affiliation->faction.empty()) continue;
        presentation::ui::GcSideLook look;
        if (const auto main = presentation::ui::faction_colour(source->factions, affiliation->faction))
            look.main = presentation::ui::BattleRgb{main->r, main->g, main->b};
        if (const auto plain = presentation::ui::faction_colour(source->factions, affiliation->faction, true))
            look.plain = presentation::ui::BattleRgb{plain->r, plain->g, plain->b};
        for (const auto& entry : presentation::ui::faction_coop_colours(source->factions, affiliation->faction))
            look.coop.push_back({entry.r, entry.g, entry.b});
        looks.emplace(seat.player, std::move(look));
    }
    return looks;
}

// #8803: the rows of the players list: the saved seats with the live departures, the lobby's names, and each faction's name and
// owner colour as the map draws them. Nothing here reads the world (no planets, credits or fleets: those are fogged).
std::vector<galactic_view::LanRosterRow> GalacticMode::State::lan_roster_view(const GalacticLanView& view) const {
    if (!options.lan_match || !displayed_snapshot || !content || !galaxy || !lan_roster.words_loaded) return {};
    const auto seats = displayed_snapshot->seats();
    const auto faction_of = [this](const sim::galactic::PlayerId player) -> std::optional<galactic_view::LanRosterFaction> {
        const auto* affiliation = galactic_view::affiliation_for_owner(*content, player);
        if (!affiliation || affiliation->faction.empty()) return std::nullopt;
        const auto channel = [](const float value) {
            return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0F, 1.0F) * 255.0F));
        };
        return galactic_view::LanRosterFaction{affiliation->faction,
            {channel(affiliation->secondary.r), channel(affiliation->secondary.g), channel(affiliation->secondary.b)}};
    };
    // One colour per player for the whole match: the chips of humans who share a faction are the colours a battle will draw them in.
    std::map<sim::SeatId, presentation::ui::BattleRgb> seat_colours;
    if (const auto* source = colour_source()) {
        const auto looks = match_colour_looks(std::span<const sim::galactic::Seat>(seats.data(), seats.size()));
        const auto look_of = [&](const sim::galactic::PlayerId player) -> std::optional<presentation::ui::GcSideLook> {
            const auto found = looks.find(player);
            return found == looks.end() ? std::nullopt : std::optional<presentation::ui::GcSideLook>{found->second};
        };
        seat_colours = galactic_view::lan_roster_seat_colours({seats.begin(), seats.end()}, view.departed, look_of, source->palette);
    }
    return galactic_view::lan_roster_rows(std::span<const sim::galactic::Seat>(seats.data(), seats.size()), options.lan_players, view,
        sim::SeatId{galaxy->local.seat}, faction_of, lan_roster.words, seat_colours);
}

std::vector<presentation::ui::mp_roster::Row> GalacticMode::State::battle_roster() {
    if (!options.lan_match || !battle_text || !displayed_snapshot || !galaxy) return {};
    if (!lan_roster.words_loaded) {
        lan_roster.words = galactic_view::lan_roster_words(battle_text);
        lan_roster.words_loaded = true;
    }
    const auto view = options.lan_match->view();
    const auto signature = galactic_view::lan_roster_signature(displayed_snapshot->seats(), view, sim::SeatId{galaxy->local.seat});
    if (!lan_roster.battle_rows_built || signature != lan_roster.battle_signature) {
        const auto rows = lan_roster_view(view);
        lan_roster.battle_rows = galactic_view::battle_roster_rows(rows);
        lan_roster.battle_signature = signature;
        lan_roster.battle_rows_built = true;
    }
    return lan_roster.battle_rows;
}

// True when the list on screen already matches the signature and HUD size.
bool GalacticMode::State::lan_roster_current(const std::uint64_t signature, const bool ended) {
    lan_roster.ended = ended;
    if (!lan_roster.built || lan_roster.signature != signature || !hud || lan_roster.hud_size != hud->get_size()) return false;
    return true;
}

void GalacticMode::State::toggle_lan_roster() {
    lan_roster.open = !lan_roster.open;
    lan_roster.built = false; // the panel is rebuilt on the next frame
}

// The roster panel uses the dialogs' kit theme and shows one row per seat.
void GalacticMode::State::service_lan_roster(const GalacticLanView& view) {
    if (!options.lan_match || !host || !hud || !displayed_snapshot || !galaxy || !battle_text) return;
    if (!lan_roster.words_loaded) { // the words come from the text table, once
        lan_roster.words = galactic_view::lan_roster_words(battle_text);
        lan_roster.words_loaded = true;
        lan_roster.built = false;
    }
    // #11147: the host's "Remove <name>" on a free seat's row.
    if (const auto seat = lan_roster.board.take_action())
        options.lan_match->remove_player(sim::SeatId{static_cast<std::uint32_t>(*seat)});
    const auto seats = displayed_snapshot->seats();
    const auto signature = galactic_view::lan_roster_signature(seats, view, sim::SeatId{galaxy->local.seat});
    const bool ended = view.phase == GalacticLanPhase::ended;
    if (lan_roster_current(signature, ended)) return; // the roster did not change: no rows are built this frame
    show_lan_roster(lan_roster_view(view), ended, signature);
}

// `--eawr-galactic-roster-fixture N` (capture and rig runs only): the list with N made-up players on a galaxy map that has no match,
// for the eye sheet of the full roster. Without the flag a map with no multiplayer match has no list.
void GalacticMode::State::service_lan_roster_fixture() {
    struct Fixture { std::size_t count{}; bool ended{}; std::string set; };
    static const Fixture fixture = [] {
        Fixture found;
        const auto arguments = godot::OS::get_singleton()->get_cmdline_user_args();
        for (int64_t index = 0; index < arguments.size(); ++index) {
            if (arguments[index] == godot::String("--eawr-galactic-roster-fixture") && index + 1 < arguments.size())
                found.count = static_cast<std::size_t>(arguments[index + 1].to_int());
            if (arguments[index] == godot::String("--eawr-galactic-roster-fixture-set") && index + 1 < arguments.size())
                found.set = arguments[index + 1].utf8().get_data();
            if (arguments[index] == godot::String("--eawr-galactic-roster-ended")) found.ended = true;
        }
        return found;
    }();
    if ((fixture.count == 0 && fixture.set.empty()) || !battle_text) return;
    if (!lan_roster.words_loaded) {
        lan_roster.words = galactic_view::lan_roster_words(battle_text);
        lan_roster.words_loaded = true;
        lan_roster.built = false;
    }
    const std::uint64_t signature = 0xF1C70000ULL + fixture.count + (fixture.set.empty() ? 0 : 0x100 + fixture.set.size()); // the fixture never changes
    if (lan_roster_current(signature, fixture.ended)) return;
    show_lan_roster(fixture.set.empty() ? galactic_view::lan_roster_fixture_rows(fixture.count, lan_roster.words)
                                        : galactic_view::lan_roster_fixture_set_rows(fixture.set, lan_roster.words),
        fixture.ended, signature);
}

godot::Ref<godot::Texture2D> GalacticMode::State::LanRosterHost::texture(const std::string& name) { return state_.command_texture(name); }

FontProvider& GalacticMode::State::LanRosterHost::fonts() { return *state_.hud_fonts; }

godot::Ref<godot::Texture2D> GalacticMode::State::LanRosterHost::faction_icon(const std::string& faction) {
    if (!state_.audio_catalog) return {};
    if (const auto resolved = state_.audio_catalog->resolve(faction, data::Category::faction))
        if (const auto* tag = resolved.value().value("Multiplayer_Map_Preview_Icon")) {
            const auto name = core::trim(tag->value.raw_text, core::xml_whitespace);
            if (!name.empty()) return state_.command_texture(name);
        }
    return {};
}

// The Players list rides the command-bar route (the same authored-data path as the production tray and the skirmish roster): the
// frame art and text of the mounted skin, placed by the layered Data/XML/RevisedMpRoster.xml. A skin or layer without the
// definition (or without its entry template) has no list; no dialog look is substituted.
void GalacticMode::State::show_lan_roster(const std::vector<galactic_view::LanRosterRow>& rows, const bool /*ended*/, const std::uint64_t signature) {
    if (!host || !hud || !command_bar || !hud_fonts || !filesystem) return;
    const auto size = hud->get_size();
    if (size.x < 64 || size.y < 64) return;
    if (!lan_roster.board_tried) {
        lan_roster.board_tried = true;
        std::vector<core::Diagnostic> diagnostics;
        LanRosterHost roster_host(*this);
        lan_roster.board.open(command_catalog, *filesystem, roster_host, "english", diagnostics);
        for (const auto& diagnostic : diagnostics)
            godot::UtilityFunctions::push_warning(godot::String::utf8(core::format_diagnostic(diagnostic).c_str()));
    }
    if (lan_roster.built && lan_roster.hud_size == size && lan_roster.shown == rows) {
        return;
    }
    if (lan_roster.board.available()) {
        if (lan_roster.open && !rows.empty()) {
            const auto lines = galactic_view::lan_roster_board_rows(rows, lan_roster.words);
            const auto header = battle_text ? battle_text("TEXT_EAWR_ROSTER_HEADER") : std::string();
            presentation::godot_backend::MpRosterBoard::Show request;
            request.parent = hud;
            request.viewport = size;
            request.space = command_bar->space();
            request.kind = presentation::godot_backend::MpRosterBoard::Kind::galaxy;
            request.lines = lines;
            request.max_rows = lan_roster.board.layout()->galaxy_max_rows;
            if (const auto cut = presentation::ui::mp_roster::cut_rows_warning(lines.size(), request.max_rows); !cut.empty() && !lan_roster.cut_warned) {
                lan_roster.cut_warned = true;
                godot::UtilityFunctions::push_warning(godot::String::utf8(core::format_diagnostic(
                    core::Diagnostic{"EAWR-UI-MPR-003", core::Severity::warning, cut, {}, {}, {}, {}}).c_str()));
            }
            request.header = godot::String::utf8((header.empty() ? std::string("Players") : header).c_str());
            LanRosterHost roster_host(*this);
            request.host = &roster_host;
            if (kit_theme_builder && std::any_of(lines.begin(), lines.end(), [](const auto& line) { return !line.action.empty(); }))
                request.action_theme = kit_theme_builder(size);
            lan_roster.board.show(request);
        } else {
            lan_roster.board.hide();
        }
    }
    if (!lan_roster.built || lan_roster.shown != rows) {
        std::string line;
        for (const auto& row : rows)
            line += (line.empty() ? "" : "; ") + row.name + "|" + row.faction + "|" + galactic_view::lan_roster_status_text(row, lan_roster.words);
        godot::UtilityFunctions::print(godot::String("EAWR galactic roster: ") + (lan_roster.open ? "open" : "closed") + godot::String(" rows=")
            + godot::String::num_int64(static_cast<int64_t>(rows.size())) + godot::String(" ") + godot::String::utf8(line.c_str()));
    }
    lan_roster.shown = rows;
    lan_roster.signature = signature;
    lan_roster.hud_size = size;
    lan_roster.built = true;
    ++lan_roster.builds;
}

} // namespace eawr::presentation::godot_backend
