#include "battle_input.hpp"
#include "land_hardpoint_ui.hpp"
#include "interface_switch.hpp"
#include "key_map_input.hpp"
#include "settings_store.hpp"
#include "eawr/net/match_chat_hub.hpp"

#include "eawr/presentation/live/land_minimap_input.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world2d.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <limits>
#include <map>
#include <utility>

namespace eawr::presentation::godot_backend {
using namespace godot;

namespace {
// OF-06: take all three coordinates from one terrain intersection, independently
// of the order payload and voice destination.
[[nodiscard]] std::optional<sim::math::Vec3> land_feedback_point(const std::optional<ui::Vec3f>& hit) {
    if (!hit) return std::nullopt;
    const auto x = scene::fixed_from_binary32((*hit)[0]);
    const auto y = scene::fixed_from_binary32((*hit)[1]);
    const auto z = scene::fixed_from_binary32((*hit)[2]);
    if (!x || !y || !z) return std::nullopt;
    return sim::math::Vec3{x.value(), y.value(), z.value()};
}

[[nodiscard]] ui::Modifiers modifiers_of(const InputEventWithModifiers& event) {
    return ui::Modifiers{event.is_shift_pressed(), event.is_ctrl_pressed(), event.is_alt_pressed()};
}

[[nodiscard]] const ui::PlayerSettings& key_settings() {
    static const ui::PlayerSettings defaults;
    const auto* saved = ActiveSettings::get();
    return saved != nullptr ? *saved : defaults;
}

// KM-B6: a chord whose first holder is a scroll row is the camera's (KM-S5: a command listed before the scroll rows keeps
// a chord it shares with one).
[[nodiscard]] bool camera_holds(const InputEventKey& event) {
    const auto* saved = ActiveSettings::get();
    if (saved == nullptr || event.is_meta_pressed()) return false;
    const auto* holder = ui::find_key_command(ui::retail_holder_of(*saved, key_map_chord(event)));
    return holder != nullptr && holder->consumer == ui::camera_scroll_consumer;
}

// #10798: the keys that only show information, so a view that commands nothing answers them too.
[[nodiscard]] constexpr bool information_action(const ui::BattleKeyAction action) noexcept {
    using Action = ui::BattleKeyAction;
    return action == Action::player_list || action == Action::mission_holocron || action == Action::overview
        || action == Action::toggle_interface;
}

} // namespace

bool BattleInput::ping_input(const Ref<InputEvent>& event, BattleCamera& space) {
    if (const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr());
        button && button->get_button_index() == MOUSE_BUTTON_LEFT) {
        const auto point = button->get_position();
        return ping_click_.handle(button->is_pressed(), point.x, point.y, ping_hits_,
            [&](float x, float y) { space.live_camera_focus(x, y); });
    }
    return false;
}

bool BattleInput::input(const Ref<InputEvent>& event, LiveSessionView& live, const BattleScene& population,
                        BattleCamera& space) {
    scene_ = &population;
    if (event.is_null()) return false;
    // A watched battle permits inspection, but never enters the order input path.
    if (live.view_only()) {
        if (ping_input(event, space)) return true;
        if (const auto* pressed_key = Object::cast_to<InputEventKey>(event.ptr())) {
            if (!pressed_key->is_pressed() || pressed_key->is_echo()) return false;
            const Key code = pressed_key->get_physical_keycode() != KEY_NONE ? pressed_key->get_physical_keycode()
                                                                              : pressed_key->get_keycode();
            const auto modifiers = modifiers_of(*pressed_key);
            if (beacon_gate_.armed && code == KEY_ESCAPE) { beacon_gate_.cancel(); return true; }
            if (camera_holds(*pressed_key)) return false;
            // #9382: a spectator's ping is a presentation message to the other spectators, never an order.
            const auto command = ui::battle_key(key_settings(), {modifiers.ctrl, modifiers.shift, modifiers.alt, key_map_name(code)});
            if (command && command->action == ui::BattleKeyAction::place_beacon) return beacon_click(live);
            const bool taken = key(static_cast<std::int64_t>(code), modifiers, live, space);
            if (taken) ++events_;
            return taken;
        }
        if (const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr()); button && beacon_gate_.armed) {
            if (button->get_button_index() == MOUSE_BUTTON_RIGHT && button->is_pressed()) { beacon_gate_.cancel(); return true; }
            if (button->get_button_index() == MOUSE_BUTTON_LEFT) {
                if (!button->is_pressed()) {
                    const auto point = button->get_position();
                    left_release({static_cast<float>(point.x), static_cast<float>(point.y)}, {}, live);
                }
                return true;
            }
        }
        if (const auto* motion = Object::cast_to<InputEventMouseMotion>(event.ptr())) {
            pointer_ = {static_cast<float>(motion->get_position().x), static_cast<float>(motion->get_position().y)};
            return false;
        }
        if (const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr());
            button && button->get_button_index() == MOUSE_BUTTON_LEFT) {
            if (!button->is_pressed()) {
                refresh(live, population, space);
                const std::array<float, 2> at{static_cast<float>(button->get_position().x),
                                              static_cast<float>(button->get_position().y)};
                const auto pick_ray = ray(at[0], at[1]);
                auto picked = pick_ray ? ui::pick_unit(*pick_ray, units_) : std::nullopt;
                if (const auto reticle = world_ui_->reticle_at(at)) picked = reticle->selection;
                else if (const auto icon = world_ui_->icon_at(at)) picked = *icon;
                selection_.clear();
                inspect_ = picked;
                refresh_cards(live);
                draw();
            }
            return true;
        }
        return false;
    }
    if (ping_input(event, space)) return true;
    if (const auto* modified = Object::cast_to<InputEventWithModifiers>(event.ptr()))
        right_modifiers_ = modifiers_of(*modified);
    // Capture before refreshing/picking; decoding an input may span simulation
    // frames. LAN reserves this epoch until its intent reaches the core.
    const auto input_epoch = live.input_epoch();
    if (input_epoch) live.note_native_input(input_epoch.epoch());
    const auto* saved_selection = ActiveSettings::get();
    if (saved_selection == nullptr) saved_selection = &selection_fallback_;
    const auto select_action = [&](const std::optional<std::size_t> action) {
        if (!action) return false;
        refresh(live, population, space);
        std::vector<ui::BattleUnit> candidates;
        const auto& snapshot = live.battle_frame().latest;
        if (snapshot && live.tables()) {
            // Admission is independent of render nodes, camera culling and fog draw lists.
            std::map<sim::tactical::TypeId, const units::UnitType*> types;
            for (const auto& type : live.tables()->units) types.emplace(battle::type_id(type.id), &type);
            std::map<sim::tactical::TypeId, const units::LandCompany*> companies;
            for (const auto& company : live.tables()->land_companies) companies.emplace(battle::type_id(company.id), &company);
            for (const auto& instance : snapshot->instances()) {
                if (instance.owner != live.local_player() || !live.can_control(instance)
                    || (instance.durability && instance.durability->hull.raw() <= 0)) continue;
                const auto found = types.find(instance.type_id);
                if (found == types.end()) continue;
                const auto& type = *found->second;
                ui::BattleUnit candidate;
                candidate.entity = instance.entity_id;
                candidate.type = instance.type_id;
                candidate.own = true;
                candidate.selectable = type.selectable;
                candidate.selection_denied = type.selection_denied;
                candidate.locomotion = type.locomotion;
                candidate.decoration = type.decoration;
                candidate.hero = type.named_hero || type.generic_hero || type.team_named_hero || type.team_generic_hero;
                // Craft select their squadron once; the container supplies ownership and hero identity.
                if (const auto parent = live.squadron_of().find(instance.entity_id); parent != live.squadron_of().end()) {
                    const auto* container = live.snapshot_index().instance(parent->second);
                    if (!container || container->owner != live.local_player() || !live.can_control(*container)) continue;
                    const auto team_type = types.find(container->type_id);
                    candidate.entity = parent->second;
                    if (team_type != types.end()) {
                        const auto& team = *team_type->second;
                        candidate.hero = candidate.hero || team.named_hero || team.generic_hero || team.team_named_hero || team.team_generic_hero;
                        candidate.selectable = candidate.selectable && team.selectable;
                        candidate.selection_denied = candidate.selection_denied || team.selection_denied;
                    } else {
                        // Land roots use company profiles, separate from renderable unit types (LC-01).
                        const auto company = companies.find(container->type_id);
                        if (company == companies.end()) continue;
                        candidate.hero = candidate.hero || std::any_of(company->second->members.begin(), company->second->members.end(),
                            [](const auto& member) { return member.named_hero || member.generic_hero || member.kind == units::LandObjectKind::hero; });
                    }
                }
                if (*action == 1) {
                    const float radius = static_cast<float>(instance.soft_radius.raw()) / static_cast<float>(sim::math::Fixed::scale);
                    ui::Vec3f origin{};
                    for (std::size_t axis = 0; axis < 3; ++axis)
                        origin[axis] = static_cast<float>(instance.fixed_transform.rows[axis][3].raw())
                            / static_cast<float>(sim::math::Fixed::scale);
                    // SH-01: projected soft-radius bounds; partial overlap counts, behind camera does not.
                    for (unsigned corner = 0; corner < 8; ++corner) {
                        auto point = origin;
                        for (std::size_t axis = 0; axis < 3; ++axis)
                            point[axis] += (corner & (1U << axis)) ? radius : -radius;
                        if (const auto pixel = project(point)) {
                            if (!candidate.selection_bounds) candidate.selection_bounds = std::array<float, 4>{(*pixel)[0], (*pixel)[1], (*pixel)[0], (*pixel)[1]};
                            else {
                                auto& bounds = *candidate.selection_bounds;
                                bounds[0] = std::min(bounds[0], (*pixel)[0]); bounds[1] = std::min(bounds[1], (*pixel)[1]);
                                bounds[2] = std::max(bounds[2], (*pixel)[0]); bounds[3] = std::max(bounds[3], (*pixel)[1]);
                            }
                        }
                    }
                }
                candidates.push_back(candidate);
            }
        }
        inspect_.reset();
        selection_.bulk(candidates, *action == 1 ? std::optional(viewport_rect()) : std::nullopt,
            saved_selection->selection_config.actions[*action].include_heroes);
        note(*action == 0 ? "select own all" : "select own on screen");
        acknowledge(*action == 0 ? Acknowledgement::Kind::select_all : Acknowledgement::Kind::select_screen);
        refresh_cards(live);
        ++events_;
        draw();
        return true;
    };
    if (const auto* mouse = Object::cast_to<InputEventMouseButton>(event.ptr())) {
        const auto action = ui::selection_mouse_action(*saved_selection,
            selection_mouse_number(static_cast<int>(mouse->get_button_index())),
            mouse->is_shift_pressed(), mouse->is_ctrl_pressed(), mouse->is_alt_pressed(),
            mouse->is_meta_pressed(), space.live_camera_free());
        if (action) return mouse->is_pressed() ? select_action(action) : true;
    }
    if (const auto* motion = Object::cast_to<InputEventMouseMotion>(event.ptr())) {
        pointer_ = {static_cast<float>(motion->get_position().x), static_cast<float>(motion->get_position().y)};
        if (left_) {
            left_->end = {static_cast<float>(motion->get_position().x), static_cast<float>(motion->get_position().y)};
            left_->moved = true;
        }
        return false;  // the camera keeps its edge scroll and drags
    }
    if (const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr())) {
        const auto index = button->get_button_index();
        if (placing_ && (index == MOUSE_BUTTON_WHEEL_UP || index == MOUSE_BUTTON_WHEEL_DOWN)) {
            // WR-X01: claim both press and release so the camera cannot zoom during the drag.
            if (button->is_pressed()) {
                static_cast<void>(live.rotate_reinforcement(button->get_factor()
                    * (index == MOUSE_BUTTON_WHEEL_UP ? 1.0 : -1.0)));
            }
            return true;
        }
        if (index != MOUSE_BUTTON_LEFT && index != MOUSE_BUTTON_RIGHT) return false;
        ++events_;
        refresh(live, population, space);
        const std::array<float, 2> at{static_cast<float>(button->get_position().x),
                                      static_cast<float>(button->get_position().y)};
        const ui::Modifiers modifiers = modifiers_of(*button);
        if (index == MOUSE_BUTTON_LEFT) {
            if (button->is_pressed()) {
                if (live.land_terrain()) ignore_left_release_ = false;
                // WR-95: a left press on the battle gives a held unit back; the press then selects as usual.
                if (placement_held_) cancel_placement(live);
                // #9031: with Options > Game "both buttons rotate" on, left held with right turns the camera: the right order and
                // the left selection box both give way (the camera adapter turns the view).
                if (right_start_ && saved_both_buttons_rotate()) {
                    right_start_.reset();
                    hide_compass();
                    ignore_left_release_ = true;
                    left_.reset();
                    return true;
                }
                if (right_start_ && population.domain() == sim::tactical::BattleDomain::space
                    && !selection_.empty() && std::none_of(units_.begin(), units_.end(), [&](const auto& unit) {
                        return selection_.contains(unit.entity) && unit.part != sim::invalid_entity_id;
                    })) {
                    right_start_.reset();
                    hide_compass();
                    ignore_left_release_ = true;
                    return true; // O-2: both buttons cancel the compass.
                }
                if (live.land_terrain()) {
                    const auto [pan, rotate] = space.live_camera_pointer_mode(button->is_ctrl_pressed());
                    if (pan || rotate || (right_start_ && saved_right_button_scroll())) {
                        left_.reset();
                        ignore_left_release_ = true;
                        return true;
                    }
                }
                if (button->is_double_click() && !beacon_gate_.armed && !land_targeting()
                    && (!live.order_input() || live.order_input()->mode() != ui::OrderMode::waypoint)) {
                    // FoC: the double click selects the type on screen and its release is spent.
                    // #550 (WU-23a, WSU-38): an own squadron's icon takes it before the world under
                    // it and selects every own squadron with a craft of its leader's type on screen.
                    // WSU-18 (#531): a hardpoint reticle under the cursor stands for its ship; it is
                    // tested before the icon, as for a single click (WU-41).
                    const auto reticle = world_ui_->reticle_at(at);
                    const auto icon = reticle ? std::nullopt : world_ui_->icon_at(at);
                    if (icon) {
                        const auto leader = own_squadron_leader_type(*icon);
                        if (leader && selection_.craft_type_on_screen(*leader, units_, viewport_rect())) {
                            note("double click: craft type on screen");
                            acknowledge(Acknowledgement::Kind::select);
                        } else {
                            note(leader ? "double click: no new squadron on screen" : "double click: not an own squadron");
                        }
                    } else {
                        auto picked = ray(at[0], at[1]) ? ui::pick_unit(*ray(at[0], at[1]), units_) : std::nullopt;
                        if (reticle) picked = reticle->selection;
                        if (const auto pick_ray = ray(at[0], at[1])) record_pick_candidates(*pick_ray);
                        if (selection_.double_click(picked, units_, viewport_rect())) {
                            note("double click: type on screen");
                            acknowledge(Acknowledgement::Kind::select);
                        }
                    }
                    ignore_left_release_ = true;
                    left_.reset();
                } else {
                    left_ = Drag{at, at, false};
                }
            } else {
                left_release(at, modifiers, live);
            }
        } else if (button->is_pressed() && left_ && saved_both_buttons_rotate()) {
            // #9031: right pressed while left is held: the camera turns, nothing is selected or ordered.
            left_.reset();
            ignore_left_release_ = true;
            right_start_.reset();
            hide_compass();
        } else if (button->is_pressed()) {
            if (live.land_terrain()) left_.reset();
            right_start_ = at;
            right_held_seconds_ = 0.0;
            hide_compass();
            right_double_click_ = button->is_double_click();
            // O-2: a drag orders at the press, so keep its ray and whether it was on a selected unit
            // (a facing-only drag) now; the ships and the camera move while the button is held.
            right_press_ray_ = ray(at[0], at[1]);
            right_press_on_selected_ = false;
            right_press_allows_compass_ = false;
            if (right_press_ray_ && !selection_.empty()) {
                auto pressed = ui::pick_unit(*right_press_ray_, units_);
                if (const auto reticle = world_ui_->reticle_at(at); live.land_terrain() && reticle)
                    pressed = reticle->selection;
                else if (const auto icon = world_ui_->icon_at(at)) pressed = *icon;
                right_press_on_selected_ = pressed && selection_.contains(*pressed);
                const auto over = std::find_if(units_.begin(), units_.end(), [&](const auto& unit) {
                    return pressed && unit.entity == *pressed;
                });
                right_press_allows_compass_ = over == units_.end() || right_press_on_selected_
                    || (over->own && !over->hostile);
            }
        } else {
            right_release(at, modifiers, live);
        }
        refresh_cards(live);
        draw();
        return true;
    }
    if (const auto* pressed_key = Object::cast_to<InputEventKey>(event.ptr())) {
        if (!pressed_key->is_pressed() || pressed_key->is_echo()) return false;
        const Key code = pressed_key->get_physical_keycode() != KEY_NONE ? pressed_key->get_physical_keycode()
                                                                          : pressed_key->get_keycode();
        // SH-01: physical feature bindings precede camera command relocation.
        if (code >= KEY_A && code <= KEY_Z) {
            const auto action = ui::selection_action(*saved_selection, static_cast<char>('A' + code - KEY_A),
                pressed_key->is_shift_pressed(), pressed_key->is_ctrl_pressed(), pressed_key->is_alt_pressed(),
                pressed_key->is_meta_pressed(), space.live_camera_free());
            if (action) {
                return select_action(action);
            }
        }
        const auto modifiers = modifiers_of(*pressed_key);
        if (camera_holds(*pressed_key)) return false;
        refresh(live, population, space);
        const bool taken = key(static_cast<std::int64_t>(code), modifiers, live, space);
        if (taken) {
            refresh_cards(live);
            ++events_;
            draw();
        }
        return taken;
    }
    return false;
}

void BattleInput::left_release(const std::array<float, 2> at, const ui::Modifiers modifiers, LiveSessionView& live) {
    if (beacon_gate_.armed) {
        left_.reset();
        const auto pick = ray(at[0], at[1]);
        const auto point = pick ? ground_point(*pick) : std::nullopt;
        if (!point) return;
        if (live.view_only()) {
            beacon_gate_.placed();
            if (const auto hub = net::ActiveMatchChat::current()) {
                const net::MatchPingPayload ping{net::MatchPingTarget::battle_spectator, 0,
                                                 {(*point)[0], (*point)[1], (*point)[2]}};
                static_cast<void>(hub->submit_ping(ping));
            }
            return;
        }
        const auto x = scene::fixed_from_binary32((*point)[0]);
        const auto y = scene::fixed_from_binary32((*point)[1]);
        if (!x || !y) return;
        // A land beacon stands on the picked ground (#9426); a space beacon keeps the battle plane (z 0).
        sim::math::Fixed height{};
        if (live.land_terrain()) {
            const auto picked = scene::fixed_from_binary32((*point)[2]);
            if (!picked) return;
            height = picked.value();
        }
        beacon_gate_.placed();
        if (live.place_beacon({x.value(), y.value(), height})) {
            if (auto hub = net::ActiveMatchChat::current()) {
                const net::MatchPingPayload attribution{net::MatchPingTarget::battle_attribution, 0,
                                                        {(*point)[0], (*point)[1], 0.0F}};
                static_cast<void>(hub->submit_ping(attribution));
            }
            ++orders_;
            note("beacon placement tick " + std::to_string(live.order_tick()));
        } else { ++refused_; negative_feedback(); }
        return;
    }
    if (ignore_left_release_) {
        ignore_left_release_ = false;
        left_.reset();
        return;
    }
    if (strike_target_) {
        left_.reset();
        const auto aim = strike_point(at, live);
        if (!aim) return;
        ui::TacticalIntent request;
        request.verb = ui::TacticalVerb::land_strike;
        request.strike = *strike_target_;
        request.destination = aim->point;
        if (!aim->valid || !strike_button(live, *strike_target_).enabled()
            || !live.command_sink() || !live.command_sink()->issue(request)) {
            ++special_invalid_;
            ++refused_;
            negative_feedback();
            return; // HCB-46b: leave the player aiming, without spending the strike.
        }
        ++orders_;
        ++special_fires_;
        strike_target_.reset();
        note("land strike requested");
        return;
    }
    // HCB-57: waypoint placement owns a left release before selection gestures.
    if (auto* input = live.order_input(); input && input->mode() == ui::OrderMode::waypoint && !placing_ && !ability_target_) {
        left_.reset();
        const auto pick_ray = ray(at[0], at[1]);
        const auto point = pick_ray ? ground_point(*pick_ray) : std::nullopt;
        if (!point) return;
        const auto x = scene::fixed_from_binary32((*point)[0]);
        const auto y = scene::fixed_from_binary32((*point)[1]);
        if (!x || !y) return;
        const sim::math::Vec3 destination{x.value(), y.value(), {}};
        input->set_selection(controlled_selection(live));
        ui::OrderMode point_order{};
        const auto issued = input->world_command(ui::WorldPick{destination}, ui::CommandOrigin::world_click,
            ui::OrderModifiers{modifiers.ctrl, modifiers.alt, false}, nullptr, &point_order);
        if (issued && issued.value()) {
            ++orders_;
            note("waypoint placement tick " + std::to_string(live.order_tick()));
            if (move_feedback_) {
                if (!live.options().land) move_feedback_(destination, ui::OrderMode::move, false, live.order_tick());
                else if (const auto hit = land_feedback_point(point))
                    move_feedback_(*hit, point_order, false, live.order_tick());
            }
            if (!live.options().land || !(modifiers.ctrl && modifiers.alt))
                acknowledge(Acknowledgement::Kind::move, sim::invalid_entity_id, sim::tactical::attack_hull, destination);
        } else if (!issued) {
            ++refused_;
            note("refused: " + issued.error().message);
        }
        return;
    }
    // WR-15: the original press belonged to the pool's GUI, so a drag drop needs no world press.
    if (placing_) {
        const auto type = *placing_;
        placing_.reset();
        placement_held_ = false;
        left_.reset();
        // WR-16: a refused drop cancels.
        if (!deploy_placement(at, type, live))
            live.reinforcement_feedback(LiveSessionView::ReinforcementFeedback::Kind::cancelled, type);
        return;
    }
    if (!left_) return;
    const bool box = selection_drag(at) == ui::SelectionDrag::box;
    const Drag drag = *left_;
    left_.reset();
    if (box) {
        ++boxes_;
        if (!modifiers.shift) inspect_.reset(); // #4919: a box drag leaves the inspect card
        auto icons = world_ui_->box_icons();
        if (live.controller_policy_enabled()) std::erase_if(icons, [&](const auto& icon) { return !live.can_control(icon.entity); });
        if (selection_.box(ui::drag_rect(drag.start, at), modifiers.shift, units_, icons)) {
            note("box select");
            acknowledge(Acknowledgement::Kind::select);
        }
        return;
    }
    if (live.land_terrain() && surface_at(at) != ui::DropSurface::world) return;
    const auto pick_ray = ray(at[0], at[1]);
    const auto picked_index = pick_ray ? ui::pick_index(*pick_ray, units_) : std::nullopt;
    auto picked = picked_index ? std::optional(special_target_source_
        ? ui::special_weapon_pick_target(units_[*picked_index].entity, units_[*picked_index].part)
        : units_[*picked_index].entity) : std::nullopt;
    // WU-23: a squadron icon takes the click before the world under it; WU-41: a hardpoint reticle
    // replaces the picked object and is tested before the icon.
    const auto hit_reticle = world_ui_->reticle_at(at);
    if (hit_reticle) {
        picked = special_target_source_ ? hit_reticle->entity : hit_reticle->selection;
    } else if (const auto icon = world_ui_->icon_at(at)) {
        // MC-11: the icon is not a special-weapon target, even over a valid world pick.
        picked = special_target_source_
            ? ui::special_weapon_pick_target(*icon, sim::invalid_entity_id, true) : *icon;
    }
    if (special_target_source_) {
        const auto target = picked.value_or(sim::invalid_entity_id);
        if (!special_target_valid(target, live)) {
            ++special_invalid_;
            negative_feedback();
            note("special weapon: invalid target");
            return;
        }
        const auto source = *special_target_source_;
        if (live.special_fire(source, target)) {
            const auto* instance = live.snapshot_index().instance(source);
            if (instance && !instance->planetary_weapon) {
                Acknowledgement ack;
                ack.cue = audio::CommandCue::attack;
                acknowledgements_.push_back(std::move(ack));
            }
            special_target_source_.reset();
            ++special_fires_;
            ++orders_;
            note("special fire " + std::to_string(source) + " target " + std::to_string(target));
        } else negative_feedback();
        return;
    }
    if (ability_target_) {
        const auto kind = sim::tactical::ability_kind(ui::ability_name(ability_target_->ability));
        const auto name = ui::ability_name(ability_target_->ability);
        const bool land_point = name == "PROXIMITY_MINES"
            || name == "RADIOACTIVE_CONTAMINATE";
        // CBA-09 / WAD-38: area abilities accept a world point, including empty space.
        if (land_point || (live.options().land && ability_target_->ability == ui::ability_index("JET_PACK"))
            || kind == sim::tactical::AbilityKind::weaken_enemy || kind == sim::tactical::AbilityKind::fow_reveal_ping || kind == sim::tactical::AbilityKind::barrage
            || kind == sim::tactical::AbilityKind::buzz_droids || kind == sim::tactical::AbilityKind::corrupt_systems) {
            const auto point = ability_point(at, live);
            if (!point) {
                negative_feedback();
                if (name == "PROXIMITY_MINES") {
                    note("ability point out of reach"); // WLAB-70: the aiming stays on
                    return;
                }
                cancel_ability_target("invalid ability point");
                return;
            }
            auto request = *ability_target_;
            request.position = *point;
            ability_target_.reset();
            ++ability_targeted_;
            note("ability " + std::string(ui::ability_name(request.ability)) + " at point");
            if (ability_commands_) ability_commands_->request(request);
            acknowledge(Acknowledgement::Kind::attack);
            return;
        }
        // #561 (CBA-11): the click aims the waiting targeted ability; the selection stays.
        const auto unit = std::find_if(units_.begin(), units_.end(),
            [&](const ui::BattleUnit& candidate) {
                return hit_reticle ? matches_reticle(candidate, hit_reticle->selection, hit_reticle->entity)
                                   : picked && candidate.entity == *picked;
            });
        if (unit == units_.end()) {
            // BA-28: invalid targeted ability actions request refusal feedback; cancellation keys do not.
            negative_feedback();
            cancel_ability_target("empty space");
            return;
        }
        // A squadron is aimed at through the craft clicked (space-abilities AB-62).
        const auto aimed = unit->part != sim::invalid_entity_id ? unit->part : unit->entity;
        const bool friendly_target = ui::ability_targets_friendly(ability_target_->ability);
        const auto* victim = friendly_target ? live.snapshot_index().instance(aimed) : nullptr;
        if (friendly_target ? victim == nullptr || !live.is_ally_of_local(victim->owner) : !unit->hostile) {
            negative_feedback();
            cancel_ability_target(friendly_target ? "not a friendly unit" : "not an enemy");
            return;
        }
        if (!ability_filter_admits(aimed, live)) {
            // #7186, CU-09: the ability's own target gates refuse this contact; same refusal as a non-enemy.
            negative_feedback();
            cancel_ability_target("target filtered");
            return;
        }
        auto request = *ability_target_;
        ability_target_.reset();
        request.target = aimed;
        ++ability_targeted_;
        note("ability " + std::string(ui::ability_name(request.ability)) + " at " + std::to_string(request.target));
        if (ability_commands_ != nullptr) ability_commands_->request(request);
        live.flash_order_target(request.target);  // WU-60
        acknowledge(Acknowledgement::Kind::attack);
        return;
    }
    ui::OrderInput* input = live.order_input();
    const bool armed = input != nullptr && input->mode() != ui::OrderMode::none;
    if (armed) {
        // An armed attack or move mode: a click on empty space or an own unit disarms it.
        const auto unit = std::find_if(units_.begin(), units_.end(),
            [&](const ui::BattleUnit& candidate) { return picked && candidate.entity == *picked; });
        if (!picked || (unit != units_.end() && unit->own)) input->cancel_mode();
        if (!picked) return;
    }
    if (!modifiers.ctrl && !modifiers.alt && !armed) {
        if (repair_click(at, live)) return;
    }
    // WLAB-17: the first click selects a deployed builder (its ability buttons stay
    // reachable); a click on the selected one opens what it builds.
    const auto builder = picked ? live.builder_member(*picked) : std::nullopt;
    const bool unselected_builder = builder && !selection_.contains(*picked) && !selection_.contains(live.company_of(*picked));
    const auto opened = builder ? builder : picked;
    if (opened && !unselected_builder && live.pad_action_allowed(*opened)) {
        pad_palette_.open(*opened, true);
        // A builder keeps its company selected; a pad is selected itself.
        const std::array<sim::EntityId, 1> selected{builder ? live.company_of(*opened) : *opened};
        selection_.replace(selected);
        cards_snapshot_.reset();
        refresh_cards(live);
        note("pad palette " + std::to_string(*picked));
        return;
    }
    pad_palette_.close();
    cards_snapshot_.reset();
    // #4919 (deliberate deviation): a plain click on an allied structure inspects it. The inspect target
    // stays out of selection_, so no order, build menu or ability can reach it; nothing goes to the sim.
    if (const ui::BattleUnit* inspected = ui::inspect_click(units_, picked, armed, modifiers)) {
        selection_.clear();
        inspect_ = inspected->entity;
        note("inspect allied " + std::to_string(*inspect_));
        return;
    }
    inspect_.reset();
    if (selection_.click(picked, modifiers, units_, viewport_rect())) {
        note(picked ? "click select " + std::to_string(*picked) : std::string("click: deselect"));
        acknowledge(Acknowledgement::Kind::select);
    }
}

bool BattleInput::saved_both_buttons_rotate() const noexcept {
    const auto* saved = ActiveSettings::get();
    return saved != nullptr && saved->gameplay.both_buttons_rotate;
}

bool BattleInput::saved_right_button_scroll() const noexcept {
    const auto* saved = ActiveSettings::get();
    return saved != nullptr && saved->gameplay.right_button_scroll;
}

void BattleInput::right_release(const std::array<float, 2> at, const ui::Modifiers modifiers, LiveSessionView& live) {
    const auto start = right_start_;
    right_start_.reset();
    hide_compass();
    if (beacon_gate_.armed) { beacon_gate_.cancel(); return; }
    if (special_target_source_ || strike_target_) { cancel_special_target("right click"); return; }
    if (placing_) {
        // WR-95, WR-96: on a unit on the pointer, left there or still dragged, a right click deploys it; a refused point
        // keeps it. A right drag that scrolled the camera asks nothing.
        const auto held = ui::right_release(start, at, *world_ui_settings_.drag_select_distance,
                                            *world_ui_settings_.drag_click_distance);
        if (held == ui::RightRelease::ignored || (held != ui::RightRelease::click && saved_right_button_scroll())) return;
        if (ui::held_gesture(ui::HeldGesture::right_release, deploy_placement(at, *placing_, live)) == ui::DropOutcome::deploy) {
            placing_.reset();
            placement_held_ = false;
        }
        return;
    }
    // #561 (CBA-11): a right click cancels a waiting targeted ability and orders nothing.
    if (ability_target_) {
        cancel_ability_target("right click");
        return;
    }
    auto gesture = ui::right_release(start, at, *world_ui_settings_.drag_select_distance,
                                     *world_ui_settings_.drag_click_distance);
    if (gesture == ui::RightRelease::ignored) return;  // the press was cancelled (focus loss, pointer exit) or never seen
    // #9031: with Options > Game "right button scroll" on, a right drag scrolled the camera (WGUI-139: scroll tracking instead of
    // the compass): it orders nothing. A click still orders.
    if (gesture != ui::RightRelease::click && saved_right_button_scroll()) return;
    // O-2: the double-click move ignores the drag rules (the release point orders it, as a click does).
    if (right_double_click_) gesture = ui::RightRelease::click;
    // O-2: the release point still decides what the order is; a drag only changes a plain move.
    ui::OrderInput* input = live.order_input();
    if (input != nullptr && input->mode() == ui::OrderMode::none && !modifiers.ctrl && !modifiers.alt) {
        if (repair_click(at, live)) return;
    }
    if (input == nullptr || selection_.empty()) return;
    const auto pick_ray = ray(at[0], at[1]);
    if (!pick_ray) return;
    // WU-41, WU-23b: the reticle wins even outside its hull, then the icon, then the ray.
    const auto reticle = world_ui_->reticle_at(at);
    const auto icon = reticle ? std::nullopt : world_ui_->icon_at(at);
    const auto hit = reticle || icon ? std::nullopt : ui::pick_index(*pick_ray, units_);
    auto picked = icon;
    if (hit) picked = units_[*hit].entity;
    const auto unit = std::find_if(units_.begin(), units_.end(),
        [&](const ui::BattleUnit& candidate) {
            return reticle ? matches_reticle(candidate, reticle->selection, reticle->entity)
                           : picked && candidate.entity == *picked;
        });
    const ui::BattleUnit* over = unit == units_.end() ? nullptr : &*unit;
    // LC-97/98: a reticle and a hull both identify a physical host. An icon identifies
    // only a root. Never substitute its first member or the object behind the marker.
    const auto* body = reticle ? over : (hit ? &units_[*hit] : nullptr);
    if (body && live.land_terrain()) {
        if (const auto intent = live.land_garrison_click(*body, gesture, input->mode(), modifiers, selection_.units())) {
            const bool unload = intent->verb == ui::TacticalVerb::land_unload;
            const std::string action = unload ? "unload" : "garrison";
            if (!intent->units.empty() && live.command_sink()->issue(*intent)) {
                const auto host = unload ? intent->units.front() : intent->target;
                ++orders_;
                note(action + " " + std::to_string(host) + " tick " + std::to_string(live.order_tick()));
            } else {
                ++refused_;
                negative_feedback();
                note("refused: " + action);
            }
            return;
        }
    }
    // #7192: a neutral map object that is no enemy (a capture point the squad is sent onto) is no target: the click is
    // the ground order under it. Without this a pad with a model and a pick volume swallowed the order.
    over = ui::right_click_target(over, over != nullptr && live.economy().pads.point(over->type) != nullptr);
    const ui::OrderMode mode = input->mode();
    const bool over_selected = over != nullptr && selection_.contains(over->entity);
    // OR-01: Ctrl attack-moves and Ctrl with Alt guards, even over a unit a plain click ignores.
    const bool guarding = mode == ui::OrderMode::guard || (mode == ui::OrderMode::none && modifiers.ctrl && modifiers.alt);
    // WBP-30: the guard override on a selected sale-capable child requests sale.
    if (guarding && over_selected && live.pad_sale_allowed(over->entity)) {
        if (live.sell_pad_structure(over->entity)) {
            ++orders_;
            input->cancel_mode();
            note("sell " + std::to_string(over->entity) + " tick " + std::to_string(live.order_tick()));
        }
        return;
    }
    const bool attack_moving = mode == ui::OrderMode::attack_move || (mode == ui::OrderMode::none && modifiers.ctrl && !modifiers.alt);
    // HCB-57: only Waypoint needs an Alt override; OR-01 ordinary point clicks already order.
    const bool queueing = modifiers.alt && mode == ui::OrderMode::waypoint;
    // #10195: a compass drag from a selected ship in space is the face order whatever is under the release point.
    const bool face_drag = gesture == ui::RightRelease::compass && right_press_on_selected_
        && scene_ != nullptr && scene_->domain() == sim::tactical::BattleDomain::space;
    const auto click = guarding || attack_moving || queueing ? ui::RightClick::order : ui::right_click(mode, over, over_selected, face_drag);
    switch (click) {
    case ui::RightClick::nothing:
        return;
    case ui::RightClick::disarm:
        input->cancel_mode();
        note(mode == ui::OrderMode::waypoint ? "waypoint mode cancelled" : "attack mode cancelled");
        return;
    case ui::RightClick::order:
        break;
    }
    const auto point = ground_point(*pick_ray);
    if (!point) return;
    auto x = scene::fixed_from_binary32((*point)[0]);
    auto y = scene::fixed_from_binary32((*point)[1]);
    if (!x || !y) return;
    ui::WorldPick pick{{x.value(), y.value(), sim::math::Fixed{}}, over ? over->entity : sim::invalid_entity_id,
                       over != nullptr && over->hostile, over != nullptr && over->own, over_selected};
    if (reticle && over != nullptr) aim_reticle(pick, *over, reticle->hardpoint);
    input->set_selection(controlled_selection(live));
    const std::uint64_t tick = live.order_tick();
    // O-2: a drag past MinimumDragDistance orders a move at the PRESS point (a drag of MinimumDragSelectDistance
    // or more cancels it); a press on a selected ship in space turns the ships in place towards the drag
    // instead (MV-20, land has no facing-only order). O-6 carries the space ship move's final yaw.
    std::optional<ui::RightDrag> drag;
    std::optional<ui::Vec3f> press_point;
    ui::Vec3f order_point = *point;
    if (gesture == ui::RightRelease::cancel) {
        drag = ui::RightDrag{{}, true, std::nullopt};
    } else if (gesture == ui::RightRelease::compass) {
        if (right_press_ray_) press_point = ground_point(*right_press_ray_);
        const bool space = scene_ != nullptr && scene_->domain() == sim::tactical::BattleDomain::space;
        const auto plan = ui::compass_plan(press_point, *point, right_press_on_selected_, space);
        const auto press_x = scene::fixed_from_binary32(plan.press[0]);
        const auto press_y = scene::fixed_from_binary32(plan.press[1]);
        if (plan.kind == ui::CompassPlan::Kind::cancel || !press_x || !press_y) {
            // The press met no ground: the release point must not stand in for it (O-2), nothing is ordered.
            drag = ui::RightDrag{{}, true, std::nullopt};
        } else {
            drag = ui::RightDrag{{press_x.value(), press_y.value(), sim::math::Fixed{}}, false, std::nullopt};
            order_point = plan.press;
            if (plan.kind == ui::CompassPlan::Kind::face) {
                const auto toward_x = scene::fixed_from_binary32(plan.toward[0]);
                const auto toward_y = scene::fixed_from_binary32(plan.toward[1]);
                if (toward_x && toward_y) drag->face_toward = sim::math::Vec3{toward_x.value(), toward_y.value(), sim::math::Fixed{}};
            } else if (space && !right_press_on_selected_) {
                // Fighters keep their existing orders. A mixed selection also keeps the plain move.
                const bool fighters = std::any_of(units_.begin(), units_.end(), [&](const auto& unit) {
                    return selection_.contains(unit.entity) && unit.part != sim::invalid_entity_id;
                });
                const bool plain_move = mode == ui::OrderMode::move || mode == ui::OrderMode::waypoint
                    || (mode == ui::OrderMode::none && !modifiers.ctrl);
                if (!fighters && plain_move) drag->final_yaw = ui::compass_yaw(plan.press, *point);
            }
        }
    }
    const bool turning = drag && drag->face_toward;
    ui::OrderMode point_order{};
    auto issued = input->world_command(pick, ui::CommandOrigin::world_click,
        ui::OrderModifiers{modifiers.ctrl, modifiers.alt, right_double_click_}, drag ? &*drag : nullptr, &point_order);
    if (issued && !issued.value() && drag && drag->cancel) {
        note("right drag: move cancelled");
        return;
    }
    if (issued && issued.value()) {
        ++orders_;
        std::string units;
        for (const sim::EntityId entity : selection_.units()) units += (units.empty() ? "" : ",") + std::to_string(entity);
        // Move mode moves even onto an enemy (O-3).
        const bool attacked = pick.hostile && mode != ui::OrderMode::move && mode != ui::OrderMode::waypoint;
        // O-2: a compass drag moved the point move to the press; an attack or a guard keeps the release point.
        const bool dragged = drag && !attacked && !guarding;
        sim::math::Vec3 destination = pick.point;
        if (dragged) destination = drag->press_point;
        char where[96];
        const auto& shown = dragged ? order_point : *point;
        std::snprintf(where, sizeof(where), "%.9g,%.9g,0", static_cast<double>(shown[0]), static_cast<double>(shown[1]));
        std::string what = "move @" + std::string(where);
        if (drag && drag->final_yaw) what += " final yaw " + std::to_string(
            static_cast<double>(drag->final_yaw->raw()) / sim::math::Fixed::scale);
        if (dragged && turning) {
            what = "face (right drag) toward " + std::to_string(static_cast<double>(drag->face_toward->x.raw()) / sim::math::Fixed::scale) + ","
                + std::to_string(static_cast<double>(drag->face_toward->y.raw()) / sim::math::Fixed::scale);
        } else if (attacked) {
            what = "attack " + std::to_string(pick.entity);
            if (pick.hardpoint != sim::tactical::attack_hull) {
                what += " hardpoint " + std::to_string(pick.hardpoint);
                world_ui_->flash_reticle(pick.entity, pick.hardpoint);  // WU-42
                ++hardpoint_orders_;
            } else {
                live.flash_order_target(pick.entity);  // WU-61: hull clicks only
            }
        } else if (guarding) {
            what = pick.entity != sim::invalid_entity_id && pick.own && !over_selected
                ? "guard " + std::to_string(pick.entity) : "guard @" + std::string(where);
        } else if (attack_moving) {
            what = "attack-move @" + std::string(where);
        }
        note(what + " units " + units + " tick " + std::to_string(tick));
        const bool waypoint_guard = live.options().land && mode == ui::OrderMode::waypoint && modifiers.ctrl && modifiers.alt;
        if (move_feedback_ && local_order_selection(live)) {
            if (live.options().land) {
                // A cancelled move has no press payload. Intersect the original ray for a surviving guard.
                if (gesture == ui::RightRelease::cancel && point_order == ui::OrderMode::guard && right_press_ray_)
                    press_point = ground_point(*right_press_ray_);
                const auto terrain_hit = ui::land_order_feedback_hit(point_order, gesture, press_point, *point);
                if (const auto origin = land_feedback_point(terrain_hit))
                    move_feedback_(*origin, point_order, right_double_click_, tick);
            } else if (!attacked) {
                // #10195: space shows the green move marker at the ship after a face drag too.
                const auto feedback_mode = guarding ? ui::OrderMode::guard
                    : attack_moving ? ui::OrderMode::attack_move : ui::OrderMode::move;
                move_feedback_(destination, feedback_mode, right_double_click_, tick);
            }
        }
        // BA-25/26 (SND-20/23): retain the aimed hardpoint; guard has its own response.
        // O-4: a turn in place is not a move: no move response (retail response for it unverified).
        // The land session has no guard or attack-move payload. Those modes
        // can still send an ordinary attack when released on a hostile unit.
        if (live.options().land && (guarding || attack_moving || waypoint_guard) && !pick.hostile) return;
        if (!(dragged && turning)) {
            acknowledge(attacked || waypoint_guard ? Acknowledgement::Kind::attack
                                 : guarding ? Acknowledgement::Kind::guard : Acknowledgement::Kind::move,
                        pick.entity, pick.hardpoint, destination);
        }
    } else if (!issued) {
        ++refused_;
        note("refused: " + issued.error().message);
    }
}

namespace {
std::optional<ui::WorldPick> land_minimap_pick(const sim::tactical::LandTerrain& terrain, double x, double y) {
    // Reject padding before rounding to the same binary32 points as a world click.
    const double spacing = static_cast<double>(terrain.spacing().raw()) / sim::math::Fixed::scale;
    if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || y < 0
        || x > spacing * (terrain.width() - 1) || y > spacing * (terrain.height() - 1)) return std::nullopt;
    const auto fixed_x = scene::fixed_from_binary32(static_cast<float>(x));
    const auto fixed_y = scene::fixed_from_binary32(static_cast<float>(y));
    if (!fixed_x || !fixed_y) return std::nullopt;
    return live::land_minimap_ground(terrain, fixed_x.value(), fixed_y.value());
}
} // namespace

void BattleInput::land_minimap_look(const double x, const double y, const bool double_click,
                                    const LiveSessionView& live, BattleCamera& view) {
    const auto terrain = live.land_terrain();
    if (!terrain || !land_minimap_pick(*terrain, x, y)) return;
    tether_minimap_click(double_click); // TT-10: a single press or drag leaves tracking on.
    view.live_camera_focus(static_cast<float>(x), static_cast<float>(y));
}

bool BattleInput::minimap_move(const double x, const double y, const bool double_click, LiveSessionView& live) {
    if (live.view_only()) return false; // #8182: a watched battle orders nothing from the minimap
    ui::OrderInput* input = live.order_input();
    if (input == nullptr || selection_.empty()) return false;
    const ui::OrderMode mode = input->mode();
    ui::WorldPick pick;
    const auto terrain = live.land_terrain();
    if (live.options().land && !terrain) return false;
    if (terrain) {
        if (placing_ || beacon_gate_.armed || ability_target_ || special_target_source_ || strike_target_
            || !presentation::live::land_minimap_move_allowed(mode, right_modifiers_.ctrl, right_modifiers_.alt)) return false;
        const auto ground = land_minimap_pick(*terrain, x, y);
        if (!ground) return false;
        pick = *ground;
    } else {
        const auto fixed_x = scene::fixed_from_binary32(static_cast<float>(x));
        const auto fixed_y = scene::fixed_from_binary32(static_cast<float>(y));
        if (!fixed_x || !fixed_y) return false;
        pick.point = {fixed_x.value(), fixed_y.value(), {}};
    }
    auto selected = controlled_selection(live);
    if (terrain) {
        // Pads and structures can be selected, but land moves address owned
        // squad roots only, including companies bound after the start.
        std::erase_if(selected, [&](const auto id) {
            const auto* instance = live.snapshot_index().instance(id);
            return !instance || instance->owner != live.local_player() || !live.squadron_members().contains(id);
        });
        if (selected.empty()) return false;
    }
    input->set_selection(std::move(selected));
    const std::uint64_t tick = live.order_tick();
    auto issued = input->world_command(pick, ui::CommandOrigin::minimap);
    if (!issued) {
        ++refused_;
        note("minimap refused: " + issued.error().message);
        return false;
    }
    if (!issued.value()) return false;
    ++orders_;
    char where[96];
    std::snprintf(where, sizeof(where), "%.9g,%.9g,%.9g", x, y,
        static_cast<double>(pick.point.z.raw()) / sim::math::Fixed::scale);
    note("minimap move @" + std::string(where) + " tick " + std::to_string(tick));
    if (!live.options().land || (mode != ui::OrderMode::attack_move && mode != ui::OrderMode::guard))
        acknowledge(Acknowledgement::Kind::move, sim::invalid_entity_id, sim::tactical::attack_hull, pick.point);
    // OF-07: the radar lifts its 2D coordinate to Z zero for feedback only.
    if (move_feedback_ && local_order_selection(live))
        move_feedback_({pick.point.x, pick.point.y, {}}, mode, double_click, tick);
    return true;
}

std::vector<sim::EntityId> BattleInput::controlled_selection(const LiveSessionView& live) const {
    auto selected = selection_.units();
    // TL-15: command admission refuses a unit whose script flag cleared Set_Selectable.
    if (const auto& refused = live.snapshot_index().script_unselectable(); !refused.empty())
        std::erase_if(selected, [&](const auto id) { return std::binary_search(refused.begin(), refused.end(), id); });
    if (live.controller_policy_enabled()) std::erase_if(selected, [&](const auto id) { return !live.can_control(id); });
    return selected;
}

bool BattleInput::local_order_selection(const LiveSessionView& live) const {
    return std::any_of(selection_.units().begin(), selection_.units().end(), [&](const auto entity) {
        const auto* instance = live.snapshot_index().instance(entity);
        return instance != nullptr && instance->owner == live.local_player() && live.can_control(*instance);
    });
}

bool BattleInput::key(const std::int64_t code, const ui::Modifiers modifiers, LiveSessionView& live,
                      BattleCamera& space) {
    // #8182: no order, selection or control-group key for a view that commands nothing; only the information keys (#10798).
    if (live.view_only()) {
        const auto watched = ui::battle_key(key_settings(), {modifiers.ctrl, modifiers.shift, modifiers.alt, key_map_name(code)});
        if (!watched || !information_action(watched->action)) return false;
    }
    ui::OrderInput* input = live.order_input();
    // MP-06: requests enter the shared future-tick options stream, never local pacing.
    // The keyboard binding is a remake control; MP-U1 allows either human to request.
    if (live.multiplayer() && !live.view_only() && !modifiers.ctrl && !modifiers.alt && !modifiers.shift
        && (code == static_cast<std::int64_t>(KEY_EQUAL) || code == static_cast<std::int64_t>(KEY_MINUS))) {
        const auto step = live.lan_view().options.tactical_speed;
        const auto requested = code == static_cast<std::int64_t>(KEY_EQUAL)
            ? std::min<std::uint32_t>(step + 1, static_cast<std::uint32_t>(ui::speed_step_rates.size() - 1))
            : step == 0 ? 0 : step - 1;
        if (requested != step) static_cast<void>(live.request_speed(requested));
        return true;
    }
    if (left_ && live.land_terrain() && code == static_cast<std::int64_t>(KEY_ESCAPE)) {
        left_.reset();
        if (!land_targeting()) return true;
    }
    if (inspect_ && code == static_cast<std::int64_t>(KEY_ESCAPE)) { // #4919: Esc drops the inspect card
        inspect_.reset();
        return true;
    }
    if (beacon_gate_.armed && code == static_cast<std::int64_t>(KEY_ESCAPE)) {
        beacon_gate_.cancel();
        return true;
    }
    if ((special_target_source_ || strike_target_) && code == static_cast<std::int64_t>(KEY_ESCAPE)) {
        cancel_special_target("escape");
        return true;
    }
    // #561 (CBA-11): Esc cancels a waiting targeted ability.
    if (ability_target_ && code == static_cast<std::int64_t>(KEY_ESCAPE)) {
        cancel_ability_target("escape");
        return true;
    }
    // #9031: the remaining keys come from the player's key map (docs/ui/keyboard-map.md): an override, else the
    // default; a rebound command answers on its new chord only, an unbound one on none (KM-B2).
    const ui::PlayerSettings& settings = key_settings();
    const ui::KeyChord chord{modifiers.ctrl, modifiers.shift, modifiers.alt, key_map_name(code)};
    const auto command = ui::battle_key(settings, chord);
    using Action = ui::BattleKeyAction;
    // #454 CBA-10: an ability key presses the selection's buttons of that ability; a key no shown button takes goes on to
    // the other bindings. KM-S5 (PR 3, a shared chord is allowed, KM-I6): when a command and an ability row share the chord
    // the lower index answers, so the ability goes first only when its row comes before the command's.
    const ui::KeyMapCommand* ability_row = ui::ability_hotkey_row(settings, chord);
    if (ability_row != nullptr && (!command || ability_row->index < command->command->index)) {
        const auto ability = ui::ability_index(ability_row->ab10);
        const bool hunt = live.options().land && ability == ui::ability_index("HUNT");
        if (hunt) refresh_cards(live);
        const bool shown = std::any_of(ability_bar_.buttons.begin(), ability_bar_.buttons.end(),
            [&](const ui::AbilityButton& button) { return button.ability == ability && (!hunt || !button.disabled); });
        if (shown) {
            ++ability_hotkeys_;
            note("ability key " + std::string(ui::ability_name(ability)));
            static_cast<void>(press_ability(ability, live));
            return true;
        }
    }
    if (command && command->action == Action::select_all) {
        // S-5a: use the selection path, without issuing an order or focusing the camera.
        auto own_units = units_;
        for (auto& unit : own_units) {
            // S-5a: allied community property is click-selectable, but select-all is owner-only.
            const auto* instance = live.snapshot_index().instance(unit.entity);
            unit.own = instance != nullptr && instance->owner == live.local_player() && live.can_control(*instance);
        }
        inspect_.reset();
        selection_.all(own_units);
        note("select all");
        acknowledge(Acknowledgement::Kind::select);
        return true;
    }
    if (command && command->action == Action::tether_camera) {
        // TT-6: the key tethers the camera to the first selected unit, or releases it. It does nothing without a selection.
        const bool was_active = tether_.active();
        if (!tether_.toggle(selection_.units(), space.live_camera_scroll_serial())) return false;
        note(was_active ? "tether off" : "tether on " + std::to_string(*tether_.object()));
        return true;
    }
    if (command && (command->action == Action::group_select || command->action == Action::group_assign
                    || command->action == Action::group_add_to_selection || command->action == Action::group_add_selection)) {
        // G-1 (foc-battle-selection): n selects group n, Ctrl assigns, Shift adds the
        // group to the selection, Alt adds the selection to the group (the default chords).
        const auto group = command->group;
        std::optional<ui::Vec3f> focus;
        if (command->action == Action::group_assign) {
            selection_.assign_group(group);
            note("assign group " + std::to_string(group));
        } else if (command->action == Action::group_add_selection) {
            focus = selection_.add_to_group(group, logical_frame(live), units_);
            note("add to group " + std::to_string(group));
            acknowledge(Acknowledgement::Kind::select);
        } else {
            const bool add = command->action == Action::group_add_to_selection;
            focus = selection_.recall_group(group, add, logical_frame(live), units_);
            note((add ? "add group " : "select group ") + std::to_string(group));
            acknowledge(Acknowledgement::Kind::select);
        }
        if (focus) {
            ++focuses_;
            space.live_camera_focus((*focus)[0], (*focus)[1]);
            note("focus group " + std::to_string(group));
        }
        return true;
    }
    if (!command) return false;
    if (command->action == Action::stop) {
        command_click(ui::OrderMode::none, true, live, ui::CommandOrigin::hotkey);
        return true;
    }
    // OR-01: attack, move, attack-move, guard and waypoint arm their mode; the key
    // of the armed mode disarms it, another key replaces it (OR-01).
    const auto order = [&]() -> std::optional<std::pair<ui::OrderMode, const char*>> {
        switch (command->action) {
        case Action::attack: return std::pair{ui::OrderMode::attack, "attack mode"};
        case Action::move: return std::pair{ui::OrderMode::move, "move mode"};
        case Action::attack_move: return std::pair{ui::OrderMode::attack_move, "attack-move mode"};
        case Action::guard: return std::pair{ui::OrderMode::guard, "guard mode"};
        case Action::waypoint: return std::pair{ui::OrderMode::waypoint, "waypoint mode"};
        default: return std::nullopt;
        }
    }();
    if (order) {
        if (input == nullptr) return true;
        command_click(order->first, false, live, ui::CommandOrigin::hotkey);
        note(order->second);
        return true;
    }
    if (command->action == Action::place_beacon) {
        static_cast<void>(beacon_click(live));
        return true;
    }
    if (command->action == Action::toggle_interface) {
        // TOGGLE_INTERFACE (owner 12-02): hides and restores the command bar and the radar, in a space or a land battle. The press
        // reaches no command; the map mode, the console and the other surfaces follow the switch (interface_switch.hpp).
        const bool hidden = InterfaceSwitch::instance().press();
        ++interface_toggles_;
        note(hidden ? "interface hidden" : "interface shown");
        return true;
    }
    if (command->action == Action::reinforce) {
        if (reinforce_key_) reinforce_key_();
        note("reinforce key");
        return true;
    }
    if (command->action == Action::mission_holocron) {
        if (holocron_key_) holocron_key_();
        note("holocron key");
        return true;
    }
    if (command->action == Action::player_list) {
        ++player_list_presses_;
        note("player list");
        return true;
    }
    if (command->action == Action::overview) {
        space.live_camera_overview_key();
        note("overview " + space.live_camera_overview());
        return true;
    }
    return false;
}

void BattleInput::acknowledge(const Acknowledgement::Kind kind, const sim::EntityId target,
                              const std::uint32_t hardpoint, const std::optional<sim::math::Vec3> destination) {
    // BA-20: a unit response needs a nonempty selection with a ranked speaker.
    if (selection_.empty() && kind != Acknowledgement::Kind::select_all
        && kind != Acknowledgement::Kind::select_screen) return;
    Acknowledgement acknowledgement;
    acknowledgement.kind = kind;
    acknowledgement.units = selection_.units();
    if (live_ && live_->options().land && (kind == Acknowledgement::Kind::move
        || kind == Acknowledgement::Kind::attack || kind == Acknowledgement::Kind::stop)) {
        // Preserve selection order for BA-20, but only let squads actually
        // submitted by this seat answer. Stop on an empty input is a no-op.
        const auto* input = live_->order_input();
        if (!input) return;
        const auto& submitted = input->selection();
        std::erase_if(acknowledgement.units, [&](const auto id) {
            return !live_->squadron_members().contains(id)
                || !std::binary_search(submitted.begin(), submitted.end(), id);
        });
        if (acknowledgement.units.empty()) return;
    }
    acknowledgement.target = target;
    acknowledgement.hardpoint = hardpoint;
    acknowledgement.destination = destination;
    acknowledgements_.push_back(std::move(acknowledgement));
}

bool BattleInput::command_click(const ui::OrderMode mode, const bool stop, LiveSessionView& live,
                                const ui::CommandOrigin origin) {
    auto* input = live.order_input();
    if (!input) return false;
    beacon_gate_.cancel();
    // OR-01: an ordinary command owns the next gesture, including Stop.
    cancel_special_target("ordinary order");
    cancel_ability_target("ordinary order");
    if (placing_) cancel_placement(live);
    audio::CommandCue cue = audio::CommandCue::none;
    if (stop) {
        input->set_selection(controlled_selection(live));
        if (!selection_.empty()) {
            if (auto stopped = input->stop(origin); stopped) {
                ++orders_;
                note("stop");
                acknowledge(Acknowledgement::Kind::stop);
            } else ++refused_;
        }
        cue = audio::CommandCue::stop;
    } else {
        if (input->mode() == mode) input->cancel_mode();
        else input->arm(mode);
        switch (mode) {
        case ui::OrderMode::attack: cue = audio::CommandCue::attack; break;
        case ui::OrderMode::attack_move: cue = audio::CommandCue::attack_move; break;
        case ui::OrderMode::guard: cue = audio::CommandCue::guard; break;
        case ui::OrderMode::move: cue = audio::CommandCue::move; break;
        case ui::OrderMode::waypoint: cue = audio::CommandCue::waypoint; break;
        case ui::OrderMode::none: break;
        }
    }
    if (audio::command_cue_on_press(cue, input->mode() == mode)) {
        Acknowledgement feedback;
        feedback.cue = cue;
        acknowledgements_.push_back(std::move(feedback));
    }
    return true;
}

void BattleInput::negative_feedback() {
    Acknowledgement feedback;
    feedback.cue = audio::CommandCue::negative;
    acknowledgements_.push_back(std::move(feedback));
}

bool BattleInput::repair_click(const std::array<float, 2> at, LiveSessionView& live) {
    const auto reticle = world_ui_->reticle_at(at);
    if (!reticle || !live.repair_hardpoint(reticle->entity, reticle->hardpoint)) return false;
    ++orders_;
    world_ui_->flash_reticle(reticle->entity, reticle->hardpoint);
    note("repair " + std::to_string(reticle->entity) + " hardpoint " + std::to_string(reticle->hardpoint));
    Acknowledgement feedback; // BA-27: only an issued repair is confirmed
    feedback.cue = audio::CommandCue::repair;
    acknowledgements_.push_back(std::move(feedback));
    return true;
}

std::vector<BattleInput::Acknowledgement> BattleInput::take_acknowledgements() {
    return std::exchange(acknowledgements_, {});
}

} // namespace eawr::presentation::godot_backend
