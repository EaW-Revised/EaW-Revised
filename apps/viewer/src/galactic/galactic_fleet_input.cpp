#include "galactic_mode_internal.hpp"
#include "ground_stack.hpp"
#include "ui/input_routing.hpp"
#include "fleet_drag.hpp"
#include "fleet_member_placement.hpp"
#include "land_tray_hud.hpp"
#include "eawr/presentation/ui/fleet_pathfinder.hpp"
#include "ui/tactical_hud_internal.hpp"
#include <godot_cpp/classes/base_button.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/canvas_item_material.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <godot_cpp/classes/label.hpp>
#include <algorithm>
#include <array>
#include <cmath>

using namespace godot;
namespace eawr::presentation::godot_backend {
namespace {
const sim::galactic::Fleet* local_fleet(const GalacticMode::State& state, std::uint64_t id) {
    if (!state.published_snapshot || !state.galaxy) return nullptr;
    const auto fleets = state.published_snapshot->fleets();
    const auto row = std::lower_bound(fleets.begin(), fleets.end(), id,
        [](const auto& fleet, auto key) { return fleet.id < key; });
    return row != fleets.end() && row->id == id && row->owner == state.galaxy->local.player
        && row->orbit && !row->motion.transit ? &*row : nullptr;
}
bool allowed(const GalacticMode::State& state) {
    const auto& gates = state.map_input.gates;
    return state.game && state.galaxy && state.published_snapshot && !state.tactical && !state.loading
        && gates.galactic && gates.hud_enabled && gates.world_allowed() && !gates.tutorial_locked
        && !gates.action_menu && !gates.selection_locked && !state.retreat_dialog_open
        && !state.battle_prompt_holds_orders()
        && (state.pause_allows(presentation::GalacticPausedAction::fleet_management)
            || state.pause_allows(presentation::GalacticPausedAction::fleet_move)
            || state.pause_allows(presentation::GalacticPausedAction::surface_deploy)
            || state.pause_allows(presentation::GalacticPausedAction::ability));
}
void hide_empty_fleet_slots(GalacticMode::State& state) {
    for (std::size_t icon = 0; icon < state.fleet_empty_slots.size(); ++icon) {
        if (state.fleet_empty_slots[icon]) state.fleet_empty_slots[icon]->hide();
        state.fleet_empty_shown[icon] = false;
    }
}
}

void GalacticMode::State::attach_fleet_drag(Control* control, const std::string& component,
    std::function<FleetDragSource()> identity) {
    auto* drag = memnew(EawrFleetDrag); control->add_child(drag);
    // #3072: the dragged art follows the pointer unless the component sets
    // Should_Render_At_Drag_Pos False (FoC authors False only on reinforcement pads).
    const auto* authored = command_catalog.find(component);
    const bool preview = !authored || authored->flag(data::ui::Field::should_render_at_drag_pos, true);
    drag->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    const bool should_ghost = authored && authored->flag(data::ui::Field::should_ghost);
    const bool base_only = authored && authored->flag(data::ui::Field::ghost_base_only);
    const bool drag_back = authored && authored->flag(data::ui::Field::drag_back);
    drag->set_grabbable(authored && authored->flag(data::ui::Field::drag_and_drop));
    drag->right_action([this, identity, component](Vector2 point) {
        const auto picked = identity();
        if (component.ends_with("_0000")) {
            if (picked.member && !request_pathfinder(picked.fleet, 0, true) && audio) audio->negative_feedback();
            return;
        }
        // GHUD-S93: reuse the exact cell representative, never its type stack or whole fleet header.
        static_cast<void>(open_object_sale(picked.member, point));
    });
    drag->source([this, control, component, preview, should_ghost, base_only, drag_back, identity = std::move(identity)](Vector2 start) -> std::optional<std::uint64_t> {
        auto* input = Input::get_singleton();
        if (!allowed(*this) || !input) return std::nullopt;
        const auto picked = identity();
        const bool pathfinder = component.ends_with("_0000");
        const bool ctrl = !pathfinder && input->is_key_pressed(KEY_CTRL);
        if (ctrl && !picked.member) return std::nullopt; // Galaxy stack Ctrl path remains separate.
        const auto id = picked.fleet;
        const auto* source = local_fleet(*this, id);
        if (!source || !fleet_drag_receiver) return std::nullopt;
        // #3072: a whole card or stack icon carries every local fleet of its slots.
        dragged_stack = picked.slots.empty() ? std::vector<galactic_view::ObjectId>{}
            : galactic_view::stack_fleets(*published_snapshot, galaxy->local.player, source->orbit, picked.slots);
        if (std::find(dragged_stack.begin(), dragged_stack.end(), id) == dragged_stack.end()) dragged_stack = {id};
        dragged_members.clear();
        dragged_type_stack = ctrl;
        if (picked.member) {
            for (const auto fleet_id : dragged_stack) {
                const auto* fleet = local_fleet(*this, fleet_id);
                if (!fleet) continue;
                for (const auto& member : fleet->members) {
                    if (!pathfinder && picked.cell_slot && pathfinder_source(*picked.cell_slot).member == member.id) continue;
                    const auto actors = published_snapshot->actor_records();
                    const auto actor = std::lower_bound(actors.begin(), actors.end(), member.id,
                        [](const auto& row, auto key) { return row.id < key; });
                    const auto type = actor != actors.end() && actor->id == member.id && actor->original_type
                        ? actor->original_type : member.type;
                    if ((!ctrl && member.id == picked.member) || (ctrl && picked.cell_type == type))
                        dragged_members.push_back({fleet_id, member.id});
                }
            }
            if (dragged_members.empty()) return std::nullopt;
        }
        dragged_pathfinder = pathfinder;
        dragged_fleet = id; map_input.dragged = id; map_input.hyperspace = true;
        dragged_cell_slot = picked.cell_slot; dragged_cell_type = picked.cell_type;
        ++fleet_drag_begins;
        // WGP-184: the held icon has left its rest point (GUI activation here, not the >12 px seam).
        if (audio) audio->ui_sound("GUI_Drag_Fleet");
        std::optional<std::size_t> count;
        std::size_t remainder{};
        if (picked.member && picked.cell_slot) {
            if (const auto* card = shown_panel_cards[*picked.cell_slot])
                for (const auto& group : card->groups) if (group.representative == picked.member) {
                    const auto counts = galactic_view::fleet_drag_counts(group.count, !ctrl, should_ghost);
                    count = ctrl ? dragged_members.size() : counts.first; remainder = counts.second;
                    break;
                }
        }
        fleet_drag_receiver->start(preview ? EawrFleetDrag::ghost_of(*control,
            start - control->get_global_position(), count, false, drag_back) : nullptr);
        if (preview) {
            fleet_drag_receiver->lift_source(*control, remainder ? std::optional(remainder) : std::nullopt,
                should_ghost && base_only && !ctrl);
            // Ctrl may take a type displayed at more than one remembered cell.
            if (ctrl && picked.cell_slot) if (const auto* card = shown_panel_cards[*picked.cell_slot]) {
                const auto& names = fleet_group_buttons[*picked.cell_slot];
                const auto& owners = fleet_cell_layouts[*picked.cell_slot].owners;
                for (std::size_t cell = 0; cell < names.size() && cell < owners.size(); ++cell) {
                    if (!owners[cell] || *owners[cell] >= card->groups.size()) continue;
                    const auto& group = card->groups[*owners[cell]];
                    if (!group.representative || !std::any_of(dragged_members.begin(), dragged_members.end(),
                            [&](const auto& ref) { return ref.member == *group.representative; })) continue;
                    const auto found = fleet_buttons.find(names[cell]);
                    if (found != fleet_buttons.end() && found->second != control && found->second->is_visible_in_tree())
                        fleet_drag_receiver->lift_source(*found->second);
                }
            }
        }
        return id;
    }, [control] {
        if (control->is_visible_in_tree() && !static_cast<EawrHudButton*>(control)->is_disabled())
            static_cast<EawrHudButton*>(control)->_pressed();
    });
}

void GalacticMode::State::attach_ground_stack_drag(Control* control, const galactic_view::ObjectId planet) {
    auto* drag = memnew(EawrFleetDrag); control->add_child(drag);
    drag->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    const auto* authored = command_catalog.find("g_planet_land_forces");
    drag->set_grabbable(authored && authored->flag(data::ui::Field::drag_and_drop));
    drag->source([this, control, planet](Vector2 start) -> std::optional<std::uint64_t> {
        if (!allowed(*this) || !fleet_drag_receiver || !control->is_visible_in_tree()
            || static_cast<EawrHudButton*>(control)->is_disabled()
            || !pause_allows(presentation::GalacticPausedAction::fleet_management)) return {};
        const auto stack = galactic_view::ground_stack(*published_snapshot, galaxy->local.player, planet, 0);
        if (!stack) return {};
        auto units = galactic_view::ground_stack_units(*stack);
        if (units.empty()) return {};
        dragged_ground_planet = planet; dragged_ground_units = std::move(units); ground_stack_accepted = false;
        map_input.dragged = planet; map_input.hyperspace = true; ++fleet_drag_begins;
        const auto* style = command_catalog.find("g_planet_land_forces");
        if (!style || style->flag(data::ui::Field::should_render_at_drag_pos, true)) {
            fleet_drag_receiver->start(EawrFleetDrag::ghost_of(*control, start - control->get_global_position(), {}, false,
                style && style->flag(data::ui::Field::drag_back)));
            fleet_drag_receiver->lift_source(*control);
        } else fleet_drag_receiver->start();
        if (audio) audio->ui_sound("GUI_Drag_Fleet");
        return planet;
    }, [control] {
        if (control->is_visible_in_tree() && !static_cast<EawrHudButton*>(control)->is_disabled())
            static_cast<EawrHudButton*>(control)->_pressed();
    });
}

bool GalacticMode::State::ground_stack_drop(const Vector2 point, const bool submit) {
    if (!allowed(*this) || !dragged_ground_planet || dragged_ground_units.empty()
        || !pause_allows(presentation::GalacticPausedAction::fleet_management)) return false;
    const auto origin = dragged_ground_planet;
    galactic_view::ObjectId destination{}, target{};
    std::uint8_t source_slot{};
    std::optional<std::uint8_t> arrival_slot;
    bool hit{}, land_on_arrival{};
    for (const auto& [key, badge] : fleet_badges) {
        if (!badge.shown || !badge.button->is_visible_in_tree() || !badge.button->get_global_rect().has_point(point)) continue;
        if (badge.ground_planet) {
            if (key.first == origin || !pause_allows(presentation::GalacticPausedAction::surface_deploy)) return false;
            destination = key.first; hit = true; land_on_arrival = true; break;
        }
        destination = key.first; hit = true;
        const auto slot = badge.owner == galaxy->local.player ? stack_icon_slot(destination, key.second) : std::nullopt;
        if (destination == origin) {
            if (!slot) return false;
            target = badge.fleet.value_or(0); source_slot = target ? 0 : *slot;
        } else arrival_slot = slot; // GGS-04: as for a fleet, only a local icon names a slot.
        break;
    }
    for (std::size_t icon = 0; !hit && icon < fleet_empty_slots.size(); ++icon) {
        if (!fleet_empty_shown[icon] || !fleet_empty_slots[icon]->is_visible_in_tree()
            || !fleet_empty_slots[icon]->get_global_rect().has_point(point)) continue;
        destination = fleet_drag_planet; hit = true;
        const auto slot = stack_icon_slot(destination, static_cast<std::uint8_t>(icon));
        if (destination != origin) { arrival_slot = slot; continue; }
        if (!slot) return false;
        source_slot = *slot;
    }
    if (!hit && selected_planet == origin && fleet_organize && fleet_organize->is_visible_in_tree()) {
        for (std::size_t panel = 0; panel < fleet_drop_rects.size(); ++panel) {
            if (!fleet_drop_rects[panel].has_point(point)) continue;
            if (!fleet_panels.drop_slot[panel]) return false;
            destination = origin; hit = true;
            const auto* card = shown_panel_cards[panel];
            target = card ? card->fleet.value_or(0) : 0;
            source_slot = target ? 0 : *fleet_panels.drop_slot[panel];
            break;
        }
    }
    if (!hit) {
        if (hud && pointer_over_panel(*hud, point)) return false;
        const auto* picked = picked_planet(point.x, point.y);
        if (!picked || picked->id == origin) return false;
        destination = picked->id;
    }
    std::vector<sim::galactic::PlanetId> path;
    if (destination != origin) {
        if (!pause_allows(presentation::GalacticPausedAction::fleet_move)
            || galactic_view::observer_discovery(*published_snapshot, galaxy->local.player, destination) != true) return false;
        const auto planets = input_planets();
        auto planned = galactic_view::destination_path(*published_snapshot, galaxy->local.player, origin, destination, planets);
        if (!planned) return false;
        path = std::move(*planned); source_slot = 2; // GGS-04 / WGM-199.
    }
    const auto intent = galactic_view::ground_stack_launch(*published_snapshot, galaxy->local.player,
        origin, dragged_ground_units, target, source_slot, std::move(path), arrival_slot, land_on_arrival);
    if (!intent) return false;
    const auto planets = input_planets();
    const auto command = map_input.command(*intent, planets);
    if (!command) return false;
    if (!submit) return true;
    submit_order(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat}, *command, {}});
    ++submitted_orders; ++ground_hud.launch_orders; ground_stack_accepted = true;
    ground_hud.last_launch_units = dragged_ground_units; ground_hud.last_launch_target = target;
    ground_hud.last_launch_slot = source_slot; ground_hud.last_launch_path = intent->path;
    ground_hud.last_launch_land = land_on_arrival; ground_hud.last_launch_arrival = intent->destination_slot;
    if (audio) audio->ui_sound("GUI_Drop_Fleet");
    return true;
}

void GalacticMode::State::build_fleet_drag_receiver() {
    fleet_drag_receiver = memnew(EawrFleetDrag); hud->add_child(fleet_drag_receiver);
    fleet_drag_receiver->set_anchors_and_offsets_preset(Control::PRESET_FULL_RECT);
    fleet_drag_receiver->receiver([this](auto id, auto point, bool submit) {
        return dragged_ground_planet ? ground_stack_drop(point, submit) : fleet_drop(id, point, submit);
    },
        [this] { cancel_fleet_drag(); }, [this](Vector2 point) { fleet_drag_hover(point); });
}

void GalacticMode::State::cancel_fleet_drag() {
    if (dragged_ground_planet) {
        if (!ground_stack_accepted) { ++ground_hud.rejected; if (audio) audio->negative_feedback(); }
        dragged_ground_planet = 0; dragged_ground_units.clear(); ground_stack_accepted = false;
    }
    if (dragged_fleet) ++fleet_drag_ends;
    if (bribe_display) bribe_display->hide();
    bribe_shown = 0;
    dragged_fleet = 0; map_input.dragged = 0; map_input.hyperspace = false;
    dragged_stack.clear(); fleet_drag_planet = 0; hide_empty_fleet_slots(*this);
    if (fleet_drag_highlight) fleet_drag_highlight->hide();
    refresh_fleet_reach();
    dragged_cell_slot.reset(); dragged_cell_type.reset();
    dragged_members.clear();
    dragged_type_stack = false;
    dragged_pathfinder = false;
    if (fleet_drag_receiver) fleet_drag_receiver->cancel();
    if (ground_hud.input && ground_hud.input->drag_art) ground_hud.input->drag_art->cancel();
}

std::optional<std::uint8_t> GalacticMode::State::stack_icon_slot(const galactic_view::ObjectId planet,
    const std::uint8_t icon) const {
    // fleet_stacks.hpp: local-only icons are slots 0/1/2; with another owner
    // present, the centre is slot 1 and the right icon gathers slots 0 and 2.
    // With two or more other owners (split_fleet_planets) the left and right icons are theirs and the centre holds
    // every local slot; a drop on it lands in slot 1, as in the mixed layout.
    if (!mixed_fleet_planets.contains(planet)) return icon <= 2 ? std::optional{icon} : std::nullopt;
    return icon == 1 ? std::optional{std::uint8_t{1}} : std::nullopt;
}

std::vector<std::uint8_t> GalacticMode::State::stack_icon_slots(const galactic_view::ObjectId planet,
    const std::uint8_t icon) const {
    return viewer::galactic::stack_icon_local_slots(mixed_fleet_planets.contains(planet),
        split_fleet_planets.contains(planet), icon);
}

bool GalacticMode::State::fleet_drag_held() const {
    return dragged_fleet || dragged_ground_planet || (ground_hud.pressed_object && map_input.box_end);
}

void GalacticMode::State::hide_fleet_reach_slots() {
    for (auto& [planet, slots] : fleet_reach_slots)
        for (auto* button : slots) if (button) button->hide();
}

// GFDH-03: the source of the held stack and the planets a hyperspace path reaches from it. A held
// fleet uses its own path admission (combat skipping); a held ground stack the plain one.
void GalacticMode::State::refresh_fleet_reach() {
    galactic_view::ObjectId origin{};
    bool combat_skip = false;
    // GHUD-S103: a held unit cell reaches no other planet, so it lights no slots there.
    if (published_snapshot && galaxy && fleet_drag_held() && dragged_members.empty()) {
        if (dragged_fleet) {
            if (const auto* source = local_fleet(*this, dragged_fleet); source && !source->motion.transit) {
                origin = source->orbit;
                const auto skip = published_snapshot->fleet_combat_skip(dragged_fleet);
                combat_skip = skip && skip.value();
            }
        } else {
            origin = dragged_ground_planet ? dragged_ground_planet : selected_planet;
        }
    }
    // Same source, same publication: nothing to do (the per-frame path).
    if (origin == fleet_reach_origin && (!origin || fleet_reach_publication == published_snapshot)) return;
    std::vector<galactic_view::ObjectId> next;
    if (origin) {
        const auto planets = input_planets();
        auto key = galactic_view::reach_key(*published_snapshot, galaxy->local.player, origin, planets, combat_skip);
        fleet_reach_origin = origin; fleet_reach_publication = published_snapshot;
        // A new publication with unchanged movement inputs keeps the set: no searches.
        if (key == fleet_reach_key) return;
        ++fleet_reach_builds;
        next = galactic_view::reachable_destinations(*published_snapshot, galaxy->local.player, origin, planets, combat_skip);
        fleet_reach_key = std::move(key);
    } else {
        fleet_reach_origin = 0; fleet_reach_publication = nullptr; fleet_reach_key = {};
    }
    if (next == fleet_reach_planets) return;
    // Re-place the planets that gain or lose slots (ground drags do not re-place every planet).
    hide_fleet_reach_slots();
    const auto unplace = [this](const galactic_view::ObjectId id) {
        if (const auto label = planet_label_records.find(id); label != planet_label_records.end()) label->second.placed = false;
    };
    for (const auto id : fleet_reach_planets) unplace(id);
    for (const auto id : next) unplace(id);
    hud_label_key.reset();
    fleet_reach_planets = std::move(next);
    // GFDH-04: a held ground stack lights its empty receivers by this set, which arrives after the drag-start rebuild.
    if (!dragged_fleet && !dragged_ground_units.empty()) fleet_layout_dirty = true;
}

galactic_view::ObjectId GalacticMode::State::fleet_reach_slot_planet(const Vector2 point) const {
    for (const auto& [planet, slots] : fleet_reach_slots)
        for (const auto* button : slots)
            if (button && button->is_visible_in_tree() && button->get_global_rect().has_point(point)) return planet;
    return 0;
}

void GalacticMode::State::fleet_drag_hover(const Vector2 point) {
    const auto change_planet = [this](const galactic_view::ObjectId planet) {
        if (planet == fleet_drag_planet) return;
        hide_empty_fleet_slots(*this);
        // Hover receivers change without a simulation publication (especially paused).
        // Re-place both ends so the shared empty-slot controls appear at the new planet.
        hud_label_key.reset();
        for (const auto id : {fleet_drag_planet, planet})
            if (const auto label = planet_label_records.find(id); label != planet_label_records.end())
                label->second.placed = false;
        fleet_drag_planet = planet;
    };
    if (fleet_drag_highlight) fleet_drag_highlight->hide();
    if (!fleet_drag_held()) {
        show_drag_bribe(point, 0); hide_empty_fleet_slots(*this); change_planet(0); return;
    }
    if (hud && pointer_over_panel(*hud, point)) {
        show_drag_bribe(point, 0);
        hide_empty_fleet_slots(*this);
        change_planet(0);
        return;
    }
    // The pointer's planet: one of its stack icons (empty ones included, so the
    // shown targets stay while the pointer moves onto them) or its pick area.
    galactic_view::ObjectId planet{};
    if (destruction_hud.slot && destruction_hud.slot->is_visible_in_tree()
        && destruction_hud.slot->get_global_rect().has_point(point) && destruction_hud.drop)
        planet = destruction_hud.drop->planet;
    // Action slots can sit outside the planet pick area.
    for (const auto* slots : {&destruction_hud.ability_slots, &destruction_hud.raid_slots})
        for (const auto& [owner, slot] : *slots)
            if (!planet && slot.button && slot.button->is_visible_in_tree() && slot.button->get_global_rect().has_point(point))
                planet = owner;
    for (std::size_t icon = 0; icon < fleet_empty_slots.size() && !planet; ++icon)
        if (fleet_empty_shown[icon] && fleet_empty_slots[icon]->is_visible_in_tree()
            && fleet_empty_slots[icon]->get_global_rect().has_point(point)) planet = fleet_drag_planet;
    // GFDH-03: another reachable planet's shown slot takes the pointer to that planet.
    if (!planet) planet = fleet_reach_slot_planet(point);
    for (const auto& [key, badge] : fleet_badges) {
        if (planet) break;
        if (badge.shown && badge.button->is_visible_in_tree() && badge.button->get_global_rect().has_point(point))
            planet = key.first;
    }
    if (!planet) if (const auto* picked = picked_planet(point.x, point.y)) planet = picked->id;
    change_planet(planet);
    fleet_drag_pointer = point;
    show_fleet_drag_highlight(point, planet);
    show_drag_bribe(point, planet);
}

// WGM-84/85: while a fleet or ground stack is held over a planet, the original shows the route's bribe beside the pointer
// (bribe_display): "Bribe:" and the cost in whole credits, white when the local credits cover it and red when not. Its centre
// sits 20 layout units right of and below the pointer, or on the other side where that leaves the screen; the authored icon
// (I_bribe.tga) is not in the stock data, so the stock display is its two texts at their authored offsets. A held unit cell
// shows none, as in the original.
void GalacticMode::State::show_drag_bribe(const Vector2 point, const galactic_view::ObjectId planet) {
    const auto hide = [this] { if (bribe_display) bribe_display->hide(); bribe_shown = 0; };
    const auto* style = command_catalog.find("bribe_display");
    if (!planet || !published_snapshot || !galaxy || !style || !hud || !hud_fonts || !command_bar || !battle_text
        || !dragged_members.empty()) return hide();
    const auto planets = input_planets();
    std::vector<sim::galactic::PlanetId> path;
    std::vector<sim::galactic::FleetMember> departing;
    if (dragged_fleet) {
        const auto intent = galactic_view::fleet_destination_intent(*published_snapshot, galaxy->local.player, dragged_fleet,
            planet, planets, dragged_stack);
        if (!intent || intent->kind != galactic_view::DropKind::move || !published_snapshot->movement()) return hide();
        path = intent->path;
        // The stack merges into the dragged fleet and departs as that one fleet (#3072).
        const auto fleets = published_snapshot->fleets();
        const auto source = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == dragged_fleet; });
        if (source == fleets.end()) return hide();
        auto merged = *source;
        for (const auto other : dragged_stack) if (other != dragged_fleet) {
            const auto row = std::find_if(fleets.begin(), fleets.end(), [&](const auto& fleet) { return fleet.id == other; });
            if (row != fleets.end()) merged.members.insert(merged.members.end(), row->members.begin(), row->members.end());
        }
        departing = galactic_view::departing_members(merged, *published_snapshot->movement());
    } else if (dragged_ground_planet) {
        auto planned = galactic_view::destination_path(*published_snapshot, galaxy->local.player, dragged_ground_planet, planet, planets);
        if (!planned) return hide();
        path = std::move(*planned);
        // The launched surface identities are the departing fleet's members.
        for (const auto id : dragged_ground_units)
            if (const auto type = published_snapshot->current_type(id)) departing.push_back({id, type.value()});
    } else return hide();
    const auto cost = galactic_view::route_bribe(*published_snapshot, galaxy->local.player, path, departing);
    if (cost <= 0) return hide();
    std::int64_t credits = 0;
    if (const auto& economy = published_snapshot->player_economy())
        for (const auto& row : economy->players) if (row.player == galaxy->local.player) credits = row.credits.raw() / sim::math::Fixed::scale;
    const float scale = static_cast<float>(command_bar->placement().scale);
    if (scale <= 0) return hide();
    if (!bribe_display) {
        bribe_display = memnew(Control); bribe_display->set_name("bribe_display");
        bribe_display->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        bribe_display->set_z_index(galactic_view::hud_layer::tooltip);
        hud->add_child(bribe_display);
        for (auto& text : bribe_texts) {
            text = memnew(Label); text->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            text->set_vertical_alignment(VERTICAL_ALIGNMENT_CENTER);
            bribe_display->add_child(text);
        }
    }
    const auto face = hud_fonts->resolve({std::string(style->text(data::ui::Field::font_name)),
        style->integer(data::ui::Field::font_point_size).value_or(0)}, "english");
    const int pixels = std::max(1, presentation::ui::font_pixel_height(face.point_size, camera.height));
    const Color ink = cost <= credits ? Color(1, 1, 1) : Color(1, 0, 0);
    const std::array<std::string, 2> words{battle_text("TEXT_BRIBE_DISPLAY_TEXT"), std::to_string(cost)};
    const std::array<data::ui::Vec2, 2> offsets{style->vec2(data::ui::Field::text_offset).value_or(data::ui::Vec2{}),
        style->vec2(data::ui::Field::text_offset2).value_or(data::ui::Vec2{})};
    const float margin = 20.0F * scale;
    Vector2 centre(point.x + margin, point.y + margin);
    if (centre.x > static_cast<float>(camera.width)) centre.x -= 2 * margin;
    if (centre.y > static_cast<float>(camera.height)) centre.y -= 2 * margin;
    const int shadow = static_cast<int>(std::max(1.0F, std::round(scale)));
    for (std::size_t index = 0; index < bribe_texts.size(); ++index) {
        auto* label = bribe_texts[index];
        label->set_text(String::utf8(words[index].c_str()));
        label->add_theme_font_override("font", hud_fonts->font(face));
        label->add_theme_font_size_override("font_size", pixels);
        label->add_theme_color_override("font_color", ink);
        if (style->flag(data::ui::Field::text_emboss)) { // the kit text's emboss: a 0.75 black copy one source pixel down-right
            label->add_theme_color_override("font_shadow_color", Color(0, 0, 0, 0.75F));
            label->add_theme_constant_override("shadow_offset_x", shadow);
            label->add_theme_constant_override("shadow_offset_y", shadow);
        }
        const auto size = label->get_minimum_size();
        // Text offsets are y-up shell units from the centre; a left-justified text starts there, centred on it vertically.
        label->set_position(Vector2(centre.x + offsets[index].x * scale, centre.y - offsets[index].y * scale - size.y / 2));
        label->set_size(size);
    }
    bribe_shown = cost;
    bribe_display->show();
}

// GFDH-01: the hovered map icon (a shown empty slot or a fleet stack) draws the g_planet_fleet
// Mouse_Over_Texture_Name quad additively over its art: the third entry for an empty slot, the
// first for a fleet. The hover admits the source planet or a planet a hyperspace path reaches.
// GFDH-04: the planet's action slot (g_special_ability, its first entry) and a ground control that takes the drop
// (g_planet_land_forces, its second entry) draw their own quad the same way.
void GalacticMode::State::show_fleet_drag_highlight(const Vector2 point, const galactic_view::ObjectId planet) {
    if (fleet_drag_highlight) fleet_drag_highlight->hide();
    if (!planet || !fleet_drag_held()) return;
    const auto under = [&](TextureButton* button) {
        return button && button->is_visible_in_tree() && button->get_global_rect().has_point(point);
    };
    TextureButton* target = nullptr;
    const char* component = "g_planet_fleet";
    std::size_t texture_index = 0;
    // The action slot takes any held icon (GFDH-04).
    for (auto* slots : {&destruction_hud.ability_slots, &destruction_hud.raid_slots}) {
        const auto found = slots->find(static_cast<sim::galactic::PlanetId>(planet));
        if (!target && found != slots->end() && under(found->second.button)) target = found->second.button;
    }
    if (!target && destruction_hud.drop && destruction_hud.drop->planet == planet && under(destruction_hud.slot))
        target = destruction_hud.slot;
    if (target) component = "g_special_ability";
    // A ground control takes a held fleet at its own planet, on an allied surface or as a raid; held ground units on another
    // allied surface (GFDH-04).
    for (const auto& [key, badge] : fleet_badges) {
        if (target) break;
        if (key.first != planet || !badge.ground_planet || !badge.shown || !under(badge.button)) continue;
        const bool raid = std::any_of(destruction_hud.raids.begin(), destruction_hud.raids.end(),
            [&](const auto& row) { return row.planet == planet; });
        const bool admitted = dragged_fleet ? planet == fleet_reach_origin || badge.allied || raid
                                            : badge.allied && planet != fleet_reach_origin
                                                && std::binary_search(fleet_reach_planets.begin(), fleet_reach_planets.end(), planet);
        if (!admitted) return;
        target = badge.button; component = "g_planet_land_forces"; texture_index = 1;
    }
    if (!target) {
        bool empty_target = false;
        if (planet == fleet_drag_planet)
            for (std::size_t icon = 0; icon < fleet_empty_slots.size() && !target; ++icon)
                if (fleet_empty_shown[icon] && under(fleet_empty_slots[icon])) { target = fleet_empty_slots[icon]; empty_target = true; }
        for (const auto& [key, badge] : fleet_badges) {
            if (target) break;
            if (key.first == planet && !badge.ground_planet && badge.shown && under(badge.button)) target = badge.button;
        }
        // GFDH-01: a held fleet admits any planet it can reach. A held ground stack lights exactly what its release
        // takes, by the release's own decision; a pressed company its own planet only.
        if (!target || (dragged_fleet ? !std::binary_search(fleet_reach_planets.begin(), fleet_reach_planets.end(), planet)
                        : dragged_ground_planet ? !ground_stack_drop(point, false) : planet != fleet_reach_origin)) return;
        texture_index = empty_target ? 2 : 0;
    }
    const auto* style = command_catalog.find(component);
    if (!style) return;
    const auto textures = style->list(data::ui::Field::mouse_over_texture_name);
    if (texture_index >= textures.size()) return;
    auto texture = command_texture(textures[texture_index]);
    const auto normal = target->get_texture_normal();
    if (texture.is_null() || normal.is_null() || normal->get_width() <= 0) return;
    if (!fleet_drag_highlight) {
        fleet_drag_highlight = memnew(TextureRect);
        fleet_drag_highlight->set_name("fleet_drag_highlight");
        fleet_drag_highlight->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        fleet_drag_highlight->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
        fleet_drag_highlight->set_stretch_mode(TextureRect::STRETCH_SCALE);
        Ref<CanvasItemMaterial> material; material.instantiate();
        material->set_blend_mode(CanvasItemMaterial::BLEND_MODE_ADD);
        fleet_drag_highlight->set_material(material);
    }
    if (fleet_drag_highlight->get_parent() != target) {
        if (fleet_drag_highlight->get_parent()) fleet_drag_highlight->get_parent()->remove_child(fleet_drag_highlight);
        target->add_child(fleet_drag_highlight);
    }
    if (fleet_drag_highlight_texture != textures[texture_index]) {
        // The quad adds its authored RGB independently of its stored alpha (GFDH-01).
        if (auto image = texture->get_image(); image.is_valid()) {
            image->convert(Image::FORMAT_RGB8);
            texture = ImageTexture::create_from_image(image);
        }
        fleet_drag_highlight->set_texture(texture);
        fleet_drag_highlight_texture = textures[texture_index];
    }
    const auto size = fleet_drag_highlight->get_texture()->get_size() * (target->get_size().x / normal->get_width());
    fleet_drag_highlight->set_position((target->get_size() - size) * 0.5F);
    fleet_drag_highlight->set_size(size);
    fleet_drag_highlight->show();
}

bool GalacticMode::State::submit_fleet_stack(const galactic_view::DropIntent& intent,
    const std::span<const galactic_view::ObjectId> stack) {
    const auto planets = input_planets();
    const auto order = map_input.command(intent, planets);
    if (!order) return false;
    auto commands = galactic_view::fleet_stack_orders(*published_snapshot, galaxy->local.player, intent, stack, *order,
        [this](const auto fleet, const auto planet) { return hero_ability_drop(fleet, planet); });
    if (!commands) return false;
    for (auto& command : *commands) {
        submit_order(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat}, std::move(command), {}});
        ++submitted_orders;
    }
    return true;
}

bool GalacticMode::State::request_pathfinder(const sim::galactic::FleetId fleet, const sim::EntityId member, const bool submit) {
    if (!allowed(*this)) return false;
    const auto frame = game->frame(sim::SeatId{galaxy->local.seat});
    if (!frame.latest) return false;
    const bool pending = frame.pending_conflict != nullptr;
    const bool hold = galactic_view::fleet_orders_held(frame, sim::SeatId{galaxy->local.seat}, galaxy->local.player);
    const auto order = presentation::ui::fleet_pathfinder_order(*frame.latest, sim::SeatId{galaxy->local.seat}, fleet, member, hold, pending);
    if (!order) return false;
    if (submit) {
        submit_order(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat}, *order, {}});
        ++submitted_orders; ++fleet_drag_orders;
        if (audio) audio->ui_sound("GUI_Drop_Fleet");
    }
    return true;
}

bool GalacticMode::State::fleet_drop(std::uint64_t id, Vector2 point, bool submit) {
    if (!allowed(*this) || id != dragged_fleet) return false;
    const auto* source = local_fleet(*this, id);
    if (!source) return false; // Stable identity is revalidated at the current publication.
    if (fleet_organize && fleet_organize->is_visible_in_tree()) {
        for (const auto& [name, control] : fleet_buttons) {
            if (!name.ends_with("_0000") || !control->is_visible_in_tree() || !control->get_global_rect().has_point(point)) continue;
            // A disabled frame (another owner's panel, tutorial lock) is no drop target (#4029 follow-up).
            if (control->is_disabled()) return false;
            const auto panel = static_cast<std::size_t>(name[1] - '1');
            if (source->orbit != selected_planet || galactic_view::fleet_panel_for_slot(fleet_panels.mode, source->orbit_slot) != panel
                || dragged_members.size() != 1) return false;
            if (!request_pathfinder(id, dragged_members.front().member, false)) return false;
            // A panel can aggregate several native fleets. Replace its old selector
            // through commands too; presentation never clears a published flag itself.
            std::vector<sim::galactic::FleetId> clear;
            for (const auto& fleet : published_snapshot->fleets()) {
                if (fleet.id == id || fleet.owner != source->owner || fleet.orbit != source->orbit || fleet.motion.transit
                    || galactic_view::fleet_panel_for_slot(fleet_panels.mode, fleet.orbit_slot) != panel) continue;
                if (std::any_of(fleet.members.begin(), fleet.members.end(), [](const auto& member) { return member.pathfinder; })) {
                    if (!request_pathfinder(fleet.id, 0, false)) return false;
                    clear.push_back(fleet.id);
                }
            }
            if (submit) for (const auto fleet : clear) static_cast<void>(request_pathfinder(fleet, 0, true));
            return request_pathfinder(id, dragged_members.front().member, submit);
        }
        // GHUD-R44: returning the selector to its fleet's ordinary area clears it;
        // it never transfers the whole fleet or changes membership.
        if (dragged_pathfinder) {
            const auto panel = galactic_view::fleet_panel_for_slot(fleet_panels.mode, source->orbit_slot);
            return source->orbit == selected_planet && fleet_drop_rects[panel].has_point(point)
                && request_pathfinder(id, 0, submit);
        }
    }
    if (dragged_pathfinder) return false;
    // GHUD-S103: a held unit cell has no receiver outside the focused planet's panels and ground control. Only
    // a whole fleet (its galaxy stack or card) travels, merges by stack icon or takes a planet's action slot.
    const bool unit_cell = !dragged_members.empty();
    for (const auto& [planet, slot] : destruction_hud.raid_slots)
        if (slot.button && slot.button->is_visible_in_tree() && slot.button->get_global_rect().has_point(point))
            return drop_raid(id, planet, submit);
    for (const auto& [planet, slot] : destruction_hud.ability_slots)
        if (slot.button && slot.button->is_visible_in_tree() && slot.button->get_global_rect().has_point(point))
            return drop_hero_ability(id, submit, planet);
    // WGCH-154: the first galaxy special slot consumes its own release before
    // ordinary fleet movement. A rejection cannot fall through into the world.
    if (destruction_hud.slot && destruction_hud.slot->is_visible_in_tree()
        && destruction_hud.slot->get_global_rect().has_point(point))
        return destruction_source(id)
            ? source->orbit == destruction_hud.facts->planet && drop_destruction(id, submit)
            : drop_hero_ability(id, submit);
    if (fleet_organize && fleet_organize->is_visible_in_tree()) {
        for (const auto& [name, button] : ground_hud.buttons) {
            if (!button->is_visible_in_tree() || !button->get_global_rect().has_point(point)) continue;
            if (name == "b_underground") return false; // Ability/raid provider seam, #2263/#1156.
            // GHUD-S68: the structure slots bind a click only (no receive logic): a drop there is rejected.
            if (name.starts_with("Planet_structure_")) return false;
            // #7178: a dragged unit cell lands that unit only (over a defended enemy surface: invades with it alone,
            // GGS-10); a whole card or stack icon keeps the fleet landing.
            const bool accepted = dragged_members.empty() ? request_ground_land(submit, id)
                : request_ground_land_members(submit, dragged_members);
            if (accepted && submit) {
                ++fleet_drag_orders; last_fleet_drag_kind = galactic_view::DropKind::land;
                last_fleet_drag_source = id; last_fleet_drag_target = 0; last_fleet_drag_destination = selected_planet;
            }
            return accepted;
        }
    }
    std::optional<galactic_view::DropIntent> intent;
    if (fleet_organize && fleet_organize->is_visible_in_tree()) {
        for (std::size_t slot = 0; slot < fleet_drop_rects.size(); ++slot) {
            if (!fleet_drop_rects[slot].has_point(point)) continue;
            if (source->orbit != selected_planet
                || !pause_allows(presentation::GalacticPausedAction::fleet_management)) return false;
            // WGUI-175: the other owner's panel takes no drop; a local panel names the orbit slot it stands for.
            if (!fleet_panels.drop_slot[slot]) return false;
            const std::uint8_t orbit_slot = *fleet_panels.drop_slot[slot];
            if (!dragged_members.empty()) {
                const auto& cells = fleet_cell_rects[slot];
                const auto cell = std::find_if(cells.begin(), cells.end(), [point](const auto& rect) { return rect.has_point(point); });
                if (cell == cells.end()) return false;
                const auto authored = static_cast<std::size_t>(cell - cells.begin());
                // Linked footprint cells draw one native button. Receiving on
                // that button names its anchor, including its enlarged hit area.
                // A raw empty-cell drop still names the authored cell itself.
                std::vector<presentation::ui::PixelRect> buttons(fleet_group_buttons[slot].size());
                for (std::size_t at = 0; at < buttons.size(); ++at) {
                    const auto found = fleet_buttons.find(fleet_group_buttons[slot][at]);
                    if (found == fleet_buttons.end() || !found->second->is_visible_in_tree()) continue;
                    const auto rect = found->second->get_global_rect();
                    buttons[at] = {rect.position.x, rect.position.y, rect.size.x, rect.size.y};
                }
                const auto index = galactic_view::fleet_member_target_cell(authored, buttons, {point.x, point.y});
                const bool reorder = dragged_cell_slot == slot;
                const auto* target = shown_panel_cards[slot];
                // GHUD-S87: a safe target joins matching destination units;
                // an unlike-type/footprint collision keeps a separate placement.
                const auto selected = [&](const sim::galactic::ObservedFleetGroup& group) {
                    return group.representative && std::any_of(dragged_members.begin(), dragged_members.end(),
                        [&](const auto& ref) { return ref.member == *group.representative; });
                };
                presentation::ui::FleetCellIcon moving;
                if (dragged_cell_slot) if (const auto* card = shown_panel_cards[*dragged_cell_slot])
                    for (std::size_t group = 0; group < card->groups.size(); ++group)
                        if (selected(card->groups[group])) { moving = fleet_cell_looks[*dragged_cell_slot][group].footprint; break; }
                std::vector<presentation::ui::FleetCellIcon> icons;
                std::vector<std::optional<sim::galactic::TypeId>> types;
                if (target) for (std::size_t group = 0; group < target->groups.size(); ++group) {
                    if (reorder && selected(target->groups[group]) && (dragged_type_stack || target->groups[group].count == 1)) continue;
                    auto icon = fleet_cell_looks[slot][group].footprint;
                    if (fleet_cell_layouts[slot].groups[group]) icon.previous = fleet_cell_layouts[slot].groups[group]->cell;
                    icon.nearest = false; icons.push_back(icon); types.push_back(target->groups[group].type);
                }
                std::vector<std::optional<presentation::ui::FleetCellCoordinate>> coordinates;
                for (const auto& name : fleet_group_buttons[slot]) coordinates.push_back(presentation::ui::fleet_cell_coordinate(name));
                if (!dragged_cell_type) return false;
                const auto placement = galactic_view::fleet_member_cell_drop(coordinates, types, icons, moving,
                    *dragged_cell_type, index);
                if (!placement) return false;
                if (!reorder) {
                    const auto fleet = target && target->fleet ? *target->fleet : 0;
                    if (fleet && !local_fleet(*this, fleet)) return false;
                    if (!submit) return true;
                    submit_order(platform::LiveGameOrder{sim::SeatId{galaxy->local.seat},
                        sim::galactic::TransferFleetMembers{dragged_members, fleet,
                            fleet ? std::uint8_t{} : orbit_slot}, {}});
                    ++submitted_orders; ++fleet_drag_orders;
                }
                if (!submit) return true;
                std::vector<sim::EntityId> incoming, matching;
                for (const auto& member : dragged_members) incoming.push_back(member.member);
                if (placement->second) {
                    const auto actors = published_snapshot->actor_records();
                    for (const auto& fleet : published_snapshot->fleets()) {
                        if (fleet.owner != galaxy->local.player || fleet.orbit != selected_planet
                            || galactic_view::fleet_panel_for_slot(fleet_panels.mode, fleet.orbit_slot) != slot
                            || fleet.motion.transit) continue;
                        for (const auto& member : fleet.members) {
                            const auto actor = std::lower_bound(actors.begin(), actors.end(), member.id,
                                [](const auto& row, auto key) { return row.id < key; });
                            const auto type = actor != actors.end() && actor->id == member.id && actor->original_type
                                ? actor->original_type : member.type;
                            if (type == *dragged_cell_type) matching.push_back(member.id);
                        }
                    }
                }
                galactic_view::remember_fleet_member_drop(fleet_gui_indices, incoming, matching, *placement);
                fleet_layout_dirty = true;
                if (reorder) ++fleet_cell_reorders;
                last_fleet_drag_kind = target && target->fleet ? galactic_view::DropKind::merge : galactic_view::DropKind::orbit_slot;
                last_fleet_drag_source = id; last_fleet_drag_target = target && target->fleet ? *target->fleet : 0;
                last_fleet_drag_destination = selected_planet;
                if (audio) audio->ui_sound("GUI_Drop_Fleet");
                return true;
            }
            const auto* target = shown_panel_cards[slot];
            if (target && target->fleet) {
                // A source already shown on the slot's card is in that stack.
                if (std::any_of(dragged_stack.begin(), dragged_stack.end(),
                        [target](auto fleet) { return sim::galactic::holds_fleet(*target, fleet); })
                    || sim::galactic::holds_fleet(*target, id) || !local_fleet(*this, *target->fleet)) return false;
                intent = galactic_view::DropIntent{galactic_view::DropKind::merge, id, *target->fleet, selected_planet, {}, {}, {}, {}};
            } else {
                if (source->orbit_slot == orbit_slot) return false;
                intent = galactic_view::DropIntent{galactic_view::DropKind::orbit_slot, id, 0, selected_planet, {},
                    orbit_slot, {}, {}};
            }
            break;
        }
    }
    galactic_view::ObjectId destination{};
    std::optional<std::uint8_t> destination_slot;
    if (!intent) {
        for (std::size_t index = 0; index < radar_controls.size(); ++index) {
            const auto* radar = radar_controls[index];
            if (!radar || !radar->is_visible_in_tree() || !radar->get_global_rect().has_point(point)) continue;
            if (unit_cell) return false; // GHUD-S103
            for (const auto& [planet, blip] : radar_blips[index])
                if (blip->is_visible_in_tree() && blip->get_global_rect().has_point(point)) { destination = planet; break; }
            if (!destination) return false; // Radar empty space is never a planet command.
        }
        if (!destination) {
            // An unrelated HUD surface cannot become a world drop through it.
            for (const auto* shell : {command_bar, fleet_organize, advanced_map_shell})
                if (shell && shell->is_visible_in_tree() && shell->hit(point.x, point.y)) return false;
            // #3072: an empty stack icon of the hovered planet is a slot target.
            for (std::size_t icon = 0; icon < fleet_empty_slots.size(); ++icon) {
                if (!fleet_empty_shown[icon] || !fleet_empty_slots[icon]->is_visible_in_tree()
                    || !fleet_empty_slots[icon]->get_global_rect().has_point(point)) continue;
                if (unit_cell) return false; // GHUD-S103
                const auto slot = stack_icon_slot(fleet_drag_planet, static_cast<std::uint8_t>(icon));
                if (fleet_drag_planet != source->orbit) { destination = fleet_drag_planet; destination_slot = slot; break; }
                if (!slot || source->orbit_slot == *slot) return false;
                intent = galactic_view::DropIntent{galactic_view::DropKind::orbit_slot, id, 0, source->orbit, {}, *slot, {}, {}};
                break;
            }
            for (const auto& [key, badge] : fleet_badges) {
                if (intent || destination) break;
                if (!badge.shown || !badge.button->is_visible_in_tree()
                    || !badge.button->get_global_rect().has_point(point)) continue;
                if (badge.ground_planet) {
                    // GGS-05: only the existing same-planet landing command is expressible here. On a non-allied
                    // surface that landing is the invasion (WGM-39/42); the ground control is its target too.
                    if (key.first != source->orbit || !pause_allows(presentation::GalacticPausedAction::surface_deploy)) return false;
                    if (dragged_stack.size() > 1 && !pause_allows(presentation::GalacticPausedAction::fleet_management)) return false;
                    const auto* roster = command_roster(key.first);
                    if (!roster || !roster->accessible
                        || (dragged_members.empty()
                            ? !galactic_view::fleet_can_land(*published_snapshot, galaxy->local.player, id, dragged_stack)
                            : !galactic_view::dragged_units_landing(*published_snapshot, galaxy->local.player, key.first, dragged_members)))
                        return false;
                    intent = galactic_view::DropIntent{galactic_view::DropKind::land, id, 0, key.first, {}, {}, {}, {}};
                    break;
                }
                if (unit_cell) return false; // GHUD-S103
                if (badge.owner != galaxy->local.player) {
                    // GHUD-S77: a foreign stack is its planet, never a merge
                    // target or a request for the foreign fleet's orbit slot.
                    destination = key.first;
                    break;
                }
                if (key.first != source->orbit) {
                    // #3072: another planet's own stack: move there, into that stack's slot.
                    destination = key.first; destination_slot = stack_icon_slot(key.first, key.second);
                    break;
                }
                galactic_view::ObjectId target = badge.fleet ? *badge.fleet : 0;
                if (!target) {
                    const auto row = std::find_if(galaxy->fleets.begin(), galaxy->fleets.end(),
                        [&](const auto& value) { return value.planet == key.first && value.owner == badge.owner; });
                    if (row != galaxy->fleets.end()) target = row->fleet;
                }
                if (!target || target == id || !local_fleet(*this, target)
                    || std::find(dragged_stack.begin(), dragged_stack.end(), target) != dragged_stack.end()) return false;
                intent = galactic_view::DropIntent{galactic_view::DropKind::merge, id, target, source->orbit, {}, {}, {}, {}};
                break;
            }
            if (!intent && !destination) {
                if (unit_cell) return false; // GHUD-S103
                const auto* picked = picked_planet(point.x, point.y);
                if (!picked) return false;
                destination = picked->id;
            }
        }
        if (!intent) {
            if (destination == source->orbit || galactic_view::observer_discovery(*published_snapshot, galaxy->local.player, destination) != true)
                return false;
            if (!pause_allows(presentation::GalacticPausedAction::fleet_move)
                || (dragged_stack.size() > 1 && !pause_allows(presentation::GalacticPausedAction::fleet_management))) return false;
            if (!submit) return published_snapshot->movement() != nullptr;
            // Search only on release, never in the GUI's per-frame drop predicate.
            const auto planets = input_planets();
            intent = galactic_view::fleet_destination_intent(*published_snapshot, galaxy->local.player, id, destination, planets, dragged_stack);
            if (intent) intent->destination_slot = destination_slot;
        }
    }
    if (!intent) return false;
    if (intent->kind == galactic_view::DropKind::land && !dragged_members.empty()) {
        // #7178: the dragged unit cell lands that unit only.
        const bool accepted = request_ground_land_members(submit, dragged_members);
        if (accepted && submit) {
            ++fleet_drag_orders; last_fleet_drag_kind = galactic_view::DropKind::land;
            last_fleet_drag_source = id; last_fleet_drag_target = intent->target; last_fleet_drag_destination = intent->planet;
        }
        return accepted;
    }
    if (intent->kind == galactic_view::DropKind::land
        && !galactic_view::fleet_can_land(*published_snapshot, galaxy->local.player, id, dragged_stack)) return false;
    if (!pause_allows(intent->kind == galactic_view::DropKind::move ? presentation::GalacticPausedAction::fleet_move
            : intent->kind == galactic_view::DropKind::land ? presentation::GalacticPausedAction::surface_deploy
            : presentation::GalacticPausedAction::fleet_management)) return false;
    if (!submit) return true;
    if (!submit_fleet_stack(*intent, dragged_stack)) return false;
    // WGP-184: a same-owner merge drop (only local fleets are merge targets here).
    if (intent->kind == galactic_view::DropKind::merge && audio) audio->ui_sound("GUI_Drop_Fleet");
    ++fleet_drag_orders; last_fleet_drag_kind = intent->kind;
    last_fleet_drag_source = id; last_fleet_drag_target = intent->target; last_fleet_drag_destination = intent->planet;
    return true;
}
} // namespace eawr::presentation::godot_backend

namespace eawr::presentation::godot_backend {
// CU-13: the original shows the open hand over a shown, enabled command-bar control authored Drag_And_Drop: a planet's
// fleet and ground icons, the fleet panel's cards and cells, the planet's unit pads and the land tray's slots.
bool GalacticMode::State::pointer_can_grab(const Vector2 point, const Control* hovered) const {
    if (const auto* drag = Object::cast_to<EawrFleetDrag>(hovered); drag && drag->grabbable()) {
        const auto* source = Object::cast_to<BaseButton>(drag->get_parent());
        return source && source->is_visible_in_tree() && !source->is_disabled();
    }
    const auto authored = [this](const std::string& name) {
        const auto* component = command_catalog.find(name);
        return component && component->flag(data::ui::Field::drag_and_drop);
    };
    if (ground_hud.input && hovered == ground_hud.input && fleet_organize && fleet_organize->is_visible_in_tree()) {
        for (const auto& widget : ground_hud.widgets) {
            const auto name = "Pad_" + (widget.id < 10 ? std::string("0") : std::string{}) + std::to_string(widget.id);
            const auto button = ground_hud.buttons.find(name);
            if (button != ground_hud.buttons.end() && widget.enabled && widget.object && widget.visible
                && button->second->get_global_rect().has_point(point)) return authored(name);
        }
    }
    for (std::size_t slot = 0; slot < land_fleet_buttons.size(); ++slot) {
        const auto* button = land_fleet_buttons[slot];
        if (button && slot < land_tray_shown.size() && button->is_visible_in_tree() && !button->is_disabled()
            && button->get_global_rect().has_point(point)) return authored(galactic_view::land_tray_slot_name(slot));
    }
    return false;
}
} // namespace eawr::presentation::godot_backend
