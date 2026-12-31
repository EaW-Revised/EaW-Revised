#include "galactic_mode_internal.hpp"
#include "ui/tactical_hud_internal.hpp"
#include "eawr/core/from_chars.hpp"
#include "eawr/core/text.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/presentation/ui/layout.hpp"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <utility>

using namespace godot;
namespace eawr::presentation::godot_backend {
namespace {
std::string texture_name(const data::ui::CommandBarComponent& component, data::ui::Field field) {
    const auto values = component.list(field);
    return values.empty() ? std::string{} : values.front();
}
template<class Map> auto find_name(Map& map, std::string_view name) {
    return std::find_if(map.begin(), map.end(), [&](const auto& entry) { return core::iequals(entry.first, name); });
}
}

// Dialog shells are authored command-bar components with their own model and
// anchors. Build the addressed shell from those data, not from campaign names.
bool GalacticMode::State::build_story_dialog(const data::ui::CommandBarComponent& shell) {
    if (!filesystem || !hud || !hud_fonts || shell.type != data::ui::ComponentType::shell
        || !shell.flag(data::ui::Field::dialog_scene)) return false;
    if (find_name(story_dialogs, shell.name) != story_dialogs.end()) return true;
    auto loaded = data::ui::load_shell_anchors(*filesystem, shell.text(data::ui::Field::model_name));
    if (!loaded) return false;
    StoryDialogSurface surface;
    surface.anchors = std::move(loaded).value().shell;
    surface.panel = memnew(EawrTacticalHud);
    surface.panel->set_name(String::utf8(shell.name.c_str()));
    surface.panel->set_z_index(10);
    hud->add_child(surface.panel);
    EawrTacticalHud::Setup setup;
    setup.view = presentation::ui::hud_view_model(surface.anchors, command_catalog,
        presentation::ui::alt_variant(command_faction), presentation::ui::vfs_shell_masks(*filesystem),
        presentation::ui::ShellOrigin::centre);
    const auto look = presentation::ui::hud_shell(surface.anchors, command_catalog, command_faction);
    for (const auto& mesh : look.meshes)
        setup.meshes.push_back({mesh.blend, shell_texture(mesh.texture, true, look.model), mesh.triangles, {}});
    surface.panel->setup(std::move(setup), nullptr);
    // A selector shell authors enabled_/disabled_ overlay components on the real button's bone: the same rectangle, at the same
    // or a lower depth, listed after it. Retail picks one component per pointer ray (debug build: a single hit name, no
    // per-component fallthrough; SGC-16). The
    // shell is drawn in ascending depth, so the nearest mesh answers, and equal depths tie to the first in bone order: the
    // real button answers, the overlays never do. That nearest-mesh/tie order is the observed outcome, not read from a
    // retail pick trace. Overlays stay addressable by name for GUI calls and forced clicks.
    {
        std::vector<galactic_view::StoryPickCandidate> candidates;
        for (const auto& anchor : surface.anchors.anchors()) {
            const auto* component = command_catalog.find(anchor.name);
            if (!component || !anchor.alt.shown_for(presentation::ui::alt_variant(command_faction))) continue;
            if (component->type != data::ui::ComponentType::button && component->type != data::ui::ComponentType::text_button) continue;
            candidates.push_back({component->name, anchor.rect, anchor.z_min, anchor.z_max});
        }
        surface.pick_shadowed = galactic_view::story_pick_shadowed(candidates);
    }
    // SGC-18: art added without Selected_Alpha adds its RGB unweighted by its own alpha (as GCF-01): a locked choice's
    // bar stores a bright red under a low alpha. One copy a texture.
    std::map<std::string, Ref<Texture2D>> added_art;
    const auto added = [&](const std::string& name) -> Ref<Texture2D> {
        const auto found = added_art.find(name);
        if (found != added_art.end()) return found->second;
        Ref<Texture2D> texture = command_texture(name);
        if (texture.is_valid()) {
            if (auto image = texture->get_image(); image.is_valid()) {
                image->convert(Image::FORMAT_RGB8);
                texture = ImageTexture::create_from_image(image);
            }
        }
        return added_art.emplace(name, texture).first->second;
    };
    for (const auto& anchor : surface.anchors.anchors()) {
        const auto* component = command_catalog.find(anchor.name);
        if (!component || !anchor.alt.shown_for(presentation::ui::alt_variant(command_faction))) continue;
        if (component->type != data::ui::ComponentType::button && component->type != data::ui::ComponentType::text_button) continue;
        auto* button = memnew(EawrHudButton);
        button->set_name(String::utf8(component->name.c_str()));
        button->set_visible(!component->flag(data::ui::Field::hidden));
        // The script's icon (GUI_Button_Icon) is added first, so the state art below lies over it.
        auto* icon = memnew(TextureRect);
        icon->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        icon->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
        icon->set_stretch_mode(TextureRect::STRETCH_SCALE);
        button->add_child(icon);
        icon->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
        surface.icons.emplace(component->name, icon);
        const auto art = [&](data::ui::Field field) { return command_texture(texture_name(*component, field)); };
        if (component->flag(data::ui::Field::swap_texture)) {
            button->setup_art({.normal = art(data::ui::Field::icon_texture_name), .hover = art(data::ui::Field::mouse_over_texture_name),
                .pressed = art(data::ui::Field::selected_texture_name), .disabled = art(data::ui::Field::disabled_texture_name),
                .portrait = {}, .overlays = {}});
        } else {
            // As on the command bar (GCF-01, HCB-12g): the state art overlays the retained icon.
            button->setup_art({.normal = art(data::ui::Field::icon_texture_name), .hover = {}, .pressed = {}, .disabled = {}, .portrait = {},
                .overlays = HudButtonArt::Overlays{art(data::ui::Field::mouse_over_texture_name),
                    component->flag(data::ui::Field::selected_alpha) ? art(data::ui::Field::selected_texture_name)
                        : added(texture_name(*component, data::ui::Field::selected_texture_name)),
                    art(data::ui::Field::disabled_texture_name),
                    !component->flag(data::ui::Field::selected_alpha), true}});
        }
        story_dialog_states.add(*component);
        button->set_toggle_mode(story_dialog_states.holds_selection(component->name));
        button->set_special_disabled(component->flag(data::ui::Field::disabled));
        button->set_sounds(*component, [this](const std::string& cue) { if (audio) audio->ui_sound(cue); });
        button->set_action([this, name = component->name] { press_story_control(name); });
        if (const auto keys = component->list(data::ui::Field::tooltip_text); !keys.empty()) {
            if (!story_gui_texts_loaded) {
                story_gui_texts_loaded = true;
                if (auto texts = data::ui::shared_language_text_database(*filesystem, "english"))
                    story_gui_texts = std::move(texts).value();
            }
            if (const auto* entry = story_gui_texts ? story_gui_texts->find(keys.front()) : nullptr)
                button->set_tooltip_text(String::utf8(data::ui::to_utf8(entry->value).c_str()));
        }
        surface.panel->add_child(button);
        surface.controls.emplace(component->name, button);
        if (!component->text(data::ui::Field::font_name).empty()) {
            auto* label = memnew(EawrHudText);
            const auto key = component->text(data::ui::Field::associated_text);
            if (!key.empty()) {
                if (!story_gui_texts_loaded) {
                    story_gui_texts_loaded = true;
                    if (auto texts = data::ui::shared_language_text_database(*filesystem, "english"))
                        story_gui_texts = std::move(texts).value();
                }
                if (story_gui_texts) {
                    const auto* entry = story_gui_texts->find(key);
                    const auto text = entry ? data::ui::to_utf8(entry->value) : std::string(key);
                    label->set_text(String::utf8(text.c_str()));
                }
            }
            button->add_child(label);
            surface.labels.emplace(component->name, label);
        }
    }
    surface.panel->set_visible(!shell.flag(data::ui::Field::hidden));
    story_dialogs.emplace(shell.name, std::move(surface));
    return true;
}

// A dialog button's press, the player's or a forced one: its selection state changes and the story hears the player's click.
void GalacticMode::State::press_story_control(const std::string& name) {
    if (story_hud.controls_locked() && !command_presses.forced_press()) return;
    if (!command_presses.forced_press() && !story_click_gate.allows(name)) return; // WST-136: nor does its selection change
    story_dialog_states.press(name);
    raise_story_click(name);
}

void GalacticMode::State::reset_story_gui() {
    for (auto& [name, surface] : story_dialogs) {
        static_cast<void>(name);
        if (surface.panel) {
            if (auto* parent = surface.panel->get_parent()) parent->remove_child(surface.panel);
            surface.panel->queue_free();
        }
    }
    story_dialogs.clear();
    story_dialog_states = galactic_view::ControlStates{};
    hud_text_styles.clear(); // its keys are the freed labels
    story_gui_properties = {};
    story_gui_restore.reset();
    story_gui_cursor = 0;
    script_particle_cursor = 0;
    script_particle_backlog.clear();
    forced_click_cursor = 0;
    story_movie_cursor = 0;
    close_full_movie();
    story_click_gate = {}; // WST-136: another timeline starts with everything allowed
    // EawrTray: the other game's filter goes; the refresh order brings this one's back.
    for (const auto& [name, lit] : tray_script.selected()) {
        static_cast<void>(lit);
        for (const auto& [control, button] : command_buttons) {
            if (!core::iequals(control, name)) continue;
            authored_controls.set_selected(control, false);
            button->set_pressed_no_signal(false);
        }
    }
    tray_script.clear();
    tray_refresh_sent = 0;
    tray_reported.clear();
    hud_command_key.reset();
}

// EawrTray.Hide_Types / Set_Selected for this seat (docs/ui/tray-lua-api.md). Presentation only.
void GalacticMode::State::apply_tray_request(const sim::galactic::story::ConsumerRequest& request) {
    if (!galaxy || !tray_script.apply(request, galaxy->local.seat)) return;
    if (request.reward_name == sim::galactic::story::tray_selected_request) {
        const auto& name = request.parameters[1];
        const auto found = std::find_if(command_buttons.begin(), command_buttons.end(),
            [&](const auto& entry) { return core::iequals(entry.first, name); });
        if (found != command_buttons.end()) authored_controls.set_selected(found->first, request.parameters[2] == "1");
        else if (tray_reported.insert(name).second) {
            core::LoadNote entry; entry.code = "EAWR-TRAY-SELECT"; entry.object = name;
            entry.tag = "EawrTray.Set_Selected"; entry.authored_value = name; entry.action = core::LoadAction::runtime_degraded;
            entry.phase = core::LoadPhase::runtime; entry.message = "the command bar has no control of this name; nothing is lit";
            UtilityFunctions::push_warning(String::utf8(core::format_diagnostic(core::load_note_diagnostic(entry)).c_str()));
        }
    }
    hud_command_key.reset(); // the bar and the tray redraw this frame, also while the galaxy is paused
}

// One TrayRefresh per game this screen starts or recovers, once its own seat is active (docs/ui/tray-lua-api.md). Only
// when a loaded script defines EawrTray_On_Refresh: otherwise the epoch is 0 and no order is ever sent.
void GalacticMode::State::service_tray_refresh() {
    if (!game || !galaxy || tactical || loading) return;
    const auto epoch = game->tray_refresh_epoch();
    if (!epoch || epoch == tray_refresh_sent) return;
    const sim::SeatId seat{galaxy->local.seat};
    const auto frame = game->frame(seat);
    if (!frame.latest) return;
    const auto& seats = frame.latest->seats();
    if (std::none_of(seats.begin(), seats.end(), [&](const auto& row) {
            return row.seat_id == seat && row.active && row.kind == sim::galactic::SeatKind::human;
        })) return;
    game->submit(platform::LiveGameOrder{seat, sim::galactic::TrayRefresh{}, {}});
    ++submitted_orders;
    tray_refresh_sent = epoch;
}

galactic_view::StoryGuiState GalacticMode::State::story_gui_for_save() const {
    if (story_gui_restore) return *story_gui_restore; // saved again before the loaded state was applied
    return {story_gui_properties.requests(), story_dialog_states.selected_names()};
}

void GalacticMode::State::service_story_gui() {
    if (!game || !galaxy) return;
    const auto published = game->story_presentation_after(story_gui_cursor, sim::SeatId{galaxy->local.seat});
    const auto apply_control = [this](StoryDialogSurface& surface, const sim::galactic::story::ConsumerRequest& request) {
        if (request.parameters.size() < 2) return;
        const auto& name = request.parameters[0];
        const auto& value = request.parameters[1];
        const auto control = find_name(surface.controls, name);
        if (control == surface.controls.end()) return;
        if (request.reward_name == "GUI_Component_Visibility") control->second->set_visible(value == "1");
        else if (request.reward_name == "GUI_Component_Enable") {
            if (auto* button = Object::cast_to<EawrHudButton>(control->second)) button->set_special_disabled(value != "1");
        } else if (request.reward_name == "GUI_Component_Text") {
            const auto label = find_name(surface.labels, name);
            if (label == surface.labels.end()) return;
            if (!story_gui_texts_loaded && filesystem) {
                story_gui_texts_loaded = true;
                if (auto texts = data::ui::shared_language_text_database(*filesystem, "english"))
                    story_gui_texts = std::move(texts).value();
            }
            const auto* entry = story_gui_texts ? story_gui_texts->find(value) : nullptr;
            label->second->set_text(String::utf8((entry ? data::ui::to_utf8(entry->value) : value).c_str()));
        } else if (request.reward_name == "GUI_Button_Icon") {
            const auto icon = find_name(surface.icons, name);
            if (icon == surface.icons.end() || request.parameters.size() != 6) return;
            float channel[4]{};
            bool valid = true;
            for (std::size_t index = 0; index < 4; ++index) {
                const auto& text = request.parameters[index + 2];
                const auto parsed = core::from_chars(text.data(), text.data() + text.size(), channel[index]);
                valid = valid && parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
            }
            if (!valid) return;
            icon->second->set_texture(command_texture(value));
            icon->second->set_modulate(Color(channel[0], channel[1], channel[2], channel[3]));
        }
    };
    std::vector<const platform::LiveStoryPresentation*> updates;
    if (published.incomplete) {
        // Build shells before restoring their children's properties; the last
        // shell update can have followed the last child update in the stream.
        for (const bool shells : {true, false}) for (const auto& row : published.gui_state) {
            const auto* request = std::get_if<sim::galactic::story::ConsumerRequest>(&row.event.payload);
            const auto* component = request && !request->parameters.empty() ? command_catalog.find(request->parameters.front()) : nullptr;
            if (component && (component->type == data::ui::ComponentType::shell) == shells) updates.push_back(&row);
        }
    } else for (const auto& row : published.events) updates.push_back(&row);
    // EawrTray requests, in call order; a reader that fell behind gets the latest one of each (the feed's state rows).
    for (const auto& row : published.incomplete ? published.gui_state : published.events) {
        const auto* request = std::get_if<sim::galactic::story::ConsumerRequest>(&row.event.payload);
        if (request && request->consumer == sim::galactic::story::Consumer::tray) apply_tray_request(*request);
    }
    const auto apply = [&](const sim::galactic::story::ConsumerRequest& request) {
        if (request.consumer != sim::galactic::story::Consumer::gui || request.parameters.size() < 2) return;
        const auto& name = request.parameters[0];
        const auto* component = command_catalog.find(name);
        if (!component) return;
        if (component->type == data::ui::ComponentType::shell) {
            const bool already_built = find_name(story_dialogs, name) != story_dialogs.end();
            if (!build_story_dialog(*component)) return;
            story_gui_properties.record_shell(request);
            auto found = find_name(story_dialogs, name);
            if (!already_built) story_gui_properties.for_each([&](const auto& saved) { apply_control(found->second, saved); });
            if (const auto visible = galactic_view::story_shell_visibility_effect(request))
                found->second.panel->set_visible(*visible);
            return;
        }
        story_gui_properties.record(request);
        for (auto& [shell_name, surface] : story_dialogs) {
            static_cast<void>(shell_name);
            apply_control(surface, request);
        }
    };
    if (const auto restored = std::exchange(story_gui_restore, std::nullopt)) { // SGC-19: before any call of the new timeline
        for (const auto& request : restored->requests) apply(request);
        for (const auto& name : restored->selected) story_dialog_states.set_selected(name, true);
    }
    for (const auto* update : updates) {
        story_gui_cursor = update->cursor;
        if (const auto* request = std::get_if<sim::galactic::story::ConsumerRequest>(&update->event.payload)) apply(*request);
    }
    story_gui_cursor = std::max(story_gui_cursor, published.through);
    for (auto& [shell_name, surface] : story_dialogs) {
        static_cast<void>(shell_name);
        // Properties and selection are retained while a page is closed. Lay it out on the frame it is shown.
        if (!surface.panel->is_visible()) continue;
        const auto placement = surface.panel->placement();
        for (const auto& [name, control] : surface.controls) {
            const auto* anchor = surface.anchors.find(name);
            if (!anchor) continue;
            const auto rect = presentation::ui::shell_to_screen(anchor->rect, placement);
            // WSU-60: a component with Pixel_Align (the default) draws its quads from whole screen pixels.
            const auto* authored = command_catalog.find(name);
            const bool align = authored && authored->flag(data::ui::Field::pixel_align, true);
            const auto quad = align ? presentation::ui::pixel_aligned(rect) : rect;
            control->set_position(Vector2(static_cast<float>(quad.x), static_cast<float>(quad.y)));
            control->set_size(Vector2(static_cast<float>(rect.width), static_cast<float>(rect.height)));
            if (auto* button = Object::cast_to<EawrHudButton>(control)) {
                button->set_hit_rect(surface.pick_shadowed.contains(name) ? Rect2() : Rect2(Vector2(), button->get_size()));
                // State art keeps its own texture size times the authored Scale, centred on the button (as GHUD-S73): the
                // selection bars reach well beyond the bone's rectangle. A forced press flips the pressed flag by itself, so
                // the flag is compared as well as what was last drawn.
                button->set_special_overlay_pixel_align(align ? std::optional<Vector2>(Vector2(
                    static_cast<float>(rect.x - quad.x), static_cast<float>(rect.y - quad.y))) : std::nullopt);
                const bool selected = story_dialog_states.selected(name);
                const float art_scale = authored && !authored->flag(data::ui::Field::swap_texture)
                    ? authored->number(data::ui::Field::scale).value_or(1.0F) * static_cast<float>(placement.scale) : 0.0F;
                const std::pair<bool, float> wanted{selected, art_scale};
                const auto drawn = surface.drawn_art.find(name);
                if (drawn == surface.drawn_art.end() || drawn->second != wanted || button->is_pressed() != selected) {
                    button->set_order_selected(selected);
                    if (art_scale > 0.0F) button->set_special_overlay_natural_scale(art_scale);
                    surface.drawn_art.insert_or_assign(name, wanted);
                }
            }
            const auto found_label = surface.labels.find(name);
            const auto* component = authored;
            if (found_label == surface.labels.end() || !component) continue;
            auto* label = found_label->second;
            // SGC-17: the command bar's text rule. The face takes the bold request, the authored Scale sizes the glyphs and
            // the line is anchored at the bone origin plus Text_Offset: it starts there (Left_Justified), ends there
            // (Right_Justified) or is centred on it.
            const bool left = component->flag(data::ui::Field::left_justified);
            const bool right = !left && component->flag(data::ui::Field::right_justified);
            label->set_horizontal_alignment(left ? HORIZONTAL_ALIGNMENT_LEFT
                : right ? HORIZONTAL_ALIGNMENT_RIGHT : HORIZONTAL_ALIGNMENT_CENTER);
            // The line is rasterised at its authored point size, bold request included, and the whole cell is then shrunk or
            // grown by the authored Scale, about the anchor.
            configure_command_bar_text(placement, *label, *component, *anchor, false, false);
            // A line at its own size (no Scale) has the original's solid one pixel ring; a scaled one is a shrunk or
            // grown cell and keeps the command bar's drawing.
            if (component->flag(data::ui::Field::text_outline)
                && component->number(data::ui::Field::scale).value_or(1.0F) == 1.0F)
                label->set_ring_font(label->font(), hud_fonts->device_widths(
                    hud_fonts->resolve({label->style().text.face, label->style().text.point_size}, "english"),
                    label->glyph_pixels()));
            const auto colour = component->color(data::ui::Field::text_color)
                .value_or(component->color(data::ui::Field::color).value_or(data::ui::Rgba8{255,255,255,255}));
            label->set_colour(Color(colour.r/255.0F, colour.g/255.0F, colour.b/255.0F, colour.a/255.0F));
            const auto origin = anchor->origin.value_or(assets::Vec2f{
                anchor->rect.x + anchor->rect.width * 0.5F, anchor->rect.y + anchor->rect.height * 0.5F});
            const auto offset = component->vec2(data::ui::Field::text_offset).value_or(data::ui::Vec2{});
            const auto point = presentation::ui::text_anchor({origin.x, origin.y, 0.0F, 0.0F}, {offset.x, offset.y}, placement);
            // Text wider than the button overflows about the anchor.
            const float scale = std::max(0.01F, component->number(data::ui::Field::scale).value_or(1.0F));
            const float width = std::max(static_cast<float>(rect.width), label->get_minimum_size().x * scale);
            label->set_scale(Vector2(scale, scale));
            label->set_size(Vector2(width, static_cast<float>(rect.height)) / scale);
            label->set_position(Vector2(static_cast<float>(point.x - rect.x) - (left ? 0.0F : right ? width : width * 0.5F),
                static_cast<float>(point.y_shift)));
        }
    }
}
} // namespace eawr::presentation::godot_backend
