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

void GalacticMode::State::show_lan_roster(const std::vector<galactic_view::LanRosterRow>& rows, const bool /*ended*/, const std::uint64_t signature) {
    if (!host || !hud || !kit_theme_builder) return;
    const auto size = hud->get_size();
    if (size.x < 64 || size.y < 64) return;
    if (lan_roster.built && lan_roster.hud_size == size && lan_roster.shown == rows) {
        return;
    }
    using godot::Vector2;
    using godot::String;
    const float scale = std::clamp(size.y / 720.0F, 0.75F, 3.0F);
    const auto px = [scale](const float value) { return std::round(value * scale); };
    if (!lan_roster.root) {
        lan_roster.root = memnew(godot::Control);
        lan_roster.root->set_name("GalacticLanRoster");
        lan_roster.root->set_theme_type_variation("EawrUi");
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
    // rename it).
    if (lan_roster.panel) { lan_roster.root->remove_child(lan_roster.panel); lan_roster.panel->queue_free(); lan_roster.panel = nullptr; }
    // The top right holds the leader portrait buttons (about 50 px at 720p): the list sits under them.
    const float margin = px(12), top = px(56);
    if (lan_roster.open && !rows.empty()) {
        const float pad = px(10), row_h = px(24), swatch = px(14), gap = px(8);
        // Rows are grouped by faction (owner 12-03): a faction held by several rows is one faction line (chip and name once) with its
        // players under it by name; every other row is one line as before.
        const auto lines = galactic_view::lan_roster_lines(rows);
        const float indent = px(14);
        float name_w = 0, faction_w = 0, state_w = 0;
        std::map<std::string, godot::Ref<godot::Texture2D>> icons;
        float icon_w = 0;
        for (const auto& row : rows) {
            if (icons.contains(row.faction)) continue;
            godot::Ref<godot::Texture2D> icon;
            if (audio_catalog) {
                if (const auto faction = audio_catalog->resolve(row.faction, data::Category::faction)) {
                    if (const auto* tag = faction.value().value("Multiplayer_Map_Preview_Icon")) {
                        const auto name = core::trim(tag->value.raw_text, core::xml_whitespace);
                        if (!name.empty()) icon = command_texture(name);
                    }
                }
            }
            if (icon.is_valid() && icon->get_height() > 0)
                icon_w = std::max(icon_w, row_h * icon->get_width() / icon->get_height());
            icons.emplace(row.faction, icon);
        }
        const auto text_style = kit_text_style(*lan_roster.root, "Global_Default");
        const auto font = text_style.font;
        const auto font_size = text_style.size;
        const auto width = [&](const std::string& value) {
            return font.is_valid() ? std::ceil(font->get_string_size(String::utf8(value.c_str()), godot::HORIZONTAL_ALIGNMENT_LEFT, -1, font_size).x)
                                   : px(static_cast<float>(value.size()) * 8.0F);
        };
        std::vector<presentation::ui::CompactPlayerRow> compact;
        compact.reserve(lines.size());
        for (const auto& line : lines) {
            const auto& row = rows[line.row];
            using Kind = presentation::ui::RosterLineKind;
            presentation::ui::CompactPlayerRow entry;
            entry.faction_icon = row.faction;
            entry.colour = line.kind == Kind::header ? row.faction_colour : row.colour;
            entry.dimmed = row.state == galactic_view::LanRosterState::left || row.state == galactic_view::LanRosterState::left_quit
                || row.state == galactic_view::LanRosterState::left_lost;
            if (line.kind != Kind::header) {
                const float shift = line.kind == Kind::member ? indent : 0.0F;
                entry.columns[0] = row.name;
                entry.columns[3] = galactic_view::lan_roster_status_text(row, lan_roster.words);
                name_w = std::max(name_w, shift + width(entry.columns[0]));
            }
            if (line.kind != Kind::member) entry.columns[1] = row.faction;
            compact.push_back(std::move(entry));
        }
        const auto widths = presentation::ui::compact_player_widths(std::span<const presentation::ui::CompactPlayerRow>(compact), width);
        faction_w = widths[1]; state_w = widths[3];
        // Fit narrow windows too; labels already clip text within their columns.
        const float icon_gap = icon_w > 0 ? gap : 0;
        const float available = std::max(0.0F, size.x - 2 * margin - 2 * pad - swatch - 3 * gap - icon_w - icon_gap);
        const float columns = name_w + faction_w + state_w;
        if (columns > available && columns > 0) {
            const float factor = available / columns;
            name_w *= factor; faction_w *= factor; state_w *= factor;
        }
        const float panel_w = pad * 2 + swatch + gap + icon_w + icon_gap + name_w + gap + faction_w + gap + state_w;
        const float panel_h = pad * 2 + row_h * static_cast<float>(lines.size());
        auto* panel = memnew(EawrUiFrame);
        panel->set_name("GalacticLanRosterPanel");
        panel->set_small(true);
        panel->set_position({size.x - margin - panel_w, top + px(32)});
        panel->set_size({panel_w, panel_h});
        panel->set_mouse_filter(godot::Control::MOUSE_FILTER_STOP);
        float y = pad;
        const auto is_gone = [](const galactic_view::LanRosterRow& row) {
            return row.state == galactic_view::LanRosterState::left || row.state == galactic_view::LanRosterState::left_quit
                || row.state == galactic_view::LanRosterState::left_lost;
        };
        for (std::size_t at = 0; at < lines.size(); ++at) {
            const auto& line = lines[at];
            const auto& row = rows[line.row];
            using Kind = presentation::ui::RosterLineKind;
            // A faction line is dimmed once every one of its players is gone.
            bool gone = is_gone(row);
            if (line.kind == Kind::header) {
                gone = true;
                for (std::size_t member = 1; member <= line.count; ++member) gone = gone && is_gone(rows[lines[at + member].row]);
            }
            const float alpha = gone ? 0.55F : 1.0F;
            const float shift = line.kind == Kind::member ? indent : 0.0F;
            // The chip: a faction line and a lone row show the faction's colour once; a grouped player shows none, except a player of
            // the viewer's own faction, whose match colour differs from the others' (#9309).
            const bool chip_shown = line.kind != Kind::member || row.match_colour;
            if (chip_shown) {
                const auto& colour = *compact[at].colour;
                auto* chip = memnew(godot::ColorRect);
                chip->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
                chip->set_color(godot::Color(colour[0] / 255.0F, colour[1] / 255.0F, colour[2] / 255.0F, alpha));
                chip->set_position({pad + shift, y + (row_h - swatch) / 2});
                chip->set_size({swatch, swatch});
                panel->add_child(chip);
            }
            const auto text = [&](const std::string& value, const float x, const float width, const bool dim) {
                auto* label = memnew(EawrUiLabel);
                label->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
                label->set_role("Global_Default");
                label->set_wrap(false);
                label->set_centre_vertically(true);
                label->set_clip_contents(true);
                label->set_text(String::utf8(value.c_str()));
                label->set_position({x, y});
                label->set_size({width, row_h});
                if (dim) label->set_ink(godot::Color(0.7F, 0.7F, 0.7F, 1.0F));
                panel->add_child(label);
            };
            const auto icon = icons.find(compact[at].faction_icon);
            if (line.kind != Kind::member && icon != icons.end() && icon->second.is_valid()) {
                auto* picture = memnew(godot::TextureRect);
                picture->set_name("GalacticLanRosterFactionIcon");
                picture->set_texture(icon->second);
                picture->set_expand_mode(godot::TextureRect::EXPAND_IGNORE_SIZE);
                picture->set_stretch_mode(godot::TextureRect::STRETCH_KEEP_ASPECT_CENTERED);
                picture->set_mouse_filter(godot::Control::MOUSE_FILTER_IGNORE);
                picture->set_position({pad + swatch + gap, y});
                picture->set_size({icon_w, row_h});
                picture->set_modulate(godot::Color(1, 1, 1, alpha));
                panel->add_child(picture);
            }
            float x = pad + swatch + gap + icon_w + icon_gap;
            if (line.kind == Kind::header) {
                text(compact[at].columns[1], x, name_w + gap + faction_w, gone);
            } else {
                text(compact[at].columns[0], x + shift, name_w - shift, gone);
                if (line.kind == Kind::single) text(compact[at].columns[1], x + name_w + gap, faction_w, gone);
                text(compact[at].columns[3],
                    x + name_w + gap + faction_w + gap, state_w, gone);
            }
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
