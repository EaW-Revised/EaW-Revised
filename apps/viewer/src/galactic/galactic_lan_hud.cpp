#include "galactic_mode_internal.hpp"
#include "galactic_lan_hud.hpp"
#include "ui/tactical_hud_internal.hpp"
#include "ui/battle_overlay.hpp"
#include "ui/kit.hpp"
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <cmath>

namespace eawr::presentation::godot_backend {

void GalacticMode::State::service_lan_hud() {
    if (!host) return;
    if (!options.lan_match) { service_lan_roster_fixture(); return; }
    const auto view = options.lan_match->view();
    for (const auto& refusal : view.clock_refusals) {
        if (refusal.seat == options.lan_match->local_seat() && refusal.completed_tick > lan_clock_refusal_seen) {
            lan_clock_refusal_seen = refusal.completed_tick;
            pause_guard = galactic_view::PauseToggleGuard{};
            speed_guard.reset();
        }
    }
    if (galactic_lan_gameplay_enabled(view) && game && !game->frame(sim::SeatId{galaxy->local.seat}).battle
        && galactic_view::lan_releases_departed_pause(view, options.lan_players, options.lan_match->local_seat())) request_pause(false);
    if (displayed_snapshot)
        speed_guard.observe(displayed_snapshot->clock().strategic_speed.raw(), sim::SeatId{galaxy->local.seat}, snapshot_events,
            view.completed_tick);
    const std::uint64_t now_ms = godot::Time::get_singleton()->get_ticks_msec();
    auto text = lan_notice_model.notice(view, options.lan_players, now_ms);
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
    service_lan_roster(view);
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
    return galactic_view::lan_roster_rows(std::span<const sim::galactic::Seat>(seats.data(), seats.size()), options.lan_players, view,
        sim::SeatId{galaxy->local.seat}, faction_of, lan_roster.words);
}

// True when the list on screen already matches `signature` at the current hud size: nothing is rebuilt; only the button's disabled
// state follows the match (once it has ended the button is disabled and Ctrl+P does nothing, so the list stays as it was).
bool GalacticMode::State::lan_roster_current(const std::uint64_t signature, const bool ended) {
    lan_roster.ended = ended;
    if (!lan_roster.built || lan_roster.signature != signature || !hud || lan_roster.hud_size != hud->get_size()) return false;
    if (auto* button = godot::Object::cast_to<godot::BaseButton>(lan_roster.button)) button->set_disabled(ended);
    return true;
}

void GalacticMode::State::toggle_lan_roster() {
    lan_roster.open = !lan_roster.open;
    lan_roster.built = false; // the panel is rebuilt on the next frame
}

// #8803: the Players button (top right) and its panel. Both are kit controls under the HUD, drawn with the dialogs' own theme;
// the panel is closed until the button or Ctrl+P opens it, and shows one row per seat: colour, name, faction, state.
void GalacticMode::State::service_lan_roster(const GalacticLanView& view) {
    if (!options.lan_match || !host || !hud || !displayed_snapshot || !galaxy || !battle_text) return;
    if (!lan_roster.words_loaded) { // the words come from the text table, once
        lan_roster.words = galactic_view::lan_roster_words(battle_text);
        lan_roster.words_loaded = true;
        lan_roster.built = false;
    }
    const auto seats = displayed_snapshot->seats();
    const auto signature = galactic_view::lan_roster_signature(seats, view, sim::SeatId{galaxy->local.seat});
    const bool ended = view.phase == GalacticLanPhase::ended;
    if (lan_roster_current(signature, ended)) return; // the roster did not change: no rows are built this frame
    show_lan_roster(lan_roster_view(view), ended, signature);
}

// `--eawr-galactic-roster-fixture N` (capture and rig runs only): the list with N made-up players on a galaxy map that has no match,
// for the eye sheet of the full roster. Without the flag a map with no multiplayer match has no list.
void GalacticMode::State::service_lan_roster_fixture() {
    struct Fixture { std::size_t count{}; bool ended{}; };
    static const Fixture fixture = [] {
        Fixture found;
        const auto arguments = godot::OS::get_singleton()->get_cmdline_user_args();
        for (int64_t index = 0; index < arguments.size(); ++index) {
            if (arguments[index] == godot::String("--eawr-galactic-roster-fixture") && index + 1 < arguments.size())
                found.count = static_cast<std::size_t>(arguments[index + 1].to_int());
            if (arguments[index] == godot::String("--eawr-galactic-roster-ended")) found.ended = true; // the button as it is after the match ended
        }
        return found;
    }();
    if (fixture.count == 0 || !battle_text) return;
    if (!lan_roster.words_loaded) {
        lan_roster.words = galactic_view::lan_roster_words(battle_text);
        lan_roster.words_loaded = true;
        lan_roster.built = false;
    }
    const std::uint64_t signature = 0xF1C70000ULL + fixture.count; // the fixture never changes
    if (lan_roster_current(signature, fixture.ended)) return;
    show_lan_roster(galactic_view::lan_roster_fixture_rows(fixture.count, lan_roster.words), fixture.ended, signature);
}

void GalacticMode::State::show_lan_roster(const std::vector<galactic_view::LanRosterRow>& rows, const bool ended, const std::uint64_t signature) {
    if (!host || !hud || !kit_theme_builder) return;
    const auto size = hud->get_size();
    if (size.x < 64 || size.y < 64) return;
    if (lan_roster.built && lan_roster.hud_size == size && lan_roster.shown == rows) {
        if (auto* button = godot::Object::cast_to<godot::BaseButton>(lan_roster.button)) button->set_disabled(ended);
        return;
    }
    using godot::Vector2;
    using godot::String;
    const float scale = std::clamp(size.y / 720.0F, 0.75F, 3.0F);
    const auto px = [scale](const float value) { return std::round(value * scale); };
    if (!lan_roster.root) {
        lan_roster.root = memnew(godot::Control);
        lan_roster.root->set_name("GalacticLanRoster");
        lan_roster.root->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
        lan_roster.root->set_z_index(21);
        hud->add_child(lan_roster.root);
    }
    if (!lan_roster.theme.is_valid() || lan_roster.hud_size != size) {
        lan_roster.theme = kit_theme_builder(size);
        lan_roster.root->set_theme(lan_roster.theme);
    }
    lan_roster.root->set_position({0, 0});
    lan_roster.root->set_size(size);
    // The panel is rebuilt; it leaves the tree before it is freed, so the new one never meets a same-named sibling (Godot would
    // rename it). The button stays: its hover and focus survive a toggle.
    if (lan_roster.panel) { lan_roster.root->remove_child(lan_roster.panel); lan_roster.panel->queue_free(); lan_roster.panel = nullptr; }
    // The top right holds the leader portrait buttons (about 50 px at 720p): the list sits under them.
    const float margin = px(12), top = px(56), button_w = px(110), button_h = px(26);
    auto* button = godot::Object::cast_to<EawrUiButton>(lan_roster.button);
    if (!button) {
        button = memnew(EawrUiButton);
        button->set_name("GalacticLanRosterButton");
        button->set_fit_to_rect(true);
        auto* relay = memnew(EawrOverlayButton);
        button->add_child(relay);
        relay->hide();
        relay->set_action([this] { toggle_lan_roster(); });
        button->connect("pressed", callable_mp(relay, &EawrOverlayButton::activate));
        lan_roster.root->add_child(button);
        lan_roster.button = button;
    }
    button->set_text(godot::String::utf8((lan_roster.open ? lan_roster.words.button_open : lan_roster.words.button).c_str()));
    button->set_position({size.x - margin - button_w, top});
    button->set_size({button_w, button_h});
    button->set_disabled(ended);
    if (lan_roster.open && !rows.empty()) {
        const float pad = px(10), row_h = px(24), swatch = px(14), gap = px(8);
        const float name_w = px(170), faction_w = px(130), state_w = px(130);
        const float panel_w = pad * 2 + swatch + gap + name_w + gap + faction_w + gap + state_w;
        const float panel_h = pad * 2 + row_h * static_cast<float>(rows.size());
        auto* panel = memnew(EawrUiFrame);
        panel->set_name("GalacticLanRosterPanel");
        panel->set_small(true);
        panel->set_position({size.x - margin - panel_w, top + button_h + px(6)});
        panel->set_size({panel_w, panel_h});
        panel->set_mouse_filter(godot::Control::MOUSE_FILTER_STOP);
        float y = pad;
        for (const auto& row : rows) {
            const bool gone = row.state == galactic_view::LanRosterState::left || row.state == galactic_view::LanRosterState::left_quit
                || row.state == galactic_view::LanRosterState::left_lost;
            const float alpha = gone ? 0.55F : 1.0F;
            auto* chip = memnew(godot::ColorRect);
            chip->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
            chip->set_color(godot::Color(row.colour[0] / 255.0F, row.colour[1] / 255.0F, row.colour[2] / 255.0F, alpha));
            chip->set_position({pad, y + (row_h - swatch) / 2});
            chip->set_size({swatch, swatch});
            panel->add_child(chip);
            const auto text = [&](const std::string& value, const float x, const float width) {
                auto* label = memnew(EawrUiLabel);
                label->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
                label->set_role("Global_Default");
                label->set_wrap(false);
                label->set_centre_vertically(true);
                label->set_clip_contents(true);
                label->set_text(String::utf8(value.c_str()));
                label->set_position({x, y});
                label->set_size({width, row_h});
                if (gone) label->set_ink(godot::Color(0.7F, 0.7F, 0.7F, 1.0F));
                panel->add_child(label);
            };
            float x = pad + swatch + gap;
            text(galactic_view::lan_roster_clip(row.name, 22), x, name_w); x += name_w + gap;
            text(galactic_view::lan_roster_clip(row.faction, 16), x, faction_w); x += faction_w + gap;
            text(galactic_view::lan_roster_clip(galactic_view::lan_roster_status_text(row, lan_roster.words), 16), x, state_w);
            y += row_h;
        }
        lan_roster.root->add_child(panel);
        lan_roster.panel = panel;
    }
    if (!lan_roster.built || lan_roster.shown != rows) {
        std::string line;
        for (const auto& row : rows)
            line += (line.empty() ? "" : "; ") + row.name + "|" + row.faction + "|" + galactic_view::lan_roster_status_text(row, lan_roster.words);
        godot::UtilityFunctions::print(String("EAWR galactic roster: ") + (lan_roster.open ? "open" : "closed") + String(" rows=")
            + String::num_int64(static_cast<int64_t>(rows.size())) + String(" ") + String::utf8(line.c_str()));
    }
    lan_roster.shown = rows;
    lan_roster.signature = signature;
    lan_roster.hud_size = size;
    lan_roster.built = true;
    ++lan_roster.builds;
}

} // namespace eawr::presentation::godot_backend
