#include "galactic_mode_internal.hpp"
#include "corruption_hover.hpp"
#include "planet_thumbnails.hpp"
#include "ui/tactical_hud_internal.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/text_server.hpp>
#include <pugixml.hpp>
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <ostream>

using namespace godot;
namespace eawr::presentation::godot_backend {
namespace {
std::string first(const data::ui::CommandBarComponent& component, data::ui::Field field) {
    const auto values = component.list(field);
    return values.empty() ? std::string{} : values.front();
}
bool admitted(const sim::galactic::ObservedCorruptionChoice& row) {
    return row.affordable && row.units_satisfied && row.missions_satisfied && row.planets_satisfied && row.mission_available;
}
bool same_menu(const sim::galactic::CorruptionMenu& a, const sim::galactic::CorruptionMenu& b) {
    if (a.player != b.player || a.actor != b.actor || a.planet != b.planet || a.ability != b.ability
        || a.information_only != b.information_only || a.choices.size() != b.choices.size()) return false;
    return std::equal(a.choices.begin(),a.choices.end(),b.choices.begin(),[](const auto& x,const auto& y) {
        const auto& p = x.prepared.choice; const auto& q = y.prepared.choice;
        const auto& r = p.requirements; const auto& s = q.requirements;
        return x.slot == y.slot && x.affordable == y.affordable && x.units_satisfied == y.units_satisfied
            && x.missions_satisfied == y.missions_satisfied && x.planets_satisfied == y.planets_satisfied
            && x.mission_available == y.mission_available
            && p.type == q.type && p.briefing == q.briefing && p.map == q.map && p.script == q.script
            && p.credits == q.credits && p.mode == q.mode && r.unit_types == s.unit_types
            && r.planet_types == s.planet_types && r.unit_count == s.unit_count
            && r.mission_count == s.mission_count && r.mission_type == s.mission_type;
    });
}
std::string suffix(unsigned slot) { return std::string(1, static_cast<char>('a' + slot - 1)); }
}
bool GalacticMode::State::build_corruption_hud() {
    if (!filesystem || !hud || !hud_fonts) return true;
    if (options.hud_provider && !options.hud_provider->corruption(*this)) return false;
    const auto* shell = command_catalog.find("corruption_shell");
    if (!shell) return true;
    const auto bytes = filesystem->open("data/xml/gameconstants.xml");
    if (!bytes) { failure = core::format_diagnostic(bytes.error()); return false; }
    pugi::xml_document document;
    if (!document.load_buffer(bytes.value().data(), bytes.value().size(), pugi::parse_default | pugi::parse_doctype)) {
        failure = "corruption HUD requires valid GameConstants XML"; return false;
    }
    for (const auto node : document.children()) if (node.type() == pugi::node_doctype) {
        failure = "corruption HUD forbids a document type"; return false;
    }
    std::size_t list{};
    for (const auto tag : {"Corruption_Choice_Icon_Name", "Corruption_Choice_Name", "Corruption_Choice_Benefit",
        "Corruption_Mission_Requirement_Icon_Name", "Corruption_Choice_Encyclopedia"}) {
        std::istringstream stream(document.document_element().child(tag).text().as_string());
        std::string token;
        while (stream >> token) corruption_menu.display[list].push_back(token);
        ++list;
    }
    std::size_t marker{};
    for (const auto tag : {"Corruption_Encyclopedia_Incomplete", "Corruption_Encyclopedia_Complete"}) {
        std::istringstream stream(document.document_element().child(tag).text().as_string());
        stream >> corruption_menu.satisfaction_textures[marker++];
    }
    auto model = assets::load_model(*filesystem, "data/art/models/" + std::string(shell->text(data::ui::Field::model_name)));
    if (!model) { failure = core::format_diagnostic(model.error()); return false; }
    corruption_menu.anchors = data::ui::shell_anchors(model.value()).shell;
    // The authored titles and body text attach to bone-only points, which
    // the mesh-anchor loader intentionally does not turn into rectangles.
    auto player = presentation::animation::Player::create(model.value());
    if (!player) { failure = core::format_diagnostic(player.error()); return false; }
    auto pose = player.value().sample({});
    if (!pose) { failure = core::format_diagnostic(pose.error()); return false; }
    for (std::size_t index = 0; index < model.value().bones.size(); ++index) {
        const auto& name = model.value().bones[index].name;
        const auto* component = command_catalog.find(name);
        if (corruption_menu.anchors.find(name) || !component
            || component->text(data::ui::Field::font_name).empty()) continue;
        const auto& transform = pose.value().bones[index].model_asset;
        data::ui::ShellAnchor anchor;
        anchor.name = name; anchor.alt = data::ui::split_alt(name);
        anchor.rect = {transform[12], transform[13], 0, 0};
        anchor.origin = assets::Vec2f{transform[12], transform[13]};
        corruption_menu.anchors.add(std::move(anchor));
    }
    corruption_menu.blocker = memnew(Control); hud->add_child(corruption_menu.blocker);
    corruption_menu.blocker->set_name("corruption_modal"); corruption_menu.blocker->set_z_index(10);
    corruption_menu.blocker->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    corruption_menu.blocker->set_mouse_filter(Control::MOUSE_FILTER_STOP); corruption_menu.blocker->hide();
    corruption_menu.panel = memnew(EawrTacticalHud); corruption_menu.blocker->add_child(corruption_menu.panel);
    EawrTacticalHud::Setup setup;
    setup.view = presentation::ui::hud_view_model(corruption_menu.anchors, command_catalog,
        presentation::ui::alt_variant(command_faction), presentation::ui::vfs_shell_masks(*filesystem),
        presentation::ui::ShellOrigin::centre);
    const auto look = presentation::ui::hud_shell(corruption_menu.anchors, command_catalog, command_faction);
    for (const auto& mesh : look.meshes) {
        setup.meshes.push_back({mesh.blend, shell_texture(mesh.texture), mesh.triangles, {}, mesh.uv_scroll_rate});
    }
    corruption_menu.panel->setup(std::move(setup), nullptr);
    // WGCH-217: the planet's picture fills the i_planet_image mesh (laid out each frame while the dialog is open).
    corruption_menu.picture = memnew(TextureRect); corruption_menu.panel->add_child(corruption_menu.picture);
    corruption_menu.picture->set_name("corrupt_planet_image");
    corruption_menu.picture->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    corruption_menu.picture->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
    corruption_menu.picture->set_stretch_mode(TextureRect::STRETCH_KEEP_ASPECT_CENTERED);
    corruption_menu.picture->hide();
    // Choices can share an overlay. Keep only the cut texture, scoped to this
    // dialog so a lower page never populates the ordinary command cache.
    std::map<std::string, Ref<Texture2D>> hovers;
    const auto choice_hover = [&](const std::string& name) {
        auto [it, inserted] = hovers.try_emplace(name);
        if (!inserted) return it->second;
        if (command_atlas && command_textures && command_textures->page_failure().empty()) {
            if (auto lower = galactic_view::corruption_hover_fallback(*filesystem, &command_atlas->directory, name)) {
                const auto slot = presentation::ui::resolve_ui_texture(name, &lower->directory, {});
                UiTextures textures(*lower, *filesystem);
                it->second = textures.texture(slot, 1.0, 1.0);
            }
        }
        if (it->second.is_null()) it->second = command_texture(name);
        return it->second;
    };
    for (const auto& anchor : corruption_menu.anchors.anchors()) {
        const auto* component = command_catalog.find(anchor.name);
        if (!component || !anchor.alt.shown_for(presentation::ui::alt_variant(command_faction))) continue;
        const bool choice = anchor.name.starts_with("corrupt_button_icon_") && anchor.name.size() == 21;
        const bool close = anchor.name == "corrupt_close";
        const bool requirement = anchor.name.starts_with("corrupt_icon_");
        if (choice || close || requirement) {
            auto* button = memnew(EawrHudButton);
            button->set_sounds(*component, [this](const std::string& cue) { if (audio) audio->ui_sound(cue); });
            button->set_name(String::utf8(anchor.name.c_str()));
            if (!close) { button->set_order_icon({},false); button->set_icon_fit(presentation::ui::IconFitMode::contain); }
            button->set_texture_normal(command_texture(first(*component,data::ui::Field::icon_texture_name)));
            // WGCH-218: a choice's mouse-over art is added over its icon (the art has no alpha), lightening it.
            if (choice) button->set_special_overlays(choice_hover(first(*component,data::ui::Field::mouse_over_texture_name)),
                {}, {}, false, true);
            else button->set_texture_hover(command_texture(first(*component,data::ui::Field::mouse_over_texture_name)));
            button->set_texture_pressed(command_texture(first(*component,data::ui::Field::selected_texture_name)));
            button->set_texture_disabled(command_texture(first(*component,data::ui::Field::disabled_texture_name)));
            corruption_menu.panel->add_child(button);
            if (close) { corruption_menu.close = button; button->set_action([this] { close_corruption(); }); }
            else if (choice && anchor.name.back() >= 'a' && anchor.name.back() <= 'c') {
                const auto slot = static_cast<unsigned>(anchor.name.back() - 'a' + 1);
                corruption_menu.choices[slot-1] = button;
                button->set_action([this,slot] { choose_corruption(slot); });
            } else {
                // Passive requirement inspection still owns native hover and
                // pointer input; it never forwards a press to world selection.
                button->set_action([this] { static_cast<void>(map_input.hud_event()); });
            }
            corruption_menu.icons.emplace(anchor.name,button);
        }
        if (component->text(data::ui::Field::font_name).empty()) continue;
        auto* label = memnew(Label); label->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        label->set_name(String::utf8((anchor.name+"_text").c_str()));
        const auto face = hud_fonts->resolve({std::string(component->text(data::ui::Field::font_name)),
            component->integer(data::ui::Field::font_point_size).value_or(0)},"english");
        label->add_theme_font_override("font",hud_fonts->font(face));
        corruption_menu.label_faces.insert_or_assign(anchor.name, face);
        const auto tint = component->color(data::ui::Field::text_color)
            .value_or(component->color(data::ui::Field::color).value_or(data::ui::Rgba8{255,255,255,255}));
        label->add_theme_color_override("font_color",Color(tint.r/255.0F,tint.g/255.0F,tint.b/255.0F,tint.a/255.0F));
        label->set_horizontal_alignment(component->flag(data::ui::Field::left_justified)
            ? HORIZONTAL_ALIGNMENT_LEFT : HORIZONTAL_ALIGNMENT_CENTER);
        // A text component wraps only at an authored width (its Size); the requirement label has none and stays one line.
        if ((anchor.name.starts_with("corrupt_text") || anchor.name.starts_with("corrupt_planet_defiler"))
            && component->vec2(data::ui::Field::size)) label->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
        corruption_menu.panel->add_child(label); corruption_menu.labels.emplace(anchor.name,label);
    }
    return true;
}
void GalacticMode::State::close_corruption() {
    if (!corruption_menu.blocker || !corruption_menu.blocker->is_visible_in_tree()) return;
    static_cast<void>(map_input.hud_event()); corruption_menu.closed = true;
    if (corruption_menu.facts && corruption_menu.facts->preparation)
        corruption_menu.dismissed_preparation = corruption_menu.facts->preparation;
    if (!corruption_menu.fixture && game && corruption_menu.facts && corruption_menu.facts->preparation)
        submit_order(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat},
            sim::galactic::CancelGalacticAbility{corruption_menu.facts->actor, corruption_menu.facts->preparation}, {}});
    if (!corruption_menu.fixture && corruption_menu.facts && corruption_menu.facts->information_only) {
        corruption_menu.information_planet.reset(); corruption_menu.facts.reset(); corruption_menu.publication.reset();
    }
    ++corruption_menu.closes; corruption_menu.blocker->hide();
}
void GalacticMode::State::choose_corruption(unsigned slot) {
    if (!corruption_menu.facts || corruption_menu.facts->information_only || !corruption_menu.enabled || corruption_menu.closed) return;
    const auto& rows = corruption_menu.facts->choices;
    const auto row = std::find_if(rows.begin(),rows.end(),[slot](const auto& value) { return value.slot == slot; });
    if (row == rows.end() || !admitted(*row)) return;
    if (!corruption_menu.fixture) {
        if (!game || !row->live_prepared) return;
        submit_order(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat}, sim::galactic::ExecutePreparedAbility{*row->live_prepared}, {}});
    }
    static_cast<void>(map_input.hud_event()); corruption_menu.accepted_slot = slot;
    if (corruption_menu.facts->preparation) corruption_menu.dismissed_preparation = corruption_menu.facts->preparation;
    ++corruption_menu.choices_accepted; corruption_menu.closed = true; corruption_menu.blocker->hide();
}
void GalacticMode::State::open_corruption_information(const sim::galactic::PlanetId planet) {
    if (!displayed_snapshot || !game || galaxy_modal_open() || !map_input.gates.hud_enabled
        || map_input.gates.tutorial_locked) return;
    const auto icon = corruption_info_icons.find(planet);
    if (icon == corruption_info_icons.end() || !icon->second->is_visible_in_tree()
        || !static_cast<bool>(icon->second->get_meta("information_only", false))
        || !displayed_snapshot->corruption_information(planet)) return;
    static_cast<void>(map_input.hud_event());
    corruption_menu.information_planet = planet;
    corruption_menu.publication.reset(); corruption_menu.closed = false; corruption_menu.notified = false;
    update_corruption_hud();
}
void GalacticMode::State::update_corruption_hud() {
    auto& state = corruption_menu;
    if (!state.blocker || !displayed_snapshot) return;
    const auto publication = state.fixture ? state.fixture : displayed_snapshot;
    const auto* actor_menu = publication->corruption_menu();
    if (!actor_menu || actor_menu->preparation != state.dismissed_preparation)
        state.dismissed_preparation.reset();
    if (state.information_planet && !publication->corruption_information(*state.information_planet)) {
        state.information_planet.reset(); state.facts.reset(); state.publication.reset();
        state.closed = false; state.notified = false;
    }
    const auto menu = [&](const auto& snapshot) {
        return state.information_planet ? snapshot->corruption_information(*state.information_planet) : snapshot->corruption_menu();
    };
    const auto* next = menu(publication);
    const auto* last = state.publication ? menu(state.publication) : nullptr;
    const bool fresh = !state.publication || next != last;
    // #7357: a republished menu with the same facts keeps the dialog as it is and only refreshes the facts a choice sends.
    // Laying the dialog out again used to hide and disable every button for a moment, and a click whose press and release
    // straddled a republication was lost (Close, a choice): the dialog stayed open and no Cancel was sent.
    const bool changed = fresh && (!next || !last || next->preparation != last->preparation || !same_menu(*next, *last));
    if (fresh && !changed && next && state.facts && next->player == galaxy->local.player) state.facts = *next;
    state.publication = publication;
    const bool enabled = map_input.gates.hud_enabled && !map_input.gates.tutorial_locked
        && (state.blocker->is_visible_in_tree() || !galaxy_modal_open());
    if (!changed && state.width == camera.width && state.height == camera.height && enabled == state.enabled) return;
    state.width = camera.width; state.height = camera.height; state.enabled = enabled;
    if (changed) {
        state.publication = publication; ++state.rebuilds;
        const auto* facts = next;
        if (facts && facts->player == galaxy->local.player) {
            if (!state.facts || facts->preparation != state.facts->preparation || facts->player != state.facts->player
                || facts->planet != state.facts->planet || facts->information_only != state.facts->information_only) {
                state.closed = facts->preparation && state.dismissed_preparation == facts->preparation;
                state.notified = false;
            }
            state.facts = *facts;
        } else { state.facts.reset(); state.closed = false; }
    }
    const bool available = state.facts && (state.facts->information_only || !state.facts->choices.empty());
    const bool opening = available && enabled && !state.closed && !state.blocker->is_visible();
    // WGCH-121: opening either dialog emits once, never on a requirement refresh or resize.
    if (opening && !state.notified && !state.fixture && game) {
        state.notified = true;
        submit_order(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat},
            sim::galactic::CorruptionDialogOpened{state.facts->planet}, {}});
        ++state.open_notices_submitted;
        state.blocker->set_meta("open_notices_submitted", static_cast<int64_t>(state.open_notices_submitted));
    }
    state.blocker->set_visible(available && enabled && !state.closed);
    const auto placement = state.panel->placement();
    const auto position = [&](Control* control, std::string_view name) {
        const auto* anchor = state.anchors.find(name); if (!anchor) return;
        const auto rect = presentation::ui::shell_to_screen(anchor->rect,placement);
        control->set_position(Vector2(static_cast<float>(rect.x),static_cast<float>(rect.y)));
        control->set_size(Vector2(static_cast<float>(rect.width),static_cast<float>(rect.height)));
    };
    for (const auto& [name,label] : state.labels) {
        position(label,name); label->set_text({}); label->hide(); label->set_modulate(Color(1.0F,1.0F,1.0F));
        const auto* component = command_catalog.find(name);
        const auto tint = component->color(data::ui::Field::text_color)
            .value_or(component->color(data::ui::Field::color).value_or(data::ui::Rgba8{255,255,255,255}));
        label->add_theme_color_override("font_color", Color(tint.r/255.0F,tint.g/255.0F,tint.b/255.0F,tint.a/255.0F));
        if (name.starts_with("corrupt_text") || name.starts_with("corrupt_planet_defiler")) {
            // Text components author the wrap width in the second Size field;
            // Godot derives the height from the localized paragraph and font.
            const auto size = component->vec2(data::ui::Field::size).value_or(data::ui::Vec2{});
            if (size.y > 0) label->set_size(Vector2(size.y * static_cast<float>(placement.scale), 0));
        }
        // Text_Offset is in the shell's units, y up.
        const auto offset = component->vec2(data::ui::Field::text_offset).value_or(data::ui::Vec2{});
        label->set_position(label->get_position()+Vector2(offset.x,-offset.y)*static_cast<float>(placement.scale));
        // WGCH-215: a requirement count starts at its component's bone plus the text offset (left-justified), centred on the
        // bone's height, which puts it beside the previous slot's icon.
        if (name.starts_with("corrupt_icon_")) if (const auto* anchor = state.anchors.find(name); anchor && anchor->origin) {
            const auto point = presentation::ui::shell_to_screen({anchor->origin->x, anchor->origin->y, 0, 0}, placement);
            label->set_vertical_alignment(VERTICAL_ALIGNMENT_CENTER);
            label->set_position(Vector2(static_cast<float>(point.x) + offset.x * static_cast<float>(placement.scale),
                static_cast<float>(point.y) - label->get_size().y * 0.5F));
        }
        const int pixels = std::max(1,presentation::ui::font_pixel_height(
            component->integer(data::ui::Field::font_point_size).value_or(0),camera.height));
        label->add_theme_font_size_override("font_size",pixels);
        // WGCH-215: the original centres a text's first line on its point: its text cell (the face's GDI cell, the engine's
        // own metrics for a system face) is centred there and later lines follow one cell apart. Hanging the text from the
        // point instead put every title and the "Requirements:" line half a line low, onto the icons below.
        if (const auto face = state.label_faces.find(name); face != state.label_faces.end()
            && label->get_vertical_alignment() == VERTICAL_ALIGNMENT_TOP && name != "corrupt_close") {
            const auto font = label->get_theme_font("font");
            if (font.is_valid()) {
                const float ascent = static_cast<float>(font->get_ascent(pixels));
                const float descent = static_cast<float>(font->get_descent(pixels));
                const auto cell = presentation::ui::gdi_text_cell(hud_fonts->cache(), face->second, pixels);
                const float cell_ascent = cell.ascent > 0 ? static_cast<float>(cell.ascent) : ascent;
                const float cell_height = cell.ascent > 0 ? static_cast<float>(cell.ascent + cell.descent) : ascent + descent;
                label->set_position(label->get_position() + Vector2(0.0F, cell_ascent - ascent - cell_height * 0.5F));
                label->add_theme_constant_override("line_spacing", static_cast<int>(std::lround(cell_height - ascent - descent)));
            }
        }
    }
    // #7357: a button shown again below keeps its visibility and enabled state through the re-layout, so a press in progress
    // still releases into its action; only the buttons this layout does not show are hidden and disabled, at the end.
    std::set<EawrHudButton*> shown;
    struct Settle { std::function<void()> run; ~Settle() { run(); } } settle{[&] {
        for (const auto& [name,button] : state.icons) {
            static_cast<void>(name);
            if (!shown.contains(button)) { button->hide(); button->set_disabled(true); }
        }
    }};
    for (const auto& [name,button] : state.icons) {
        position(button,name); button->set_hit_rect({{},button->get_size()});
        button->set_icon_texture({}); button->set_tooltip_text({});
        button->set_modulate(Color(1.0F,1.0F,1.0F));
    }
    // WGCH-215: the Cancel button's art is its texture at the HUD scale (times the component's Scale), centred on the
    // component's point; the shorter mesh alone takes the pointer, and the caption is centred in the art.
    if (state.close) if (const auto* anchor = state.anchors.find("corrupt_close"); anchor && state.close->get_texture_normal().is_valid()) {
        const auto* component = command_catalog.find("corrupt_close");
        const auto mesh = presentation::ui::shell_to_screen(anchor->rect, placement);
        const auto point = anchor->origin ? presentation::ui::shell_to_screen({anchor->origin->x, anchor->origin->y, 0, 0}, placement)
            : presentation::ui::PixelRect{mesh.x + mesh.width / 2.0, mesh.y + mesh.height / 2.0, 0, 0};
        const float scale = static_cast<float>(placement.scale) * (component ? component->number(data::ui::Field::scale).value_or(1.0F) : 1.0F);
        const Vector2 size = state.close->get_texture_normal()->get_size() * scale;
        const Vector2 corner = Vector2(static_cast<float>(point.x), static_cast<float>(point.y)) - size * 0.5F;
        state.close->set_position(corner); state.close->set_size(size);
        state.close->set_hit_rect(Rect2(Vector2(static_cast<float>(mesh.x), static_cast<float>(mesh.y)) - corner,
            Vector2(static_cast<float>(mesh.width), static_cast<float>(mesh.height))));
        if (const auto label = state.labels.find("corrupt_close"); label != state.labels.end() && component) {
            const auto offset = component->vec2(data::ui::Field::text_offset).value_or(data::ui::Vec2{});
            // The caption's text cell is centred in the art (the engine centres its own, shorter line box).
            float shift = 0.0F;
            const int pixels = std::max(1, presentation::ui::font_pixel_height(
                component->integer(data::ui::Field::font_point_size).value_or(0), camera.height));
            if (const auto face = state.label_faces.find("corrupt_close"); face != state.label_faces.end())
                if (const auto font = label->second->get_theme_font("font"); font.is_valid()) {
                    const auto cell = presentation::ui::gdi_text_cell(hud_fonts->cache(), face->second, pixels);
                    const float ascent = static_cast<float>(font->get_ascent(pixels));
                    const float descent = static_cast<float>(font->get_descent(pixels));
                    if (cell.ascent > 0)
                        shift = static_cast<float>(cell.ascent) - ascent - (static_cast<float>(cell.ascent + cell.descent) - ascent - descent) * 0.5F;
                }
            label->second->set_vertical_alignment(VERTICAL_ALIGNMENT_CENTER);
            label->second->set_position(corner + Vector2(offset.x, -offset.y) * static_cast<float>(placement.scale) + Vector2(0.0F, shift));
            label->second->set_size(size);
        }
    }
    const auto text = [&](const std::string& name, const std::string& value) {
        if (const auto found = state.labels.find(name); found != state.labels.end()) {
            auto* label = found->second;
            label->set_text(String::utf8(value.c_str())); label->set_visible(!value.empty());
            // WGCH-215: a centred text authored on a point (the planet's name) is centred on that point.
            if (label->get_horizontal_alignment() == HORIZONTAL_ALIGNMENT_CENTER && label->get_autowrap_mode() == TextServer::AUTOWRAP_OFF)
                if (const auto* anchor = state.anchors.find(name); anchor && anchor->rect.width <= 1.0F) {
                    const float width = label->get_minimum_size().x;
                    label->set_size(Vector2(width, label->get_size().y));
                    label->set_position(Vector2(label->get_position().x - width * 0.5F, label->get_position().y));
                }
        }
    };
    if (state.close) {
        state.close->show(); shown.insert(state.close);
        // WGCH-121, WGCH-215: the dialog's button is Cancel, whether it was opened by a hero or for information.
        state.close->set_disabled(!enabled); text("corrupt_close",battle_text("TEXT_BUTTON_CANCEL"));
    }
    if (!available) return;
    text("corrupt_planet_title00",battle_text(state.facts->information_only ? "TEXT_PLANETARY_CORRUPTION_INFO" : "TEXT_CORRUPTION_TITLE"));
    text("corrupt_planet_defiler_00", state.facts->information_only ? battle_text("TEXT_CORRUPTION_REQUIRED") : std::string{});
    if (const auto planet = hud_facts.find(state.facts->planet); planet != hud_facts.end())
        text("corrupt_planet_title01",planet->second.display_name);
    const auto display = [&](std::size_t list, sim::galactic::corruption_actions::Type type) {
        const auto ordinal = static_cast<std::size_t>(type);
        return ordinal > 0 && ordinal <= state.display[list].size() ? state.display[list][ordinal-1] : std::string{};
    };
    const auto art = [&](sim::galactic::TypeId type) -> const galactic_view::ProductionArt* {
        const auto name = production_names.find(type); if (name == production_names.end()) return nullptr;
        const auto found = production_art.find(name->second); return found == production_art.end() ? nullptr : &found->second;
    };
    for (const auto& row : state.facts->choices) {
        if (row.slot < 1 || row.slot > 3) continue;
        const auto tail = suffix(row.slot); const auto& choice = row.prepared.choice;
        auto* button = state.choices[row.slot-1]; if (!button) continue;
        // A choice's description is its encyclopedia entry above the dialog (WGCH-216), not a tooltip line.
        button->show(); shown.insert(button); button->set_icon_texture(command_texture(display(0,choice.type)));
        // WGCH-215: a choice the player cannot take (short of credits or of a requirement) is left disabled with its icon
        // greyed; its title keeps its colour, and its price turns red only when the player cannot afford it.
        const bool available = admitted(row);
        button->set_disabled(state.facts->information_only || !enabled || !available || (!state.fixture && !row.live_prepared));
        if (!available) button->set_modulate(Color(0.5F,0.5F,0.5F));
        text("corrupt_title_"+tail,battle_text(display(1,choice.type)));
        text("corrupt_cost_"+tail,"$ "+galactic_view::credit_balance(choice.credits));
        if (const auto cost = state.labels.find("corrupt_cost_"+tail); cost != state.labels.end())
            cost->second->add_theme_color_override("font_color", row.affordable ? Color(1.0F,1.0F,1.0F) : Color(1.0F,0.0F,0.0F));
        // The benefit wraps down the row's text lines; the briefing is the choice's encyclopedia entry, not a row line.
        text("corrupt_text00"+tail,battle_text(display(2,choice.type)));
        text("corrupt_text04"+tail,battle_text("TEXT_CORRUPTION_REQUIREMENT"));
        // WGCH-215: a required mission's icon takes the row's first requirement slot and a required unit's the fifth (the first
        // without a mission); each shows "have/need" in the component after it, white when met and red when not, and the icon
        // greys when not met. Required planets follow in the remaining slots, with "found/1" after the last.
        const auto requirement = [&](unsigned index, const std::string& texture, const std::string& title, unsigned have,
            unsigned need, bool satisfied, bool counted) {
            const auto name_of = [&](unsigned at) { return "corrupt_icon_0" + std::to_string(at) + tail; };
            if (index > 7) return;
            const auto found = state.icons.find(name_of(index)); if (found == state.icons.end()) return;
            found->second->show(); shown.insert(found->second); found->second->set_icon_texture(command_texture(texture));
            found->second->set_tooltip_text(String::utf8(title.c_str()));
            found->second->set_disabled(false);
            found->second->set_modulate(satisfied ? Color(1.0F,1.0F,1.0F) : Color(0.5F,0.5F,0.5F));
            if (!counted || index + 1 > 7) return;
            const auto count = name_of(index + 1);
            text(count, std::to_string(std::min(have, need)) + "/" + std::to_string(need));
            if (const auto label = state.labels.find(count); label != state.labels.end())
                label->second->add_theme_color_override("font_color", satisfied ? Color(1.0F,1.0F,1.0F) : Color(1.0F,0.0F,0.0F));
        };
        const auto& requirements = choice.requirements;
        const auto mission_type = row.live_choice ? row.live_choice->required_mission_type : requirements.mission_type;
        const unsigned mission_count = row.live_choice ? row.live_choice->mission_count : requirements.mission_count;
        const unsigned unit_count = row.live_choice ? row.live_choice->unit_count : requirements.unit_count;
        std::vector<sim::galactic::TypeId> unit_types, planet_types;
        if (row.live_choice) {
            unit_types.assign(row.live_choice->unit_types.begin(), row.live_choice->unit_types.end());
            planet_types.assign(row.live_choice->planet_types.begin(), row.live_choice->planet_types.end());
        } else {
            unit_types.assign(requirements.unit_types.begin(), requirements.unit_types.end());
            planet_types.assign(requirements.planet_types.begin(), requirements.planet_types.end());
        }
        unsigned slot = 0;
        if (mission_count && mission_type != sim::galactic::corruption_actions::Type::none) {
            requirement(0, display(3,mission_type), battle_text(display(1,mission_type)), row.completed_missions, mission_count,
                row.missions_satisfied, true);
            slot = 1;
        }
        const auto unit_type = row.required_unit_type ? row.required_unit_type : unit_types.empty() ? sim::galactic::TypeId{} : unit_types.front();
        if (unit_count && unit_type) if (const auto* value = art(unit_type)) {
            requirement(slot * 4, value->icon, battle_text(value->text), static_cast<unsigned>(row.available_units), unit_count,
                row.units_satisfied, true);
            ++slot;
        }
        if (slot < 2 && !planet_types.empty()) {
            unsigned index = slot * 4;
            for (const auto type : planet_types) if (const auto* value = art(type))
                requirement(index++, value->icon, battle_text(value->text), 0, 1, row.planets_satisfied, false);
            if (index <= 7) {
                const auto count = "corrupt_icon_0" + std::to_string(index) + tail;
                text(count, std::string(row.planets_satisfied ? "1" : "0") + "/1");
                if (const auto label = state.labels.find(count); label != state.labels.end())
                    label->second->add_theme_color_override("font_color", row.planets_satisfied ? Color(1.0F,1.0F,1.0F) : Color(1.0F,0.0F,0.0F));
            }
        }
    }
}
// WGCH-217: the dialog's left panel shows the planet's own galaxy model, turning, on the i_planet_image mesh. The picture is
// requested every frame the dialog is open (the shared thumbnail renderer draws only planets asked for that frame).
void GalacticMode::State::service_corruption_picture() {
    auto& state = corruption_menu;
    if (!state.picture) return;
    const auto* anchor = state.anchors.find("i_planet_image");
    if (!state.facts || !anchor || !state.blocker || !state.blocker->is_visible_in_tree()) { state.picture->hide(); return; }
    const auto rect = presentation::ui::shell_to_screen(anchor->rect, state.panel->placement());
    state.picture->set_position(Vector2(static_cast<float>(rect.x), static_cast<float>(rect.y)));
    state.picture->set_size(Vector2(static_cast<float>(rect.width), static_cast<float>(rect.height)));
    if (!planet_search_thumbnails) planet_search_thumbnails = std::make_unique<PlanetThumbnails>(*this);
    const auto texture = planet_search_thumbnails->thumbnail(state.facts->planet,
        static_cast<std::int32_t>(std::min(rect.width, rect.height)));
    state.picture->set_texture(texture);
    state.picture->set_visible(texture.is_valid());
}
// WGCH-216: while the dialog is open the encyclopedia popup hangs from its i_corrupt_encycl point. A hovered choice shows the
// choice's mission requirement icon and name, then its briefing, or the type's encyclopedia text when it has none.
void GalacticMode::State::service_corruption_encyclopedia(const Control* pointer, const double elapsed) {
    auto& state = corruption_menu;
    constexpr std::uint64_t choice_identity = std::uint64_t{1} << 59;
    unsigned slot{};
    for (unsigned index = 0; index < state.choices.size(); ++index)
        if (state.choices[index] && pointer == state.choices[index] && state.choices[index]->is_visible_in_tree()) slot = index + 1;
    encyclopedia_timing.service(slot ? (choice_identity | slot) : 0, elapsed, true);
    const auto shown = encyclopedia_timing.shown;
    const auto* anchor = state.anchors.find("i_corrupt_encycl");
    const auto shown_slot = static_cast<unsigned>(shown & ~choice_identity);
    const auto row = state.facts ? std::find_if(state.facts->choices.begin(), state.facts->choices.end(),
        [&](const auto& value) { return value.slot == shown_slot; }) : decltype(state.facts->choices.end()){};
    if (!(shown & choice_identity) || !anchor || !battle_text || !state.facts || row == state.facts->choices.end()) {
        encyclopedia_panel->hide(); state.encyclopedia_slot = 0; return;
    }
    if (state.encyclopedia_slot != shown_slot || state.encyclopedia_publication != state.publication
        || state.encyclopedia_width != camera.width || state.encyclopedia_height != camera.height) {
        const auto ordinal = static_cast<std::size_t>(row->prepared.choice.type);
        const auto display = [&](std::size_t list) {
            return ordinal > 0 && ordinal <= state.display[list].size() ? state.display[list][ordinal-1] : std::string{};
        };
        std::string briefing;
        if (row->live_choice) briefing = row->live_choice->briefing;
        else if (const auto key = state.briefing_keys.find(row->prepared.choice.briefing); key != state.briefing_keys.end())
            briefing = key->second;
        presentation::ui::UnitCardLooks looks;
        looks.icon = display(3); looks.name = battle_text(display(1)); looks.icon_scale = 1.0F;
        looks.description = battle_text(briefing.empty() ? display(4) : briefing);
        const auto placement = state.panel->placement();
        const auto point = anchor->origin ? presentation::ui::shell_to_screen({anchor->origin->x, anchor->origin->y, 0, 0}, placement)
            : presentation::ui::shell_to_screen({anchor->rect.x, anchor->rect.y + anchor->rect.height, 0, 0}, placement);
        // The popup is laid out from its bottom-left corner; the dialog's point is its top-left, so lay it out once to learn
        // its height.
        const Rect2 bounds(0, 0, static_cast<float>(camera.width), static_cast<float>(camera.height));
        const Vector2 top_left(static_cast<float>(point.x), static_cast<float>(point.y));
        encyclopedia_panel->update(looks, {}, top_left, command_bar->space(), static_cast<float>(placement.scale), bounds);
        encyclopedia_panel->update(looks, {}, top_left + Vector2(0, encyclopedia_panel->get_size().y), command_bar->space(),
            static_cast<float>(placement.scale), bounds);
        // The next ordinary hover rebuilds the popup's own content.
        encyclopedia_ability = false; encyclopedia_type = 0; encyclopedia_existing_object = false;
        state.encyclopedia_slot = shown_slot; state.encyclopedia_publication = state.publication;
        state.encyclopedia_width = camera.width; state.encyclopedia_height = camera.height;
    }
    encyclopedia_panel->set_z_index(11); // above the dialog
    encyclopedia_panel->set_modulate(Color(1, 1, 1, static_cast<float>(encyclopedia_timing.alpha)));
    encyclopedia_panel->show();
}
void GalacticMode::State::write_corruption_report(std::ostream& output) const {
    using galactic_detail::json;
    using galactic_detail::utf8;
    const auto& state = corruption_menu;
    output << "{\"source\": " << json(state.fixture ? "controlled-observer-snapshot" : "campaign-snapshot")
        << ", \"activation_seam\": \"campaign corruption host\", \"execution_seam\": \"queued corruption command provider\""
        << ", \"briefing_seam\": \"campaign content-ID/text-key resolver\""
        << ", \"requirement_display_seam\": \"campaign content-ID/art resolver and authored pane capacity\""
        << ", \"text_flow_seam\": \"GHUD-C08 retail text overflow; controlled minimal non-overlap fallback\""
        << ", \"active\": " << (state.blocker && state.blocker->is_visible_in_tree() ? "true" : "false")
        << ", \"rebuilds\": " << state.rebuilds << ", \"choices_accepted\": " << state.choices_accepted
        << ", \"closes\": " << state.closes << ", \"open_notices_submitted\": " << state.open_notices_submitted
        << ", \"accepted_slot\": " << (state.accepted_slot ? std::to_string(*state.accepted_slot) : "null")
        << ", \"controls\": [";
    bool comma{};
    for (const auto& [name,button] : state.icons) {
        if (!button->is_visible()) continue;
        const auto rect = button->get_global_rect();
        output << (comma ? ", " : "") << "{\"name\": " << json(name) << ", \"enabled\": " << (!button->is_disabled() ? "true" : "false")
            << ", \"shaded\": " << (button->get_modulate().r < 1.0F ? "true" : "false")
            << ", \"rect\": [" << rect.position.x << ", " << rect.position.y << ", " << rect.size.x << ", " << rect.size.y << "]}";
        comma = true;
    }
    output << "], \"options\": ["; comma = false;
    if (state.facts) for (const auto& row : state.facts->choices) {
        const auto& choice = row.prepared.choice;
        output << (comma ? ", " : "") << "{\"slot\": " << row.slot << ", \"type\": " << static_cast<unsigned>(choice.type)
            << ", \"briefing\": " << choice.briefing << ", \"credits_raw\": " << choice.credits.raw()
            << ", \"affordable\": " << (row.affordable ? "true" : "false") << ", \"units_satisfied\": " << (row.units_satisfied ? "true" : "false")
            << ", \"missions_satisfied\": " << (row.missions_satisfied ? "true" : "false") << ", \"planets_satisfied\": " << (row.planets_satisfied ? "true" : "false")
            << ", \"mission_available\": " << (row.mission_available ? "true" : "false") << "}";
        comma = true;
    }
    output << "], \"labels\": ["; comma = false;
    for (const auto& [name,label] : state.labels) if (label->is_visible()) {
        const auto rect = label->get_global_rect();
        output << (comma ? ", " : "") << "{\"name\": " << json(name) << ", \"text\": " << json(utf8(label->get_text()))
            << ", \"shaded\": " << (label->get_modulate().r < 1.0F ? "true" : "false")
            << ", \"rect\": [" << rect.position.x << ", " << rect.position.y << ", " << rect.size.x << ", " << rect.size.y << "]}";
        comma = true;
    }
    output << "]}";
}
} // namespace eawr::presentation::godot_backend
