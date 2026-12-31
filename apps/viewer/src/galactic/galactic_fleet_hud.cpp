#include <algorithm>
#include <span>
#include "transit_reveal.hpp"
#include "eawr/campaign/forecast_observation.hpp"
#include "transit_marker_pick.hpp"
#include "eawr/data/tag_trace.hpp"
#include <pugixml.hpp>
#include <cmath>
#include <numbers>
#include <cstdlib>
#include <set>
#include "eawr/data/ui/text_database.hpp"
#include <godot_cpp/classes/center_container.hpp>
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/h_box_container.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/panel_container.hpp>
#include <godot_cpp/classes/scroll_container.hpp>
#include <godot_cpp/classes/text_server.hpp>
#include <godot_cpp/classes/v_box_container.hpp>
#include "galactic_mode_internal.hpp"
#include "ground_stack.hpp"
#include "galactic/fleet_popup_title.hpp"
#include "command_bar_scale.hpp"
#include "eawr/sim/galactic/ground_intelligence.hpp"
#include "ui/tactical_hud_internal.hpp"
#include "ui/input_routing.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/fleet_pathfinder.hpp"
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <cmath>
#include <limits>
#include <ostream>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace {
// GHUD-S53: the shell alternate of a destroyed planet.
constexpr std::uint32_t destroyed_planet_terrain_index = 8U;

std::string first(const data::ui::CommandBarComponent& component, data::ui::Field field) {
    const auto values = component.list(field);
    return values.empty() ? std::string{} : values.front();
}
}

Ref<Texture2D> GalacticMode::State::fleet_faction_texture(const galactic_view::PlayerId owner, const bool galaxy_overview, const bool hover) {
    const auto name = fleet_faction_icon_name(owner, galaxy_overview, hover);
    return name.empty() ? Ref<Texture2D>{} : command_texture(name);
}

// The texture name of a player's faction emblem: the one table both the fleet buttons and the income panel read.
std::string GalacticMode::State::fleet_faction_icon_name(const galactic_view::PlayerId owner, const bool galaxy_overview, const bool hover) const {
    const auto player = std::find_if(metadata.players.begin(), metadata.players.end(),
        [owner](const auto& row) { return row.id == owner; });
    if (player == metadata.players.end()) return {};
    const auto faction = presentation::ui::hud_faction_from(player->faction);
    if (!faction) return {};
    const auto* component = command_catalog.find(galaxy_overview ? "g_planet_fleet" : "q1_fleet");
    if (!component) return {};
    const auto icons = component->list(hover ? data::ui::Field::mouse_over_texture_name : data::ui::Field::icon_alternate_texture_name);
    std::size_t index = *faction == presentation::ui::HudFaction::empire ? 1
        : *faction == presentation::ui::HudFaction::rebel ? 0 : 2;
    // FoC Config.meg DATA/XML/COMMANDBARCOMPONENTS.XML q1_fleet:
    // i_icon_rebels_big, i_icon_empire_big, i_icon_pirates_big, rebel raid.
    // g_planet_fleet: encyclopedia rebel, empire, pirates, underworld, hutt,
    // raid and death-star symbols. These table orders differ from shell ALT.
    // GHUD-C06: q1_fleet has no Underworld slot; index 2 uses its authored
    // pirates fallback pending a capture of the live FoC Underworld q1 icon.
    // q4's aggregate reuses q1's table; q4_fleet has the same authored entries
    // at indices 0..2 (Rebel/Empire/pirates), without q1's fourth raid entry.
    if (galaxy_overview && *faction == presentation::ui::HudFaction::underworld) index = 3;
    return index < icons.size() ? icons[index] : std::string{};
}

GalacticMode::State::FleetDragSource GalacticMode::State::pathfinder_source(const std::size_t panel) const {
    if (!published_snapshot || !galaxy || panel >= 3 || !shown_panel_cards[panel] || !shown_panel_cards[panel]->local) return {};
    std::vector<std::uint8_t> slots;
    for (std::uint8_t slot = 0; slot < 3; ++slot)
        if (galactic_view::fleet_panel_for_slot(fleet_panels.mode, slot) == panel) slots.push_back(slot);
    const auto found = presentation::ui::fleet_pathfinder(*published_snapshot, galaxy->local.player, selected_planet, slots);
    if (!found) return {};
    auto type = found->member.type;
    const auto actors = published_snapshot->actor_records();
    const auto actor = std::lower_bound(actors.begin(), actors.end(), found->member.id,
        [](const auto& row, auto id) { return row.id < id; });
    if (actor != actors.end() && actor->id == found->member.id && actor->original_type) type = actor->original_type;
    return {found->fleet, {}, static_cast<std::uint8_t>(panel), type, found->member.id};
}

void GalacticMode::State::build_planet_info() {
    const auto* component = command_catalog.find("planet_info");
    if (!component || !fleet_anchors.find("planet_info") || !hud) return;
    const auto text = data::ui::shared_language_text_database(*filesystem, "english");
    const auto get = [&](const char* key) {
        if (!text) return std::string{};
        const auto* entry = text.value()->find(key);
        return entry ? data::ui::to_utf8(entry->value) : std::string{};
    };
    planet_info_texts = {get("TEXT_BUTTON_PLANET_INFO"), get("TEXT_TACTICAL_INFORMATION"), get("TEXT_PLANETARY_ADVANTAGES"),
        get("TEXT_HISTORICAL_REFERENCE"), get("TEXT_PLANET_INFO_WEATHER"), get("TEXT_BUTTON_CLOSE")};
    const auto make_button = [&](const char* name, Node* parent) {
        auto* button = memnew(EawrHudButton);
        button->set_name(name);
        button->set_sounds(*component, [this](const std::string& cue) { if (audio) audio->ui_sound(cue); });
        button->set_texture_normal(command_texture(galactic_view::command_bar_text_button_face(*component)));
        button->set_texture_hover(command_texture(first(*component, data::ui::Field::mouse_over_texture_name)));
        button->set_order_icon({}, false);
        parent->add_child(button);
        return button;
    };
    planet_info_button = make_button("planet_info", fleet_organize);
    planet_info_button->set_action([this] {
        if (!map_input.hud_event() || !map_input.gates.world_allowed()) return;
        open_planet_info();
    });
    planet_info_caption = memnew(EawrHudText);
    planet_info_caption->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    planet_info_button->add_child(planet_info_caption);

    // The dialog: a dimmed full-screen blocker with a centred panel (no retail frame art is captured, GHUD-C04).
    // PLACEHOLDER: this dialog uses the default Godot theme until the retail dialog art is captured (GHUD-C04).
    planet_info_dialog = memnew(Control);
    planet_info_dialog->set_name("planet_info_dialog");
    planet_info_dialog->set_mouse_filter(Control::MOUSE_FILTER_STOP);
    planet_info_dialog->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    planet_info_dialog->set_z_index(50);
    hud->add_child(planet_info_dialog);
    auto* dim = memnew(ColorRect);
    dim->set_color(Color(0, 0, 0, 0.8F));
    dim->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    dim->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    planet_info_dialog->add_child(dim);
    // The panel is sized explicitly (a container would shrink it to its smallest child, #5854).
    auto* panel = memnew(PanelContainer);
    planet_info_panel = panel;
    panel->set_name("panel");
    const auto layout = galactic_view::planet_info_layout(static_cast<float>(camera.width), static_cast<float>(camera.height));
    panel->set_size({layout.panel_width, layout.panel_height});
    panel->set_position({layout.panel_x, layout.panel_y});
    planet_info_dialog->add_child(panel);
    auto* column = memnew(VBoxContainer);
    column->set_name("column");
    panel->add_child(column);
    planet_info_title = memnew(Label);
    planet_info_title->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_CENTER);
    column->add_child(planet_info_title);
    auto* scroll = memnew(ScrollContainer);
    scroll->set_name("scroll");
    scroll->set_mouse_filter(Control::MOUSE_FILTER_PASS);
    scroll->set_horizontal_scroll_mode(ScrollContainer::SCROLL_MODE_DISABLED);
    scroll->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    scroll->set_v_size_flags(Control::SIZE_EXPAND_FILL);
    column->add_child(scroll);
    planet_info_content = memnew(VBoxContainer);
    planet_info_content->set_h_size_flags(Control::SIZE_EXPAND_FILL);
    scroll->add_child(planet_info_content);
    auto* close = make_button("planet_info_close", column);
    close->set_custom_minimum_size(Vector2(layout.close_width, layout.close_height));
    close->set_h_size_flags(Control::SIZE_SHRINK_CENTER);
    // The button never had a hit rectangle, so the press was ignored (#5854).
    close->set_hit_rect({{}, {layout.close_width, layout.close_height}});
    auto* close_caption = memnew(Label);
    close_caption->set_text(String::utf8(planet_info_texts[5].c_str()).to_upper());
    close_caption->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    close_caption->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    close_caption->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_CENTER);
    close_caption->set_vertical_alignment(VERTICAL_ALIGNMENT_CENTER);
    close->add_child(close_caption);
    close->set_action([this] { close_planet_info(); });
    planet_info_dialog->hide();
}

void GalacticMode::State::open_planet_info() {
    if (!planet_info_dialog || !galaxy) return;
    const auto planet = std::find_if(galaxy->planets.begin(), galaxy->planets.end(),
        [this](const auto& row) { return row.id == selected_planet; });
    if (planet == galaxy->planets.end()) return;
    const auto layout = galactic_view::planet_info_layout(static_cast<float>(camera.width), static_cast<float>(camera.height));
    planet_info_panel->set_size({layout.panel_width, layout.panel_height});
    planet_info_panel->set_position({layout.panel_x, layout.panel_y});
    planet_info_planet = planet->id;
    // The captured title is "Planet Info <name>" (GHUD-R45), with the localized display name like the planet HUD.
    const auto facts = hud_facts.find(planet->id);
    planet_info_title->set_text(String::utf8(galactic_view::planet_info_title(planet_info_texts[0],
        facts == hud_facts.end() ? nullptr : &facts->second).c_str()));
    while (planet_info_content->get_child_count() > 0) {
        auto* child = planet_info_content->get_child(0);
        planet_info_content->remove_child(child);
        child->queue_free();
    }
    const Color heading_colour(1.0F, 0.85F, 0.3F);
    const auto section = [&](const std::string& heading, const std::string& body) {
        if (body.empty()) return;
        if (!heading.empty()) {
            auto* head = memnew(Label);
            head->set_text(String::utf8(heading.c_str()));
            head->add_theme_color_override("font_color", heading_colour);
            planet_info_content->add_child(head);
        }
        auto* label = memnew(Label);
        label->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
        label->set_h_size_flags(Control::SIZE_EXPAND_FILL);
        label->set_text(String::utf8(body.c_str()));
        planet_info_content->add_child(label);
    };
    section(planet_info_texts[1], planet->info.tactical);
    section(planet_info_texts[2], planet->info.advantage);
    section(planet_info_texts[3], planet->info.history);
    // Weather: icon and name, then the planet's own weather description.
    if (!planet->weather.icon.empty() || !planet->weather.name.empty()) {
        auto* row = memnew(HBoxContainer);
        planet_info_content->add_child(row);
        if (const auto art = command_texture(galactic_view::planet_info_weather_picture(planet->weather.icon)); art.is_valid()) {
            auto* icon = memnew(TextureRect);
            icon->set_texture(art);
            // #6756: the dialog's weather picture is a picture gadget of a fixed 128 x 128 slot in the 975 x 718
            // dialog: the art is stretched to it, whatever its own size (a mod may author a full loading picture).
            const float slot = 128.0F * layout.panel_width / 975.0F;
            icon->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
            icon->set_stretch_mode(TextureRect::STRETCH_SCALE);
            icon->set_custom_minimum_size(Vector2(slot, slot));
            row->add_child(icon);
        }
        auto* head = memnew(Label);
        head->set_text(String::utf8((planet_info_texts[4] + planet->weather.name).c_str()));
        head->add_theme_color_override("font_color", heading_colour);
        row->add_child(head);
    }
    section({}, planet->info.weather);
    section({}, planet->info.population);
    section({}, planet->info.terrain);
    section({}, planet->info.wildlife);
    planet_info_dialog->show();
}

void GalacticMode::State::close_planet_info() {
    if (planet_info_dialog) planet_info_dialog->hide();
    planet_info_planet = 0;
}

void GalacticMode::State::update_planet_info(const presentation::ui::ShellPlacement& placement) {
    if (!planet_info_button) return;
    const auto* anchor = fleet_anchors.find("planet_info");
    const auto* component = command_catalog.find("planet_info");
    if (!anchor || !component) { planet_info_button->hide(); return; }
    const auto art = planet_info_button->get_texture_normal();
    if (art.is_null()) { planet_info_button->hide(); return; }
    const auto face = galactic_view::button_face_rect(*anchor, static_cast<float>(art->get_width()),
        static_cast<float>(art->get_height()), galactic_view::command_bar_component_scale(*component, 1.0F));
    const auto pixels = presentation::ui::shell_to_screen(face, placement);
    // #8369: the authored Scale hides the button and its caption together (Scale 0.001 leaves no pixel of either).
    const bool collapsed = galactic_view::button_face_collapsed(
        {static_cast<float>(pixels.x), static_cast<float>(pixels.y), static_cast<float>(pixels.width), static_cast<float>(pixels.height)});
    planet_info_button->set_visible(!collapsed);
    planet_info_button->set_position({static_cast<float>(pixels.x), static_cast<float>(pixels.y)});
    planet_info_button->set_size({static_cast<float>(pixels.width), static_cast<float>(pixels.height)});
    planet_info_button->set_hit_rect({{}, planet_info_button->get_size()});
    planet_info_button->set_disabled(!map_input.gates.hud_enabled || map_input.gates.tutorial_locked);
    planet_info_caption->set_position({});
    planet_info_caption->set_size(planet_info_button->get_size());
    const auto caption = String::utf8(planet_info_texts[0].c_str()).to_upper();
    if (planet_info_caption->get_text() != caption) planet_info_caption->set_text(caption);
    configure_command_bar_text(placement, *planet_info_caption, *component, *anchor, false, true);
    const auto tint = component->color(data::ui::Field::text_color).value_or(data::ui::Rgba8{255, 255, 255, 255});
    planet_info_caption->set_colour(Color(tint.r / 255.0F, tint.g / 255.0F, tint.b / 255.0F, tint.a / 255.0F));
    planet_info_caption->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_CENTER);
    // The dialog belongs to the focused planet: leaving focus or changing the selection closes it.
    if (planet_info_dialog && planet_info_dialog->is_visible()
        && (seat_flight().state() != galactic_view::CameraState::focused || selected_planet != planet_info_planet))
        close_planet_info();
}

bool GalacticMode::State::build_fleet_hud() {
    const auto* shell = command_catalog.find("i_main_organize");
    if (!shell) return true; // Optional authored surface; no fabricated placement.
    auto loaded = data::ui::load_shell_anchors(*filesystem, shell->text(data::ui::Field::model_name));
    if (!loaded) { failure = core::format_diagnostic(loaded.error()); return false; }
    fleet_anchors = std::move(loaded).value().shell;
    // GHUD-S98: focused text buttons can be attached to bones without meshes.
    // Their face supplies their size, while the model supplies their centre.
    for (const auto* name : {"advanced_planetary", "planet_info"}) {
        if (fleet_anchors.find(name)) continue;
        const auto* bone = fleet_anchors.find_bone(name);
        const auto* component = command_catalog.find(name);
        if (!bone || !component) continue;
        const auto art = command_texture(galactic_view::command_bar_text_button_face(*component));
        if (art.is_null()) continue;
        fleet_anchors.add(galactic_view::bone_button_anchor(*bone, static_cast<float>(art->get_width()),
            static_cast<float>(art->get_height()), galactic_view::command_bar_component_scale(*component, 1.0F)));
    }
    auto* mask = memnew(EawrUiHitMask);
    mask->set_force_pass_scroll_events(true); // #5085: the organize shell has no wheel action.
    hud->add_child(mask); mask->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    fleet_organize = memnew(EawrTacticalHud); mask->add_child(fleet_organize);
    EawrTacticalHud::Setup setup;
    setup.view = presentation::ui::hud_view_model(fleet_anchors, command_catalog,
        presentation::ui::alt_variant(command_faction), presentation::ui::vfs_shell_masks(*filesystem));
    // The shell's alternate index is the focused planet's terrain index, not the faction (GHUD-S rows).
    const auto look = presentation::ui::hud_shell(fleet_anchors, command_catalog, command_faction, true);
    for (const auto& mesh : look.meshes) {
        setup.meshes.push_back({mesh.blend, shell_texture(mesh.texture, true, look.model), mesh.triangles, mesh.alternate, mesh.uv_scroll_rate});
    }
    fleet_organize->setup(std::move(setup), nullptr);
    mask->set_hit_test([this](double x, double y) {
        return fleet_organize->is_visible_in_tree() && fleet_organize->hit(x, y);
    });
    for (const auto& anchor : fleet_anchors.anchors()) {
        const auto& name = anchor.name;
        if (name.size() < 3 || name[0] != 'q' || name[1] < '1' || name[1] > '4' || name[2] != '_') continue;
        const auto* component = command_catalog.find(name);
        if (!component || name.ends_with("_frame")) continue;
        auto* button = memnew(EawrHudButton);
        button->set_sounds(*component, [this](const std::string& cue) { if (audio) audio->ui_sound(cue); });
        button->set_name(String::utf8(name.c_str()));
        button->set_texture_normal(command_texture(first(*component, data::ui::Field::blank_texture_name)));
        button->set_texture_hover(command_texture(first(*component, data::ui::Field::mouse_over_texture_name)));
        button->set_texture_pressed(command_texture(first(*component, data::ui::Field::selected_texture_name)));
        button->set_order_icon({}, false);
        const auto* text_style = name.ends_with("_fleet")
            ? command_catalog.find("text_fleet" + std::string(1, name[1])) : component;
        // GHUD-C06: q4 has no authored text_fleet4; reuse the existing fleet
        // count font pending enemy-count label qualification, never point-size 0.
        if (!text_style && name == "q4_fleet") text_style = command_catalog.find("text_fleet1");
        if (!text_style) text_style = component;
        const auto face = hud_fonts->resolve({std::string(text_style->text(data::ui::Field::font_name)),
            text_style->integer(data::ui::Field::font_point_size).value_or(0)}, "english");
        const auto tint = text_style->color(data::ui::Field::text_color).value_or(data::ui::Rgba8{255,255,255,255});
        if (name.ends_with("_fleet")) {
            // Aggregate labels keep their separate authored text_fleet anchors.
            auto* label = memnew(Label); label->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            button->add_child(label); fleet_counts.emplace(name, label);
            if (name[1] <= '3') {
                // icon_fleet0n Icon_Alternate_Texture_Name[0]: the zoomed stealth mark of an all-stealth card.
                auto* mark = memnew(TextureRect);
                mark->set_name("fleet_stealth_zoomed");
                mark->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
                mark->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
                mark->hide();
                button->add_child(mark);
                fleet_stealth_marks.emplace(name, mark);
            }
            label->add_theme_font_override("font", hud_fonts->font(face));
            label->add_theme_font_size_override("font_size", std::max(1,
                presentation::ui::font_pixel_height(face.point_size, camera.height)));
            label->add_theme_color_override("font_color", Color(tint.r / 255.0F, tint.g / 255.0F, tint.b / 255.0F, tint.a / 255.0F));
            label->add_theme_constant_override("outline_size", text_style->flag(data::ui::Field::text_outline) ? 1 : 0);
        } else {
            FleetCellResources resources;
            resources.face = face;
            resources.text.font = hud_fonts->font(face);
            resources.text.top = resources.text.bottom = Color(tint.r / 255.0F, tint.g / 255.0F, tint.b / 255.0F, tint.a / 255.0F);
            resources.text.outline = text_style->flag(data::ui::Field::text_outline);
            resources.text.emboss = text_style->flag(data::ui::Field::text_emboss);
            // GHUDL-22: the selected and mouse-over brackets are added over the cell; their art has no alpha, so only its colour
            // counts (an opaque copy, the shared texture unchanged).
            const auto opaque = [](const Ref<Texture2D>& texture) -> Ref<Texture2D> {
                if (texture.is_null()) return texture;
                auto image = texture->get_image();
                if (image.is_null()) return texture;
                image->convert(Image::FORMAT_RGB8);
                return ImageTexture::create_from_image(image);
            };
            resources.normal = button->get_texture_normal(); resources.pressed = opaque(button->get_texture_pressed());
            resources.disabled = command_texture(first(*component, data::ui::Field::disabled_texture_name));
            for (const auto& texture : component->list(data::ui::Field::mouse_over_texture_name))
                resources.hover.push_back(opaque(command_texture(texture)));
            fleet_cell_resources.emplace(name, std::move(resources));
            button->set_portrait_cell_enabled(true);
        }
        button->set_action([this, name] {
            if (!map_input.hud_event() || !map_input.gates.world_allowed()) return;
            const std::size_t slot = static_cast<std::size_t>(name[1] - '1');
            if (name.ends_with("_0000")) {
                const auto picked = pathfinder_source(slot);
                if (picked.member) { selected_fleet = picked.fleet; selected_fleet_member = picked.member; update_fleet_hud(); }
                return;
            }
            // Cells act on their panel's card; the aggregate icons keep the local slot / other-owner cards.
            const sim::galactic::ObservedFleet* card = name.ends_with("_fleet") ? shown_fleet_cards[slot] : slot < 3 ? shown_panel_cards[slot] : nullptr;
            // The other owner's panel is read-only: its ships cannot be selected or given orders.
            if (card && !card->local && !name.ends_with("_fleet")) return;
            if (!card) return;
            selected_fleet = card->fleet.value_or(0); selected_fleet_member = 0;
            if (!name.ends_with("_fleet") && slot < 3) {
                const auto& buttons = fleet_group_buttons[slot];
                const auto found = std::find(buttons.begin(), buttons.end(), name);
                const auto cell = static_cast<std::size_t>(found - buttons.begin());
                const auto& owners = fleet_cell_layouts[slot].owners;
                if (cell >= owners.size() || !owners[cell]) return;
                const auto index = *owners[cell];
                if (index >= card->groups.size() || !card->groups[index].representative) return;
                selected_fleet_member = *card->groups[index].representative;
                // A merged slot card binds the group's own fleet.
                selected_fleet = card->groups[index].fleet.value_or(selected_fleet);
            }
            update_fleet_hud(); // Presentation selection only; S08 owns drag/move.
        });
        fleet_organize->add_child(button); fleet_buttons.emplace(name, button);
        if (name[1] <= '3' && name.ends_with("_fleet")) {
            attach_fleet_drag(button, name, [this, name, button] {
                if (!button->is_visible_in_tree() || button->is_disabled()) return FleetDragSource{};
                const auto* card = shown_fleet_cards[static_cast<std::size_t>(name[1] - '1')];
                // #3072: the whole card moves all its slot's fleets as one stack.
                if (!card || !card->local || !card->orbit_slot) return FleetDragSource{};
                return FleetDragSource{card->fleet.value_or(0), {*card->orbit_slot}, {}, {}};
            });
        }
        if (!name.ends_with("_fleet") && name[1] <= '3') {
            fleet_group_buttons[static_cast<std::size_t>(name[1] - '1')].push_back(name);
            attach_fleet_drag(button, name, [this, name, button] {
                if (!button->is_visible_in_tree() || button->is_disabled()) return FleetDragSource{};
                const auto slot = static_cast<std::size_t>(name[1] - '1');
                if (name.ends_with("_0000")) return pathfinder_source(slot);
                const auto* card = shown_panel_cards[slot];
                if (!card || !card->local || !card->fleet) return FleetDragSource{};
                const auto& names = fleet_group_buttons[slot];
                const auto cell = static_cast<std::size_t>(std::find(names.begin(), names.end(), name) - names.begin());
                const auto& owners = fleet_cell_layouts[slot].owners;
                if (cell >= owners.size() || !owners[cell]) return FleetDragSource{};
                const auto index = *owners[cell];
                // GHUD-S86: a panel icon binds one admitted unit, distinct from
                // the card header and galaxy stack's whole-fleet drag.
                if (index >= card->groups.size() || !card->groups[index].representative) return FleetDragSource{};
                auto slots = card->orbit_slot ? std::vector<std::uint8_t>{*card->orbit_slot} : std::vector<std::uint8_t>{};
                return FleetDragSource{card->groups[index].fleet.value_or(*card->fleet), std::move(slots),
                    static_cast<std::uint8_t>(slot), card->groups[index].type, *card->groups[index].representative};
            });
        }
    }
    // GHUD-R43: the leading selector has its own snapshot binding, outside ordinary packing.
    for (auto& slots : fleet_group_buttons) {
        std::sort(slots.begin(), slots.end());
        slots.erase(std::remove_if(slots.begin(), slots.end(), [](const auto& name) { return name.ends_with("_0000"); }), slots.end());
    }
    // WGUI-175: TEXT_FLEET_PANE_n captions in the authored text_fleet1..3 style, placed on each panel's frame (the
    // shell's Text_Fleet bones carry no mesh anchor); hidden with the shell.
    for (std::size_t panel = 0; panel < fleet_captions.size(); ++panel) {
        const std::string name = "text_fleet" + std::to_string(panel + 1);
        if (!fleet_anchors.find("q" + std::to_string(panel + 1) + "_frame") || !command_catalog.find(name)) continue;
        auto* label = memnew(EawrHudText);
        label->set_name(String::utf8(("fleet_caption_" + std::to_string(panel + 1)).c_str()));
        label->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        fleet_organize->add_child(label);
        fleet_captions[panel] = label;
    }
    if (const auto* component = command_catalog.find("advanced_planetary"); component && fleet_anchors.find("advanced_planetary")) {
        // H033/H034: the focused view's way into the advanced planetary map (the same command as the wheel).
        auto* button = memnew(EawrHudButton);
        button->set_name("advanced_planetary");
        button->set_sounds(*component, [this](const std::string& cue) { if (audio) audio->ui_sound(cue); });
        // A text button's face is its Blank texture, or its Icon texture when the data authors only that one (the
        // planet_info button here does the same): the data decides, no name is special.
        button->set_texture_normal(command_texture(galactic_view::command_bar_text_button_face(*component)));
        button->set_texture_hover(command_texture(first(*component, data::ui::Field::mouse_over_texture_name)));
        button->set_order_icon({}, false);
        button->set_action([this] {
            if (!map_input.hud_event() || !map_input.gates.world_allowed()) return;
            static_cast<void>(request_hud_zoom(true));
        });
        fleet_organize->add_child(button);
        advanced_open_button = button;
    }
    build_planet_info();
    fleet_organize->hide();
    build_fleet_drag_receiver();
    build_fleet_stack_popup();
    return true;
}

// GHUD-S87: save every currently displayed local unit's resolved cell, including
// untouched automatic groups, without changing authoritative membership.
std::map<galactic_view::ObjectId, std::int64_t> GalacticMode::State::fleet_order_for_save() const {
    auto result = fleet_gui_indices;
    if (!displayed_snapshot || !galaxy) return result;
    const auto actors = displayed_snapshot->actor_records();
    for (const auto& fleet : displayed_snapshot->fleets()) {
        if (fleet.owner != galaxy->local.player || fleet.orbit != selected_planet || fleet.orbit_slot >= shown_panel_cards.size()) continue;
        // WGUI-175: with another owner aware here, slots 0 and 2 both list in panel 3.
        const auto panel = galactic_view::fleet_panel_for_slot(fleet_panels.mode, fleet.orbit_slot);
        const auto* card = shown_panel_cards[panel];
        if (!card || !card->local) continue;
        const auto& layout = fleet_cell_layouts[panel];
        for (const auto& member : fleet.members) {
            const auto actor = std::lower_bound(actors.begin(), actors.end(), member.id,
                [](const auto& row, auto key) { return row.id < key; });
            const auto type = actor != actors.end() && actor->id == member.id && actor->original_type
                ? actor->original_type : member.type;
            // GHUD-S105: save the resolved stack cell even for members with stale or absent hints.
            for (std::size_t group = 0; group < card->groups.size() && group < layout.groups.size(); ++group)
                if (card->groups[group].type == type && layout.groups[group]) {
                    result[member.id] = static_cast<std::int64_t>(layout.groups[group]->cell); break;
                }
        }
    }
    return result;
}

// WGUI-166: hovering a stack icon opens the shared fleet encyclopedia popup
// after its authored delay, using observer-filtered contents.
void GalacticMode::State::build_fleet_stack_popup() {
    if (!hud_fonts || !command_bar) return;
    EawrUnitCards::Setup setup;
    std::vector<core::Diagnostic> diagnostics;
    fill_encyclopedia_popup(setup, command_catalog, *filesystem, *hud_fonts, "english", nullptr, diagnostics);
    setup.texture = [this](const std::string& name) { return command_texture(name); };
    setup.name = [](const std::string&) { return String(); };
    setup.encyclopedia = [](const std::string&) { return presentation::ui::UnitCardLooks{}; };
    setup.placement = [this] { return command_bar->placement(); };
    setup.space = [this] { return command_bar->space(); };
    fleet_popup = memnew(EawrUnitCards);
    fleet_popup->set_name("FleetStackEncyclopedia");
    fleet_popup->set_z_index(galactic_view::hud_layer::hover_card);
    hud->add_child(fleet_popup);
    fleet_popup->setup(std::move(setup));
}

// The hovered icon's encyclopedia content: the owner side's fleet name, the
// stack with its best ship, the population of the listed units and one cell
// per listed type. A count-only cell shows the unknown-unit picture and names no type (GHUD-S104).
presentation::ui::UnitCardLooks GalacticMode::State::fleet_stack_looks(const FleetStackBadge& badge) {
    presentation::ui::UnitCardLooks looks;
    const auto art_of = [this](const std::optional<sim::galactic::TypeId>& type) -> const galactic_view::ProductionArt* {
        if (!type) return nullptr;
        const auto name = production_names.find(*type);
        if (name == production_names.end()) return nullptr;
        const auto art = production_art.find(name->second);
        return art == production_art.end() ? nullptr : &art->second;
    };
    // WGUI-166 and the project rule of #8396: the owner side's fleet name. A faction outside the stock sides is named by its
    // own display name, never as the enemy; an owner with no faction record keeps the stock pirate wording.
    std::string_view faction, display_name;
    std::string display;
    if (content) if (const auto owner = content->factions.find(badge.owner); owner != content->factions.end()) {
        faction = owner->second.faction;
        display = faction_display_name(badge.owner);
        display_name = display;
        if (const auto tint = owner_display_colour(badge.owner)) looks.icon_back_tint = data::ui::Rgba8{
            static_cast<std::uint8_t>(std::lround(std::clamp(tint->r, 0.0F, 1.0F) * 255.0F)),
            static_cast<std::uint8_t>(std::lround(std::clamp(tint->g, 0.0F, 1.0F) * 255.0F)),
            static_cast<std::uint8_t>(std::lround(std::clamp(tint->b, 0.0F, 1.0F) * 255.0F)), 255};
    }
    looks.name = galactic_view::fleet_popup_title(faction, content ? content->side_names : presentation::ui::SideNames{},
        display_name, badge.ground_planet, battle_text);
    // WGUI-92/166: an all-stealth fleet adds the first authored Tooltip_Text key of icon_fleet01.
    if (badge.stealth) if (const auto* tip = command_catalog.find("icon_fleet01")) {
        const auto keys = tip->list(data::ui::Field::tooltip_text);
        if (!keys.empty()) looks.description = battle_text(keys.front());
    }
    if (const auto* art = art_of(badge.best)) looks.icon = art->icon;
    if (const auto* style = command_catalog.find(badge.ground_planet ? "g_planet_land_forces" : "g_planet_fleet")) {
        const auto stacks = style->list(data::ui::Field::blank_texture_name);
        if (!stacks.empty()) looks.icon_back = stacks[std::min(badge.texture, stacks.size() - 1)];
        looks.icon_scale = style->vec2(data::ui::Field::size).value_or(data::ui::Vec2{}).x;
    }
    for (const auto& entry : badge.contents) {
        const auto* art = art_of(entry.type);
        const std::string icon = art ? art->icon : entry.unknown ? std::string(galactic_view::unknown_unit_art(entry.look)) : std::string{};
        // The original names the mark art itself (GHUD-S102); a blank cell carries none.
        looks.cells.push_back({icon, static_cast<std::uint32_t>(entry.count),
            entry.stealth && !icon.empty() ? std::string{"i_icon_stealth.tga"} : std::string{}});
    }
    // The population of the listed units (shared content: negative usage).
    const auto usage = galactic_view::stack_population(badge.contents, [&](const sim::galactic::TypeId type) -> std::optional<std::int64_t> {
        const auto* art = art_of(type);
        return art ? std::optional<std::int64_t>{-art->population} : std::nullopt;
    });
    if (usage > 0) looks.population = -static_cast<std::int32_t>(std::min<std::int64_t>(usage, std::numeric_limits<std::int32_t>::max()));
    // #10014: the debug ID viewer appends `#<id> Fleet (<faction>)` per fleet the stack names (observer-filtered cards only). The
    // gate comes first: with the viewer off nothing below runs. "Fleet" is the master text TEXT_FLEET (the key itself, or no text
    // source, falls back to the English word).
    if (!badge.fleets.empty() && presentation::console::debug_id_shown(debug_id_context(true))) {
        std::vector<presentation::console::DebugIdEntry> entries;
        const std::string owner_name = faction_display_name(badge.owner);
        std::string fleet_word = battle_text ? battle_text("TEXT_FLEET") : std::string{};
        if (fleet_word.empty() || fleet_word == "TEXT_FLEET") fleet_word = "Fleet";
        for (const auto fleet : badge.fleets) entries.push_back({fleet, fleet_word, owner_name});
        const auto lines = presentation::console::debug_id_lines(debug_id_context(true), entries);
        if (!lines.empty()) looks.description += (looks.description.empty() ? "" : "\n") + lines;
    }
    return looks;
}

sim::galactic::FleetIntelligence GalacticMode::State::popup_fleets(
    const sim::galactic::GalacticSnapshot& snapshot, sim::galactic::PlanetId planet) {
    std::vector<sim::galactic::FleetDisplayVisibility> visibility;
    const auto collect = [&](const auto& rows) {
        for (const auto& row : rows) if (row.planet == planet) visibility.push_back(row);
    };
    if (fleet_visibility_for.get() == &snapshot) collect(fleet_visibility);
    else collect(galactic_view::live_fleet_visibility(snapshot));
    auto display_traits = fleet_display_traits;
    if (snapshot.fleet_control())
        galactic_view::apply_fleet_transport_traits(display_traits, snapshot.fleet_control()->types);
    auto complete = sim::galactic::observed_fleets(snapshot, galaxy->local.player,
        display_traits, std::numeric_limits<std::size_t>::max(), visibility, {}, {}, {}, departing_transports, unknown_unit_lookup());
    if (snapshot.fleet_control())
        galactic_view::apply_local_transport_traits(complete.cards, snapshot.fleets(), snapshot.fleet_control()->types);
    return complete;
}

// Only the display metadata is current. The ticket owns both membership and intel.
void GalacticMode::State::forecast_opposition(galactic_view::BattleDialogView& view, const platform::LiveGameFrame& frame) {
    if (!view.forecast || !view.forecast->observation || !frame.latest || !galaxy ||
        view.forecast->player.owner != galaxy->local.player) return;
    auto display_traits = fleet_display_traits;
    if (frame.latest->fleet_control())
        galactic_view::apply_fleet_transport_traits(display_traits, frame.latest->fleet_control()->types);
    const auto opposition = view.forecast->observation->forecast_opposition(display_traits, unknown_unit_lookup());
    FleetStackBadge badge;
    badge.owner = view.forecast->enemy.owner;
    view.incomplete_intel = opposition.incomplete;
    const auto station_icon = [&](sim::galactic::TypeId type) {
        if (const auto name = production_names.find(type); name != production_names.end()) {
            const auto art = production_art.find(name->second);
            if (art != production_art.end() && !art->second.icon.empty() && art->second.icon != "i_button_temporary.tga"
                && command_texture(art->second.icon).is_valid()) return art->second.icon;
        }
        const auto* pips = command_catalog.find("g_space_level_pips");
        return pips ? std::string(first(*pips, data::ui::Field::icon_alternate_texture_name)) : std::string{};
    };
    for (std::size_t i = 0; i < view.forecast->player.units.size() && i < view.forecast_icons.size(); ++i)
        if (const auto& unit = view.forecast->player.units[i]; unit.station)
            view.forecast_icons[i] = station_icon(unit.type);
    if (opposition.station) view.opposition.push_back({station_icon(opposition.station), 1, false, false, true});
    for (const auto& [type, count] : opposition.buildings) view.opposition.push_back({station_icon(type), count, false, false, true});
    for (const auto& card : opposition.cards) galactic_view::add_stack_contents(badge.contents, card);
    if (badge.contents.empty()) return;
    const auto looks = fleet_stack_looks(badge);
    for (std::size_t i = 0; i < badge.contents.size(); ++i) {
        const auto& item = badge.contents[i];
        const auto name = item.type ? production_names.find(*item.type) : production_names.end();
        const auto art = name == production_names.end() ? battle_result_types.end() : battle_result_types.find(name->second);
        view.opposition.push_back({looks.cells[i].icon, item.count, art != battle_result_types.end() && art->second.hero,
            !item.type});
    }
    if (view.incomplete_intel) view.opposing_population = std::max(0, -looks.population);
}

void GalacticMode::State::service_fleet_stack_popup() {
    if (!fleet_popup) return;
    std::uint64_t hovered{};
    const FleetStackBadge* shown{};
    fleet_popup_admitted = encyclopedia_admitted() && !dragged_fleet && !dragged_ground_planet;
    auto* pointer = hud->get_viewport()->gui_get_hovered_control();
    if (pointer != fleet_popup_pointer_control) {
        fleet_popup_pointer_control = pointer; // name only on change, no per-frame text
        fleet_popup_pointer = pointer ? galactic_detail::utf8(pointer->get_name()) : std::string{};
    }
    if (fleet_popup_admitted && pointer) {
        for (const auto& [key, badge] : fleet_badges) {
            if (!badge.shown || badge.contents.empty() || !badge.button->is_visible_in_tree()) continue;
            // The icon's drag source (attach_fleet_drag) is a child covering it.
            if (pointer != badge.button && !badge.button->is_ancestor_of(pointer)) continue;
            // Key: planet and icon, never zero (zero means no hover).
            hovered = ((key.first << 2U) | key.second) + 1U; shown = &badge; break;
        }
    }
    // #10304: a fleet marker in transit opens the same card as an orbit stack icon (retail capture: the route line itself shows
    // nothing). The card is the observer's own knowledge only (observed_transit_fleet: own and allied fleets), so a hostile marker
    // stays without one. The key lies above every orbit key ((planet << 2 | icon) + 1) and names the fleet.
    std::optional<FleetStackBadge> transit_badge;
    if (!hovered && fleet_popup_admitted && fleet_publication && galaxy && world_pointer && hud
        && !pointer_over_panel(*hud, *world_pointer) && seat_flight().state() == galactic_view::CameraState::overview) {
        const Vector3 eye(camera.eye[0], camera.eye[1], camera.eye[2]);
        const Vector3 target(camera.target[0], camera.target[1], camera.target[2]);
        const Vector3 forward = (target - eye).normalized();
        const Vector3 right = forward.cross(Vector3(0, 1, 0)).normalized();
        const Vector3 up = right.cross(forward);
        viewer::galactic::TransitPickCamera view;
        view.eye = {eye.x, eye.y, eye.z}; view.forward = {forward.x, forward.y, forward.z};
        view.right = {right.x, right.y, right.z}; view.up = {up.x, up.y, up.z};
        view.tangent = std::tan(camera.vertical_fov_degrees * std::numbers::pi_v<float> / 360.0F);
        view.width = static_cast<float>(camera.width); view.height = static_cast<float>(camera.height);
        view.near_plane = camera.near_plane;
        std::vector<viewer::galactic::TransitPickMarker> markers;
        for (const auto& marker : galaxy->fleets) {
            if (!marker.transit) continue;
            markers.push_back({marker.fleet, galactic_view::render_point(marker.position)});
        }
        const auto picked = viewer::galactic::pick_transit_marker(markers, view, world_pointer->x, world_pointer->y, 24.0F);
        if (picked) {
            hovered = (std::uint64_t{1} << 62U) | *picked;
            if (hovered != fleet_popup_key || fleet_popup_publication != fleet_publication) {
                if (const auto card = sim::galactic::observed_transit_fleet(*fleet_publication, galaxy->local.player, *picked)) {
                    const std::vector<const sim::galactic::ObservedFleet*> cards{&*card};
                    std::size_t textures = 0;
                    if (const auto* style = command_catalog.find("g_planet_fleet"))
                        textures = style->list(data::ui::Field::blank_texture_name).size();
                    const auto icons = galactic_view::fleet_stack_icons(cards, {}, textures, std::nullopt, {},
                        presentation::console::debug_id_shown(debug_id_context(true)));
                    if (!icons.empty()) {
                        FleetStackBadge popup;
                        popup.owner = icons.front().owner; popup.best = icons.front().best; popup.texture = icons.front().texture;
                        popup.contents = icons.front().contents; popup.stealth = icons.front().stealth;
                        popup.fleets = icons.front().fleets;
                        transit_badge = std::move(popup);
                    }
                }
            }
        }
    }
    // #10014: the copy chord copies the first fleet of the hovered icon while the debug ID viewer shows ids.
    const auto note_debug_hover = [this, &hovered] {
        if (hovered && !fleet_popup_debug_fleets.empty() && presentation::console::debug_id_shown(debug_id_context(true)))
            debug_id_hovered = presentation::console::debug_id_clipboard_text(fleet_popup_debug_fleets.front());
    };
    if (hovered == fleet_popup_key && fleet_popup_publication == fleet_publication) { note_debug_hover(); return; }
    fleet_popup_key = hovered; fleet_popup_publication = fleet_publication;
    fleet_popup_debug_fleets.clear();
    std::optional<presentation::ui::UnitCardLooks> looks;
    if (transit_badge) {
        fleet_popup_debug_fleets = transit_badge->fleets;
        if (!transit_badge->contents.empty()) looks = fleet_stack_looks(*transit_badge);
    } else if (shown && shown->ground_planet) {
        looks = fleet_stack_looks(*shown);
    } else if (shown && fleet_publication) {
        // WGUI-166: the encyclopedia lists all admitted types. WGUI-72's
        // focused-grid capacity and individually positioned groups belong to
        // the grid, so reuse the observer filter without those display limits.
        // This work runs only when the hovered icon or publication changes.
        const auto planet = (hovered - 1U) >> 2U;
        auto complete = popup_fleets(*fleet_publication, planet);
        std::vector<const sim::galactic::ObservedFleet*> cards;
        for (const auto& card : complete.cards) if (card.planet == planet) cards.push_back(&card);
        std::optional<sim::galactic::PlayerId> other;
        for (const auto& row : complete.presence)
            if (row.planet == planet && row.owner != galaxy->local.player) { other = row.owner; break; }
        const auto icons = galactic_view::fleet_stack_icons(cards, {}, 0, other, {}, presentation::console::debug_id_shown(debug_id_context(true)));
        for (const auto& icon : icons) {
            if (icon.icon != ((hovered - 1U) & 3U) || icon.owner != shown->owner) continue;
            FleetStackBadge popup;
            popup.owner = shown->owner; popup.best = shown->best; popup.texture = shown->texture;
            popup.contents = icon.contents; popup.stealth = icon.stealth;
            popup.fleets = icon.fleets; fleet_popup_debug_fleets = icon.fleets;
            if (!popup.contents.empty()) looks = fleet_stack_looks(popup);
            break;
        }
    }
    fleet_popup->set_external_hover(hovered, std::move(looks));
    note_debug_hover();
}

// GHUD-S52..54: the organize shell's alternate index is the planet's Zoomed_Terrain_Index (the panel
// land_art_ALT<n> with a matching n shows; none when no panel matches, as in a mod with a larger index).
// A destroyed planet uses the fixed index of GHUD-S53. The panel dims to a quarter alpha while neither the
// ground contents nor the ground count of the planet are known to the local player.
void GalacticMode::State::update_fleet_diorama() {
    std::optional<std::uint32_t> index;
    float alpha = 1.0F;
    if (selected_planet && displayed_snapshot) {
        bool destroyed = false;
        if (displayed_snapshot->control()) {
            const auto& planets = displayed_snapshot->control()->planets;
            const auto row = std::find_if(planets.begin(), planets.end(),
                [this](const auto& value) { return value.planet == selected_planet; });
            destroyed = row != planets.end() && row->destroyed;
        }
        if (destroyed) {
            index = destroyed_planet_terrain_index;
        } else if (content) {
            const auto art = content->art.find(selected_planet);
            if (art != content->art.end()) index = art->second.terrain_index;
        }
        const auto observations = displayed_snapshot->observations();
        const auto seen = std::find_if(observations.begin(), observations.end(), [this](const auto& row) {
            return row.player == galaxy->local.player && row.planet == selected_planet; });
        alpha = seen != observations.end() && (seen->knowledge.ground_contents || seen->knowledge.ground_count)
            ? 1.0F : 0.25F;
    }
    fleet_diorama_alternate = index; fleet_diorama_alpha = alpha;
    fleet_organize->set_alternate(index, alpha);
}

void GalacticMode::State::rebuild_ground_badges() {
    const auto* style = command_catalog.find("g_planet_land_forces");
    if (!style || !displayed_snapshot || !galaxy) return;
    const auto stacks = style->list(data::ui::Field::blank_texture_name);
    const auto displays = sim::galactic::observed_ground_display(*displayed_snapshot, galaxy->local.player,
        [this](sim::galactic::TypeId type) -> std::optional<sim::galactic::GroundDisplayType> {
            const auto name = production_names.find(type);
            if (name == production_names.end()) return {};
            const auto art = production_art.find(name->second);
            if (art == production_art.end()) return {};
            const auto& look = art->second;
            return sim::galactic::GroundDisplayType{galactic_view::stack_health_rank(look.max_health),
                look.named_hero, look.generic_hero, !look.icon.empty(), look.hero_rank};
        });
    const auto roster_index = galactic_view::ground_roster_index(*displayed_snapshot, galaxy->local.player);
    const auto unknown_look = unknown_unit_lookup();
    for (const auto& planet : galaxy->planets) {
        const bool surface_held = !dragged_ground_units.empty()
            || (ground_hud.pressed_object && map_input.box_end);
        const auto icon = galactic_view::ground_drop_stack(*displayed_snapshot, galaxy->local.player,
            planet.id, stacks.size(), dragged_fleet, dragged_stack, surface_held, dragged_members, &roster_index, unknown_look);
        if (!icon || stacks.empty()) continue;
        // GFDH-04 (#8553): while a ground stack is held, an allied empty surface is a receiver only where the stack's path reaches.
        const galactic_view::EmptyReceiverInput receiver{surface_held && dragged_fleet == 0 && icon->count == 0 && icon->texture == 0,
            icon->allied, std::binary_search(fleet_reach_planets.begin(), fleet_reach_planets.end(), planet.id)};
        if (!galactic_view::ground_empty_receiver_shown(receiver)) continue;
        const bool lit = galactic_view::ground_empty_receiver_lit(receiver);
        const auto key = std::pair{planet.id, std::uint8_t{3}};
        auto [entry, inserted] = fleet_badges.try_emplace(key);
        auto& badge = entry->second;
        if (inserted) {
            auto* button = memnew(EawrHudButton);
            button->set_sounds(*style, [this](const std::string& cue) { if (audio) audio->ui_sound(cue); });
            button->set_name(String::utf8(("ground_presence_" + std::to_string(planet.id)).c_str()));
            add_planet_overlay(planet.id, button); badge.button = button;
            badge.ship = memnew(TextureRect);
            badge.ship->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            badge.ship->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
            badge.ship->set_stretch_mode(TextureRect::STRETCH_SCALE);
            button->add_child(badge.ship);
            button->set_action([this, id = planet.id] {
                if (!map_input.hud_event() || map_input.gates.selection_locked || !map_input.gates.world_allowed()) return;
                const auto planets = selection_planets();
                apply_selection(map_input.select(planets, id, seat_flight().state()));
            });
            attach_ground_stack_drag(button, planet.id);
            if (fleet_drag_receiver) hud->move_child(fleet_drag_receiver, hud->get_child_count() - 1);
        }
        // GGS-05: a ground control that appears with a held fleet (unknown enemy ground) is placed at once; the
        // label pass otherwise waits for the next camera or hover change and the target stays unplaced.
        if (inserted || badge.hidden) {
            hud_label_key.reset();
            if (const auto label = planet_label_records.find(planet.id); label != planet_label_records.end())
                label->second.placed = false;
        }
        badge.ground_planet = planet.id; badge.owner = icon->owner; badge.shown = true; badge.hidden = false;
        badge.allied = icon->allied;
        badge.texture = icon->texture; badge.contents = icon->contents;
        const auto hover = style->list(data::ui::Field::mouse_over_texture_name);
        badge.ground_lit = lit;
        badge.button->set_texture_hover((icon->contents_known || lit) && hover.size() > 1 ? command_texture(hover[1]) : Ref<Texture2D>{});
        // GGS-09: image permission is independent of tooltip contents. The
        // projection publishes candidates only, never a hidden payload identity.
        const auto display = std::find_if(displays.begin(), displays.end(),
            [&](const auto& row) { return row.planet == planet.id; });
        const auto best = display == displays.end() ? std::nullopt : display->image(ground_hero_preference);
        badge.best = best;
        if (badge.shown_stack.set(icon->texture)) badge.button->set_texture_normal(command_texture(stacks[icon->texture]));
        if (badge.shown_ship.set(best)) {
            Ref<Texture2D> image;
            if (best) if (const auto name = production_names.find(*best); name != production_names.end())
                if (const auto art = production_art.find(name->second); art != production_art.end()) image = command_texture(art->second.icon);
            badge.ship->set_texture(image);
        }
        const bool owner_changed = badge.shown_owner.set(icon->owner), lit_changed = badge.shown_lit.set(lit);
        if (owner_changed || lit_changed) {
            Color tint(1, 1, 1, 1);
            // Lit: the local player's faction colour at alpha 128/255 (the held-stack empty look), else the owner's.
            const auto colour_owner = lit ? galaxy->local.player : icon->owner;
            if (const auto resolved = owner_display_colour(colour_owner))
                tint = Color(resolved->r, resolved->g, resolved->b, lit ? 128.0F / 255.0F : 1.0F);
            badge.button->set_self_modulate(tint);
        }
        visible_fleet_badges[planet.id].push_back(badge.button);
    }
}

viewer::galactic::StackHealth GalacticMode::State::fleet_stack_health() {
    // #4316: the projection asks for a type's health once per member and per stack icon; the answer comes from the
    // authored art, which does not change, so it is looked up by name once per type.
    return [this](const sim::galactic::TypeId type) -> std::optional<float> {
        if (const auto cached = fleet_health_cache.find(type); cached != fleet_health_cache.end()) return cached->second;
        std::optional<float> value;
        if (const auto name = production_names.find(type); name != production_names.end())
            if (const auto art = production_art.find(name->second); art != production_art.end()) value = art->second.max_health;
        fleet_health_cache.emplace(type, value);
        return value;
    };
}

viewer::galactic::StackHeroPreference GalacticMode::State::fleet_hero_preference() {
    // #6122: the same hero bit that steers the ground badge steers the space fleet image (GHUDL-16, the debug
    // build's best-ship helper): named heroes, and generic heroes with an icon, rank by Ranking_In_Category.
    // #8428: cached per type like the health, from the same never-reassigned authored art.
    return {ground_hero_preference, [this](const sim::galactic::TypeId type) -> std::optional<std::int64_t> {
        if (const auto cached = fleet_hero_rank_cache.find(type); cached != fleet_hero_rank_cache.end()) return cached->second;
        std::optional<std::int64_t> value;
        if (const auto name = production_names.find(type); name != production_names.end())
            if (const auto art = production_art.find(name->second); art != production_art.end()) {
                const auto& look = art->second;
                if (look.named_hero || (look.generic_hero && !look.icon.empty())) value = look.hero_rank;
            }
        fleet_hero_rank_cache.emplace(type, value);
        return value;
    }};
}

sim::galactic::UnknownUnitLookup GalacticMode::State::unknown_unit_lookup() {
    return [this](const sim::galactic::TypeId type) {
        if (const auto cached = unknown_look_cache.find(type); cached != unknown_look_cache.end()) return cached->second;
        sim::galactic::UnknownUnitLook look;
        if (const auto name = production_names.find(type); name != production_names.end())
            if (const auto art = production_art.find(name->second); art != production_art.end()) {
                look.no_icon = art->second.icon.empty();
                // WGUI-73: the original lays the list out from the type's own large picture before it hides it.
                if (!look.no_icon) if (const auto big = command_texture_optional("big_" + art->second.icon); big.is_valid()) {
                    const auto size = big->get_size();
                    look.wide = size.x >= presentation::ui::double_cell_pixels;
                    look.high = size.y >= presentation::ui::double_cell_pixels;
                }
                look.population = std::max(0, -art->second.population);
            }
        unknown_look_cache.emplace(type, look);
        return look;
    };
}

void GalacticMode::State::update_fleet_projection(const std::shared_ptr<const sim::galactic::GalacticSnapshot>& source) {
    const auto measured = measure_zoom(FramePhase::fleet_projection);
    if (fleet_visibility_for != source) {
        if (!fixture_enabled(GalacticHudFixture::Feature::fleet_visibility))
            fleet_visibility = galactic_view::live_fleet_visibility(*source);
        fleet_visibility_for = source;
    }
    if (fleet_indices_pruned_for != source) {
        if (!fleet_gui_indices.empty()) {
            std::set<sim::EntityId> live;
            for (const auto& fleet : source->fleets()) for (const auto& member : fleet.members) live.insert(member.id);
            if (source->fleet_control()) for (const auto& unit : source->fleet_control()->detached_units)
                live.insert(unit.member.id);
            std::erase_if(fleet_gui_indices, [&](const auto& entry) { return !live.contains(entry.first); });
        }
        fleet_indices_pruned_for = source;
    }
    const auto health = fleet_stack_health();
    const auto hero_preference = fleet_hero_preference();
    const std::vector<std::pair<sim::EntityId, std::int64_t>> indices(fleet_gui_indices.begin(), fleet_gui_indices.end());
    auto display_traits = fleet_display_traits;
    if (source->fleet_control())
        galactic_view::apply_fleet_transport_traits(display_traits, source->fleet_control()->types);
    const galactic_view::FleetProjectionInputs inputs{galaxy->local.player, display_traits, fleet_group_buttons[0].size(),
        fleet_visibility,
        [&health](const sim::galactic::TypeId type) -> std::optional<std::uint32_t> { return galactic_view::stack_health_rank(health(type)); },
        indices, hero_preference.rank, departing_transports, ground_hero_preference ? 1U : 0U, unknown_unit_lookup()};
    fleet_projection_cache.update(source, inputs);
    fleet_icon_cache.note(fleet_projection_cache);
    if (options.hud_verify) {
        // Developer verify mode (--eawr-galactic-hud-verify yes): the incremental projection equals a full one.
        ++hud_verify_checks;
        const auto full = galactic_view::project_observed_fleets(*source, inputs);
        if (const auto planet = galactic_view::first_fleet_projection_difference(full, fleet_projection_cache.result())) {
            ++hud_verify_mismatches;
            if (hud_verify_detail.empty()) hud_verify_detail = "fleet projection planet " + std::to_string(*planet);
        }
    }
}

void GalacticMode::State::reset_fleet_projection() {
    shown_fleet_cards.fill(nullptr); // these point into the projection; the next card update fills them again
    fleet_projection_cache.reset();
    fleet_icon_cache.reset();
}

const sim::galactic::FleetIntelligence* GalacticMode::State::project_publication_fleets(
    const std::shared_ptr<const sim::galactic::GalacticSnapshot>& shown) {
    if (!fleet_organize || !galaxy) return nullptr;
    update_fleet_projection(shown);
    // The map keeps a departing transport's fleet that the HUD leaves out; the projections differ only then.
    if (!departing_transports.empty()) return nullptr;
    const auto seat = std::find_if(metadata.seats.begin(), metadata.seats.end(),
        [this](const auto& row) { return row.id == galaxy->local.seat; });
    if (seat == metadata.seats.end() || seat->player != galaxy->local.player) return nullptr;
    return &fleet_projection_cache.result();
}

void GalacticMode::State::rebuild_fleet_projection() {
    fleet_publication = displayed_snapshot;
    // Prunes the presentation indices once per publication; a no-op when the refresh already projected it.
    update_fleet_projection(displayed_snapshot);
    const auto health = fleet_stack_health();
    const auto hero_preference = fleet_hero_preference();
    ++fleet_projection_rebuilds;
    auto icons_timer = measure_zoom(FramePhase::fleet_icons);
    visible_fleet_badges.clear();
    // GHUD-S76: stack icons require a filtered fleet card, never presence
    // alone. Presence still qualifies the mixed orbit-slot layout.
    std::map<galactic_view::ObjectId, std::vector<const sim::galactic::ObservedFleet*>> by_planet;
    for (const auto& card : fleet_intelligence.cards) by_planet[card.planet].push_back(&card);
    // Any aware non-local owner flips the planet to the mixed layout, also
    // when the observer knows only its presence (no card).
    std::map<galactic_view::ObjectId, galactic_view::PlayerId> aware_other;
    for (const auto& row : fleet_intelligence.presence)
        if (row.owner != galaxy->local.player) aware_other.try_emplace(row.planet, row.owner);
    const auto* style = command_catalog.find("g_planet_fleet");
    const auto stacks = style ? style->list(data::ui::Field::blank_texture_name) : std::span<const std::string>{};
    // fleet_stacks.hpp's mixed layout: the same any-other-owner test as fleet_stack_icons.
    mixed_fleet_planets.clear();
    for (const auto& row : aware_other) mixed_fleet_planets.insert(row.first);
    for (const auto& card : fleet_intelligence.cards) if (!card.local) mixed_fleet_planets.insert(card.planet);
    split_fleet_planets.clear();
    for (const auto& [planet, cards] : by_planet)
        if (viewer::galactic::foreign_sides_split(cards)) split_fleet_planets.insert(planet);
    const auto icons_for = [&](const galactic_view::ObjectId planet, const std::vector<const sim::galactic::ObservedFleet*>& cards) {
        const auto other = aware_other.find(planet);
        const auto aware = other == aware_other.end() ? std::nullopt : std::optional{other->second};
        return viewer::galactic::fleet_stack_icons(cards, health, stacks.size(), aware, hero_preference);
    };
    const auto& cached_icons = fleet_icon_cache.update(stacks.size(), by_planet, icons_for);
    if (options.hud_verify) {
        ++hud_verify_checks;
        galactic_view::FleetIconCache::Icons full;
        for (const auto& [planet, cards] : by_planet) full.emplace(planet, icons_for(planet, cards));
        if (full != cached_icons) {
            ++hud_verify_mismatches;
            if (hud_verify_detail.empty()) hud_verify_detail = "fleet stack icons";
        }
    }
    std::vector<std::pair<galactic_view::ObjectId, const viewer::galactic::FleetStackIcon*>> placed;
    for (const auto& [planet, icons] : cached_icons) for (const auto& icon : icons) placed.emplace_back(planet, &icon);
    icons_timer.finish();
    for (auto& [key, badge] : fleet_badges) badge.shown = false;
    { const auto measured = measure_zoom(FramePhase::fleet_ground); rebuild_ground_badges(); }
    const auto badges_timer = measure_zoom(FramePhase::fleet_badges);
    for (const auto& [planet, shown_icon] : placed) {
        const auto& icon = *shown_icon;
        const auto key = std::pair{planet, icon.icon};
        auto [entry, inserted] = fleet_badges.try_emplace(key);
        auto& badge = entry->second;
        if (inserted) {
            auto* button = memnew(EawrHudButton);
            if (const auto* component = command_catalog.find("g_planet_fleet"))
                button->set_sounds(*component, [this](const std::string& cue) { if (audio) audio->ui_sound(cue); });
            button->set_name(String::utf8(("fleet_presence_" + std::to_string(planet) + "_" + std::to_string(icon.icon)).c_str()));
            add_planet_overlay(planet, button); badge.button = button;
            badge.ship = memnew(TextureRect);
            badge.ship->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            badge.ship->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
            badge.ship->set_stretch_mode(TextureRect::STRETCH_SCALE);
            button->add_child(badge.ship);
            badge.stealth_overlay = memnew(TextureRect);
            badge.stealth_overlay->set_name("fleet_stealth_overlay");
            badge.stealth_overlay->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            badge.stealth_overlay->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
            badge.stealth_overlay->set_stretch_mode(TextureRect::STRETCH_SCALE);
            badge.stealth_overlay->hide();
            button->add_child(badge.stealth_overlay);
            // GHUD-S103 (#7401): a click without a drag does nothing, as in the original; the press starts a drag.
            button->set_action([] {});
            attach_fleet_drag(button, "g_planet_fleet", [this, key, button] {
                if (!button->is_visible_in_tree() || button->is_disabled()) return FleetDragSource{};
                const auto found = fleet_badges.find(key);
                if (found == fleet_badges.end() || found->second.owner != galaxy->local.player) return FleetDragSource{};
                // #3072: the stack icon moves every local fleet of the slots it shows.
                auto slots = stack_icon_slots(key.first, key.second);
                if (found->second.fleet) return FleetDragSource{*found->second.fleet, std::move(slots), {}, {}};
                const auto marker = std::find_if(galaxy->fleets.begin(), galaxy->fleets.end(),
                    [&](const auto& value) { return value.planet == key.first && value.owner == found->second.owner; });
                return FleetDragSource{marker != galaxy->fleets.end() ? marker->fleet : 0, std::move(slots), {}, {}};
            });
            // Control picking follows sibling order; the drag-only receiver
            // stays above badges created by later snapshot publications.
            if (fleet_drag_receiver) hud->move_child(fleet_drag_receiver, hud->get_child_count() - 1);
        }
        // #4316: a badge whose stack picture, best ship or owner colour is what it already shows takes no native call.
        badge.owner = icon.owner; badge.fleet = icon.fleet; badge.texture = icon.texture; badge.shown = true;
        badge.hidden = false;
        if (badge.contents != icon.contents) badge.contents = icon.contents;
        badge.best = icon.best;
        badge.stealth = icon.stealth;
        if (badge.shown_stealth.set(icon.stealth)) {
            // WGUI-92: the fleet overlay uses the padded asset; its art positions the badge in the corner.
            badge.stealth_overlay->set_texture(icon.stealth ? command_texture("i_icon_stealth.tga")
                                                          : Ref<Texture2D>{});
        }
        if (badge.shown_stack.set(icon.texture)) badge.button->set_texture_normal(stacks.empty() ? Ref<Texture2D>{}
            : command_texture(stacks[std::min(icon.texture, stacks.size() - 1)]));
        if (badge.shown_ship.set(icon.best)) {
            Ref<Texture2D> ship;
            if (icon.best) if (const auto name = production_names.find(*icon.best); name != production_names.end())
                if (const auto art = production_art.find(name->second); art != production_art.end())
                    ship = command_texture(art->second.icon);
            badge.ship->set_texture(ship);
        }
        if (badge.shown_owner.set(icon.owner)) {
            // Background: the owner faction's colour (debug build stack icon colouring).
            Color tint(1, 1, 1, 1);
            if (const auto resolved = owner_display_colour(icon.owner)) tint = Color(resolved->r, resolved->g, resolved->b, 1.0F);
            badge.button->set_self_modulate(tint);
        }
        visible_fleet_badges[planet].push_back(badge.button);
    }
    // A badge is hidden once when it leaves the projection, not on every publication; the revision tells the label
    // pass that the badge changed under it.
    for (auto& [key, badge] : fleet_badges) {
        if (badge.shown) continue;
        badge.contents.clear();
        if (badge.hidden) continue;
        badge.button->hide(); badge.hidden = true; ++badge.revision;
    }
    const bool selected_live = std::any_of(fleet_intelligence.cards.begin(), fleet_intelligence.cards.end(),
        [&](const auto& row) { return row.planet == selected_planet && sim::galactic::holds_fleet(row, selected_fleet); });
    if (!selected_live) { selected_fleet = 0; selected_fleet_member = 0; }
}

void GalacticMode::State::update_fleet_panel_cards() {
    fleet_view_planet = selected_planet; fleet_view_selection = selected_fleet; fleet_view_member = selected_fleet_member;
    shown_fleet_cards.fill(nullptr); shown_panel_cards.fill(nullptr); shown_enemy_count = 0;
    std::vector<const sim::galactic::ObservedFleet*> at_planet;
    for (const auto& card : fleet_intelligence.cards) if (card.planet == selected_planet) {
        at_planet.push_back(&card);
        if (card.local && card.orbit_slot && *card.orbit_slot < 3) {
            if (!shown_fleet_cards[*card.orbit_slot]) shown_fleet_cards[*card.orbit_slot] = &card;
        } else if (!card.local) {
            // WGUI-29 defines detailed awareness as size knowledge plus
            // nonstealth (allies bypass); contents is a separate predicate.
            // WGUI-42: q4 gathers all nonlocal admitted fleets, including
            // allies; "enemy" is the source panel name, not an alliance filter.
            shown_enemy_count += card.count;
            if (!shown_fleet_cards[3]) shown_fleet_cards[3] = &card;
        }
    }
    // WGUI-175: the three orbit panels show the local fleets by slot until another owner is aware here.
    fleet_panels = galactic_view::plan_fleet_panels(at_planet, mixed_fleet_planets.contains(selected_planet),
        fleet_group_buttons[0].size(), fleet_intelligence.foreign_panels);
    for (std::size_t panel = 0; panel < 3; ++panel)
        if (fleet_panels.panel[panel]) shown_panel_cards[panel] = &*fleet_panels.panel[panel];
    for (std::size_t panel = 0; panel < 3; ++panel) if (fleet_panels.panel[panel]) {
        const auto picked = pathfinder_source(panel);
        std::vector<std::uint8_t> slots;
        for (std::uint8_t slot = 0; slot < 3; ++slot)
            if (galactic_view::fleet_panel_for_slot(fleet_panels.mode, slot) == panel) slots.push_back(slot);
        presentation::ui::separate_pathfinder(*fleet_panels.panel[panel], *displayed_snapshot, picked.member, slots);
    }
}

void GalacticMode::State::rebuild_fleet_cell_layouts(const presentation::ui::ShellPlacement& placement) {
    fleet_cell_placement = placement;
    for (std::size_t slot = 0; slot < fleet_group_buttons.size(); ++slot) {
        std::vector<std::optional<presentation::ui::FleetCellCoordinate>> coordinates;
        for (const auto& name : fleet_group_buttons[slot]) coordinates.push_back(presentation::ui::fleet_cell_coordinate(name));
        std::vector<FleetCellLook> looks;
        std::vector<presentation::ui::FleetCellIcon> icons;
        if (const auto* card = shown_panel_cards[slot]) for (const auto& group : card->groups) {
            FleetCellLook look;
            look.planet = card->planet; look.owner = card->owner;
            look.type = group.type; look.gui_index = group.gui_index;
            if (group.type) if (const auto type = production_names.find(*group.type); type != production_names.end())
                if (const auto art = production_art.find(type->second); art != production_art.end()) {
                    // The big_ variant is optional by design: a miss falls back to the small icon silently.
                    const auto big = command_texture_optional("big_" + art->second.icon);
                    look.icon = big.is_valid() ? big : command_texture(art->second.icon);
                    if (big.is_valid()) {
                        const auto size = big->get_size();
                        look.footprint.width = size.x; look.footprint.height = size.y;
                    }
                }
            // GHUD-S104: the one-cell picture stands in the first of the cells the hidden unit's own picture would fill.
            if (group.unknown) {
                look.icon = command_texture(galactic_view::unknown_unit_art(group.look));
                if (group.look.wide) look.footprint.width = presentation::ui::double_cell_pixels;
                if (group.look.high) look.footprint.height = presentation::ui::double_cell_pixels;
            }
            // GHUD-S105: the rest of a stack keeps its group identity
            // even when its representative changes. Scope the cached cell
            // to this orbit card, including its local placement index.
            if (look.type) for (std::size_t old = 0; old < fleet_cell_looks[slot].size(); ++old)
                if (fleet_cell_looks[slot][old].planet == look.planet
                    && fleet_cell_looks[slot][old].owner == look.owner
                    && fleet_cell_looks[slot][old].type == look.type
                    && fleet_cell_looks[slot][old].gui_index == look.gui_index
                    && old < fleet_cell_layouts[slot].groups.size() && fleet_cell_layouts[slot].groups[old]) {
                    look.footprint.previous = fleet_cell_layouts[slot].groups[old]->cell; break;
                }
            // GHUD-S105: one placement hint per true type.
            if (group.gui_index && *group.gui_index >= 0
                && static_cast<std::uint64_t>(*group.gui_index) < coordinates.size()) {
                look.footprint.previous = static_cast<std::size_t>(*group.gui_index);
                look.footprint.nearest = true;
            }
            icons.push_back(look.footprint); looks.push_back(std::move(look));
        }
        fleet_cell_layouts[slot] = presentation::ui::fleet_cell_layout(coordinates, icons);
        fleet_cell_looks[slot] = std::move(looks);
    }
}

void GalacticMode::State::place_unit_stealth_mark(Control& button, const bool shown, const Vector2 centre, const float scale) {
    auto* mark = Object::cast_to<TextureRect>(button.get_node_or_null(NodePath("unit_stealth_mark")));
    // The original names this art itself (GHUD-S102): the stack overlay's canvas, its badge in the lower-left corner.
    const Ref<Texture2D> art = shown ? command_texture("i_icon_stealth.tga") : Ref<Texture2D>{};
    if (art.is_null()) { if (mark) mark->hide(); return; }
    if (!mark) {
        // A TextureRect child, so a drag of the button carries the mark with the portrait.
        mark = memnew(TextureRect);
        mark->set_name("unit_stealth_mark");
        mark->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        mark->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
        mark->set_stretch_mode(TextureRect::STRETCH_SCALE);
        button.add_child(mark);
    }
    const Vector2 size = art->get_size() * scale;
    mark->set_texture(art);
    mark->set_size(size);
    mark->set_position(centre - size * 0.5F);
    mark->show();
}

void GalacticMode::State::update_fleet_controls(const presentation::ui::ShellPlacement& placement, const bool changed) {
    fleet_drop_rects.fill({});
    for (const auto& [name, native] : fleet_buttons) {
        auto* button = static_cast<EawrHudButton*>(native);
        const auto* anchor = fleet_anchors.find(name);
        const auto pixels = presentation::ui::shell_to_screen(anchor->rect, placement);
        if (name.ends_with("_fleet")) {
            button->set_position({static_cast<float>(pixels.x), static_cast<float>(pixels.y)});
            button->set_size({static_cast<float>(pixels.width), static_cast<float>(pixels.height)});
            button->set_hit_rect({{}, button->get_size()});
        }
        const std::size_t slot = static_cast<std::size_t>(name[1] - '1');
        if (options.hud_provider) {
            if (const auto rect = options.hud_provider->ground_stack_rect(*this, name, slot, placement)) {
                button->set_position({static_cast<float>(rect->x), static_cast<float>(rect->y)});
                button->set_size({static_cast<float>(rect->width), static_cast<float>(rect->height)});
            }
        }
        if (name.ends_with("_fleet")) button->set_hit_rect({{}, button->get_size()});
        if (slot < 3 && !name.ends_with("_fleet") && !name.ends_with("_0000")) {
            const Rect2 rect(fleet_organize->get_global_position() + Vector2(static_cast<float>(pixels.x), static_cast<float>(pixels.y)),
                             Vector2(static_cast<float>(pixels.width), static_cast<float>(pixels.height)));
            auto& region = fleet_drop_rects[slot];
            region = region.size == Vector2{} ? rect : region.merge(rect);
            const auto& cell_names = fleet_group_buttons[slot];
            const auto cell_at = static_cast<std::size_t>(std::find(cell_names.begin(), cell_names.end(), name) - cell_names.begin());
            if (cell_at < cell_names.size()) {
                if (fleet_cell_rects[slot].size() != cell_names.size()) fleet_cell_rects[slot].assign(cell_names.size(), Rect2{});
                fleet_cell_rects[slot][cell_at] = rect;
            }
        }
        const sim::galactic::ObservedFleet* card = name.ends_with("_fleet") ? shown_fleet_cards[slot] : shown_panel_cards[slot];
        // The leading frame is drawn on every panel; it only acts on a local panel. On another owner's panel it is
        // disabled (drawn with its disabled art, the empty rounded frame) and takes no pointer, so a click on it
        // reaches whatever lies beneath instead of being swallowed (#4029 follow-up).
        const bool inert_frame = slot < 3 && name.ends_with("_0000") && !(card && card->local);
        button->set_disabled(!map_input.gates.hud_enabled || map_input.gates.tutorial_locked || inert_frame);
        if (slot < 3 && name.ends_with("_0000"))
            button->set_mouse_filter(inert_frame ? Control::MOUSE_FILTER_IGNORE : Control::MOUSE_FILTER_STOP);
        if (const auto mark = fleet_stealth_marks.find(name); mark != fleet_stealth_marks.end()) {
            // Only the stealth alternate has a producer (card.all_stealth); the raid alternate has none yet.
            const auto* style = command_catalog.find("icon_fleet0" + std::string(1, name[1]));
            const auto names = style ? style->list(data::ui::Field::icon_alternate_texture_name) : std::span<const std::string>{};
            Ref<Texture2D> art;
            if (const auto art_name = galactic_view::stealth_mark_art(card && card->all_stealth, names); !art_name.empty())
                art = command_texture(art_name);
            if (mark->second->get_texture() != art) mark->second->set_texture(art);
            if (art.is_valid()) {
                const auto image = art->get_size() * static_cast<float>(placement.scale);
                mark->second->set_size(image);
                mark->second->set_position((button->get_size() - image) * 0.5F);
            }
            mark->second->set_visible(art.is_valid());
        }
        if (!changed) continue; // No text, icon resolution or allocations per render frame.
        if (slot < 3 && name.ends_with("_0000")) {
            button->set_position({static_cast<float>(pixels.x), static_cast<float>(pixels.y)});
            button->set_size({static_cast<float>(pixels.width), static_cast<float>(pixels.height)});
            button->set_hit_rect({{}, button->get_size()});
            const auto picked = pathfinder_source(slot);
            button->set_meta("pathfinder_member", static_cast<std::int64_t>(picked.member));
            button->set_meta("pathfinder_fleet", static_cast<std::int64_t>(picked.fleet));
            Ref<Texture2D> icon;
            if (picked.cell_type) if (const auto type = production_names.find(*picked.cell_type); type != production_names.end())
                if (const auto art = production_art.find(type->second); art != production_art.end()) icon = command_texture(art->second.icon);
            button->set_icon_texture(icon);
            const Vector2 centre = button->get_size() * 0.5F;
            const auto size = icon.is_valid() ? icon->get_size() * static_cast<float>(placement.scale) : Vector2{};
            button->set_cell_portrait_box({centre - size * 0.5F, size});
            const auto skip = picked.member ? std::optional(published_snapshot->actor_combat_skip(picked.member)) : std::nullopt;
            place_unit_stealth_mark(*button, skip && *skip && skip->value(), centre, static_cast<float>(placement.scale));
            const auto& resources = fleet_cell_resources.at(name);
            HudButtonArt art; art.normal = resources.normal; art.pressed = resources.pressed;
            art.disabled = resources.disabled; // the inert frame's authored disabled art (#4029 follow-up)
            if (!resources.hover.empty()) art.hover = resources.hover.front();
            button->set_cell_state_art(std::move(art), centre, static_cast<float>(placement.scale));
            button->set_tooltip_text(inert_frame ? String{} : String::utf8(battle_text("TEXT_TOOLTIP_PATHFINDER").c_str()));
            button->set_order_selected(picked.member && selected_fleet_member == picked.member);
            button->set_visible(true);
            continue;
        }
        if (!name.ends_with("_fleet")) {
            const auto hide_cell = [&] {
                button->hide(); button->set_icon_texture({}); button->set_tooltip_text({});
                button->set_position({static_cast<float>(pixels.x), static_cast<float>(pixels.y)});
                button->set_size({static_cast<float>(pixels.width), static_cast<float>(pixels.height)});
                button->set_hit_rect({{}, button->get_size()});
            };
            if (!card || slot >= fleet_group_buttons.size()) { hide_cell(); continue; }
            const auto& names = fleet_group_buttons[slot];
            const auto cell = static_cast<std::size_t>(std::find(names.begin(), names.end(), name) - names.begin());
            const auto& layout = fleet_cell_layouts[slot];
            if (cell >= layout.owners.size() || !layout.owners[cell]) { hide_cell(); continue; }
            const auto index = *layout.owners[cell];
            if (!layout.groups[index] || layout.groups[index]->cell != cell) { hide_cell(); continue; }
            const auto& group = card->groups[index];
            const auto& look = fleet_cell_looks[slot][index];
            const auto& resources = fleet_cell_resources.at(name);
            const auto icon_size = look.icon.is_valid() ? look.icon->get_size() : Vector2{};
            // GHUD-S104: the unknown-unit picture is never doubled, shifted or halved, and takes no neighbour cell.
            const bool wide = !group.unknown && !layout.compact && icon_size.x >= presentation::ui::double_cell_pixels;
            const bool high = !group.unknown && !layout.compact && icon_size.y >= presentation::ui::double_cell_pixels;
            const float art_scale = !group.unknown && layout.compact && icon_size.x >= presentation::ui::double_cell_pixels ? 0.5F : 1.0F;
            const Vector2 shift(wide ? 22.0F : 0.0F, high ? -22.0F : 0.0F);
            const auto origin = anchor->origin.value_or(assets::Vec2f{anchor->rect.x + anchor->rect.width / 2.0F,
                                                                     anchor->rect.y + anchor->rect.height / 2.0F});
            // Linked neighbours are one native input/drag surface; state art stays
            // natural-size and centred on the shifted bone, independently of it.
            Rect2 hit(Vector2(static_cast<float>(pixels.x), static_cast<float>(pixels.y)),
                      Vector2(static_cast<float>(pixels.width), static_cast<float>(pixels.height)));
            for (std::size_t neighbour = 0; neighbour < names.size(); ++neighbour) {
                if (group.unknown || layout.owners[neighbour] != index) continue;
                const auto* linked = fleet_anchors.find(names[neighbour]);
                const auto box = presentation::ui::shell_to_screen(linked->rect, placement);
                hit = hit.merge(Rect2(Vector2(static_cast<float>(box.x), static_cast<float>(box.y)),
                                     Vector2(static_cast<float>(box.width), static_cast<float>(box.height))));
            }
            // Preserve native mouse focus while a publication refreshes an
            // admitted cell: never hide it or temporarily shrink its hit area.
            button->set_position(hit.position);
            button->set_size(hit.size); button->set_hit_rect(Rect2({}, hit.size));
            const auto centre_pixels = presentation::ui::shell_to_screen({origin.x + shift.x, origin.y + shift.y, 0, 0}, placement);
            const Vector2 centre = Vector2(static_cast<float>(centre_pixels.x), static_cast<float>(centre_pixels.y)) - button->get_position();
            const auto drawn_size = icon_size * static_cast<float>(placement.scale) * art_scale;
            button->set_icon_texture(look.icon);
            button->set_cell_portrait_box(Rect2(centre - drawn_size * 0.5F, drawn_size));
            // GHUD-S102: the mark follows the portrait, a doubled or compacted one included.
            place_unit_stealth_mark(*button, group.stealth && group.type.has_value(), centre,
                static_cast<float>(placement.scale) * art_scale);
            HudButtonArt art;
            // GHUDL-22: the frame marks a disclosed transport (a ground company in orbit); a space unit's cell has none.
            art.normal = group.transport && group.type ? resources.normal : Ref<Texture2D>{};
            art.pressed = resources.pressed; art.disabled = resources.disabled;
            const std::size_t hover = (wide ? 2U : 0U) + (high ? 1U : 0U);
            if (hover < resources.hover.size()) art.hover = resources.hover[hover];
            button->set_cell_state_art(std::move(art), centre, static_cast<float>(placement.scale) * art_scale);
            const auto* text_style = command_catalog.find(name);
            const auto offset = text_style->vec2(data::ui::Field::text_offset).value_or(data::ui::Vec2{});
            // WGUI-73: compacting scales the art; text retains its authored
            // offset and resolution-based font size.
            const auto text_pixels = presentation::ui::shell_to_screen({origin.x + shift.x + offset.x - 25.0F,
                origin.y + shift.y + offset.y - 6.0F, 50.0F, 12.0F}, placement);
            auto text = resources.text;
            const auto font_pixels = presentation::ui::font_pixels({resources.face.point_size, false, 1.0},
                presentation::ui::font_screen_height(fleet_organize->space()));
            text.size = font_pixels.glyph_height;
            const auto metrics = presentation::ui::gdi_text_cell(hud_fonts->cache(), resources.face, text.size);
            text.cell_ascent = metrics.ascent; text.cell_descent = metrics.descent;
            const String value = group.count >= 2 ? String("x") + String::num_uint64(group.count) : String{};
            button->set_cell_text({text, value, Rect2(Vector2(static_cast<float>(text_pixels.x), static_cast<float>(text_pixels.y)) - button->get_position(),
                Vector2(static_cast<float>(text_pixels.width), static_cast<float>(text_pixels.height))),
                HORIZONTAL_ALIGNMENT_CENTER, static_cast<float>(placement.scale)});
            button->set_tooltip_text({});
            // GHUD-S83: the shared timed encyclopedia owns focused unit hover.
            button->set_order_selected(group.representative && selected_fleet_member == *group.representative);
            button->set_visible(true);
            continue;
        }
        auto* count = fleet_counts.at(name);
        const auto* text_anchor = fleet_anchors.find("text_fleet" + std::string(1, name[1]));
        if (text_anchor) {
            const auto text_pixels = presentation::ui::shell_to_screen(text_anchor->rect, placement);
            count->set_position(Vector2(static_cast<float>(text_pixels.x), static_cast<float>(text_pixels.y)) - button->get_position());
        }
        count->set_text({}); button->set_icon_texture({}); button->set_tooltip_text({});
        const bool visible = card != nullptr;
        if (visible) {
            count->set_text(String::num_uint64(slot < 3 ? card->count : shown_enemy_count));
            const bool one_owner = slot < 3 || std::all_of(fleet_intelligence.cards.begin(), fleet_intelligence.cards.end(),
                [&](const auto& row) { return row.local || row.planet != selected_planet || row.owner == card->owner; });
            // GHUD-C06: mixed-owner q4 icon arbitration is not sourced; retain
            // its aggregate count without choosing a first-owner faction icon.
            if (one_owner) {
                button->set_icon_fit(presentation::ui::IconFitMode::contain);
                button->set_icon_texture(fleet_faction_texture(card->owner, false));
                button->set_texture_hover(fleet_faction_texture(card->owner, false, true));
            } else button->set_texture_hover({});
            button->set_order_selected(sim::galactic::holds_fleet(*card, selected_fleet));
        }
        button->set_visible(visible); button->set_disabled(!map_input.gates.hud_enabled || map_input.gates.tutorial_locked);
    }
}

void GalacticMode::State::update_fleet_captions(const presentation::ui::ShellPlacement& placement) {
    for (std::size_t panel = 0; panel < fleet_captions.size(); ++panel) {
        auto* label = fleet_captions[panel];
        if (!label) continue;
        const std::string name = "text_fleet" + std::to_string(panel + 1);
        const auto* anchor = fleet_anchors.find("q" + std::to_string(panel + 1) + "_frame");
        const auto* component = command_catalog.find(name);
        if (!anchor || !component) { label->hide(); continue; }
        auto look = *presentation::ui::hud_readout_style(command_catalog, name, *anchor);
        const auto face = hud_fonts->resolve({look.text.face, look.text.point_size}, "english");
        const int pixels = std::max(1, presentation::ui::font_pixel_height(face.point_size, camera.height));
        label->set_style(look, hud_fonts->command_font(face, pixels), [this, face](std::int32_t height) {
            return presentation::ui::gdi_text_cell(hud_fonts->cache(), face, height);
        }, pixels, static_cast<float>(placement.scale), 1.0F / static_cast<float>(placement.scale));
        // The master text keys count from zero: TEXT_FLEET_PANE_0 is "Fleet 1".
        const std::string key = "TEXT_FLEET_PANE_" + std::to_string(panel);
        label->set_text(String::utf8((battle_text ? battle_text(key) : key).c_str()));
        // Owner retail capture 2026-10-16: the caption sits on the panel's lower-left tab, its centre about 0.236 of the
        // frame width from the left edge and 0.07 of the frame height above its bottom edge (the mesh reaches past the
        // drawn panel edge), on all three panels.
        const auto box = presentation::ui::shell_to_screen(anchor->rect, placement);
        const float width = static_cast<float>(box.width) * 0.40F;
        const float height = static_cast<float>(pixels) * 1.6F;
        label->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_CENTER);
        label->set_size(Vector2(width, height));
        label->set_position(Vector2(static_cast<float>(box.x + box.width * 0.236) - width * 0.5F,
            static_cast<float>(box.y + box.height * 0.93) - height * 0.5F));
        label->show();
    }
}

void GalacticMode::State::update_fleet_hud() {
    if (!fleet_organize || !displayed_snapshot || !galaxy) return;
    const bool publication_changed = fleet_publication != displayed_snapshot;
    // GGS-05: held targets must refresh even while paused, without rebuilding
    // the projection on every pointer motion. This also covers ground-pad drags.
    const bool ground_targets_held = dragged_fleet || !dragged_ground_units.empty()
        || (ground_hud.pressed_object && map_input.box_end);
    const bool held_changed = ground_targets_held != fleet_ground_drop_targets_held;
    fleet_ground_drop_targets_held = ground_targets_held;
    bool changed = publication_changed || fleet_layout_dirty || held_changed || fleet_view_planet != selected_planet
        || fleet_view_selection != selected_fleet || fleet_view_member != selected_fleet_member;
    if (publication_changed || fleet_layout_dirty || held_changed) {
        rebuild_fleet_projection();
    }
    auto cards_timer = measure_zoom(FramePhase::fleet_cards);
    if (changed) {
        update_fleet_panel_cards();
    }
    // GHUDL-09/11: retain the authored aggregate parking; the organization
    // shell is admitted only in the focused view, outside the advanced map.
    fleet_organize->set_visible(selected_planet && seat_flight().state() == galactic_view::CameraState::focused
        && !seat_flight().advanced_map());
    update_fleet_diorama();
    cards_timer.finish();
    auto layouts_timer = measure_zoom(FramePhase::fleet_layouts);
    const auto placement = fleet_organize->placement();
    changed = changed || placement != fleet_cell_placement || fleet_layout_dirty;
    fleet_layout_dirty = false;
    if (changed) {
        rebuild_fleet_cell_layouts(placement);
    }
    update_fleet_controls(placement, changed);
    layouts_timer.finish();
    const auto info_timer = measure_zoom(FramePhase::fleet_info);
    update_advanced_open_button(placement);
    update_planet_info(placement);
    update_planet_info_card(placement);
    if (build_tray) build_tray->lift_planet_info(*this);
    if (changed) update_fleet_captions(placement);
    service_fleet_stack_popup();
}

namespace {
// GFDH-03: the engine's fixed colour for empty orbit drop slots (RGBA 25, 85, 151, 255).
const Color drop_slot_colour(25.0F / 255.0F, 85.0F / 255.0F, 151.0F / 255.0F, 1.0F);
}

// GHUDL-16 / debug build planet fleet positioning: the left and right icons sit at the
// planet point shifted by g_planet_fleet Default_Offset X (left -X, right +X), Y up by
// Default_Offset Y; the centre icon is raised by Offset Y. Each ellipse is centred on its point.
void GalacticMode::State::update_fleet_badges(const galactic_view::ObjectId planet,
    const Vector2 anchor, const float scale, const float label_alpha) {
    // Focused labels fade out, but a held surface company still needs its orbit receivers.
    const bool surface_drag = ground_hud.pressed_object && map_input.box_end && planet == selected_planet;
    const float alpha = surface_drag ? 1.0F : label_alpha;
    const auto* style = command_catalog.find("g_planet_fleet");
    if (!style) return;
    const auto side = style->vec2(data::ui::Field::default_offset).value_or(data::ui::Vec2{});
    const auto middle = style->vec2(data::ui::Field::offset).value_or(data::ui::Vec2{});
    const float layer = middle.x;
    const auto place = [&](TextureButton* button, const std::uint8_t icon) {
        const auto texture = button->get_texture_normal();
        const auto size = texture.is_valid() ? texture->get_size() * galactic_view::command_bar_component_scale(*style, scale) : Vector2{};
        const float x = icon == 0 ? -side.x : icon == 2 ? side.x : 0.0F;
        const float y = icon == 1 ? middle.y : side.y;
        button->set_position(anchor + Vector2(x, -y) * scale - size * 0.5F);
        button->set_size(size); static_cast<EawrHudButton*>(button)->set_hit_rect({{}, size});
        return size;
    };
    // #3072 / GFDH-03: while a fleet or ground stack is held, the empty orbit slots of the
    // source and of every planet a hyperspace path reaches show as drop targets: the first
    // Blank_Texture_Name entry (the debug build's base texture 0) in the fixed drop-slot colour
    // (debug build fleet display update; not the faction colour). The hovered planet's slots
    // are the receivers the drop hit-tests; the other planets' are display-only.
    const bool hovered = planet == fleet_drag_planet;
    const bool reachable = std::binary_search(fleet_reach_planets.begin(), fleet_reach_planets.end(), planet);
    // Only a reachable planet shows slots: a hovered planet without a hyperspace path shows none.
    if (hovered && !reachable)
        for (std::size_t icon = 0; icon < fleet_empty_slots.size(); ++icon) {
            if (fleet_empty_slots[icon]) fleet_empty_slots[icon]->hide();
            fleet_empty_shown[icon] = false;
        }
    if (fleet_drag_held() && reachable) {
        const auto stacks = style->list(data::ui::Field::blank_texture_name);
        const bool mixed = mixed_fleet_planets.contains(planet);
        auto& slots = hovered ? fleet_empty_slots : fleet_reach_slots[planet];
        for (std::size_t index = 0; index < slots.size() && !stacks.empty(); ++index) {
            const auto icon = static_cast<std::uint8_t>(index);
            auto*& button = slots[icon];
            const auto filled = fleet_badges.find({planet, icon});
            if ((mixed && index == 0) || (filled != fleet_badges.end() && filled->second.shown)) {
                if (button) button->hide();
                if (hovered) fleet_empty_shown[icon] = false;
                continue;
            }
            if (!button) {
                button = memnew(EawrHudButton);
                button->set_name(String::utf8((hovered ? "fleet_empty_slot_" + std::to_string(icon)
                    : "fleet_reach_slot_" + std::to_string(planet) + "_" + std::to_string(icon)).c_str()));
                button->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
                button->set_texture_normal(command_texture(stacks.front()));
                button->set_self_modulate(drop_slot_colour);
                if (hovered && fleet_drag_receiver) hud->move_child(fleet_drag_receiver, hud->get_child_count() - 1);
            }
            // #7809: the drop slots belong to the drag target planet's group, so its depth and occluders apply.
            if (auto* group = planet_ui_group(planet); button->get_parent() != group) {
                if (button->get_parent()) button->get_parent()->remove_child(button);
                button->set_use_parent_material(true);
                group->add_child(button);
            }
            static_cast<void>(place(button, icon));
            button->set_modulate(Color(1, 1, 1, alpha));
            button->set_visible(alpha > 0 && button->get_texture_normal().is_valid());
            if (hovered) fleet_empty_shown[icon] = button->is_visible();
        }
        // The hovered planet's receivers replace its display-only copies; a pointer that came to
        // rest on one of them keeps its rollover once the receivers are placed (GFDH-01).
        if (hovered) {
            if (const auto copies = fleet_reach_slots.find(planet); copies != fleet_reach_slots.end())
                for (auto* button : copies->second) if (button) button->hide();
            show_fleet_drag_highlight(fleet_drag_pointer, planet);
        }
    }
    for (auto found = fleet_badges.lower_bound({planet, std::uint8_t{0}});
         found != fleet_badges.end() && found->first.first == planet; ++found) {
        auto& badge = found->second;
        auto* button = badge.button;
        if (!badge.shown) continue;
        if (badge.ground_planet) {
            const auto* ground_style = command_catalog.find("g_planet_land_forces");
            if (!ground_style) { button->hide(); continue; }
            const auto offset = ground_style->vec2(data::ui::Field::offset).value_or(data::ui::Vec2{});
            const auto texture = button->get_texture_normal();
            const auto size = texture.is_valid() ? texture->get_size() * galactic_view::command_bar_component_scale(*ground_style, scale) : Vector2{};
            button->set_position(anchor - Vector2(0, offset.y) * scale - size * 0.5F);
            button->set_size(size); static_cast<EawrHudButton*>(button)->set_hit_rect({{}, size});
            if (badge.ship->get_texture().is_valid()) {
                // The original sets the landed-transport picture through the same routine as the fleet picture
                // (Size X is the icon scale), so the stack Scale is not applied a second time.
                const auto texture_size = badge.ship->get_texture()->get_size();
                const auto picture = galactic_view::stack_picture(*ground_style, scale, size.x, size.y, texture_size.x, texture_size.y,
                    offset.x, badge.texture);
                badge.ship->set_position({picture.x, picture.y});
                badge.ship->set_size({picture.width, picture.height});
            }
            button->set_modulate(Color(1, 1, 1, alpha));
            button->set_visible(alpha > 0 && texture.is_valid());
            button->set_disabled(!map_input.gates.hud_enabled || map_input.gates.tutorial_locked);
            // The units this surface stack names, for a test driver that waits for an arrival.
            std::int64_t units = 0;
            for (const auto& entry : badge.contents) units += static_cast<std::int64_t>(entry.count);
            if (!button->has_meta("stack_units") || static_cast<std::int64_t>(button->get_meta("stack_units")) != units)
                button->set_meta("stack_units", units);
            continue;
        }
        const auto size = place(button, found->first.second);
        if (badge.ship->get_texture().is_valid()) {
            const auto texture_size = badge.ship->get_texture()->get_size();
            // GHUDL-16: each stack layer lifts the ship by Offset X (sign partial).
            const auto picture = galactic_view::stack_picture(*style, scale, size.x, size.y, texture_size.x, texture_size.y, layer, badge.texture);
            badge.ship->set_position({picture.x, picture.y});
            badge.ship->set_size({picture.width, picture.height});
        }
        if (badge.stealth_overlay->get_texture().is_valid()) {
            // The overlay sits over the ship image on the stack, at the same scale and lift.
            const auto texture_size = badge.stealth_overlay->get_texture()->get_size();
            const auto picture = galactic_view::stack_picture(*style, scale, size.x, size.y, texture_size.x, texture_size.y, layer, badge.texture);
            badge.stealth_overlay->set_position({picture.x, picture.y});
            badge.stealth_overlay->set_size({picture.width, picture.height});
            badge.stealth_overlay->show();
        } else badge.stealth_overlay->hide();
        button->set_modulate(Color(1, 1, 1, alpha)); button->set_visible(alpha > 0 && button->get_texture_normal().is_valid());
        button->set_disabled(!map_input.gates.hud_enabled || map_input.gates.tutorial_locked);
    }
}

void GalacticMode::State::write_fleet_report(std::ostream& output) const {
    using galactic_detail::json;
    output << "{\"selected_fleet\": " << selected_fleet << ", \"selected_member\": " << selected_fleet_member
        << ", \"diorama_panel\": " << (fleet_diorama_alternate ? std::to_string(*fleet_diorama_alternate) : "null")
        << ", \"diorama_alpha\": " << fleet_diorama_alpha
        << ", \"projection_rebuilds\": " << fleet_projection_rebuilds
        << ", \"projection_updates\": {\"full\": " << fleet_projection_cache.receipts().full
        << ", \"partial\": " << fleet_projection_cache.receipts().partial << ", \"reused\": " << fleet_projection_cache.receipts().reused
        << ", \"planets\": " << fleet_projection_cache.receipts().planets << "}"
        << ", \"visibility_source\": " << json(fixture_enabled(GalacticHudFixture::Feature::fleet_visibility)
            ? "explicit-synthetic-current-sight" : "live-WGUI-06-current-sight")
        << ", \"enemy_contents_layout\": \"GHUD-C06 expanded-list seam\", \"cards\": [";
    std::size_t written{};
    for (const auto& card : fleet_intelligence.cards) {
        output << (written++ ? ", " : "") << "{\"fleet\": " << (card.fleet ? std::to_string(*card.fleet) : "null")
            << ", \"planet\": " << card.planet << ", \"owner\": " << card.owner
            << ", \"slot\": " << (card.orbit_slot ? std::to_string(*card.orbit_slot) : "null")
            << ", \"local\": " << (card.local ? "true" : "false") << ", \"count\": " << card.count << ", \"groups\": [";
        for (std::size_t index = 0; index < card.groups.size(); ++index) {
            const auto& group = card.groups[index];
            output << (index ? ", " : "") << "{\"type\": " << (group.type ? std::to_string(*group.type) : "null")
                << ", \"representative\": " << (group.representative ? std::to_string(*group.representative) : "null")
                << ", \"fleet\": " << (group.fleet ? std::to_string(*group.fleet) : "null")
                << ", \"gui_index\": " << (group.gui_index ? std::to_string(*group.gui_index) : "null")
                << ", \"count\": " << group.count << ", \"unknown\": " << (group.unknown ? std::to_string(*group.unknown) : "null")
                << ", \"superweapon\": " << (group.superweapon ? "true" : "false")
                << ", \"hero\": " << (group.hero ? "true" : "false")
                << ", \"stealth\": " << (group.stealth ? "true" : "false") << "}";
        }
        output << "]}";
    }
    output << "], \"controls\": ["; written = 0;
    for (const auto& [name, button] : fleet_buttons) {
        const auto rect = button->get_global_rect();
        const auto* cell = static_cast<const EawrHudButton*>(button);
        const auto count = fleet_counts.find(name);
        const auto value = count != fleet_counts.end() ? count->second->get_text() : button->is_visible() ? cell->cell_text() : String{};
        output << (written++ ? ", " : "") << "{\"name\": " << json(name)
            << ", \"visible\": " << (button->is_visible_in_tree() ? "true" : "false")
            << ", \"count\": " << json(galactic_detail::utf8(value))
            << ", \"shared_cell\": " << (cell->shared_cell() ? "true" : "false")
            << ", \"rect\": [" << rect.position.x << ", " << rect.position.y << ", " << rect.size.x << ", " << rect.size.y << "]";
        if (!name.ends_with("_fleet") && name[1] <= '3') {
            const auto slot = static_cast<std::size_t>(name[1] - '1');
            const auto& names = fleet_group_buttons[slot];
            const auto index = static_cast<std::size_t>(std::find(names.begin(), names.end(), name) - names.begin());
            const auto& layout = fleet_cell_layouts[slot];
            const auto group = index < layout.owners.size() ? layout.owners[index] : std::nullopt;
            output << ", \"group\": " << (group ? std::to_string(*group) : "null")
                << ", \"compact\": " << (layout.compact ? "true" : "false");
            const auto write_box = [&](const char* field, const Rect2& box) {
                const auto at = button->get_global_position() + box.position;
                output << ", \"" << field << "\": [" << at.x << ", " << at.y << ", " << box.size.x << ", " << box.size.y << "]";
            };
            write_box("portrait_rect", cell->cell_portrait_box()); write_box("count_rect", cell->cell_text_box());
            // GHUD-S102: the drawn stealth mark of the cell, null without one.
            const auto* mark = Object::cast_to<TextureRect>(button->get_node_or_null(NodePath("unit_stealth_mark")));
            if (mark && mark->is_visible_in_tree()) write_box("stealth_mark", Rect2(mark->get_position(), mark->get_size()));
            else output << ", \"stealth_mark\": null";
        }
        output << "}";
    }
    output << "], \"shell_geometry\": ["; written = 0;
    if (fleet_organize) {
        const auto placement = fleet_organize->placement();
        for (const auto* anchor : fleet_anchors.for_variant(presentation::ui::alt_variant(command_faction))) {
            if (!anchor->visible || command_catalog.find(anchor->name)) continue;
            const auto rect = presentation::ui::shell_to_screen(anchor->rect,placement);
            output << (written++ ? ", " : "") << "{\"name\": " << json(anchor->name)
                << ", \"rect\": [" << rect.x << ", " << rect.y << ", " << rect.width << ", " << rect.height << "]}";
        }
    }
    output << "], \"presence\": ["; written = 0;
    for (const auto& [key, badge] : fleet_badges) {
        if (!badge.shown) continue;
        const auto rect = badge.button->get_global_rect();
        const auto tint = badge.button->get_self_modulate();
        output << (written++ ? ", " : "") << "{\"planet\": " << key.first << ", \"owner\": " << badge.owner
            << ", \"ground\": " << (badge.ground_planet ? "true" : "false")
            << ", \"icon\": " << static_cast<int>(key.second) << ", \"stack_texture\": " << badge.texture
            << ", \"fleet\": " << (badge.fleet ? std::to_string(*badge.fleet) : "null")
            << ", \"ship\": " << (badge.ship->get_texture().is_valid() ? "true" : "false")
            << ", \"ship_size\": [" << badge.ship->get_size().x << ", " << badge.ship->get_size().y << "]"
            << ", \"ship_texture_size\": [" << (badge.ship->get_texture().is_valid() ? badge.ship->get_texture()->get_size().x : 0.0F)
            << ", " << (badge.ship->get_texture().is_valid() ? badge.ship->get_texture()->get_size().y : 0.0F) << "]"
            << ", \"ship_scale\": " << ([&] {
                // The picture's expected scale from the component and the viewport alone (the rule, not the drawn rect).
                const auto* style = command_catalog.find(badge.ground_planet ? "g_planet_land_forces" : "g_planet_fleet");
                const float ui_scale = std::min(static_cast<float>(camera.width) / 1024.0F, static_cast<float>(camera.height) / 768.0F);
                return style ? galactic_view::fleet_ship_image_scale(*style, ui_scale) : 0.0F; }())
            << ", \"display_type\": " << (badge.best ? std::to_string(*badge.best) : "null")
            << ", \"name\": " << json(galactic_detail::utf8(badge.button->get_name()))
            << ", \"visible\": " << (badge.button->is_visible_in_tree() ? "true" : "false")
            << ", \"tint\": [" << tint.r << ", " << tint.g << ", " << tint.b << "]"
            << ", \"rect\": [" << rect.position.x << ", " << rect.position.y << ", " << rect.size.x << ", " << rect.size.y << "]"
            << ", \"contents\": [";
        for (std::size_t index = 0; index < badge.contents.size(); ++index) {
            const auto& entry = badge.contents[index];
            output << (index ? ", " : "") << "{\"type\": " << (entry.type ? std::to_string(*entry.type) : "null")
                << ", \"count\": " << entry.count << ", \"unknown\": " << (entry.unknown ? std::to_string(*entry.unknown) : "null")
                << ", \"stealth\": " << (entry.stealth ? "true" : "false") << "}";
        }
        output << "]}";
    }
    output << "], \"captions\": [";
    for (std::size_t panel = 0; panel < fleet_captions.size(); ++panel) {
        const auto* label = fleet_captions[panel];
        output << (panel ? ", " : "") << "{\"panel\": " << panel + 1 << ", \"exists\": " << (label ? "true" : "false");
        if (label) {
            const auto rect = label->get_global_rect();
            output << ", \"visible\": " << (label->is_visible_in_tree() ? "true" : "false")
                << ", \"text\": " << json(std::string(label->get_text().utf8().get_data()))
                << ", \"rect\": [" << rect.position.x << ", " << rect.position.y << ", " << rect.size.x << ", " << rect.size.y << "]";
        }
        output << "}";
    }
    output << "], \"stack_popup\": {\"key\": " << fleet_popup_key
        << ", \"admitted\": " << (fleet_popup_admitted ? "true" : "false")
        << ", \"pointer\": " << json(fleet_popup_pointer)
        << ", \"status_seam\": \"raid/stealth fleet line awaits published fleet flags\""
        << ", \"popup\": " << (fleet_popup ? fleet_popup->report_json() : std::string("null"))
        << ", \"debug_id\": {\"fleets\": [";
    for (std::size_t index = 0; index < fleet_popup_debug_fleets.size(); ++index) output << (index ? ", " : "") << fleet_popup_debug_fleets[index];
    output << "], \"copied\": " << json(debug_id_copied) << "}"
        << "}, \"drag\": {\"active_fleet\": " << dragged_fleet
        << ", \"begins\": " << fleet_drag_begins << ", \"ends\": " << fleet_drag_ends
        << ", \"orders\": " << fleet_drag_orders << ", \"cell_reorders\": " << fleet_cell_reorders
        << ", \"last_kind\": " << static_cast<int>(last_fleet_drag_kind)
        << ", \"last_source\": " << last_fleet_drag_source << ", \"last_target\": " << last_fleet_drag_target
        << ", \"last_destination\": " << last_fleet_drag_destination
        << ", \"member_transfer\": \"unavailable: atomic provider legacy #2586\""
        << ", \"pathfinder\": \"published selector and opcode 23\""
        << ", \"binding\": \"whole-fleet from aggregate, visible group member or badge; unit-group gesture and WGUI-U04 activation seam\""
        << ", \"aggregate_placement\": " << json(fixture_enabled(GalacticHudFixture::Feature::ground_placement) ? "explicit-synthetic-visible-controls" : "authored-GHUDL-09-parking")
        << ", \"preview\": \"dragged card or stack art (#3072)\", \"stack\": [";
    for (std::size_t index = 0; index < dragged_stack.size(); ++index) output << (index ? ", " : "") << dragged_stack[index];
    output << "], \"route_preview\": {\"segments\": " << fleet_preview_quads
        << ", \"searches\": " << fleet_preview_searches << ", \"path\": [";
    for (std::size_t index = 0; index < fleet_preview_path.size(); ++index)
        output << (index ? ", " : "") << fleet_preview_path[index];
    output << "]}, \"released_path\": [";
    if (displayed_snapshot) {
        const auto fleets = displayed_snapshot->fleets();
        const auto moved = std::find_if(fleets.begin(), fleets.end(), [this](const auto& fleet) { return fleet.id == last_fleet_drag_source; });
        if (moved != fleets.end() && moved->motion.transit) {
            const auto& path = moved->motion.transit->path;
            for (std::size_t index = 0; index < path.size(); ++index) output << (index ? ", " : "") << path[index];
        }
    }
    output << "], \"hover_planet\": " << fleet_drag_planet << ", \"empty_slots\": [";
    written = 0;
    for (std::size_t icon = 0; icon < fleet_empty_slots.size(); ++icon) {
        if (!fleet_empty_shown[icon]) continue;
        const auto rect = fleet_empty_slots[icon]->get_global_rect();
        output << (written++ ? ", " : "") << "{\"icon\": " << icon << ", \"rect\": [" << rect.position.x << ", "
            << rect.position.y << ", " << rect.size.x << ", " << rect.size.y << "]}";
    }
    output << "], \"reach_builds\": " << fleet_reach_builds << ", \"reach_planets\": [";
    for (std::size_t index = 0; index < fleet_reach_planets.size(); ++index)
        output << (index ? ", " : "") << fleet_reach_planets[index];
    output << "], \"reach_slots\": [";
    written = 0;
    for (const auto& [planet, slots] : fleet_reach_slots)
        for (std::size_t icon = 0; icon < slots.size(); ++icon) {
            if (!slots[icon] || !slots[icon]->is_visible_in_tree()) continue;
            const auto rect = slots[icon]->get_global_rect();
            const auto tint = slots[icon]->get_self_modulate();
            output << (written++ ? ", " : "") << "{\"planet\": " << planet << ", \"icon\": " << icon << ", \"rect\": ["
                << rect.position.x << ", " << rect.position.y << ", " << rect.size.x << ", " << rect.size.y
                << "], \"tint\": [" << tint.get_r8() << ", " << tint.get_g8() << ", " << tint.get_b8() << "]}";
        }
    output << "], \"ground_slots\": [";
    written = 0;
    for (const auto& [key, badge] : fleet_badges) {
        if (!badge.ground_planet || !badge.shown || !badge.ground_lit || !badge.button || !badge.button->is_visible_in_tree()) continue;
        const auto rect = badge.button->get_global_rect();
        const auto tint = badge.button->get_self_modulate();
        output << (written++ ? ", " : "") << "{\"planet\": " << badge.ground_planet << ", \"rect\": [" << rect.position.x << ", "
            << rect.position.y << ", " << rect.size.x << ", " << rect.size.y << "], \"tint\": [" << tint.get_r8() << ", "
            << tint.get_g8() << ", " << tint.get_b8() << "], \"alpha\": " << tint.get_a8() << "}";
    }
    output << "]}, \"drop_slots\": [";
    for (std::size_t slot = 0; slot < fleet_drop_rects.size(); ++slot) {
        const auto& rect = fleet_drop_rects[slot];
        output << (slot ? ", " : "") << "{\"slot\": " << slot << ", \"rect\": [" << rect.position.x
            << ", " << rect.position.y << ", " << rect.size.x << ", " << rect.size.y << "]}";
    }
    output << "]}";
}

namespace {
// An authored range in world units; anything not a finite nonnegative number is no range.
std::optional<double> authored_range(std::string_view text) {
    constexpr std::string_view blank = " \t\r\n";
    const auto first = text.find_first_not_of(blank);
    if (first == std::string_view::npos) return std::nullopt;
    const std::string value(text.substr(first, text.find_last_not_of(blank) - first + 1));
    char* end{};
    const double range = std::strtod(value.c_str(), &end);
    if (end != value.c_str() + value.size() || !std::isfinite(range) || range < 0) return std::nullopt;
    return range;
}
galactic_view::RevealPoint reveal_point(const sim::math::Vec3& value) {
    const auto real = [](sim::math::Fixed part) {
        return static_cast<double>(part.raw()) / static_cast<double>(sim::math::Fixed::scale);
    };
    return {real(value.x), real(value.y), real(value.z)};
}
} // namespace

void GalacticMode::State::refresh_transit_visibility(const sim::galactic::GalacticSnapshot& shown) {
    transit_visibility.clear();
    if (!galaxy || !shown.observer()) return;
    const auto local = galaxy->local.player;
    // WGUI-112: the authored ranges, resolved once from the type and planet data; zero or absent registers nothing.
    if (!reveal_type_ranges) {
        reveal_type_ranges.emplace();
        if (audio_catalog) {
            for (const auto& [id, name] : production_names) {
                const auto add = [&, id = id](const data::XmlNode& tag) {
                    data::tag_trace::used(tag);
                    if (const auto range = authored_range(tag.raw_text); range && *range > 0)
                        reveal_type_ranges->emplace(id, *range);
                };
                // The art pass kept the tag of every type it resolved; a name it does not hold is resolved here.
                if (const auto art = production_art.find(name); art != production_art.end() && art->second.kept_tags) {
                    if (const auto& tag = art->second.kept_tags->fleet_reveal_range) add(*tag);
                } else if (const auto type = audio_catalog->resolve(name, data::Category::game_object)) {
                    if (const auto* field = type.value().value("Hyperspace_Fleet_Reveal_Range")) add(field->value);
                }
            }
            for (const auto& planet : metadata.planets)
                if (const auto type = audio_catalog->resolve(planet.name, data::Category::game_object))
                    if (const auto* field = type.value().value("Hyperspace_Fleet_Reveal_Range")) {
                        data::tag_trace::used(field->value);
                        if (const auto range = authored_range(field->value.raw_text); range && *range > 0)
                            reveal_planet_ranges.emplace(planet.id, *range);
                    }
        }
        if (filesystem) if (auto constants = filesystem->open("data/xml/gameconstants.xml")) {
            pugi::xml_document document;
            if (document.load_buffer(constants.value().data(), constants.value().size()))
                bribery_reveal_range = authored_range(
                    document.document_element().child("Bribery_Fleet_Reveal_Range").text().as_string());
        }
    }
    // WGUI-31/32: the view applies own, view-all, own-destination, superweapon and stealth first; every other
    // travelling fleet gets a row from this range/path predicate.
    std::map<sim::galactic::PlanetId, galactic_view::RevealPoint> planet_points;
    for (const auto& planet : shown.planets()) planet_points.emplace(planet.id, reveal_point(planet.position));
    const auto fleet_point = [&](const sim::galactic::Fleet& fleet) {
        const auto orbit = planet_points.find(fleet.orbit);
        return galactic_view::fleet_reveal_point(fleet.motion.transit.has_value(), reveal_point(fleet.motion.position),
            orbit == planet_points.end() ? std::nullopt : std::optional<galactic_view::RevealPoint>(orbit->second));
    };
    std::vector<galactic_view::RevealTransit> travelling;
    const auto& humans = shown.observer()->human_observers;
    for (const auto& fleet : shown.fleets()) {
        if (!fleet.motion.transit || fleet.owner == local) continue;
        const auto& path = fleet.motion.transit->path;
        const auto hop = static_cast<std::size_t>(fleet.motion.transit->hop);
        galactic_view::RevealTransit row;
        row.fleet = fleet.id;
        row.position = fleet_point(fleet);
        row.ai_owned = fleet.owner != 0 && std::find(humans.begin(), humans.end(), fleet.owner) == humans.end();
        // WGUI-111: AI fleets keep their enroute (final) planet; human/ownerless fleets the planet left and the one ahead.
        if (!path.empty()) row.enroute = path.back();
        if (hop < path.size()) row.previous = path[hop];
        if (hop + 1 < path.size()) row.next = path[hop + 1];
        travelling.push_back(row);
    }
    if (travelling.empty()) return;
    // WGUI-112: local-owned objects (fleet members with nested contents, planet objects) and local-owned planets whose
    // type authors a positive range. WGUI-110: with a corruption player in the game, every bribed planet joins with the
    // bribery range; intimidated planet candidates are skipped.
    std::vector<galactic_view::RevealCandidate> candidates;
    std::map<sim::galactic::PlanetId, sim::galactic::corruption_fixture::Type> corruption;
    bool corrupt_player{};
    if (const auto* state = shown.economy_corruption()) {
        for (const auto& row : state->planets) corruption.emplace(row.planet, row.corruption);
        corrupt_player = std::any_of(state->players.begin(), state->players.end(), [](const auto& row) { return row.benefits; });
    }
    const auto corrupted_as = [&](sim::galactic::PlanetId planet, sim::galactic::corruption_fixture::Type kind) {
        const auto at = corruption.find(planet);
        return at != corruption.end() && at->second == kind;
    };
    std::map<sim::EntityId, const sim::galactic::MovementContents*> contents;
    if (shown.movement()) for (const auto& row : shown.movement()->contents) contents.emplace(row.container, &row);
    const auto add_type = [&](sim::galactic::TypeId type, const galactic_view::RevealPoint& at) {
        const auto range = reveal_type_ranges->find(type);
        if (range != reveal_type_ranges->end()) candidates.push_back({at, range->second});
    };
    for (const auto& fleet : shown.fleets()) {
        if (fleet.owner != local) continue;
        const auto at = fleet_point(fleet);
        const auto visit = [&](auto&& self, const sim::galactic::FleetMember& member, std::size_t depth) -> void {
            add_type(member.type, at);
            const auto children = contents.find(member.id);
            if (children != contents.end() && depth < 32)
                for (const auto& child : children->second->children) self(self, child, depth + 1);
        };
        for (const auto& member : fleet.members) visit(visit, member, 0);
    }
    if (shown.production())
        for (const auto& planet : shown.production()->planets) {
            const auto at = planet_points.find(planet.planet);
            if (at == planet_points.end()) continue;
            for (const auto& object : planet.objects) if (object.owner == local) add_type(object.type, at->second);
        }
    for (const auto& planet : shown.planets()) {
        if (corrupted_as(planet.id, sim::galactic::corruption_fixture::Type::intimidation)) continue;
        const auto at = planet_points.at(planet.id);
        if (planet.owner == local)
            if (const auto range = reveal_planet_ranges.find(planet.id); range != reveal_planet_ranges.end())
                candidates.push_back({at, range->second});
        if (corrupt_player && bribery_reveal_range
            && corrupted_as(planet.id, sim::galactic::corruption_fixture::Type::bribery))
            candidates.push_back({at, *bribery_reveal_range});
    }
    std::set<sim::galactic::PlanetId> discovered;
    for (const auto& record : shown.observer()->records)
        if (record.player == local && record.discovered) discovered.insert(record.planet);
    for (const auto& row : galactic_view::transit_reveal(travelling, candidates,
            [&](std::uint64_t planet) { return discovered.contains(planet); }))
        transit_visibility.push_back({row.fleet, row.visible});
}

} // namespace eawr::presentation::godot_backend
