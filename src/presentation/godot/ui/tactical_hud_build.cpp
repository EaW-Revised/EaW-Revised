#include "eawr/assets/asset_name_resolver.hpp"
#include "tactical_hud_internal.hpp"
#include "ui/load_game_view.hpp"
#include "eawr/presentation/ui/objective_panel.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/scene/texture_prefetch.hpp"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <coroutine>
#include <exception>
#include <future>
#include <utility>

namespace eawr::presentation::godot_backend {
using tactical_hud_detail::text;
using tactical_hud_detail::rect2;

using tactical_hud_detail::colour;

namespace {

template <typename HudState, typename ButtonTexture, typename Quad, typename LayeredButton>
void build_command_buttons(HudState& state, const vfs::Vfs& filesystem, EawrTacticalHud::Setup& setup, const ButtonTexture& button_texture, const Quad& quad, const LayeredButton& layered_button) {
    if (state.shell.options) {
        const model::HudShellButton& look = state.shell.options.value();
        state.options_button = memnew(EawrHudButton);
        state.options_button->set_name("b_option_t");
        const auto texture = [&](const std::string& state_name, const std::string& name) -> Ref<Texture2D> {
            if (name.empty()) return {};
            std::string origin;
            Ref<Texture2D> result = button_texture("b_option_t " + state_name, name, origin);
            state.button_textures.push_back(state_name + ": " + name + " (" + origin + ")");
            return result;
        };
        const Ref<Texture2D> normal = texture("normal", look.normal);
        state.options_button->setup_art({.normal = normal, .hover = texture("mouse_over", look.mouse_over),
            .pressed = texture("pressed", look.pressed), .disabled = texture("disabled", look.disabled), .portrait = {}, .overlays = {}});
        state.options_button->set_action([&state] { if (state.options_handler) state.options_handler(); state.clicked("b_option_t"); });
        setup.options_quad = quad(look, normal);
        setup.options_hit = look.rect;
    }
    if (state.shell.beacon) {
        const auto& look = *state.shell.beacon;
        auto* control = memnew(EawrHudButton);
        control->set_name("b_special_weapon2");
        std::string origin;
        const auto icon = button_texture(look.name, look.normal, origin);
        layered_button(control, look, icon);
        control->set_action([&state] { if (state.beacon_handler) state.beacon_handler(); state.clicked("b_special_weapon2"); });
        control->set_special_disabled(true);
        state.beacon_button = control;
        setup.time_buttons.push_back({control, quad(look, icon), look.rect});
    }
    // HCB-11c: the bands belong to the cinematic camera, not to its HUD button. A shell or catalogue
    // without b_camera_t still gets them when the camera is entered by its key.
    {
        auto height = model::movie_letterbox_height(filesystem);
        if (height) state.movie_height = height.value();
        else state.diagnostics.push_back(height.error());
    }
    if (state.shell.movie_camera) {
        const auto& look = *state.shell.movie_camera;
        auto* control = memnew(EawrHudButton);
        control->set_name("b_camera_t");
        std::string origin;
        const auto normal = button_texture(look.name, look.normal, origin);
        control->setup_art({.normal = normal, .hover = button_texture(look.name, look.mouse_over, origin),
            .pressed = button_texture(look.name, look.pressed, origin),
            .disabled = button_texture(look.name, look.disabled, origin), .portrait = {}, .overlays = {}});
        control->set_disabled(!state.movie_height.has_value());
        control->set_action([&state] { if (state.movie_handler) state.movie_handler(); state.clicked("b_camera_t"); });
        state.movie_button = control;
        setup.time_buttons.push_back({control, quad(look, normal), look.rect});
    }
    for (const model::HudShellButton& button : state.shell.panel_buttons) {
        std::string origin = "none";
        Ref<Texture2D> texture;
        if (!button.normal.empty()) texture = button_texture(button.name, button.normal, origin);
        const data::ui::ReferenceRect rect = quad(button, texture);
        state.panel.push_back({button.name, button.normal, origin, rect});
        // #459: pause and fast forward are toggle buttons with their four state textures
        // (TM-05, TM-06); the holocron shows or hides the story's objective list (WGP-212); help stays inert art.
        const bool pause = button.name == "b_play_pause_t";
        if (button.name == "b_story_arc_t") {
            auto* control = memnew(EawrHudButton);
            control->set_name(String(button.name.c_str()));
            const auto art = [&](const std::string& state_name, const std::string& name) -> Ref<Texture2D> {
                if (name.empty()) return {};
                std::string texture_origin;
                return button_texture(button.name + " " + state_name, name, texture_origin);
            };
            control->setup_art({.normal = texture, .hover = art("mouse_over", button.mouse_over), .pressed = art("pressed", button.pressed),
                .disabled = art("disabled", button.disabled), .portrait = {}, .overlays = {}});
            control->set_disabled(true);
            control->set_action([&state] { if (state.story_arc_handler) state.story_arc_handler(); state.clicked("b_story_arc_t"); });
            state.story_arc_button = control;
            setup.time_buttons.push_back({control, rect, button.rect});
            continue;
        }
        if (!pause && button.name != "b_fast_forward_t") {
            setup.panel.push_back({texture, rect});
            continue;
        }
        auto* control = memnew(EawrHudButton);
        control->set_name(String(button.name.c_str()));
        control->set_toggle_mode(true);
        // TM-06: fast forward acts on the press, pause on the release.
        if (!pause) control->set_action_mode(BaseButton::ACTION_MODE_BUTTON_PRESS);
        const auto state_texture = [&](const std::string& state_name, const std::string& name) -> Ref<Texture2D> {
            if (name.empty()) return {};
            std::string texture_origin;
            Ref<Texture2D> result = button_texture(button.name + " " + state_name, name, texture_origin);
            state.time_textures.push_back(button.name + " " + state_name + ": " + name + " (" + texture_origin + ")");
            return result;
        };
        control->setup_art({.normal = texture, .hover = state_texture("mouse_over", button.mouse_over),
            .pressed = state_texture("pressed", button.pressed), .disabled = state_texture("disabled", button.disabled), .portrait = {}, .overlays = {}});
        if (pause) {
            std::string flash_origin;
            control->set_flash_texture(button_texture(button.name + " flash",
                button.flash.empty() ? button.pressed : button.flash, flash_origin));
        }
        control->set_action([&state, pause] {
            const auto& handler = pause ? state.time_handlers.pause : state.time_handlers.fast_forward;
            if (handler) handler();
            state.clicked(pause ? "b_play_pause_t" : "b_fast_forward_t");
        });
        (pause ? state.pause_button : state.fast_forward_button) = control;
        setup.time_buttons.push_back({control, rect, button.rect});
    }

    for (const auto& button : state.shell.order_buttons) {
        const std::string name = button.name == "c_button00" ? "attack"
            : button.name == "c_button01" ? "attack_move" : button.name == "c_button02" ? "move"
            : button.name == "c_button03" ? "waypoint" : button.name == "c_button04" ? "stop" : "guard";
        auto* control = memnew(EawrHudButton);
        control->set_name(String(button.name.c_str()));
        control->set_toggle_mode(name != "stop");
        std::string origin;
        const auto icon = button_texture(button.name, button.normal, origin);
        const auto rect = quad(button, icon);
        layered_button(control, button, icon);
        control->set_action([&state, name, authored = button.name] { if (state.order_handler) state.order_handler(name); state.clicked(authored); });
        state.order_buttons.emplace(name, control);
        setup.time_buttons.push_back({control, rect, button.rect});
    }

    // WSW-28/29: one faction slot; the second authored resource remains separate.
    if (state.shell.special_weapon) {
        const auto& look = *state.shell.special_weapon;
        const auto& button = look.button;
        auto* control = memnew(EawrHudButton);
        control->set_name("b_special_weapon");
        std::string origin;
        // HCB-46a: land uses the fourth alternate irrespective of the local faction.
        if (state.options.land_radar) state.special_icon = button.alternates.size() > 3 ? button.alternates[3] : button.normal;
        else state.special_icon = model::special_weapon_icon(button, state.options.faction);
        const auto icon = button_texture(button.name, state.special_icon, origin);
        // WSW-28: the state art overlays the faction icon, as in the ability bar.
        layered_button(control, button, icon);
        control->set_special_disabled(true);
        control->set_action([&state] { if (state.special_handler) state.special_handler(); state.clicked("b_special_weapon"); });
        state.special_button = control;
        auto* dial = memnew(EawrSpecialWeaponDial);
        dial->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        control->add_child(dial);
        dial->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
        dial->texture = button_texture(button.name, look.build, origin);
        Ref<CanvasItemMaterial> additive;
        additive.instantiate();
        additive->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
        dial->set_material(additive);
        state.special_dial = dial;
        setup.time_buttons.push_back({control, quad(button, icon), button.rect});
    }
    // HCB-15: the retreat slot draws disabled until a caller enables it (HCB-15a/b). The lockout
    // dial reuses the special weapon's fan; a local countdown flashes the selected art.
    if (state.shell.retreat) {
        const auto& look = *state.shell.retreat;
        const auto& button = look.button;
        auto* control = memnew(EawrHudButton);
        control->set_name("b_retreat");
        std::string origin;
        const auto icon = button_texture(button.name, button.normal, origin);
        layered_button(control, button, icon);
        control->set_flash_texture(button_texture(button.name + " flash",
            button.flash.empty() ? button.pressed : button.flash, origin));
        control->set_special_disabled(true);
        control->set_action([&state] { if (state.retreat_handler) state.retreat_handler(); });
        state.retreat_button = control;
        auto* dial = memnew(EawrSpecialWeaponDial);
        dial->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        control->add_child(dial);
        dial->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
        dial->texture = button_texture(button.name, look.build, origin);
        Ref<CanvasItemMaterial> additive;
        additive.instantiate();
        additive->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
        dial->set_material(additive);
        state.retreat_dial = dial;
        setup.time_buttons.push_back({control, quad(button, icon), button.rect});
    }
    // HCB-46/63: the ordinary switch panel, with an independent card-slot version
    // when the planet-destruction lever is present. Neither depends on selection.
    // HCB-46a: only a valid local orbital source occupies the first column.
    if (state.options.bombardment && state.shell.bombardment_switch) {
        // HCB-46a: the orbital panel moves in depth. Its art, hit box and
        // meter keep the authored shell coordinates in the 2D overlay.
        const auto& look = *state.shell.bombardment_switch;
        std::string origin;
        const auto icon = button_texture(look.name, look.normal, origin);
        state.pb_base = icon;
        state.pb_ready = look.alternates.empty() ? icon : button_texture(look.name, look.alternates.front(), origin);
        auto* control = memnew(EawrHudButton);
        control->set_name("pb_switch");
        layered_button(control, look, icon);
        control->set_special_disabled(true);
        control->set_action([&state] { if (state.pb_handler) state.pb_handler(); state.clicked("pb_switch"); });
        state.pb_button = control;
        const auto panel = quad(look, icon);
        setup.time_buttons.push_back({control, panel, look.rect});
        // The land panel occupies the first two-card column on the stock shell.
        // Keep logical slot zero, its border and ability controls aligned for
        // both selection and production. Leave a separate mod panel alone.
        auto& slots = state.shell.card_slots;
        if (icon.is_valid() && slots.size() >= 2) {
            const auto centre = slots.front().card.origin;
            if (centre.x >= panel.x && centre.x < panel.right() && centre.y >= panel.y && centre.y < panel.top()) {
                slots.erase(slots.begin(), slots.begin() + 2);
                auto& borders = state.shell.card_borders;
                if (!borders.empty()) borders.erase(borders.begin());
                auto& buttons = state.shell.ability_buttons;
                if (buttons.size() >= 2) buttons.erase(buttons.begin(), buttons.begin() + 2);
            }
        }
    }
    if (state.shell.superlaser_switch) {
        auto look = state.shell.superlaser_switch->button;
        look.rect.y += 8.0F; // HCB-63: ordinary panel translation in shell units
        look.origin.y += 8.0F;
        std::string origin;
        state.sl_base = button_texture(look.name, look.normal, origin);
        state.sl_ready = look.alternates.empty() ? state.sl_base : button_texture(look.name, look.alternates.front(), origin);
        auto* control = memnew(EawrHudButton);
        control->set_name("sl_switch");
        layered_button(control, look, state.sl_base);
        control->set_visible(false);
        control->set_action([&state] { if (state.sl_handler) state.sl_handler(); });
        state.sl_button = control;
        setup.time_buttons.push_back({control, quad(look, state.sl_base), look.rect});
        if (!state.shell.card_slots.empty()) {
            auto card = state.shell.card_slots.front().card;
            card.rect.x -= 5.0F; // HCB-63: alternate panel translation
            card.origin.x -= 5.0F;
            auto* alternate = memnew(EawrHudButton);
            alternate->set_name("sl_switch_card");
            const auto icon = button_texture("SUPER_LASER", std::string(model::ability_icon(model::ability_index("SUPER_LASER"))), origin);
            layered_button(alternate, card, icon);
            alternate->set_visible(false);
            alternate->set_z_index(1);
            alternate->set_action([&state] { if (state.sl_handler) state.sl_handler(); });
            state.sl_card = alternate;
            setup.time_buttons.push_back({alternate, quad(card, icon), card.rect});
            auto* dial = memnew(EawrSpecialWeaponDial);
            dial->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            alternate->add_child(dial);
            dial->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
            dial->texture = button_texture(card.name, state.shell.card_slots.front().marks.build, origin);
            state.sl_dial = dial;
        }
    }
    const auto make_recharge = [&](const model::HudBar& look, const char* name, bool visible, float offset_y) {
        std::string origin;
        auto* bar = memnew(EawrSuperlaserBar);
        bar->set_name(name);
        bar->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        bar->set_visible(visible);
        for (const auto& texture : look.back) bar->backs.push_back(button_texture(look.name, texture, origin));
        for (const auto& texture : look.overlay) bar->overlays.push_back(button_texture(look.name, texture, origin));
        bar->max_level = look.max_level;
        bar->smooth = look.smooth;
        const auto texture = !bar->backs.empty() ? bar->backs.back()
            : !bar->overlays.empty() ? bar->overlays.back() : Ref<Texture2D>();
        bar->reference_size = texture.is_valid() ? texture->get_size() : Vector2();
        const Vector2 size = bar->reference_size * look.scale;
        const data::ui::ReferenceRect rect{look.origin.x + look.offset.x - size.x / 2.0F,
            look.origin.y + look.offset.y + offset_y - size.y / 2.0F, size.x, size.y};
        setup.time_buttons.push_back({bar, rect, {}});
        return bar;
    };
    if (state.shell.superlaser_recharge)
        state.sl_bar = make_recharge(*state.shell.superlaser_recharge, "sl_switch_recharge", false, 8.0F);
    if (state.pb_button && state.shell.bombardment_recharge)
        state.pb_bar = make_recharge(*state.shell.bombardment_recharge, "pb_switch_recharge", true, 0.0F);
    // HCB-47: the Death Star switch. Hidden until a super weapon object exists; its icons are the base art and the five
    // click-animation alternates, swapped by the presenter's view; the tooltip keys follow the view's state.
    if (state.shell.deathstar_switch) {
        const auto& look = *state.shell.deathstar_switch;
        const auto& button = look.button;
        auto* control = memnew(EawrHudButton);
        control->set_name("deathstar_switch");
        std::string origin;
        state.ds_icons.clear();
        state.ds_icons.push_back(button_texture(button.name, button.normal, origin));
        for (const auto& alternate : button.alternates) state.ds_icons.push_back(button_texture(button.name, alternate, origin));
        layered_button(control, button, state.ds_icons.front());
        control->set_special_disabled(true);
        control->set_visible(false);
        control->set_action([&state] { if (state.ds_handler) state.ds_handler(); });
        for (std::size_t index = 0; index < state.ds_tooltips.size() && index < state.shell.deathstar_tooltips.size(); ++index)
            state.ds_tooltips[index] = state.shell.deathstar_tooltips[index];
        state.ds_button = control;
        const auto art = quad(button, state.ds_icons.front());
        // The whole lever panel takes the pointer: the mesh slot and the art together, plus the rim (HCB-47).
        setup.time_buttons.push_back({control, art, model::superweapon_switch_hit(button.rect, art)});
    }

}

template <typename HudState>
void build_planet_label(HudState& state, const vfs::Vfs& filesystem, const data::Catalog* objects, const std::optional<std::string>& context_name, EawrTacticalHud::Setup& setup, std::optional<data::ui::TextDatabase>& text_database) {
    if (auto loaded_text = data::ui::load_language_text_database(filesystem, state.options.language)) {
        text_database.emplace(std::move(loaded_text.value()));
    } else {
        state.warn("EAWR-UI-0321", core::format_diagnostic(loaded_text.error()));
    }
    state.objects = objects;
    state.planet = model::planet_name(context_name, objects, text_database ? &*text_database : nullptr);
    for (const auto& diagnostic : state.planet.diagnostics) state.diagnostics.push_back(diagnostic);
    if (state.shell.planet_name) {
        state.fonts = std::make_shared<FontProvider>(std::move(state.options.font_cache));
        state.planet_face = state.fonts->resolve(
            {state.shell.planet_name->face, state.shell.planet_name->point_size}, state.options.language);
        if (state.planet_face.substituted || state.planet_face.source == model::FaceSource::engine_default) {
            state.warn("EAWR-UI-0321", state.shell.planet_name->face + " is unavailable (font cache "
                           + state.fonts->cache().directory + "); the planet name uses "
                           + (state.planet_face.face.empty() ? std::string("the engine font") : state.planet_face.face));
        }
        setup.planet = state.shell.planet_name;
        setup.planet->point_size = state.planet_face.point_size;
        setup.planet_font = state.fonts->font(state.planet_face);
        setup.planet_cell = [fonts = state.fonts, face = state.planet_face](const std::int32_t height) {
            return model::gdi_text_cell(fonts->cache(), face, height);
        };
        setup.planet_text = text(state.planet.text);
    }

}

template <typename HudState>
void build_unit_cards(HudState& state, const vfs::Vfs& filesystem, const data::ui::CommandBarCatalog& catalog, EawrTacticalHud* hud) {
    // #425: the unit cards over the shell, in the slots' own face.
    if (!state.shell.card_slots.empty()) {
        if (!state.fonts) state.fonts = std::make_shared<FontProvider>(std::move(state.options.font_cache));
        const model::HudCardSlot& first = state.shell.card_slots.front();
        state.card_face = state.fonts->resolve({first.face, first.point_size}, state.options.language);
        if (state.card_face.substituted || state.card_face.source == model::FaceSource::engine_default) {
            state.warn("EAWR-UI-0321", first.face + " is unavailable (font cache " + state.fonts->cache().directory
                           + "); the unit card counts use "
                           + (state.card_face.face.empty() ? std::string("the engine font") : state.card_face.face));
        }
        EawrUnitCards::Setup cards;
        // UI-12: every tactical hover source draws above the HUD's panel plane.
        cards.tooltip_z_index = 2;
        cards.slots = state.shell.card_slots;
        cards.borders = state.shell.card_borders;
        cards.texture = [&state](const std::string& name) { return state.command_texture(name, "unit card"); };
        cards.icon = [&state](const std::string& type) { return state.card_type(type).first; };
        cards.name = [&state](const std::string& type) { return state.card_type(type).second; };
        cards.description = [&state](const std::string& type) {
            return text(state.encyclopedia_type(type).description);
        };
        cards.encyclopedia = [&state](const std::string& type) {
            return state.encyclopedia_type(type);
        };
        fill_encyclopedia_popup(cards, catalog, filesystem, *state.fonts, state.options.language,
            state.text_database ? &*state.text_database : nullptr, state.diagnostics);
        cards.font = state.fonts->font(state.card_face);
        cards.cell = [fonts = state.fonts, face = state.card_face](const std::int32_t height) {
            return model::gdi_text_cell(fonts->cache(), face, height);
        };
        cards.point_size = state.card_face.point_size;
        if (!cards.timing) state.warn("EAWR-UI-0321", "encyclopedia timing is unavailable; hover encyclopedia is disabled");
        cards.placement = [hud] { return hud->placement(); };
        cards.space = [hud] { return hud->space(); };
        state.cards = memnew(EawrUnitCards);
        state.cards->set_name("EawrUnitCards");
        state.hud->add_child(state.cards);
        state.cards->setup(std::move(cards));
    }
}

template <typename HudState>
void build_hero_tray(HudState& state, const vfs::Vfs& filesystem, const data::ui::CommandBarCatalog& catalog, EawrTacticalHud* hud) {
    // #944 (WHE-44, HCB-44): the hero tray over the world, in the two hero frame shells. A shell data set
    // without the frames or their slots draws no tray.
    EawrHeroTray::Setup tray;
    bool any = false;
    for (const model::HeroSide side : {model::HeroSide::good, model::HeroSide::evil}) {
        auto anchors = data::ui::load_shell_anchors(filesystem, model::hero_frame_model(catalog, side));
        if (!anchors) {
            state.diagnostics.push_back(anchors.error());
            continue;
        }
        for (const auto& diagnostic : anchors.value().diagnostics) state.diagnostics.push_back(diagnostic);
        model::HudHeroFrame frame = model::hero_frame(anchors.value().shell, catalog, side);
        for (const auto& diagnostic : frame.diagnostics) state.diagnostics.push_back(diagnostic);
        any = any || !frame.slots.empty();
        tray.frames[side == model::HeroSide::good ? 0 : 1] = std::move(frame);
    }
    if (!any) return;
    // GC capture 10-20 (skirmish space, as Rebel and as Empire): the tray's side follows friendliness, not
    // faction: the local team's is the good (green) frame, the opposing team's the evil (red) one.
    tray.friendly_side = model::HeroSide::good;
    tray.texture = [&state](const std::string& name) { return state.command_texture(name, "hero tray"); };
    tray.icon = [&state](const std::string& type) { return state.card_type(type).first; };
    tray.space = [hud] { return hud->space(); };
    // WHE-46/74: the highlight's particle model. The debug build loads this one file for every faction's tray; a
    // data set without it keeps the slots plain.
    if (const std::string path = assets::resolve_model(filesystem, presentation::particles::hero_glow_model_name, "hero tray glow");
        !path.empty()) {
        if (const auto bytes = filesystem.open(path)) {
            if (auto glow = presentation::particles::load_alo(bytes.value(), path); glow && !glow.value().emitters.empty()) {
                tray.glow = std::move(glow.value());
            }
        }
    }
    state.heroes = memnew(EawrHeroTray);
    state.heroes->set_name("EawrHeroTray");
    state.hud->add_child(state.heroes);
    state.heroes->setup(std::move(tray));
}

template <typename HudState>
void build_ability_buttons(HudState& state, EawrTacticalHud* hud) {
    // #454: the ability buttons and the cards' ability marks, over the cards.
    if (!state.shell.ability_buttons.empty()) {
        EawrAbilityButtons::Setup abilities;
        abilities.buttons = state.shell.ability_buttons;
        abilities.slots = state.shell.card_slots;
        abilities.texture = [&state](const std::string& name) { return state.command_texture(name, "ability button"); };
        abilities.placement = [hud] { return hud->placement(); };
        state.abilities = memnew(EawrAbilityButtons);
        state.abilities->set_name("EawrAbilityButtons");
        state.hud->add_child(state.abilities);
        state.abilities->setup(std::move(abilities));
    }
}

template <typename HudState>
void build_production_panel(HudState& state, const vfs::Vfs& filesystem, const data::ui::CommandBarCatalog& catalog, EawrTacticalHud* hud, const std::optional<data::ui::TextDatabase>& text_database) {
    // #530: the build queue, the credits and the reinforcement pane (space-purchasing PU-63 to
    // PU-67), in the card slots' face.
    if (!state.shell.queue_slots.empty() || state.shell.credits || state.shell.reinforcement
        || state.shell.population || state.shell.tactical_tech || state.shell.garrison_respawn_counter
        || state.shell.reinforcement_counter) {
        EawrProductionPanel::Setup production;
        production.land_population_header = state.options.land_radar;
        production.queue_tint = model::production_queue_tint(filesystem);
        if (!production.queue_tint) state.warn("EAWR-UI-0322", "Right_Queue_Tint is missing/invalid; queue icons are untinted");
        production.queue = state.shell.queue_slots;
        model::apply_production_fonts(production.queue, catalog, state.message_looks);
        production.credits = state.shell.credits;
        production.population = state.shell.population;
        production.tactical_tech = state.shell.tactical_tech;
        production.reinforcement_counter = state.shell.reinforcement_counter;
        production.garrison_respawn_counter = state.shell.garrison_respawn_counter;
        production.tech_label = "TEXT_TECH";
        if (text_database) {
            if (const auto* entry = text_database->find("TEXT_TECH")) production.tech_label = data::ui::to_utf8(entry->value);
        }
        production.reinforce = state.shell.reinforcement;
        if (auto pane_anchors = data::ui::load_shell_anchors(filesystem, model::reinforce_pane_model(catalog))) {
            for (const auto& diagnostic : pane_anchors.value().diagnostics) state.diagnostics.push_back(diagnostic);
            auto pane = model::reinforce_pane(pane_anchors.value().shell, catalog, text_database ? &*text_database : nullptr);
            for (const auto& diagnostic : pane.diagnostics) state.diagnostics.push_back(diagnostic);
            model::apply_production_fonts(pane, catalog, state.message_looks);
            production.pane = std::move(pane);
        } else {
            state.diagnostics.push_back(pane_anchors.error());
        }
        production.texture = [&state](const std::string& name) { return state.command_texture(name, "production"); };
        production.optional_texture = [&state](const std::string& name) {
            return state.command_texture(name, "production", true, TacticalAssetRequirement::optional);
        };
        production.icon = [&state](const std::string& type) { return state.card_type(type).first; };
        if (!state.fonts) state.fonts = std::make_shared<FontProvider>(std::move(state.options.font_cache));
        // HCB-65/78: the panel's own texts draw in their components' fonts.
        const auto text_font = [&state](const std::string& face, const std::int32_t points) {
            const model::ResolvedFont resolved = state.fonts->resolve({face, points}, state.options.language);
            return EawrProductionPanel::TextFont{state.fonts->font(resolved), [fonts = state.fonts, resolved](const std::int32_t height) {
                return model::gdi_text_cell(fonts->cache(), resolved, height);
            }};
        };
        for (const model::HudQueueSlot& slot : production.queue)
            production.queue_fonts.push_back(slot.text ? text_font(slot.face, slot.point_size) : text_font({}, 11));
        if (production.credits) {
            const auto& label = production.credits->text;
            const auto credits_face = state.fonts->resolve({label.face, label.point_size}, state.options.language);
            production.credits_font = state.fonts->font(credits_face);
            production.credits_cell = [fonts = state.fonts, credits_face](const std::int32_t height) {
                return model::gdi_text_cell(fonts->cache(), credits_face, height);
            };
        }
        if (production.population) {
            const auto& label = production.population->text;
            const auto population_face = state.fonts->resolve({label.face, label.point_size}, state.options.language);
            production.population_font = state.fonts->font(population_face);
            production.population_cell = [fonts = state.fonts, population_face](const std::int32_t height) {
                return model::gdi_text_cell(fonts->cache(), population_face, height);
            };
        }
        if (production.tactical_tech) {
            const auto& label = production.tactical_tech->text;
            const auto tech_face = state.fonts->resolve({label.face, label.point_size}, state.options.language);
            production.tech_font = state.fonts->font(tech_face);
            production.tech_cell = [fonts = state.fonts, tech_face](const std::int32_t height) {
                return model::gdi_text_cell(fonts->cache(), tech_face, height);
            };
        }
        if (production.pane) {
            const model::HudReinforcePane& pane = *production.pane;
            production.pool_font = text_font(pane.slot_face, pane.slot_point_size);
            if (pane.population) production.pane_population_font = text_font(pane.population->text.face, pane.population->text.point_size);
            if (pane.close_text) production.close_font = text_font(pane.close_text->text.face, pane.close_text->text.point_size);
        }
        production.placement = [hud] { return hud->placement(); };
        production.space = [hud] { return hud->space(); };
        state.production = memnew(EawrProductionPanel);
        state.production->set_name("EawrProductionPanel");
        state.hud->add_child(state.production);
        state.production->setup(std::move(production));
    }
}

template <typename HudState>
void build_objective_panel(HudState& state, const data::ui::CommandBarCatalog& catalog, EawrTacticalHud* hud) {
    // #9404: the campaign battle's Mission Objectives panel from the three authored objective components.
    const auto style = model::objective_style(catalog);
    if (!style) return;
    EawrObjectivePanel::Setup setup;
    setup.style = *style;
    if (!state.fonts) state.fonts = std::make_shared<FontProvider>(std::move(state.options.font_cache));
    const auto header_face = state.fonts->resolve({style->header.face, style->header.point_size}, state.options.language);
    const auto line_face = state.fonts->resolve({style->line.face, style->line.point_size}, state.options.language);
    setup.header_font = state.fonts->font(header_face);
    setup.line_font = state.fonts->font(line_face);
    setup.header_cell = [fonts = state.fonts, header_face](const std::int32_t height) {
        return model::gdi_text_cell(fonts->cache(), header_face, height);
    };
    setup.line_cell = [fonts = state.fonts, line_face](const std::int32_t height) {
        return model::gdi_text_cell(fonts->cache(), line_face, height);
    };
    setup.texture = [&state](const std::string& name) { return state.command_texture(name, "objectives", true, TacticalAssetRequirement::optional); };
    setup.space = [hud] { return hud->space(); };
    state.objectives = memnew(EawrObjectivePanel);
    state.objectives->set_name("EawrObjectivePanel");
    state.hud->add_child(state.objectives);
    state.objectives->setup(std::move(setup));
}

template <typename HudState>
void build_minimap(HudState& state, const vfs::Vfs& filesystem, const data::ui::CommandBarCatalog& catalog, EawrTacticalHud* hud) {
    // #455: the minimap inside the radar mesh; its icons are command bar textures (MM-06).
    if (state.shell.minimap) {
        state.minimap_settings = model::minimap_settings(filesystem, state.options.land_radar);
        for (const auto& diagnostic : state.minimap_settings.diagnostics) state.diagnostics.push_back(diagnostic);
        EawrMinimap::Setup minimap;
        minimap.rect = *state.shell.minimap;
        minimap.backdrop = state.minimap_settings.backdrop;
        minimap.background = state.minimap_settings.background;
        // SND-40: clone the authored radar marker's art and scale, without owner tint.
        if (const auto* warning = catalog.find("radar_blip")) {
            const auto icons = warning->list(data::ui::Field::icon_texture_name);
            if (!icons.empty()) minimap.warning_icon = icons.front();
            minimap.warning_scale = warning->number(data::ui::Field::scale).value_or(1.0F);
        }
        minimap.texture = [&state](const std::string& name) { return state.command_texture(name, "minimap"); };
        minimap.placement = [hud] { return hud->placement(); };
        state.minimap = memnew(EawrMinimap);
        state.minimap->set_name("EawrMinimap");
        state.hud->add_child(state.minimap);
        state.minimap->setup(std::move(minimap));
        state.minimap->prepare_orders(filesystem);
        state.minimap->set_look([&state](const model::MinimapPoint point, const bool double_click) {
            const auto world = model::minimap_world(state.minimap_extents, point);
            if (state.minimap_look) state.minimap_look(world[0], world[1], double_click);
        });
        state.minimap->set_move([&state](const model::MinimapPoint point, const bool double_click) {
            const auto world = model::minimap_world(state.minimap_extents, point);
            if (state.minimap_move) state.minimap_move(world[0], world[1], double_click);
        });
    }
}

// WGP-207: the story screen text rows draw in the tutorial text component's font over the backing component's texture.
template <typename HudState>
void build_story_text_look(HudState& state, const data::ui::CommandBarCatalog& catalog) {
    const auto* text = catalog.find("tutorial_text");
    const auto* backing = catalog.find("tutorial_text_back");
    const auto line = text ? text->vec2(data::ui::Field::size) : std::nullopt;
    const auto panel = backing ? backing->vec2(data::ui::Field::size) : std::nullopt;
    if (!line || !panel || !state.fonts) return;
    TacticalHud::StoryTextLook look;
    look.face = state.fonts->resolve({std::string(text->text(data::ui::Field::font_name)),
        text->integer(data::ui::Field::font_point_size).value_or(0)}, state.options.language);
    look.font = state.fonts->font(look.face);
    look.outline = text->flag(data::ui::Field::text_outline);
    look.line_height = line->y;
    look.back_width = panel->x;
    const auto offset = text->vec2(data::ui::Field::text_offset).value_or(data::ui::Vec2{});
    look.text_offset_x = offset.x;
    look.text_offset_y = offset.y;
    if (const auto name = backing->text(data::ui::Field::blank_texture_name); !name.empty())
        look.back = state.command_texture(std::string(name), "story text backing", true);
    const auto tint = backing->color(data::ui::Field::color).value_or(data::ui::Rgba8{255, 255, 255, 255});
    look.back_colour = Color(tint.r / 255.0F, tint.g / 255.0F, tint.b / 255.0F, tint.a / 255.0F);
    state.story_text_look = std::move(look);
}

} // namespace

// WGP-209..212: the objective list draws from the objective back, header text, text and icon components. The divider is
// the encyclopedia border texture (its own size); the backing's colour carries its alpha.
std::optional<TacticalHud::ObjectivePanelLook> objective_panel_look(const data::ui::CommandBarCatalog& catalog,
    FontProvider& fonts, const std::string_view language, const ObjectiveTextureLookup& texture) {
    const auto* back = catalog.find("objective_back");
    const auto* header = catalog.find("objective_header_text");
    const auto* text = catalog.find("objective_text");
    const auto* icon = catalog.find("objective_icon");
    if (!back || !header || !text || !icon) return std::nullopt;
    const auto back_size = back->vec2(data::ui::Field::size);
    const auto header_size = header->vec2(data::ui::Field::size);
    const auto text_size = text->vec2(data::ui::Field::size);
    const auto icon_size = icon->vec2(data::ui::Field::size);
    if (!back_size || !header_size || !text_size || !icon_size || text_size->x < 1.0) return std::nullopt;
    TacticalHud::ObjectivePanelLook look;
    const auto anchor = back->vec2(data::ui::Field::default_offset).value_or(data::ui::Vec2{});
    look.anchor_x = anchor.x; look.anchor_y = anchor.y;
    if (const auto wide = back->vec2(data::ui::Field::default_offset_widescreen)) look.wide_anchor = std::array<double, 2>{wide->x, wide->y};
    const auto pad = back->vec2(data::ui::Field::offset).value_or(data::ui::Vec2{});
    look.width = back_size->x; look.pad_x = pad.x; look.pad_y = pad.y;
    look.header_row = header_size->y; look.header_gap = header_size->x;
    look.row = text_size->y; look.wrap = static_cast<std::size_t>(text_size->x);
    look.icon = icon_size->x;
    const auto face = [&](const data::ui::CommandBarComponent& component) {
        return fonts.resolve({std::string(component.text(data::ui::Field::font_name)),
            component.integer(data::ui::Field::font_point_size).value_or(0)}, language);
    };
    // Command-bar text asks for the bold weight (debug build).
    look.header_face = face(*header); look.header_font = fonts.font(look.header_face, true);
    look.text_face = face(*text); look.text_font = fonts.font(look.text_face, true);
    look.header_outline = header->flag(data::ui::Field::text_outline);
    look.text_outline = text->flag(data::ui::Field::text_outline);
    const auto colour = [](const data::ui::CommandBarComponent& component, data::ui::Field field, Color fallback) {
        const auto value = component.color(field);
        return value ? Color(value->r / 255.0F, value->g / 255.0F, value->b / 255.0F, value->a / 255.0F) : fallback;
    };
    look.header_colour = colour(*header, data::ui::Field::text_color, look.header_colour);
    look.failed_colour = colour(*header, data::ui::Field::text_color2, look.failed_colour);
    look.text_colour = colour(*text, data::ui::Field::text_color, look.text_colour);
    look.complete_colour = colour(*text, data::ui::Field::text_color2, look.complete_colour);
    look.back_colour = colour(*back, data::ui::Field::color, look.back_colour);
    const auto first_word = [](std::string_view names) {
        const auto begin = names.find_first_not_of(" \t");
        if (begin == std::string_view::npos) return std::string{};
        const auto end = names.find_first_of(" \t", begin);
        return std::string(names.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin));
    };
    if (const auto name = first_word(back->text(data::ui::Field::blank_texture_name)); !name.empty())
        look.back = texture(name, "objective backing");
    if (const auto name = first_word(icon->text(data::ui::Field::icon_texture_name)); !name.empty())
        look.complete_icon = texture(name, "objective check box");
    if (const auto name = first_word(icon->text(data::ui::Field::icon_alternate_texture_name)); !name.empty())
        look.failed_icon = texture(name, "objective failed box");
    look.divider = texture(std::string(model::objective_divider_texture), "objective divider");
    return look;
}

namespace {

template <typename HudState>
void build_objective_panel_look(HudState& state, const data::ui::CommandBarCatalog& catalog) {
    if (!state.fonts) return;
    state.objective_panel_look = objective_panel_look(catalog, *state.fonts, state.options.language,
        [&](const std::string& name, const char* use) { return state.command_texture(name, use, true); });
}

// What the battle overlay's first half hands to its second: the style so far and the dialog skin the notices' theme is built
// from. The theme itself is built by the caller in steps (build_task), between the halves.
struct OverlayBuild final {
    EawrBattleOverlay::Style overlay;
    std::shared_ptr<data::ui::DialogCatalog> skin;
    std::shared_ptr<assets::MegaTextureAtlas> page;
    std::shared_ptr<UiTextures> textures;
    std::function<model::ThemeModel(Vector2)> theme_for;
};

// The dialog catalog and the stored file of its skin's atlas, read on a worker while the panels build (build_task starts it,
// the overlay's first half takes it). Pure data: no engine call crosses the thread.
struct DialogAhead final {
    std::optional<data::ui::DialogCatalog> catalog;
    std::string catalog_failure;
    std::optional<UiTextures::StoredAtlas> atlas; // empty: the first half reads it itself (and reports why it fails)
};

// The skin's atlas file; the read-ahead and the build name it the same way.
std::string dialog_atlas_path(const std::string& texture_file) { return "data/art/textures/" + texture_file + ".mtd"; }

DialogAhead read_dialog_ahead(const vfs::Vfs& filesystem) {
    DialogAhead ahead;
    auto dialogs = data::ui::load_dialog_catalog(filesystem);
    if (!dialogs) {
        ahead.catalog_failure = core::format_diagnostic(dialogs.error());
        return ahead;
    }
    ahead.catalog.emplace(std::move(dialogs).value());
    if (auto stored = UiTextures::read_atlas(filesystem, dialog_atlas_path(ahead.catalog->skin.texture_file)))
        ahead.atlas.emplace(std::move(stored).value());
    return ahead;
}

template <typename HudState>
std::shared_ptr<OverlayBuild> build_battle_overlay_begin(HudState& state, const vfs::Vfs& filesystem, const data::ui::CommandBarCatalog& catalog, EawrTacticalHud* hud, const std::optional<data::ui::TextDatabase>& text_database,
                                                         std::future<DialogAhead>* dialog_job = nullptr) {
    // #453, #459: the battle overlay above the HUD. Texts from the text DB, looks from
    // GameConstants.xml (BE-03, TM-09; `message_looks`) and the pause banner's component fonts.
    static_cast<void>(hud);
    if (!state.fonts) state.fonts = std::make_shared<FontProvider>(std::move(state.options.font_cache));
    const auto overlay_font = [&](const std::string& face, const std::int32_t points, const std::string& use) {
        const model::ResolvedFont resolved = state.fonts->resolve({face, points}, state.options.language);
        if (resolved.substituted || resolved.source == model::FaceSource::engine_default) {
            state.warn("EAWR-UI-0321", face + " is unavailable (font cache " + state.fonts->cache().directory + "); the "
                           + use + " falls back to " + (resolved.face.empty() ? std::string("the engine font") : resolved.face));
        }
        return EawrBattleOverlay::Font{state.fonts->font(resolved), resolved.point_size};
    };
    // TM-09, GHUD-S66: the pause text and Resume Game are text buttons, which the original draws with a bold request.
    const auto bold_font = [&](const std::string& face, const std::int32_t points, const std::string& use) {
        auto font = overlay_font(face, points, use);
        const auto retail = state.fonts->retail_text(state.fonts->resolve({face, points}, state.options.language), 1);
        font.font = retail.font;
        font.smear = retail.smear;
        return font;
    };
    const auto game_text = [&](const std::string_view key) {
        const data::ui::TextEntry* entry = text_database ? text_database->find(key) : nullptr;
        if (entry == nullptr) {
            state.warn("EAWR-UI-0321", std::string(key) + " is not in the text DB; the key is shown");
            return text(key);
        }
        return text(data::ui::to_utf8(entry->value));
    };
    // TM-09: the pause text and its button take the pause shell's text components' faces
    // (text_attack, attack_button: EmpireAtWar-Medium 7 in FoC); #9082 HCB-78: without one, the command bar default.
    const auto component_font = [&](const std::string_view name) -> std::pair<std::string, std::int32_t> {
        auto font = model::command_component_font(catalog.find(name), state.message_looks);
        return {std::move(font.face), font.point_size};
    };
    for (std::size_t index = 0; index < state.world_group_fonts.size(); ++index) {
        const auto [face, points] = component_font(index == 0 ? "st_grab_bar" : "st_control_group");
        state.world_group_fonts[index] = state.fonts->font(state.fonts->resolve({face, points}, state.options.language));
    }
    const data::ui::CommandBarComponent* resume_component = catalog.find("attack_button");
    const data::ui::Rgba8 resume_colour = resume_component != nullptr
        ? resume_component->color(data::ui::Field::text_color).value_or(data::ui::Rgba8{255, 64, 64, 255})
        : data::ui::Rgba8{255, 64, 64, 255};
    EawrBattleOverlay::Style overlay;
    overlay.message = overlay_font(state.message_looks.font, state.message_looks.point_size, "win/lose message");
    overlay.win = colour(state.message_looks.win);
    overlay.lose = colour(state.message_looks.lose);
    const auto [banner_face, banner_points] = component_font("text_attack");
    overlay.banner = bold_font(banner_face, banner_points, "pause banner");
    const auto countdown = model::countdown_font(state.message_looks, {banner_face, banner_points});
    overlay.countdown = bold_font(countdown.face, countdown.point_size, "countdown lines");
    overlay.paused = colour(state.message_looks.pending);
    // BEP-03/TP-07: the fallback and extra project captions keep their 12-point face.
    // The native Resume caption below uses the component's authored point size.
    const auto [button_face, button_points] = component_font("attack_button");
    overlay.button = overlay_font(button_face, 12, "battle buttons");
    overlay.button_colour = colour(resume_colour);
    overlay.native_button = bold_font(button_face, button_points, "native Resume button");
    overlay.button_emboss = resume_component && resume_component->flag(data::ui::Field::text_emboss);
    overlay.button_outline = resume_component && resume_component->flag(data::ui::Field::text_outline);
    if (auto pause = model::pause_shell(filesystem, catalog)) {
        for (const auto& anchor : pause.value().anchors.anchors()) {
            if (anchor.name == "attack_button" || anchor.bone == "attack_button") overlay.pause_button = anchor.rect;
            if (anchor.name == "text_attack" || anchor.bone == "text_attack") overlay.pause_text = anchor.rect;
            if (anchor.name == "attack_frame" && pause.value().text_origin) {
                const auto origin = *pause.value().text_origin;
                overlay.pause_text = data::ui::ReferenceRect{origin.x - anchor.rect.width / 2.0F,
                    origin.y, anchor.rect.width, 0.0F};
            }
        }
        for (const auto& mesh : pause.value().meshes) {
            overlay.pause_meshes.push_back({mesh.blend, state.command_texture(mesh.texture, "pause shell"), mesh.triangles,
                mesh.uv_scroll_rate});
        }
        // TM-14: state art is a token list; absent hover art adds no quad.
        if (resume_component) {
            const auto rollover = resume_component->list(data::ui::Field::mouse_over_texture_name);
            if (!rollover.empty() && !rollover.front().empty()) {
                overlay.pause_rollover = state.command_texture(rollover.front(), "Resume rollover");
                overlay.pause_rollover_swap = resume_component->flag(data::ui::Field::swap_texture);
            }
        }
        if (!overlay.pause_text || !overlay.pause_button) state.warn("EAWR-UI-0320", "pause shell lacks its text/button anchors");
    } else {
        state.diagnostics.push_back(pause.error());
    }
    overlay.win_text = game_text(model::battle_message_key(model::BattleResult::victory));
    overlay.lose_text = game_text(model::battle_message_key(model::BattleResult::defeat));
    overlay.victory_title = game_text("TEXT_WIN_BATTLE");
    overlay.defeat_title = game_text("TEXT_LOST_BATTLE");
    overlay.paused_text = game_text(model::pause_text_key);
    overlay.resume_text = game_text(model::pause_resume_key);
    overlay.quit_text = game_text(model::battle_end_quit_key);
    overlay.begin_text = game_text("TEXT_BUTTON_BEGIN");
    overlay.loading_title = game_text("TEXT_LOAD_MAP_TITLE");
    overlay.space = [hud] { return hud->space(); };
    overlay.battle_time = game_text("TEXT_BATTLE_TIME");
    overlay.exit_text = game_text("TEXT_BUTTON_CONTINUE");
    overlay.result_icon = [&state](const std::string& type) {
        return state.command_texture(state.card_type(type).first, "battle result", true);
    };
    overlay.result_name = [&state](const std::string& type) { return state.card_type(type).second; };
    overlay.result_picture = [&state](const std::string& name) {
        return state.command_texture(name, "battle result picture");
    };
    // WBF-44/45: the installed dialog owns the geometry, skin and captions.
    auto build = std::make_shared<OverlayBuild>();
    std::optional<DialogAhead> ahead;
    if (dialog_job != nullptr && dialog_job->valid()) ahead = dialog_job->get();
    std::optional<data::ui::DialogCatalog> dialog_catalog;
    std::string dialog_failure;
    if (ahead) {
        dialog_catalog = std::move(ahead->catalog);
        dialog_failure = std::move(ahead->catalog_failure);
    } else if (auto dialogs = data::ui::load_dialog_catalog(filesystem)) {
        dialog_catalog.emplace(std::move(dialogs).value());
    } else {
        dialog_failure = core::format_diagnostic(dialogs.error());
    }
    if (dialog_catalog) {
        auto skin = std::make_shared<data::ui::DialogCatalog>(std::move(*dialog_catalog));
        const std::string atlas_path = dialog_atlas_path(skin->skin.texture_file);
        if (auto loaded_page = ahead && ahead->atlas
                ? UiTextures::load_atlas(filesystem, atlas_path, std::move(*ahead->atlas))
                : UiTextures::load_atlas(filesystem, atlas_path)) {
            auto page = std::make_shared<assets::MegaTextureAtlas>(std::move(loaded_page.value().atlas));
            build->textures = std::move(loaded_page.value().textures);
            build->theme_for = [&state, skin, page, fonts = state.fonts](const Vector2 size) {
                model::ThemeSources sources;
                sources.catalog = skin.get();
                sources.atlas = &page->directory;
                sources.standalone = state.standalone;
                sources.fonts = &fonts->cache();
                sources.language = state.options.language;
                const auto& families = fonts->system_families();
                sources.system = [&families](const std::string_view face) {
                    return model::match_system_face(face, families).has_value();
                };
                const auto space = model::reference_space({static_cast<std::uint32_t>(size.x),
                    static_cast<std::uint32_t>(size.y)}, state.options.rules);
                return model::build_theme_model(sources, space);
            };
            build->skin = std::move(skin);
            build->page = std::move(page);
        } else state.warn("EAWR-UI-0322", core::format_diagnostic(loaded_page.error()));
    } else state.warn("EAWR-UI-0321", dialog_failure);
    build->overlay = std::move(overlay);
    return build;
}

// The overlay's second half, after the notices' theme is set on the HUD: the lazily built dialog themes and the overlay node.
template <typename HudState>
void build_battle_overlay_finish(HudState& state, const std::shared_ptr<OverlayBuild>& build, CanvasLayer* layer) {
    EawrBattleOverlay::Style& overlay = build->overlay;
    if (build->textures) {
        const auto& skin = build->skin;
        const auto& textures = build->textures;
        const auto& theme_for = build->theme_for;
        // #9260: the Gift control's push button and recipient rows draw from this kit at the real viewport size.
        state.kit_theme = [theme_for, textures, fonts = state.fonts](const Vector2 size) {
            return build_theme(theme_for(size), *textures, *fonts);
        };
        overlay.results_dialog = [&state, skin, textures, fonts = state.fonts, theme_for](const Vector2 size) {
            const auto* dialog = skin->script.find("IDD_BATTLE_END_DIALOG");
            if (dialog == nullptr) {
                state.warn("EAWR-UI-0321", "IDD_BATTLE_END_DIALOG is absent; results use the fallback panel");
                return BuiltDialog{};
            }
            const auto theme = theme_for(size);
            auto built = build_dialog(*dialog, theme, nullptr, model::Placement::full_screen_stretched);
            built.frame->set_theme(build_theme(theme, *textures, *fonts));
            for (auto& gadget : built.gadgets) {
                if (auto* label = Object::cast_to<EawrUiLabel>(gadget.control)) {
                    // WBF-43/44: results replaces the skin's default title/time
                    // ink with white; the authored font and alignment remain.
                    if (gadget.id == "IDC_TITLE_STATIC" || gadget.id == "IDC_TIME_STATIC") {
                        const String role = gadget.statement == "RTEXT" ? "R_Text"
                            : gadget.statement == "LTEXT" ? "L_Text" : "Global_Default";
                        label->add_theme_color_override(role + String("_top"), Color(1, 1, 1, 1));
                        label->add_theme_color_override(role + String("_bottom"), Color(1, 1, 1, 1));
                    }
                    const auto* entry = state.text_database ? state.text_database->find(gadget.caption) : nullptr;
                    if (entry) label->set_text(text(data::ui::to_utf8(entry->value)));
                    else {
                        label->set_text(text(gadget.caption));
                        if (gadget.caption.starts_with("TEXT_")) state.warn("EAWR-UI-0321", gadget.caption + " is not in the text DB; the key is shown");
                    }
                } else if (auto* button = Object::cast_to<EawrUiButton>(gadget.control)) {
                    // MNU-45: the dialog is built without a text lookup, so a button (Save Replay) gets its caption
                    // from the game's text like the labels above; Continue is captioned again by the overlay.
                    const auto* entry = state.text_database ? state.text_database->find(gadget.caption) : nullptr;
                    if (entry) button->set_text(text(data::ui::to_utf8(entry->value)));
                    else if (gadget.caption.starts_with("TEXT_")) state.warn("EAWR-UI-0321", gadget.caption + " is not in the text DB; the key is shown");
                }
            }
            return built;
        };
        auto lookup = state.text_database ? std::make_shared<data::ui::TextLookup>(*state.text_database) : nullptr;
        overlay.save_replay = [&state, skin, textures, fonts = state.fonts, lookup, theme_for]() -> CanvasLayer* {
            const auto size = state.overlay->get_viewport()->get_visible_rect().size;
            const auto theme = theme_for(size);
            SaveReplayContext context;
            context.text_owner = lookup;
            context.boxes = {skin.get(), &theme, lookup.get(), build_theme(theme, *textures, *fonts), size};
            context.recorder = state.replay_writer;
            context.session_recorder = state.session_replay_writer;
            auto* screen = memnew(EawrSaveReplayScreen);
            if (!screen->open(*state.overlay, std::move(context))) {
                state.warn("EAWR-UI-0321", screen->failure());
                memdelete(screen);
                return nullptr;
            }
            return screen;
        };
    }
    state.overlay = memnew(EawrBattleOverlay);
    state.overlay->set_name("EawrBattleOverlay");
    layer->add_child(state.overlay);
    state.overlay->setup(std::move(overlay),
        [&state] { if (state.time_handlers.resume) state.time_handlers.resume(); },
        [&state] { if (state.time_handlers.quit) state.time_handlers.quit(); });
}

// HCB-47: the countdown readout. DS_Countdown_Timer carries the dial art, the font and a text offset, and the shell has a
// bone of that name (no mesh) that places it: the dial art keeps its texel size around the bone like a button's art, the
// text is left-justified at the bone plus the component's Text_Offset, at the font's point size on the HUD's reference
// height (the same sizing as the other shell readouts). Both follow the shell placement on every resize. A shell without
// the bone puts the dial at the top centre of the viewport (unverified; the readout is hidden unless a Death Star exists).
template <typename HudState, typename ButtonTexture>
void build_deathstar_readout(HudState& state, CanvasLayer* layer, const ButtonTexture& button_texture) {
    if (!state.shell.deathstar_countdown) return;
    const auto look = *state.shell.deathstar_countdown;
    const bool anchored = state.shell.deathstar_countdown_anchored;
    std::string origin;
    Ref<Texture2D> dial_art;
    if (!look.icon.empty()) dial_art = button_texture(look.text.name, look.icon, origin);
    if (!state.fonts) state.fonts = std::make_shared<FontProvider>(std::move(state.options.font_cache));
    const auto face = state.fonts->resolve({look.text.face, look.text.point_size}, state.options.language);
    const Vector2 dial_size = dial_art.is_valid() ? dial_art->get_size() : Vector2(0.0F, 0.0F);
    // The readout spans the viewport, so its children are placed in viewport pixels.
    auto* readout = memnew(Control);
    readout->set_name("ds_countdown");
    readout->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    layer->add_child(readout);
    readout->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    readout->set_visible(false);
    TextureRect* dial = nullptr;
    if (dial_art.is_valid()) {
        dial = memnew(TextureRect);
        dial->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        dial->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
        dial->set_stretch_mode(TextureRect::STRETCH_SCALE);
        dial->set_texture(dial_art);
        readout->add_child(dial);
    }
    auto* label = memnew(EawrHudText);
    label->set_name("ds_countdown_text");
    readout->add_child(label);
    label->set_colour(colour(look.text.colour));
    state.ds_readout = readout;
    state.ds_label = label;
    state.ds_dial = dial;
    state.hud->set_layout_hook([&state, look, face, dial_size, anchored](const model::ShellPlacement& placement,
                                                                         const model::ReferenceSpace& space) {
        const float scale = static_cast<float>(placement.scale);
        // The bone, or the top centre of the viewport, in viewport pixels.
        Vector2 centre;
        if (anchored) {
            const auto point = model::shell_point_to_screen(look.origin.x, look.origin.y, placement);
            centre = Vector2(static_cast<float>(point.x), static_cast<float>(point.y));
        } else {
            centre = Vector2(state.hud->get_size().x * 0.5F, dial_size.y * scale * 0.5F);
        }
        if (state.ds_dial != nullptr) {
            const Vector2 size = dial_size * scale;
            const Vector2 icon_centre = centre + Vector2(look.icon_offset.x, -look.icon_offset.y) * scale;
            state.ds_dial_rect = Rect2(icon_centre - size * 0.5F, size);
            state.ds_dial->set_position(state.ds_dial_rect.position);
            state.ds_dial->set_size(state.ds_dial_rect.size);
        }
        // The same sizing and text band as the other shell readouts: the point size on the reference height, a 120 x 16
        // shell-unit band whose left edge is the bone plus the offset and whose middle is the bone's height.
        const int pixels = model::font_pixels({look.text.point_size, false, 1.0}, model::font_screen_height(space)).glyph_height;
        const Vector2 band(120.0F * scale, 16.0F * scale);
        const Vector2 anchor_point = centre + Vector2(look.text_offset.x, -look.text_offset.y) * scale;
        state.ds_text_rect = Rect2(Vector2(look.right_justified ? anchor_point.x - band.x : anchor_point.x, anchor_point.y - band.y * 0.5F), band);
        state.ds_pixels = pixels;
        auto* label = state.ds_label;
        const Color keep = label->colour();
        // HCB-47 / GHUD-S66: this is a command-bar text button too. Keep the authored face and
        // point size, with the shared bold request, full hinting and integer advances.
        // HCB-47: the pinned font rasterizer's outline units are quarter pixels;
        // four units make the one-device-pixel black border seen in the reference.
        constexpr float outline_units_per_pixel = 4.0F;
        label->set_style(look, state.fonts->command_font(face, pixels), [fonts = state.fonts, face](const std::int32_t height) {
            return model::gdi_text_cell(fonts->cache(), face, height);
        }, pixels, scale, outline_units_per_pixel / std::max(scale, 0.01F));
        label->set_colour(keep);
        label->set_horizontal_alignment(look.right_justified ? HORIZONTAL_ALIGNMENT_RIGHT : HORIZONTAL_ALIGNMENT_LEFT);
        label->set_position(state.ds_text_rect.position);
        label->set_size(state.ds_text_rect.size);
    });
}

} // namespace

struct TacticalHud::BuildTask final {
    // A suspension point: `wait` when the build only waits for a worker; `line` names the point in a slow-segment report.
    struct Yield final {
        bool wait{};
        int line{};
    };
    struct promise_type final {
        bool result{};
        bool waiting{};
        int line{};
        std::exception_ptr failure;
        BuildTask get_return_object() { return BuildTask{std::coroutine_handle<promise_type>::from_promise(*this)}; }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        std::suspend_always yield_value(const Yield point) noexcept { waiting = point.wait; line = point.line; return {}; }
        void return_value(bool value) noexcept { result = value; }
        void unhandled_exception() noexcept { failure = std::current_exception(); }
    };
    explicit BuildTask(std::coroutine_handle<promise_type> handle) : handle_(handle) {}
    BuildTask(BuildTask&& other) noexcept : handle_(std::exchange(other.handle_, {})) {}
    BuildTask(const BuildTask&) = delete;
    ~BuildTask() { if (handle_) handle_.destroy(); }
    void advance() {
        handle_.resume();
        if (handle_.done() && handle_.promise().failure) std::rethrow_exception(handle_.promise().failure);
    }
    [[nodiscard]] bool done() const { return handle_.done(); }
    [[nodiscard]] bool result() const { return handle_.promise().result; }
    [[nodiscard]] bool waiting() const { return handle_.promise().waiting; }
    // The source line of the suspension point the last segment ended at.
    [[nodiscard]] int line() const { return handle_.promise().line; }
private:
    std::coroutine_handle<promise_type> handle_;
};

TacticalHud::BuildTask TacticalHud::build_task(const vfs::Vfs& filesystem, const data::Catalog* objects,
                        const std::optional<std::string>& context_name, Node& parent, const bool incremental) {
    State& state = *state_;
    bool invalid_project_hud = false;
    state.project_hud = model::load_project_hud(filesystem, &invalid_project_hud);
    if (invalid_project_hud) state.warn("EAWR-UI-0791", "invalid EawrHud.xml layer; project controls hidden until replaced");
    co_yield BuildTask::Yield{false, __LINE__};
    auto command_bar = data::ui::load_command_bar(filesystem);
    if (!command_bar) {
        state.failure = core::format_diagnostic(command_bar.error());
        co_return false;
    }
    co_yield BuildTask::Yield{false, __LINE__};
    const data::ui::CommandBarCatalog& catalog = command_bar.value().catalog;
    state.shell_model = model::tactical_shell_model(catalog);
    auto anchors = data::ui::load_shell_anchors(filesystem, state.shell_model);
    if (!anchors) {
        state.failure = core::format_diagnostic(anchors.error());
        co_return false;
    }
    co_yield BuildTask::Yield{false, __LINE__};
    for (const auto& diagnostic : anchors.value().diagnostics) state.diagnostics.push_back(diagnostic);
    state.shell = model::hud_shell(anchors.value().shell, catalog, state.options.faction);
    if (const auto* bone = anchors.value().shell.find_bone("Movie_tactical"))
        state.movie_bone = model::ReferencePoint{bone->origin.x, bone->origin.y};
    else if (const auto* anchor = anchors.value().shell.find("Movie_tactical"))
        state.movie_bone = model::ReferencePoint{anchor->origin ? anchor->origin->x : anchor->rect.x,
            anchor->origin ? anchor->origin->y : anchor->rect.y};
    for (const auto& diagnostic : state.shell.diagnostics) state.diagnostics.push_back(diagnostic);
    co_yield BuildTask::Yield{false, __LINE__};

    EawrTacticalHud::Setup setup;
    setup.rules = state.options.rules;
    setup.view = model::hud_view_model(anchors.value().shell, catalog, model::alt_variant(state.options.faction),
                                       model::vfs_shell_masks(filesystem));
    state.project_hud_anchors = setup.view.components;
    for (const auto& diagnostic : setup.view.diagnostics) state.diagnostics.push_back(diagnostic);
    state.faceplates = setup.view.faceplates.size();
    co_yield BuildTask::Yield{false, __LINE__};

    const model::StandaloneTextures standalone = model::vfs_standalone_textures(filesystem);
    state.standalone = standalone;
    state.quiet_standalone = model::vfs_standalone_textures(filesystem, false);
    state.atlas_path = model::command_bar_mega_texture(catalog);
    std::future<DialogAhead> dialog_job;
    if (incremental) {
        try {
            dialog_job = std::async(std::launch::async, [&filesystem] { return read_dialog_ahead(filesystem); });
        } catch (const std::exception&) {
            dialog_job = {}; // no worker: the overlay's first half reads it itself
        }
    }
    std::future<core::Result<UiTextures::StoredAtlas>> atlas_job;
    bool background_atlas = incremental;
    if (background_atlas) {
        const auto path = state.atlas_path;
        try {
            atlas_job = std::async(std::launch::async, [&filesystem, path] {
                return UiTextures::read_atlas(filesystem, path);
            });
        } catch (const std::exception&) {
            background_atlas = false;
        }
    }
    co_yield BuildTask::Yield{false, __LINE__};
    std::unique_ptr<scene::TexturePrefetch> shell_ahead;
    if (incremental) {
        try {
            scene::TexturePrefetchOptions options;
            options.fixed_readers = 2;
            shell_ahead = std::make_unique<scene::TexturePrefetch>(filesystem, options);
        } catch (const std::exception&) {
            shell_ahead.reset();
        }
    }
    if (shell_ahead) {
        for (const model::HudShellMesh& mesh : state.shell.meshes) {
            if (const auto path = standalone(mesh.texture)) shell_ahead->offer(*path, 0);
            co_yield BuildTask::Yield{false, __LINE__};
        }
    }
    // Shell art is consumed in the authored order, one mesh per step.
    std::map<std::string, Ref<Texture2D>> loaded;
    std::map<std::string, std::pair<Ref<Texture2D>, std::string>> loaded_paths;
    for (const model::HudShellMesh& mesh : state.shell.meshes) {
        auto [found, inserted] = loaded.try_emplace(mesh.texture);
        std::string origin = "loaded";
        if (inserted) {
            std::string why;
            if (const auto path = standalone(mesh.texture)) {
                std::string path_key = *path;
                std::transform(path_key.begin(), path_key.end(), path_key.begin(),
                    [](const unsigned char value) { return static_cast<char>(std::tolower(value)); });
                const auto cached = loaded_paths.find(path_key);
                if (shell_ahead && cached != loaded_paths.end()) {
                    found->second = cached->second.first;
                    why = cached->second.second;
                } else {
                    if (shell_ahead) {
                        while (!shell_ahead->ready(*path)) co_yield BuildTask::Yield{true, __LINE__};
                    }
                    auto texture = shell_ahead ? shell_ahead->acquire(*path) : assets::load_texture(filesystem, *path);
                    if (texture) {
                        const Ref<Image> image = texture_image(texture.value(), why);
                        if (image.is_valid()) found->second = ImageTexture::create_from_image(image);
                    } else {
                        why = core::format_diagnostic(texture.error());
                    }
                    if (shell_ahead) loaded_paths.emplace(std::move(path_key), std::make_pair(found->second, why));
                }
            } else {
                why = "no texture file";
            }
            if (found->second.is_null()) {
                origin = "missing";
                state.warn("EAWR-UI-0322", mesh.name + ": " + mesh.texture + " cannot be drawn: " + why, mesh.texture);
            }
        } else if (found->second.is_null()) {
            origin = "missing";
        }
        state.mesh_textures.push_back(mesh.name + ": " + mesh.texture + " (" + origin + ")");
        setup.meshes.push_back({mesh.blend, found->second, mesh.triangles, {}, mesh.uv_scroll_rate});
        co_yield BuildTask::Yield{false, __LINE__};
    }
    if (shell_ahead) shell_ahead->finish();
    co_yield BuildTask::Yield{false, __LINE__};
    // The options button's state textures: the command bar's atlas, then files.
    if (background_atlas) {
        while (atlas_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) co_yield BuildTask::Yield{true, __LINE__};
    }
    auto atlas = [&]() -> core::Result<UiTextures::Loaded> {
        if (!background_atlas) return UiTextures::load_atlas(filesystem, state.atlas_path);
        auto stored = atlas_job.get();
        if (!stored) return core::Result<UiTextures::Loaded>::failure(stored.error());
        return UiTextures::load_atlas(filesystem, state.atlas_path, std::move(stored.value()));
    }();
    if (atlas) {
        state.atlas.emplace(std::move(atlas.value().atlas));
        state.textures = std::move(atlas.value().textures);
        if (!state.textures->page_failure().empty()) {
            state.warn("EAWR-UI-0322", "atlas page: " + state.textures->page_failure(), state.atlas_path);
        }
    } else {
        state.warn("EAWR-UI-0322", core::format_diagnostic(atlas.error()), state.atlas_path);
    }
    co_yield BuildTask::Yield{false, __LINE__};
    // A button texture at texel size, "missing" when it cannot be drawn.
    const auto button_texture = [&](const std::string& button, const std::string& name, std::string& origin) {
        const model::ThemeTexture slot =
            model::resolve_ui_texture(name, state.atlas ? &state.atlas->directory : nullptr, standalone);
        Ref<Texture2D> result = state.textures ? state.textures->texture(slot, 1.0, 1.0) : Ref<Texture2D>();
        origin = result.is_valid() ? std::string(model::to_string(slot.origin)) : "missing";
        if (result.is_null()) state.warn("EAWR-UI-0322", button + ": " + name + " cannot be drawn", name);
        return result;
    };
    // Button art keeps its texture's size around the bone (button_quad).
    const auto quad = [](const model::HudShellButton& button, const Ref<Texture2D>& texture) {
        const Vector2 size = texture.is_valid() ? texture->get_size() : Vector2(button.rect.width, button.rect.height);
        return model::button_quad(button, size.x, size.y);
    };
    // CBA-07, TM-14, PU-70, HCB-12g: a Button draws its blank, its icon, then the hover, selected and
    // disabled art over the icon; the selected art is added when Selected_Alpha is off. Godot's state
    // textures replace the face, so the icon is a child control and the state art an overlay child
    // above it; the blank is the normal texture in every state.
    const auto layered_button = [&](EawrHudButton* control, const model::HudShellButton& button,
                                    const Ref<Texture2D>& icon) {
        std::string origin;
        const auto blank = button_texture(button.name, button.blank, origin);
        control->setup_art({.normal = blank, .hover = {}, .pressed = {}, .disabled = blank,
            .portrait = HudButtonArt::Portrait{icon, button.click_shift, false},
            .overlays = HudButtonArt::Overlays{button_texture(button.name, button.mouse_over, origin),
                button_texture(button.name, button.pressed, origin), button_texture(button.name, button.disabled, origin),
                !button.selected_alpha}});
    };
    build_command_buttons(state, filesystem, setup, button_texture, quad, layered_button);
    co_yield BuildTask::Yield{false, __LINE__};
    // The planet name: its component font through UI-F3, the text through the map.
    std::optional<data::ui::TextDatabase>& text_database = state.text_database;
    build_planet_label(state, filesystem, objects, context_name, setup, text_database);
    co_yield BuildTask::Yield{false, __LINE__};
    // Canvas layer -> hit mask (UI-I2) -> drawing surface -> button.
    auto* layer = memnew(CanvasLayer);
    layer->set_name("EawrTacticalHudLayer");
    // The staged path may cross frames while its controls are incomplete.
    layer->set_process_mode(Node::PROCESS_MODE_DISABLED);
    layer->set_visible(false);
    state.mask = memnew(EawrUiHitMask);
    state.mask->set_name("EawrTacticalHudMask");
    state.hud = memnew(EawrTacticalHud);
    state.hud->set_name("EawrTacticalHud");
    EawrTacticalHud* hud = state.hud;
    state.mask->set_hit_test([hud, &state](const double x, const double y) {
        const Vector2 point(static_cast<float>(x), static_cast<float>(y));
        if (state.gift_button && state.gift_button->is_visible_in_tree() && state.gift_button->get_rect().has_point(point)) return true;
        if (state.gift_scroll && state.gift_scroll->is_visible_in_tree() && state.gift_scroll->get_rect().has_point(point)) return true;
        for (auto* button : {state.pb_button, state.sl_button, state.sl_card})
            if (button && button->is_visible_in_tree()
                && Rect2(button->get_global_position() + button->hit_rect().position, button->hit_rect().size).has_point(point)) return true;
        if (state.ds_button && state.ds_button->is_visible_in_tree()
            && Rect2(state.ds_button->get_global_position() + state.ds_button->hit_rect().position, state.ds_button->hit_rect().size).has_point(point))
            return true;
        return hud->hit(x, y);
    });
    state.mask->add_child(state.hud);
    layer->add_child(state.mask);
    parent.add_child(layer);
    if (state.movie_height) {
        auto* bands = memnew(Control);
        bands->set_name("MovieLetterbox");
        bands->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        layer->add_child(bands);
        bands->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
        for (const bool bottom : {false, true}) {
            auto* band = memnew(ColorRect);
            band->set_color(Color(0, 0, 0, 1));
            band->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            bands->add_child(band);
            // Keep zero offsets: Control's default anchor setter preserves the
            // initial zero-sized rectangle instead of stretching it to the anchors.
            band->set_anchor(SIDE_RIGHT, 1.0F, true);
            band->set_anchor(SIDE_TOP, bottom ? 1.0F - *state.movie_height : 0.0F, true);
            band->set_anchor(SIDE_BOTTOM, bottom ? 1.0F : *state.movie_height, true);
        }
        bands->hide();
        state.movie_bands = bands;
    }
    {
        // TSC-11: a tactical script's screen fade, one full-screen black layer above the bands; clear (hidden) until a call.
        auto* fade = memnew(ColorRect);
        fade->set_name("ScriptScreenFade");
        fade->set_color(Color(0, 0, 0, 1));
        fade->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        layer->add_child(fade);
        fade->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
        fade->hide();
        state.fade_rect = fade;
    }
    state.hud->setup(std::move(setup), state.options_button);
    co_yield BuildTask::Yield{false, __LINE__};

    build_unit_cards(state, filesystem, catalog, hud);
    co_yield BuildTask::Yield{false, __LINE__};
    state.build_team_dock(catalog);
    co_yield BuildTask::Yield{false, __LINE__};
    state.build_mp_roster(catalog, filesystem);
    co_yield BuildTask::Yield{false, __LINE__};
    build_ability_buttons(state, hud);
    co_yield BuildTask::Yield{false, __LINE__};
    build_hero_tray(state, filesystem, catalog, hud);
    co_yield BuildTask::Yield{false, __LINE__};
    state.message_looks = model::battle_message_looks(filesystem);
    for (const auto& diagnostic : state.message_looks.diagnostics) state.diagnostics.push_back(diagnostic);
    build_production_panel(state, filesystem, catalog, hud, text_database);
    co_yield BuildTask::Yield{false, __LINE__};
    build_objective_panel(state, catalog, hud);
    co_yield BuildTask::Yield{false, __LINE__};
    build_minimap(state, filesystem, catalog, hud);
    co_yield BuildTask::Yield{false, __LINE__};
    {
        // The overlay's first half, then the notices' theme in steps (a texture or a font each, so a frame can run between
        // them), then the second half. The same theme, set on the HUD before the overlay node is made.
        const std::shared_ptr<OverlayBuild> overlay_build = build_battle_overlay_begin(state, filesystem, catalog, hud, text_database, &dialog_job);
        co_yield BuildTask::Yield{false, __LINE__};
        if (overlay_build->textures) {
            model::ThemeModel notice_theme = overlay_build->theme_for(Vector2(1280, 720));
            // Only plain kit parts (labels, frames and buttons of the default style) draw from this theme. Every dialog sets
            // its own theme at the real size, so the dialogs' own pictures would be made here for nobody.
            for (model::ThemeStyle& style : notice_theme.variations) style.textures.clear();
            co_yield BuildTask::Yield{false, __LINE__};
            ThemeBuildTask theme_task(notice_theme, *overlay_build->textures, *state.fonts);
            while (!theme_task.step()) co_yield BuildTask::Yield{false, __LINE__};
            hud->set_theme(theme_task.theme());
            co_yield BuildTask::Yield{false, __LINE__};
        }
        build_battle_overlay_finish(state, overlay_build, layer);
    }
    build_story_text_look(state, catalog);
    build_objective_panel_look(state, catalog);
    if (state.fonts) state.advisor.build(*state.hud, catalog,
        [&state](const std::string& name) { return state.command_texture(name, "advisor popup"); }, *state.fonts, state.options.language);
    co_yield BuildTask::Yield{false, __LINE__};
    build_deathstar_readout(state, layer, button_texture);
    if (state.options.probe) state.hud->set_probe([&state] { state.run_probe(); });
    layer->set_process_mode(Node::PROCESS_MODE_INHERIT);
    layer->set_visible(true);
    co_return true;
}

bool TacticalHud::build(const vfs::Vfs& filesystem, const data::Catalog* objects,
                        const std::optional<std::string>& context_name, Node& parent) {
    auto task = build_task(filesystem, objects, context_name, parent, false);
    while (!task.done()) task.advance();
    return task.result();
}

void TacticalHud::build_in_steps(const vfs::Vfs& filesystem, const data::Catalog* objects,
    const std::optional<std::string>& context_name, Node& parent, BuildQueue enqueue,
    std::function<void()> yield_frame, std::function<bool()> on_failure) {
    struct Pump final {
        std::shared_ptr<BuildTask> task;
        BuildQueue enqueue;
        std::function<void()> yield_frame;
        std::function<bool()> on_failure;
        std::size_t step{};
        bool operator()() {
            core::load_profile::Scope load_scope(core::load_profile::Phase::hud);
            const auto begun = std::chrono::steady_clock::now();
            task->advance();
            // Diagnostics: the order of a slow segment among the build's yields (a segment over a frame is named here,
            // with the source line of the suspension point that ended it).
            if (const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begun).count();
                ms >= 50.0)
                godot::UtilityFunctions::print("EAWR hud build segment ", static_cast<int64_t>(step), " ends at line ",
                    static_cast<int64_t>(task->done() ? 0 : task->line()), " ms=", ms);
            ++step;
            if (task->done()) {
                const bool ready = task->result();
                task.reset();
                return ready || on_failure();
            }
            enqueue(*this);
            if (task->waiting()) yield_frame();
            return true;
        }
    };
    enqueue(Pump{std::make_shared<BuildTask>(build_task(filesystem, objects, context_name, parent, true)),
                 enqueue, std::move(yield_frame), std::move(on_failure)});
}


void register_tactical_hud_classes() {
    GDREGISTER_CLASS(EawrTacticalHud);
    GDREGISTER_CLASS(EawrHudButton);
    GDREGISTER_CLASS(EawrSuperlaserBar);
    GDREGISTER_CLASS(EawrSpecialWeaponDial);
    GDREGISTER_CLASS(EawrUnitCards);
    GDREGISTER_CLASS(EawrHeroTray);
    GDREGISTER_CLASS(EawrHeroFrameArt);
    GDREGISTER_CLASS(EawrEncyclopediaPopup);
    GDREGISTER_CLASS(EawrProductionPanel);
    GDREGISTER_CLASS(EawrObjectivePanel);
    GDREGISTER_CLASS(EawrMinimap);
    GDREGISTER_CLASS(EawrAbilityButtons);
    GDREGISTER_CLASS(EawrBattleOverlay);
    GDREGISTER_CLASS(EawrOverlayButton);
    GDREGISTER_CLASS(EawrPerfOverlay);
}

} // namespace eawr::presentation::godot_backend
