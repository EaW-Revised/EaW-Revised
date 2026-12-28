#include "pause_banner_widget.hpp"
#include "galactic_mode_internal.hpp"
#include "ui/battle_overlay.hpp"
#include "ui/font_provider.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/presentation/ui/battle_messages.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/presentation/ui/layout.hpp"

#include <algorithm>
#include <cctype>

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

namespace eawr::presentation::godot_backend {
namespace model = presentation::ui;

namespace {
godot::Color colour_of(const data::ui::Rgba8 value) {
    return godot::Color(static_cast<float>(value.r) / 255.0F, static_cast<float>(value.g) / 255.0F,
        static_cast<float>(value.b) / 255.0F, static_cast<float>(value.a) / 255.0F);
}
} // namespace

// The pause part of the tactical HUD's battle overlay, built from the galactic HUD's own catalog, fonts and textures:
// TM-09 (the pause shell, its text and button anchors, the component fonts, Battle_Pending_Message_Color, the texts
// from the text database, the Resume button's rollover art).
void PauseBannerWidget::build(GalacticMode::State& state) {
    tried_ = true;
    auto database = data::ui::load_language_text_database(*state.filesystem, "english");
    std::shared_ptr<data::ui::TextDatabase> text;
    if (database) text = std::make_shared<data::ui::TextDatabase>(std::move(database).value());
    text_ = text;
    const auto game_text = [&](const std::string_view key) {
        const auto* entry = text ? text->find(key) : nullptr;
        if (!entry) godot::UtilityFunctions::push_warning(godot::String("[eawr-pause] ") + godot::String::utf8(std::string(key).c_str()) + " is not in the text DB; the key is shown");
        return godot::String::utf8((entry ? data::ui::to_utf8(entry->value) : std::string(key)).c_str());
    };
    const auto& catalog = state.command_catalog;
    const auto looks = model::battle_message_looks(*state.filesystem);
    looks_ = looks;
    // #9082 HCB-78: faceless text buttons take the text-button default font.
    const auto component_font = [&](const std::string_view name) -> std::pair<std::string, std::int32_t> {
        auto font = model::command_component_font(catalog.find(name), looks);
        return {std::move(font.face), font.point_size};
    };
    const auto font_of = [&](const std::string& face, const std::int32_t points) {
        const auto resolved = state.hud_fonts->resolve({face, points}, "english");
        return EawrBattleOverlay::Font{state.hud_fonts->font(resolved), resolved.point_size};
    };
    // TM-09, GHUD-S66: the pause text and Resume Game are text buttons, which the original draws with a bold request.
    const auto bold_font_of = [&](const std::string& face, const std::int32_t points) {
        const auto resolved = state.hud_fonts->resolve({face, points}, "english");
        const auto retail = state.hud_fonts->retail_text(resolved, 1);
        return EawrBattleOverlay::Font{retail.font, resolved.point_size, retail.smear};
    };
    const auto* resume_component = catalog.find("attack_button");
    const data::ui::Rgba8 resume_colour = resume_component
        ? resume_component->color(data::ui::Field::text_color).value_or(data::ui::Rgba8{255, 64, 64, 255})
        : data::ui::Rgba8{255, 64, 64, 255};
    EawrBattleOverlay::Style style;
    const auto [banner_face, banner_points] = component_font("text_attack");
    style.banner = bold_font_of(banner_face, banner_points);
    const auto countdown = model::countdown_font(looks, {banner_face, banner_points});
    style.countdown = bold_font_of(countdown.face, countdown.point_size);
    style.paused = colour_of(looks.pending);
    const auto [button_face, button_points] = component_font("attack_button");
    style.button = font_of(button_face, 12);
    style.button_colour = colour_of(resume_colour);
    style.native_button = bold_font_of(button_face, button_points);
    style.button_emboss = resume_component && resume_component->flag(data::ui::Field::text_emboss);
    style.button_outline = resume_component && resume_component->flag(data::ui::Field::text_outline);
    auto pause = model::pause_shell(*state.filesystem, catalog);
    if (!pause) {
        godot::UtilityFunctions::push_warning(godot::String("[eawr-pause] the pause shell was not built: ")
            + godot::String::utf8(core::format_diagnostic(pause.error()).c_str()));
        return;
    }
    for (const auto& anchor : pause.value().anchors.anchors()) {
        if (anchor.name == "attack_button" || anchor.bone == "attack_button") style.pause_button = anchor.rect;
        if (anchor.name == "text_attack" || anchor.bone == "text_attack") style.pause_text = anchor.rect;
        if (anchor.name == "attack_frame" && pause.value().text_origin) {
            const auto origin = *pause.value().text_origin;
            style.pause_text = data::ui::ReferenceRect{origin.x - anchor.rect.width / 2.0F, origin.y, anchor.rect.width, 0.0F};
        }
    }
    for (const auto& mesh : pause.value().meshes)
        style.pause_meshes.push_back({mesh.blend, state.command_texture(mesh.texture), mesh.triangles, mesh.uv_scroll_rate});
    if (resume_component) {
        const auto rollover = resume_component->list(data::ui::Field::mouse_over_texture_name);
        if (!rollover.empty() && !rollover.front().empty()) style.pause_rollover = state.command_texture(rollover.front());
        style.pause_rollover_swap = resume_component->flag(data::ui::Field::swap_texture);
    }
    style.paused_text = game_text(model::pause_text_key);
    style.resume_text = game_text(model::pause_resume_key);
    style.space = [&state] {
        return model::reference_space({state.camera.width, state.camera.height});
    };
    // #10375: "Watch battle" and "Galactic map" read like the join prompt's buttons: the same component's face, size, colour,
    // emboss and outline, drawn the way the prompt's captions are (EawrHudText).
    if (const auto join = model::hud_readout_style(catalog, "choice_button_left", {})) {
        style.project_button = [&state, look = join->text](const float height, const double scale) {
            const auto face = state.hud_fonts->resolve({look.face, look.point_size}, "english");
            KitTextStyle result;
            result.size = std::max(1, model::font_pixel_height(face.point_size, static_cast<std::uint32_t>(height)));
            result.font = state.hud_fonts->command_font(face, result.size);
            result.top = result.bottom = colour_of(look.colour);
            result.outline = look.outline;
            result.outline_pixels = scale > 0.0 ? static_cast<float>(1.0 / scale) : 1.0F;
            result.emboss = look.emboss;
            const auto cell = model::gdi_text_cell(state.hud_fonts->cache(), face, result.size);
            result.cell_ascent = cell.ascent;
            result.cell_descent = cell.descent;
            return result;
        };
    }
    style_ = std::move(style);
    built_ = true;
}

EawrBattleOverlay* PauseBannerWidget::make_overlay(godot::Node& parent, const char* name, std::function<void()> press) {
    auto* overlay = memnew(EawrBattleOverlay);
    overlay->set_name(name);
    overlay->set_z_index(19);
    overlay->set_visible(false);
    parent.add_child(overlay);
    auto style = style_;
    // A watched battle's bar follows the window itself: the galaxy camera is not updated while the battle view is up.
    style.space = [overlay] {
        const auto size = overlay->get_size();
        return model::reference_space({static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)});
    };
    overlay->setup(std::move(style), std::move(press), [] {});
    return overlay;
}

// #10375: the bar of a watched battle, over the battle view: "Spectating", and "Galactic map" as its button.
void PauseBannerWidget::service_watching(GalacticMode::State& state, const bool shown) {
    if (!shown) {
        if (watching_) watching_->set_visible(false);
        return;
    }
    if (!state.watch_layer || !state.hud_fonts || !state.filesystem) return;
    if (!built_ && !tried_) build(state);
    if (!built_) return;
    if (!watching_) watching_ = make_overlay(*state.watch_layer, "SpectatorNavigation", [&state] { state.leave_watched_battle(); });
    const auto caption = [&](const std::string_view key) {
        return godot::String::utf8((state.battle_text ? state.battle_text(key) : std::string(key)).c_str());
    };
    watching_->set_project_ink(true);
    watching_->show_paused(true);
    watching_->set_pause_notice(caption("TEXT_EAWR_SPECTATING"));
    watching_->set_resume_caption(caption("TEXT_EAWR_GALACTIC_MAP"), godot::String());
    watching_->set_resume_enabled(true);
    watching_->set_visible(true);
}

namespace {
[[nodiscard]] std::string trimmed(std::string text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}
} // namespace

// WGEP-173: what a type authors for its build countdown: the enabling flag, the text id (looked up in the text database)
// and the colour. Read from the type's effective fields once per type.
const PauseBannerWidget::CountdownType& PauseBannerWidget::countdown_type(GalacticMode::State& state, const std::string& type) {
    const auto found = countdown_types_.find(type);
    if (found != countdown_types_.end()) return found->second;
    CountdownType result;
    if (state.audio_catalog) {
        const auto object = state.audio_catalog->resolve(type, data::Category::game_object);
        if (object) {
            const auto field = [&](const std::string_view tag) {
                const auto* entry = object.value().value(tag);
                if (!entry) return std::string{};
                data::tag_trace::used(entry->value);
                return trimmed(entry->value.raw_text);
            };
            auto flag = field("Build_Countdown_Timer");
            for (auto& c : flag) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            result.enabled = flag == "YES" || flag == "TRUE" || flag == "1";
            const auto key = field("Build_Countdown_Text_ID");
            if (const auto* entry = text_ && !key.empty() ? text_->find(key) : nullptr)
                result.label = godot::String::utf8(data::ui::to_utf8(entry->value).c_str());
            else if (!key.empty())
                result.label = godot::String::utf8(key.c_str());
            if (const auto parsed = model::parse_countdown_colour(field("Build_Countdown_Text_RGBA"))) {
                result.colour = colour_of(*parsed);
                result.coloured = true;
            }
        }
    }
    return countdown_types_.emplace(type, std::move(result)).first->second;
}

// WGEP-173: every production queue front whose type enables the countdown timer shows "<label> MM:SS" in the stacked
// strategic countdown list: all producers in planet order, both queues of each, whoever owns them and whether or not the
// local player can see them (the original's lookup passes no owner or visibility filter).
std::vector<EawrBattleOverlay::CountdownLine> PauseBannerWidget::countdown_lines(GalacticMode::State& state) {
    std::vector<EawrBattleOverlay::CountdownLine> lines;
    if (!state.game || state.tactical || state.loading) return lines;
    const auto snapshot = state.game->frame(sim::SeatId{state.galaxy->local.seat}).latest;
    if (!snapshot || !snapshot->production()) return lines;
    for (const auto& planet : snapshot->production()->planets)
        for (const auto& queue : planet.queues) {
            if (queue.empty()) continue;
            const auto& front = queue.front();
            const auto name = state.production_names.find(front.type);
            if (name == state.production_names.end()) continue;
            const auto& type = countdown_type(state, name->second);
            if (!type.enabled || !type.coloured || type.label.is_empty()) continue;
            const float remaining = static_cast<float>(static_cast<double>(front.last_remaining.raw())
                / static_cast<double>(sim::math::Fixed::scale));
            lines.push_back({godot::String::utf8(model::production_countdown_line(type.label.utf8().get_data(), remaining).c_str()),
                type.colour});
        }
    return lines;
}

void PauseBannerWidget::service(GalacticMode::State& state) {
    if (!state.hud || !state.filesystem || !state.hud_fonts || !state.galaxy) return;
    if (!built_ && !tried_) build(state);
    if (!built_) return;
    // Resume Game is admitted exactly as the clock panel's pause button is (HCB-73): a closed clock (tutorial lock, a
    // multiplayer role without the clock) refuses it.
    if (!overlay_) overlay_ = make_overlay(*state.hud, "galactic_pause_banner", [&state] {
        if (state.watch_offered && state.stayout_orders_open) state.watch_running_battle();
        else if (state.clock_controls_enabled) state.request_pause(false);
    });
    const auto depth = state.displayed_snapshot ? state.displayed_snapshot->clock().pause_depth : 0U;
    // HCB-73: the hold of an open mission log or Escape menu is not the player's pause.
    const bool player_paused = depth > (state.published_system_hold ? 1U : 0U) && state.player_pause.shown();
    // #10375: a seat that stays out of a running battle sees its held galaxy as a paused game (the clock belongs to the battle, the
    // seat's own paused-galaxy orders work); the banner's Resume stays dead, only the battle's end releases the hold.
    const bool held_for_battle = state.stayout_orders_open;
    // #10797: no banner behind any battle prompt (side choice, fight choice, waiting, auto-resolve, summary), whoever paused
    // or holds the clock; it returns when the prompt closes and the galaxy is still paused.
    const bool prompted = state.battle_dialog && state.battle_dialog->visible();
    const bool shown = (player_paused || held_for_battle) && !prompted && !state.tactical && !state.loading;
    overlay_->show_paused(shown);
    // #10375: while that battle runs and the join prompt is gone, the banner reads "Battle in progress: <planet>" and its
    // button is "Watch battle".
    const bool spectating = held_for_battle && state.watch_offered;
    // These are project captions: the game's text database, which build() reads, does not hold them.
    const auto caption = [&](const std::string_view key) {
        if (!spectating) return godot::String();
        return godot::String::utf8((state.battle_text ? state.battle_text(key) : std::string(key)).c_str());
    };
    auto notice = caption("TEXT_EAWR_BATTLE_IN_PROGRESS");
    if (spectating) {
        const auto planet = godot::String::utf8(state.watched_planet_name().c_str());
        notice = notice.contains("%s") ? notice.replace("%s", planet) : notice + godot::String(" ") + planet;
    }
    overlay_->set_project_ink(spectating);
    overlay_->set_pause_notice(notice);
    overlay_->set_resume_caption(caption("TEXT_EAWR_WATCH_BATTLE"), caption("TEXT_EAWR_WATCH_BATTLE_TIP"));
    overlay_->set_resume_enabled(spectating || (state.clock_controls_enabled && !held_for_battle));
    auto lines = countdown_lines(state);
    const bool counting = !lines.empty();
    overlay_->show_countdown_lines(std::move(lines), looks_.strategic_countdown_x, looks_.strategic_countdown_y,
        looks_.strategic_countdown_spacing);
    overlay_->set_visible(shown || counting);
}

std::string PauseBannerWidget::report_json() const {
    if (!overlay_) return "null";
    return overlay_->report_json();
}

void service_pause_banner(GalacticMode::State& state) {
    if (!state.pause_banner) state.pause_banner = std::make_unique<PauseBannerWidget>();
    state.pause_banner->service(state);
}

void service_watch_banner(GalacticMode::State& state, const bool shown) {
    if (!state.pause_banner) state.pause_banner = std::make_unique<PauseBannerWidget>();
    state.pause_banner->service_watching(state, shown);
}
} // namespace eawr::presentation::godot_backend
