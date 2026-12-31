#include "battle_input.hpp"
#include "battle_selection_settings.hpp"
#include "space_populate.hpp"

#include "camera_input.hpp"
#include "frame_timer.hpp"
#include "hud_trace.hpp"
#include "menu_timeline.hpp"
#include "settings_store.hpp"
#include "unit_pick_mesh.hpp"
#include "eawr/presentation/ui/selection_config.hpp"
#include "eawr/net/match_chat_hub.hpp"

#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/ui/minimap.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/units/content_selection.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/sim/tactical/space.hpp"

#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world2d.hpp>
#include <godot_cpp/variant/transform2d.hpp>

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <limits>
#include <map>
#include <utility>

namespace eawr::presentation::godot_backend {

using namespace godot;

namespace {

[[nodiscard]] float to_float(const sim::math::Fixed value) {
    return static_cast<float>(static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale));
}

constexpr std::size_t log_limit = 64;

} // namespace

BattleInput::BattleInput(Node3D& host) : host_(&host), world_ui_(std::make_unique<WorldUiView>(host)) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    Viewport* viewport = host.get_viewport();
    if (rendering == nullptr || viewport == nullptr) return;
    const Ref<World2D> world = viewport->find_world_2d();
    if (world.is_null()) return;
    canvas_item_ = rendering->canvas_item_create();
    if (canvas_item_.is_valid()) rendering->canvas_item_set_parent(canvas_item_, world->get_canvas());
}

BattleInput::~BattleInput() {
    if (compass_population_ && compass_renderer_) compass_population_->release(*compass_renderer_);
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (rendering != nullptr && canvas_item_.is_valid()) rendering->free_rid(canvas_item_);
}

void BattleInput::prepare(const vfs::Vfs& filesystem, const data::Catalog& catalog, const LiveSessionView& live,
                          const std::shared_ptr<GodotShaderCache>& shaders, const EnqueueLoadStep* enqueue) {
    if (enqueue == nullptr) {
        prepare_settings(filesystem);
        prepare_world_ui(filesystem, catalog, live, shaders, nullptr);
        prepare_cursor(filesystem, nullptr);
        prepare_compass(filesystem, catalog, live, shaders, nullptr);
        return;
    }
    // The same four parts in the same order, each a load step (between frames) instead of one callback.
    const EnqueueLoadStep queue = *enqueue;
    queue([this, &filesystem]() -> bool {
        MenuTimeline::detail("battle input settings");
        prepare_settings(filesystem);
        return true;
    });
    queue([this, &filesystem, &catalog, &live, shaders, queue]() -> bool {
        MenuTimeline::detail("battle input world ui");
        prepare_world_ui(filesystem, catalog, live, shaders, &queue);
        return true;
    });
    queue([this, &filesystem, queue]() -> bool {
        MenuTimeline::detail("battle input cursor");
        prepare_cursor(filesystem, &queue);
        return true;
    });
    queue([this, &filesystem, &catalog, &live, shaders, queue]() -> bool {
        MenuTimeline::detail("battle input compass");
        prepare_compass(filesystem, catalog, live, shaders, &queue);
        return true;
    });
}

void BattleInput::prepare_settings(const vfs::Vfs& filesystem) {
    prepare_battle_selection_settings<ActiveSettings>(selection_fallback_, filesystem);
    world_ui_settings_ = ui::world_ui_settings(filesystem);
    for (const auto& diagnostic : world_ui_settings_.diagnostics) note(diagnostic);
}

void BattleInput::prepare_world_ui(const vfs::Vfs& filesystem, const data::Catalog& catalog, const LiveSessionView& live,
                                   const std::shared_ptr<GodotShaderCache>& shaders, const EnqueueLoadStep* enqueue) {
    world_ui_->prepare(filesystem, catalog, live, shaders, enqueue);
    hero_catalog_ = &catalog;
    heroes_tables_ = nullptr;
}

void BattleInput::prepare_cursor(const vfs::Vfs& filesystem, const EnqueueLoadStep* enqueue) {
    cursor_.prepare(filesystem, enqueue);
    beacon_gate_.delay = ui::beacon_place_delay(filesystem);
}

void BattleInput::prepare_compass(const vfs::Vfs& filesystem, const data::Catalog& catalog, const LiveSessionView& live,
                                  const std::shared_ptr<GodotShaderCache>& shaders, const EnqueueLoadStep* enqueue) {
    // O-2: use the authored prop through the ordinary XML/model/material path.
    // The identity selects the UI prop; its model, scale and textures remain moddable.
    if (live.land_terrain() == nullptr && catalog.find("Space_Movement_Compass", data::Category::game_object)) {
        compass_renderer_ = std::make_unique<GodotRenderer>(*host_, shaders, false);
        SpacePopulation::Options options;
        options.catalog = &catalog;
        options.texture_prefetch = enqueue != nullptr;
        BattleScene::PlacedUnit arrow;
        arrow.object_id = "Space_Movement_Compass";
        arrow.live_entity = 1;
        options.placed_ships.push_back(std::move(arrow));
        compass_population_ = std::make_unique<SpacePopulation>(std::move(options));
        auto map = std::make_shared<assets::Map>();
        map->kind = assets::MapKind::space;
        if (enqueue) {
            // A failed optional compass must not refuse the battle. Later queued
            // steps are skipped after the first failure, as in the one-shot path.
            const auto failed = std::make_shared<bool>(false);
            const auto queue = *enqueue;
            const EnqueueLoadStep optional = [queue, failed](LoadStep step) {
                queue([failed, step = std::move(step)] {
                    if (!*failed && !step()) *failed = true;
                    return true;
                });
            };
            if (!compass_population_->compose(*compass_renderer_, *map, filesystem, FixedCamera{}, {}, 1, 1, optional))
                *failed = true;
            queue([this, map, failed] {
                if (*failed) note("compass: " + compass_population_->failure());
                hide_compass();
                return true;
            });
        } else {
            if (!compass_population_->compose(*compass_renderer_, *map, filesystem, FixedCamera{}, {}, 1, 1))
                note("compass: " + compass_population_->failure());
            hide_compass();
        }
    }
}

void BattleInput::hide_compass() noexcept {
    compass_drawn_ = false;
    if (compass_renderer_) compass_renderer_->submit(empty_compass_snapshot_);
}

void BattleInput::compass_frame(const LiveSessionView& live) {
    if (!compass_population_ || !compass_renderer_) return;
    if (!right_start_ || saved_right_button_scroll()) { if (compass_drawn_) hide_compass(); return; } // #9031: scroll tracking, no compass
    const auto* input = live.order_input();
    const bool ships = !selection_.empty() && std::none_of(units_.begin(), units_.end(), [&](const auto& unit) {
        return selection_.contains(unit.entity) && unit.part != sim::invalid_entity_id;
    });
    const auto mode = input ? input->mode() : ui::OrderMode::attack;
    // O-6: attack-move/guard have no final-yaw payload yet; do not promise a heading.
    // O-4: Ctrl on the selected ship still turns in place. Armed Move ignores Ctrl.
    const bool heading_order = mode == ui::OrderMode::move || !right_modifiers_.ctrl
        || (right_press_on_selected_ && !right_modifiers_.alt);
    const bool available = heading_order && ships && right_press_allows_compass_ && !right_double_click_ && !placing_ && !beacon_gate_.armed
        && !ability_target_ && !special_target_source_ && !strike_target_
        && (mode == ui::OrderMode::none || mode == ui::OrderMode::move);
    if (!available || !pointer_ || !ui::compass_visible(right_start_, *pointer_, right_held_seconds_,
                                             *world_ui_settings_.drag_select_distance, *world_ui_settings_.drag_click_distance) || !right_press_ray_ || !scene_) {
        if (compass_drawn_) hide_compass();
        return;
    }
    const auto press = ground_point(*right_press_ray_);
    const auto cursor_ray = ray((*pointer_)[0], (*pointer_)[1]);
    const auto cursor = cursor_ray ? ground_point(*cursor_ray) : std::nullopt;
    const auto yaw = press && cursor ? ui::compass_yaw(*press, *cursor) : std::nullopt;
    if (!yaw) { if (compass_drawn_) hide_compass(); return; }
    const auto x = scene::fixed_from_binary32((*press)[0]);
    const auto y = scene::fixed_from_binary32((*press)[1]);
    if (!x || !y) { if (compass_drawn_) hide_compass(); return; }
    BattleScene::LivePose pose;
    pose.position = {x.value(), y.value(), {}};
    pose.yaw_degrees = *yaw;
    if (!compass_population_->pose_live(std::span(&pose, 1)) || !compass_population_->compose_live_pieces()) {
        hide_compass();
        return;
    }
    const auto& instances = compass_population_->instances();
    compass_renderer_->submit(std::make_shared<const sim::RenderSnapshot>(0, instances));
    compass_drawn_ = !instances.empty();
    if (compass_drawn_) ++compass_frames_;
}

void BattleInput::note(std::string text) {
    if (log_.size() < log_limit) log_.push_back(std::move(text));
}

std::array<float, 6> BattleInput::final_transform() const {
    Viewport* viewport = host_ != nullptr ? host_->get_viewport() : nullptr;
    if (viewport == nullptr) return {1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
    const Transform2D t = viewport->get_final_transform();
    return {t.columns[0].x, t.columns[0].y, t.columns[1].x, t.columns[1].y, t.columns[2].x, t.columns[2].y};
}

ui::ScreenRect BattleInput::viewport_rect() const { return {0.0F, 0.0F, viewport_[0], viewport_[1]}; }

double BattleInput::logical_frame(const LiveSessionView& live) const {
    // G-3: pause and speed changes affect the control-group focus window.
    return live.presented_tick();
}

// Read the posed frame here. Selection and projection stay in refresh(), when ownership
// changes have been applied and the view has drawn.
void BattleInput::collect_pick_units(const LiveSessionView& live, const BattleScene& population,
                                    std::vector<ui::BattleUnit>& rows) const {
    rows.clear();
    if (rows.capacity() == 0) rows.reserve(live.visible_units().size());
    const auto& squadron_of = live.squadron_of();
    // #6992: on land, the entities that have a pick volume this frame (for a pad that carries a structure, below).
    const bool land = live.land_terrain() != nullptr;
    std::vector<sim::EntityId> boxed;
    if (land) {
        for (const LiveSessionView::VisibleUnit& visible : live.visible_units())
            if (population.live_ship_box(visible.ship)) boxed.push_back(visible.entity);
        std::sort(boxed.begin(), boxed.end());
    }
    struct PickShapeSlot {
        sim::tactical::TypeId type{};
        const PickShape* shape{};
        bool occupied{};
    };
    std::array<PickShapeSlot, 128> shape_cache{};
    const auto lookup_shape = [&](const sim::tactical::TypeId type) -> const PickShape* {
        auto& slot = shape_cache[static_cast<std::size_t>((type ^ (type >> 7)) & 127U)];
        if (slot.occupied && slot.type == type) return slot.shape;
        const auto found = pick_shapes_.find(type);
        slot.type = type;
        slot.shape = found == pick_shapes_.end() ? nullptr : &found->second;
        slot.occupied = true;
        return slot.shape;
    };
    auto squadron_cursor = squadron_of.begin();
    sim::EntityId last_squadron_query = 0;
    const auto find_squadron = [&](const sim::EntityId id) {
        if (id < last_squadron_query) return squadron_of.find(id);
        last_squadron_query = id;
        while (squadron_cursor != squadron_of.end() && squadron_cursor->first < id) ++squadron_cursor;
        return (squadron_cursor != squadron_of.end() && squadron_cursor->first == id) ? squadron_cursor : squadron_of.end();
    };
    const bool has_pads = !live.economy().pads.capture.empty();
    const bool view_only = live.view_only();
    const bool local_reveal = live.local_reveal();
    const bool reveal_all = live.reveal_all();
    const auto& seen = live.snapshot_index().visible();
    for (const LiveSessionView::VisibleUnit& visible : live.visible_units()) {
        // TL-14 (unverified: whether the original still hit-tests a hidden model): a hidden unit is not pointable.
        if (live.snapshot_index().is_script_hidden(visible.entity)) continue;
        const auto box = population.live_ship_box(visible.ship);
        if (!box) continue;  // no pick volume (not drawn, or effect-only like a projectile): nothing to point at
        // #6992: a land pad that carries a structure stays drawn under it; the click belongs to the structure (or its
        // construction) when that has a pick volume in this list (pad_yields_to_structure), else the pad stays the target.
        const auto* drawn = land ? live.snapshot_index().instance(visible.entity) : nullptr;
        if (drawn && !live.mobile_builder(drawn->type_id)) if (const auto* pad = live.pad_view(visible.entity);
            pad != nullptr && ui::pad_yields_to_structure(pad->state.under_construction, pad->state.constructed,
                [&](const sim::EntityId id) { return std::binary_search(boxed.begin(), boxed.end(), id); }))
            continue;
        ui::BattleUnit unit;
        unit.entity = visible.entity;
        unit.type = visible.type;
        const PickShape* const pick_shape = lookup_shape(visible.type);
        if (pick_shape != nullptr) {
            unit.mesh = pick_shape->mesh.get();
            unit.sphere_radius = pick_shape->sphere_radius;
            unit.selectable = pick_shape->selectable;
            unit.selection_denied = pick_shape->selection_denied;
            unit.mouse_sensitive = pick_shape->mouse_sensitive;
            unit.locomotion = pick_shape->locomotion;
            unit.decoration = pick_shape->decoration;
        }
        // P-1: no model contact on land still permits an authored sphere.
        // A null mesh retains the legacy drawn-box policy for space.
        static const ui::PickMesh empty;
        if (land && !unit.mesh) unit.mesh = &empty;
        // #424 (S-7): a craft is a pick volume of its squadron, the team container.
        // LC-27: a visible land member can be across the fog boundary from its
        // parent. Keep the member as the target if the parent is out of sight.
        // #10794: what only the multiplayer cheat reveal draws is not picked or ordered at.
        if (local_reveal && !std::binary_search(seen.begin(), seen.end(), visible.entity)) continue;
        if (const auto squadron = find_squadron(visible.entity); squadron != squadron_of.end()
            && (!land || !visible.hostile || (reveal_all && !local_reveal)
                || std::binary_search(seen.begin(), seen.end(), squadron->second))) {
            const auto* container = live.snapshot_index().instance(squadron->second);
            if (container == nullptr) continue;  // the squadron left the session
            unit.entity = squadron->second;
            unit.type = container->type_id;
            unit.part = visible.entity;
            unit.part_type = visible.type;
            if (const PickShape* const team_shape = lookup_shape(container->type_id); team_shape != nullptr)
                unit.selection_denied = unit.selection_denied || team_shape->selection_denied;
        }
        // TL-15: Set_Selectable(false) refuses the unit (its squadron's flag for a craft).
        if (live.snapshot_index().script_unselectable_contains(unit.entity)) unit.selectable = false;
        unit.neutral = visible.neutral;
        // WSU-16: authored community stations are selectable by allies and retain their owner.
        unit.own = !unit.neutral && !view_only && (visible.own || (pick_shape != nullptr
            && pick_shape->community_property && live.is_ally_of_local(visible.owner)));
        // WSU-16: community property is selectable by an ally without changing ownership.
        if (const auto* instance = drawn ? drawn : live.snapshot_index().instance(visible.entity)) {
            unit.unloading = instance->unloading;
            if (has_pads) {
                if (const auto* profile = live.economy().pads.point(instance->type_id)) {
                    unit.own = unit.own || (!unit.neutral && profile->community_property && live.is_ally_of_local(visible.owner));
                }
            }
        }
        unit.hostile = visible.hostile;
        if (has_pads) {
            if (const auto* point = live.economy().pads.point(visible.type);
                point != nullptr && (point->build_pad || point->community_property) && !unit.neutral && !view_only
                    && live.is_ally_of_local(visible.owner)) {
                unit.own = true; // WBP-08/09: allied pads enter the build UI before ordinary selection.
            }
        }
        unit.controlled = live.can_control(unit.entity);
        // #4919: ownership/alliance only, never a type name; ships and decorations are not inspected.
        unit.allied_inspectable = ui::allied_inspectable(unit, live.is_ally_of_local(visible.owner));
        for (std::size_t row = 0; row < 3; ++row) {
            for (std::size_t column = 0; column < 4; ++column) {
                unit.box.model_to_world[row * 4 + column] = to_float(box->model_to_world.rows[row][column]);
            }
        }
        unit.box.low = box->low;
        unit.box.high = box->high;
        unit.box.hull_low = box->hull_low;
        unit.box.hull_high = box->hull_high;
        unit.box.has_hull = box->has_hull;
        unit.position = {static_cast<float>(visible.position[0]), static_cast<float>(visible.position[1]),
                         static_cast<float>(visible.position[2])};
        rows.push_back(unit);
    }
}

void BattleInput::prepare_space_picks(const LiveSessionView& live, const BattleScene& population) {
    prepared_picks_frame_.reset();
    if (!pick_shapes_loaded_ || live_ != &live || scene_ != &population || live.land_terrain()) return;
    collect_pick_units(live, population, prepared_picks_);
    prepared_picks_frame_ = live.live_frames();
}

void BattleInput::refresh_pick_units(const LiveSessionView& live, const BattleScene& population, const bool presented) {
    // At most one consumer, even if an input refresh precedes the frame refresh. A held
    // tick still gets a new render frame and therefore new interpolated pick volumes.
    const auto prepared = std::exchange(prepared_picks_frame_, std::nullopt);
    if (presented && prepared == live.live_frames()) units_.swap(prepared_picks_);
    else collect_pick_units(live, population, units_);
}

void BattleInput::refresh(LiveSessionView& live, const BattleScene& population, const BattleCamera& space, const bool presented) {
    if (live_ != &live || scene_ != &population) prepared_picks_frame_.reset();
    frame_ = space.live_camera_frame();
    if (Viewport* viewport = host_ != nullptr ? host_->get_viewport() : nullptr) {
        const Vector2 size = viewport->get_visible_rect().size;
        // The same whole-pixel rect the camera frame was built for (camera_input.hpp).
        viewport_ = {viewer::camera_input::whole_viewport_extent(static_cast<float>(size.x)),
                     viewer::camera_input::whole_viewport_extent(static_cast<float>(size.y))};
    }
    live_ = &live;
    scene_ = &population;
    if (!pick_shapes_loaded_ && live.tables() != nullptr) {
        // #665 (WSU-11, WSU-12): the collidable meshes projectiles hit (DG-36), in model space
        // before Scale_Factor like the pick box, and the override sphere.
        const units::FootprintTypeSelection selection(*live.tables());
        const bool land = live.land_terrain() != nullptr;
        std::map<std::vector<std::pair<const void*, const void*>>, std::shared_ptr<ui::PickMesh>> pick_meshes;
        for (const units::UnitType& type : live.tables()->units) {
            if (!selection.keeps(type)) continue;
            // The unit tables hold a shape once for every variant that uses it, so its address names it.
            std::vector<std::pair<const void*, const void*>> key;
            for (const units::CollisionMesh& mesh : type.collision_meshes) {
                if (land && !viewer::land_pointer_mesh(mesh)) continue;
                key.emplace_back(mesh.triangles.vertices().data(), mesh.triangles.indices().data());
            }
            auto& pick_mesh = pick_meshes[std::move(key)];
            if (!pick_mesh) {
                // OR-20: include attached hardpoint meshes in the unit pick; only a reticle names
                // a hardpoint in the order. Mesh contacts always identify the owning unit.
                pick_mesh = std::make_shared<ui::PickMesh>(viewer::unit_pick_mesh(type.collision_meshes, land));
            }
            PickShape shape;
            if (land || !pick_mesh->triangles.empty()) shape.mesh = pick_mesh;
            shape.sphere_radius = to_float(type.mouse_collide_sphere_radius.value_or(sim::math::Fixed{}));
            shape.movable = type.movement.max_speed && type.movement.max_speed->raw() > 0;
            shape.selectable = type.selectable;
            shape.selection_denied = type.selection_denied;
            shape.mouse_sensitive = type.mouse_sensitive;
            shape.locomotion = type.locomotion;
            shape.decoration = type.decoration;
            shape.community_property = type.station_community_property;
            pick_shapes_.insert_or_assign(battle::type_id(type.id), std::move(shape));
        }
        for (const units::ObstacleType& type : live.tables()->obstacles) {
            if (!selection.keeps(type)) continue;
            PickShape shape;
            shape.selectable = type.selectable;
            shape.selection_denied = type.selection_denied;
            shape.mouse_sensitive = type.mouse_sensitive;
            pick_shapes_.insert_or_assign(battle::type_id(type.id), std::move(shape));
        }
        for (const auto& [type, model] : live.land_pick_models()) {
            auto [entry, inserted] = pick_shapes_.try_emplace(type);
            auto& shape = entry->second;
            shape.mesh = model.mesh;
            if (inserted) {
                shape.selectable = model.selectable;
                shape.selection_denied = model.selection_denied;
                shape.mouse_sensitive = model.mouse_sensitive;
                shape.sphere_radius = model.sphere_radius;
            }
        }
        pick_shapes_loaded_ = true;
    }
    // BVS-03: before the first ticks after the load are read, so their ownership and replacement events reach the groups too.
    if (saved_groups_ && !live.alive_units().empty()) {
        selection_.restore_groups(std::move(*saved_groups_));
        saved_groups_.reset();
    }
    // WNO-23/42, WPR-52: consume reached ownership/replacement events before
    // deriving selection flags from the current frame's units. A pad capture
    // removes the previous local owner's selection and control-group memberships.
    for (const auto& tick : live.battle_frame().reached) {
        if (tick.tick <= replacement_tick_) continue;
        for (const auto& event : tick.events) {
            if (event.kind == sim::tactical::EventKind::pad_captured
                || event.kind == sim::tactical::EventKind::object_owner_changed) {
                selection_.owner_changed(event.unit, static_cast<sim::tactical::PlayerId>(event.sequence),
                    event.player, live.local_player());
            }
            if (event.kind == sim::tactical::EventKind::controller_changed && live.controller_policy_enabled()
                && live.local_controller_seat().value != 0) {
                selection_.controller_changed(event.unit, event.previous_controller, event.controller, live.local_controller_seat());
                if (event.previous_controller == live.local_controller_seat() && event.controller != event.previous_controller) {
                    live.discard_unit_orders(event.unit);
                    cancel();
                    if (auto* input = live.order_input()) input->cancel_mode();
                    cancel_ability_target("controller changed");
                    cancel_special_target("controller changed");
                }
            }
            if (event.kind == sim::tactical::EventKind::station_replaced)
                selection_.replace_entity(event.unit, event.sequence);
        }
        replacement_tick_ = tick.tick;
    }
    refresh_pick_units(live, population, presented);
    if (live.land_terrain()) world_ui_->refresh_land_reticles(live, population, units_);
    own_selection_ = false;
    movable_selection_ = false;
    for (auto& unit : units_) {
        if (unit.own && unit.controlled && selection_.contains(unit.entity)) {
            own_selection_ = true;
            const auto shape = pick_shapes_.find(unit.part != sim::invalid_entity_id ? unit.part_type : unit.type);
            movable_selection_ = movable_selection_ || (shape != pick_shapes_.end() && shape->second.movable);
        }
        // A mod has far more unit types than one battle shows: a mesh gets its boxes when its first unit can be pointed at.
        if (unit.mesh != nullptr && !unit.mesh->indexed) {
            const auto shape = pick_shapes_.find(unit.part != sim::invalid_entity_id ? unit.part_type : unit.type);
            if (shape != pick_shapes_.end() && shape->second.mesh) ui::index_pick_mesh(*shape->second.mesh);
        }
        // WSU-15: box/type selection queries the model origin, not the bounds centre.
        unit.screen = project(unit.position);
    }
    if (std::any_of(selection_.units().begin(), selection_.units().end(), [&](const auto id) {
        return live.pad_selection_target(id) != id;
    })) {
        auto selected = selection_.units();
        for (auto& id : selected) id = live.pad_selection_target(id);
        std::erase(selected, sim::invalid_entity_id);
        selection_.replace(selected);
    }
    selection_.retain_sorted(live.alive_units());
    // TL-15: the original deselects the object (and its team members) when the script clears Set_Selectable.
    selection_.remove_sorted(live.snapshot_index().script_unselectable());
    // Also recover from missed event history; only stored memberships need probing.
    const auto& snapshot = live.battle_frame().latest;
    if (live.controller_policy_enabled() && snapshot
        && controller_tick_ != std::optional(snapshot->completed_tick())) {
        controller_tick_ = snapshot->completed_tick();
        for (std::size_t group = 0; group < ui::control_group_count; ++group) {
            const auto members = selection_.group(group);
            for (const auto entity : members) if (!live.can_control(entity))
                selection_.controller_changed(entity, live.local_controller_seat(), {}, live.local_controller_seat());
        }
        const auto selected = selection_.units();
        for (const auto entity : selected) if (!live.can_control(entity))
            selection_.controller_changed(entity, live.local_controller_seat(), {}, live.local_controller_seat());
    }
}

bool BattleInput::gift_enabled(const LiveSessionView& live) const {
    const auto& snapshot = live.battle_frame().latest;
    if (!snapshot || !live.controller_policy_enabled() || live.phase() != LiveSessionView::Phase::running) return false;
    return std::any_of(selection_.units().begin(), selection_.units().end(), [&](const auto id) {
        const auto* instance = live.snapshot_index().instance(id);
        return instance && instance->control == sim::tactical::UnitControl::mobile && live.can_control(*instance)
            && (!instance->durability || instance->durability->hull.raw() > 0);
    });
}

bool BattleInput::gift_click(const sim::SeatId recipient, LiveSessionView& live) {
    const auto epoch = live.input_epoch();
    const auto& snapshot = live.battle_frame().latest;
    if (!snapshot || live.phase() != LiveSessionView::Phase::running || !live.command_sink()) return false;
    const auto eligible = ui::gift_recipients(live.local_controller_seat(), snapshot->controller_policy());
    if (!std::binary_search(eligible.begin(), eligible.end(), recipient)) return false;
    const auto chunks = ui::gift_chunks(live.local_controller_seat(), selection_.units(), snapshot->instances(), snapshot->controller_policy());
    bool issued = false;
    for (const auto& units : chunks) {
        ui::TacticalIntent intent;
        intent.verb = ui::TacticalVerb::gift;
        intent.origin = ui::CommandOrigin::hud_button;
        intent.units = units;
        intent.gift_recipient = recipient;
        if (!live.command_sink()->issue(intent)) { ++refused_; break; }
        ++orders_;
        issued = true;
    }
    if (issued) note("gift recipient " + std::to_string(recipient.value));
    return issued;
}

bool BattleInput::beacon_enabled(const LiveSessionView& live) const noexcept {
    bool available = live.beacon_available() && !live.view_only();
    if (live.view_only()) {
        if (const auto hub = net::ActiveMatchChat::current()) {
            const auto snapshot = hub->snapshot();
            available = live.spectator_ping_available() && snapshot && snapshot->attached
                && !snapshot->local_only && snapshot->self_role == net::ChatRole::bystander;
        }
    }
    return beacon_gate_.enabled(available);
}

bool BattleInput::beacon_click(LiveSessionView& live) {
    if (beacon_gate_.armed) {
        static_cast<void>(beacon_gate_.activate(live.beacon_available()));
        note("beacon placement cancelled by button");
        return true;
    }
    if (!beacon_enabled(live)) return false;
    cancel_special_target("beacon");
    cancel_ability_target("beacon");
    if (placing_) cancel_placement(live);
    if (auto* orders = live.order_input()) orders->cancel_mode();
    left_.reset();
    ignore_left_release_ = false;
    static_cast<void>(beacon_gate_.activate(true));
    note("beacon: pick a position");
    return true;
}

void BattleInput::cancel() noexcept {
    strike_target_.reset();
    beacon_gate_.cancel();
    placing_.reset();
    placement_held_ = false;
    pool_drag_ = false;
    left_.reset();
    right_start_.reset();
    hide_compass();
    ignore_left_release_ = false;
}

bool BattleInput::pointer_left() {
    const auto selection = left_ && !ignore_left_release_ && !targeting() ? left_ : std::nullopt;
    cancel();
    left_ = selection;
    return left_.has_value();
}

void BattleInput::clear_selection() noexcept {
    selection_.clear();
}

bool BattleInput::targeting() const {
    const auto* orders = live_ ? live_->order_input() : nullptr;
    return placing_ || pool_drag_ || ability_target_ || special_target_source_ || strike_target_ || beacon_gate_.armed
        || (orders && orders->mode() != ui::OrderMode::none);
}

bool BattleInput::land_targeting() const {
    return live_ && live_->land_terrain() && targeting();
}

ui::SelectionDrag BattleInput::selection_drag(const std::array<float, 2> end) const {
    if (!left_ || land_targeting()) return ui::SelectionDrag::none;
    return ui::selection_drag(left_->moved, selection_.empty(), ui::drag_extent(left_->start, end),
                              *world_ui_settings_.drag_select_distance);
}

void BattleInput::observe_pointer(const Ref<InputEvent>& event) {
    if (event.is_null()) return;
    if (const auto* motion = Object::cast_to<InputEventMouseMotion>(event.ptr())) {
        pointer_ = {static_cast<float>(motion->get_position().x), static_cast<float>(motion->get_position().y)};
    } else if (const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr())) {
        pointer_ = {static_cast<float>(button->get_position().x), static_cast<float>(button->get_position().y)};
        // Observe delivery before GUI/world routing, whichever owns the held card.
        if (camera_sample_pending_ && camera_sample_pending_->starts_with("scripted wheel ") && placing_
            && !scripted_points_.empty() && scripted_points_.back().at == *pointer_
            && button->get_factor() == 1.0) {
            const auto index = button->get_button_index();
            if (index == MOUSE_BUTTON_WHEEL_UP || index == MOUSE_BUTTON_WHEEL_DOWN) {
                note(*camera_sample_pending_ + (index == MOUSE_BUTTON_WHEEL_UP ? " in" : " out")
                    + (button->is_pressed() ? " press" : " release"));
            }
        }
        // The world owns motion and release after a world press, including over the HUD.
        // A land middle-button camera gesture still ends the selection drag.
        if (left_ && live_ && live_->land_terrain()
            && button->is_pressed() && button->get_button_index() == MOUSE_BUTTON_MIDDLE)
            left_.reset();
        // The minimap consumes this release before world input. Read its own
        // modifiers here, even when the previous world click had different ones.
        if (button->get_button_index() == MOUSE_BUTTON_RIGHT && !button->is_pressed()
            && scene_ && scene_->domain() == sim::tactical::BattleDomain::land)
            right_modifiers_ = {button->is_shift_pressed(), button->is_ctrl_pressed(), button->is_alt_pressed()};
    }
}

void BattleInput::frame(LiveSessionView& live, const BattleScene& population, BattleCamera& space, const bool controls_locked) {
    SumLapTimer lap(trace_laps_);
    refresh(live, population, space, true);
    lap.mark(hud_trace::refresh);
    refresh_cards(live);
    lap.mark(hud_trace::card_model);
    // #848: the frame after a wheel or overview key gesture is sampled once it has drawn (below).
    if (strike_target_ && !strike_button(live, *strike_target_).enabled()) cancel_special_target("support unavailable");
    if (special_target_source_) {
        const auto button = special_weapon_button(live);
        if (!button.enabled() || button.source != *special_target_source_) cancel_special_target("source unavailable");
    }
    const std::optional<std::uint64_t> overview_sample = overview_sample_pending_;
    overview_sample_pending_.reset();
    // Sample the drawn camera again after the scripted middle gesture or cursor wheel.
    if (camera_sample_pending_ && frame_) {
        camera_samples_.push_back({*camera_sample_pending_ + " after", *frame_});
        camera_sample_pending_.reset();
    }
    if (!controls_locked) follow(live, space);
    // Acceptance input is injected through the same engine event queue as the
    // ordinary scripted UI tests, using currently visible units on each seat.
    if (live.options().lan_acceptance && frame_ && live.presented_tick() >= static_cast<double>(acceptance_next_tick_)) {
        const auto tick = static_cast<std::uint64_t>(live.presented_tick());
        const auto eligible = [&](const auto& unit) {
            const auto shape = pick_shapes_.find(unit.part != sim::invalid_entity_id ? unit.part_type : unit.type);
            return unit.own && unit.selectable && shape != pick_shapes_.end() && shape->second.movable;
        };
        const auto on_screen = [&](const auto& point) {
            // Leave HUD margins; projection alone does not make a world target clickable.
            return point && (*point)[0] >= 32 && (*point)[0] < viewport_[0] - 32
                && (*point)[1] >= 64 && (*point)[1] < viewport_[1] - 180;
        };
        const auto candidates = static_cast<std::size_t>(std::count_if(units_.begin(), units_.end(), eligible));
        const auto minimap_target = [&](const auto& position, LiveSessionView::ScriptedInput& input) {
            const auto bounds = space.live_camera_bounds();
            if (!bounds) return false;
            // MM-11: scripted minimap points use normalized coordinates, like the HUD.
            const auto point = ui::minimap_point(ui::minimap_extents(
                bounds->min_x, bounds->max_x, bounds->min_y, bounds->max_y), position[0], position[1]);
            input.minimap = true;
            input.points.push_back({point.x, point.y, 0.0});
            return true;
        };
        const auto record = [&](std::string result) {
            acceptance_attempts_.push_back({tick, acceptance_stage_, std::move(result), candidates});
        };
        const auto advance = [&] {
            acceptance_stage_ = (acceptance_stage_ + 1) % 5;
            acceptance_next_tick_ = tick + (acceptance_stage_ == 0 ? 740 : 40);
            acceptance_approached_ = false;
        };
        const auto retry = [&](std::string reason, bool reselect = false) {
            record(std::move(reason)); acceptance_next_tick_ = tick + 30;
            acceptance_approached_ = false;
            if (reselect) { acceptance_stage_ = 0; acceptance_unit_.reset(); }
        };
        bool waiting = false;
        if (acceptance_sequence_) {
            if (live.order_sequence() > *acceptance_sequence_) { record("command queued"); advance(); }
            else retry("gesture produced no command", true);
            acceptance_sequence_.reset();
            waiting = true;
        }
        if (!waiting) {
            LiveSessionView::ScriptedInput input; input.tick = tick;
            const auto own = std::find_if(units_.begin(), units_.end(), [&](const auto& unit) {
                return acceptance_unit_ && unit.entity == *acceptance_unit_ && eligible(unit);
            });
            if (acceptance_stage_ == 0) {
                auto candidate = std::find_if(units_.begin(), units_.end(), [&](const auto& unit) {
                    const auto type = card_types_.find(unit.type);
                    return eligible(unit) && type != card_types_.end()
                        && (!type->second->abilities.empty() || !type->second->team_abilities.empty());
                });
                if (candidate == units_.end()) candidate = std::find_if(units_.begin(), units_.end(), eligible);
                if (candidate == units_.end()) {
                    // WPR-33/PU-60/WR-11: replace lost craft through the normal
                    // allied station menu and reinforcement drag, never by spawning.
                    const auto gesture = [&](LiveSessionView::ScriptedInput recovery, const std::string& target, const std::string& action = "click") {
                        if (acceptance_recovery_target_ != target) { acceptance_recovery_target_ = target; acceptance_approached_ = false; }
                        recovery.kind = acceptance_approached_ ? action : "hover";
                        recovery.tick = tick;
                        const auto fired = scripted_fired_; replay(recovery, live);
                        record(target + (scripted_fired_ > fired ? " gesture" : " target unavailable"));
                        acceptance_approached_ = scripted_fired_ > fired && !acceptance_approached_;
                        acceptance_next_tick_ = tick + 15;
                    };
                    const auto* economy = live.local_economy();
                    if (placing_) {
                        LiveSessionView::ScriptedInput recovery;
                        recovery.points.push_back({acceptance_recovery_anchor_[0] + 150.0, acceptance_recovery_anchor_[1] + 150.0, 0.0});
                        gesture(recovery, "reinforcement drop", "release");
                    } else if (economy && !economy->pool.empty()) {
                        LiveSessionView::ScriptedInput recovery;
                        recovery.hud = hud_point_ && hud_point_("r_0000") ? "r_0000" : "b_reinforcement";
                        gesture(recovery, recovery.hud, recovery.hud == "r_0000" ? "press" : "click");
                    } else if (economy && std::any_of(economy->queues.begin(), economy->queues.end(), [](const auto& queue) { return !queue.empty(); })) {
                        retry("replacement build pending");
                    } else if (production_station_) {
                        const auto button = std::find_if(build_buttons_.begin(), build_buttons_.end(), [&](const auto& option) {
                            const auto shape = pick_shapes_.find(option.type);
                            return option.enabled && option.disabled_reason.empty() && shape != pick_shapes_.end() && shape->second.movable;
                        });
                        if (button == build_buttons_.end()) retry("no available replacement build");
                        else { LiveSessionView::ScriptedInput recovery; recovery.card = button->slot;
                            gesture(recovery, "replacement build " + std::to_string(button->slot)); }
                    } else {
                        const auto station = std::find_if(units_.begin(), units_.end(), [&](const auto& unit) {
                            const auto* instance = live.snapshot_index().instance(unit.entity);
                            const auto* point = instance ? live.economy().pads.point(instance->type_id) : nullptr;
                            const auto* menu = instance ? live.producer_menu(*instance) : nullptr;
                            return instance && unit.own && unit.selectable && live.is_ally_of_local(instance->owner)
                                && (!point || !point->build_pad) && menu && !menu->options.empty();
                        });
                        if (station == units_.end()) retry("no allied production station for replacement");
                        else {
                            acceptance_recovery_anchor_ = station->position;
                            LiveSessionView::ScriptedInput recovery;
                            if (!on_screen(station->screen)) {
                                if (minimap_target(station->position, recovery)) gesture(recovery, "replacement station camera");
                                else retry("replacement camera bounds unavailable"); }
                            else { recovery.unit = station->entity; gesture(recovery, "replacement station selection"); }
                        }
                    }
                }
                else if (!on_screen(candidate->screen)) {
                    // MM-11: camera recovery uses the ordinary minimap gesture.
                    input.kind = acceptance_approached_ ? "click" : "hover";
                    if (!minimap_target(candidate->position, input)) retry("camera bounds unavailable");
                    else {
                        const auto fired = scripted_fired_; replay(input, live);
                        if (scripted_fired_ == fired) retry("minimap camera target unavailable");
                        else { record("minimap camera gesture"); acceptance_approached_ = !acceptance_approached_;
                            acceptance_next_tick_ = tick + 15; }
                    }
                } else {
                    acceptance_unit_ = candidate->entity;
                    input.kind = "click"; input.unit = candidate->part != sim::invalid_entity_id ? candidate->part : candidate->entity;
                    const auto fired = scripted_fired_; replay(input, live);
                    if (scripted_fired_ > fired) { record("selection gesture"); advance(); }
                    else retry("selection target unavailable");
                }
            } else if (own == units_.end() || !selection_.contains(*acceptance_unit_)) retry("selection lost", true);
            else if (!on_screen(own->screen)) retry("selected unit left viewport", true);
            else {
                bool ready = true;
                if (acceptance_stage_ == 1) {
                    input.kind = "rclick";
                    // A nearby viewport-validated destination avoids runaway camera targets.
                    input.points.push_back({own->position[0] + 30.0, own->position[1] + 30.0, 0.0});
                    if (!on_screen(project({static_cast<float>(input.points[0][0]), static_cast<float>(input.points[0][1]), 0.0F}))) ready = false;
                } else if (acceptance_stage_ == 2) {
                    input.kind = "rclick";
                    const auto enemy = std::find_if(units_.begin(), units_.end(), [&](const auto& unit) {
                        return unit.hostile && unit.selectable && on_screen(unit.screen);
                    });
                    if (enemy != units_.end()) input.unit = enemy->part != sim::invalid_entity_id ? enemy->part : enemy->entity;
                    else { input.ctrl = true; input.points.push_back({own->position[0] - 30.0, own->position[1] - 30.0, 0.0}); }
                } else {
                    input.kind = acceptance_stage_ == 3 ? "hover" : "click";
                    const ui::AbilityState& state = ability_state_ != nullptr ? *ability_state_ : ready_abilities_;
                    for (std::size_t index = 0; index < ability_bar_.buttons.size(); ++index) {
                        const auto request = ui::ability_click(ability_bar_.buttons[index], false, state);
                        if (request && !request->targeted && ability_bar_.buttons[index].disabled_reason.empty()) { input.ability = index; break; }
                    }
                    ready = input.ability.has_value();
                }
                if (!ready) {
                    record("no viewport target or ready ability");
                    // Unavailable ability does not block move/attack traffic in later cycles.
                    acceptance_stage_ = 0; acceptance_next_tick_ = tick + 120; acceptance_approached_ = false;
                } else {
                    const auto fired = scripted_fired_;
                    const auto sequence = live.order_sequence();
                    if (acceptance_stage_ == 1) {
                        // OR-01/O-3: the ordinary Move hotkey makes a nearby
                        // destination usable even over the selected hull.
                        LiveSessionView::ScriptedInput mode;
                        mode.tick = tick; mode.kind = "key"; mode.key = "M";
                        replay(mode, live);
                    }
                    replay(input, live);
                    if (scripted_fired_ == fired) retry("gesture target unavailable", true);
                    else if (input.kind == "hover") { record("ability approach"); advance(); }
                    else { record("gesture injected"); acceptance_sequence_ = sequence; acceptance_next_tick_ = tick + 10; }
                }
            }
        }
    }
    const auto& scripted = live.options().inputs;
    // A gesture fires on its tick, or with f<frame> on that shown frame (a paused battle's tick
    // holds, #459); they fire in the order given.
    const auto due = [&](const LiveSessionView::ScriptedInput& input) {
        return input.frame ? live.shown_frames() >= *input.frame
                           : static_cast<double>(input.tick) <= live.presented_tick() + 1.0e-9;
    };
    while (frame_ && next_scripted_ < scripted.size() && due(scripted[next_scripted_])) {
        // #459, #453: a hand reaches a HUD button a frame before it clicks there; Godot's GUI
        // takes a click only over a control it has already seen the pointer on.
        const LiveSessionView::ScriptedInput& input = scripted[next_scripted_];
        if ((!input.hud.empty() || input.minimap) && input.kind != "hover" && approached_ != next_scripted_ + 1U) {
            approached_ = next_scripted_ + 1U;
            const auto approach = [&]() -> std::optional<std::array<float, 2>> {
                if (input.minimap) {
                    if (!minimap_point_ || input.points.empty()) return std::nullopt;
                    return minimap_point_(input.points.front()[0], input.points.front()[1]);
                }
                return hud_point_ ? hud_point_(input.hud) : std::nullopt;
            };
            if (const auto at = approach()) {
                if (Input* engine = Input::get_singleton()) {
                    Ref<InputEventMouseMotion> motion;
                    motion.instantiate();
                    motion->set_position(Vector2((*at)[0], (*at)[1]));
                    motion->set_global_position(Vector2((*at)[0], (*at)[1]));
                    engine->parse_input_event(motion);
                    break;
                }
            }
        }
        replay(input, live);
        ++next_scripted_;
    }
    lap.mark(hud_trace::gestures);
    update_hover();
    // WSU-65. During a movie shot the world under a resting pointer is not the player's (as in cursor_frame): nothing lights.
    live.set_hover_highlight(ui::hover_highlight_targets(units_, space.live_camera_movie() ? std::nullopt : hovered_));
    lap.mark(hud_trace::hover);
    world_ui_->service();  // WU-42: one render service
    draw();
    lap.mark(hud_trace::world_draw);
    if (overview_sample) {
        overview_samples_.push_back({*overview_sample, space.live_camera_overview(), world_ui_->drawn(),
                                     overview_probe_ ? overview_probe_() : std::string("null")});
    }
}

void BattleInput::cursor_frame(const LiveSessionView& live, const BattleCamera& space,
    const double delta, const bool capture) {
    beacon_gate_.advance(delta);
    if (right_start_) right_held_seconds_ += std::max(delta, 0.0);
    compass_frame(live);
    ui::CursorInput input;
    input.dragging = left_ && selection_drag(left_->end) != ui::SelectionDrag::none;
    if (const auto* viewport = host_->get_viewport()) input.hud = viewport->gui_get_hovered_control() != nullptr;
    input.own_selection = own_selection_;
    input.movable_selection = movable_selection_;
    input.selectable = hovered_selectable_;
    input.hostile = hovered_hostile_;
    // CU-07, PU-31: reuse the hover ray's plane point and the authored playable bounds.
    input.passable = !pointer_ || hover_point_.has_value();
    if (hover_point_ && live.economy().bounds) {
        const auto& bounds = *live.economy().bounds;
        input.passable = (*hover_point_)[0] >= to_float(bounds[0]) && (*hover_point_)[1] >= to_float(bounds[1])
            && (*hover_point_)[0] <= to_float(bounds[2]) && (*hover_point_)[1] <= to_float(bounds[3]);
    }
    // During a movie shot (the super weapon's power-up, the arrival cinematic) the world under the pointer is not the
    // player's: the ground ray of the shot's camera can leave the playable area, which showed the no-entry pointer.
    if (space.live_camera_movie()) input.passable = true;
    if (auto* engine = Input::get_singleton()) {
        input.ctrl = engine->is_physical_key_pressed(KEY_CTRL);
        input.alt = engine->is_physical_key_pressed(KEY_ALT);
    }
    const auto camera = space.live_camera_pointer_mode(input.ctrl);
    input.camera_pan = camera.first;
    input.camera_rotate = camera.second;
    if (const auto* orders = live.order_input()) input.mode = orders->mode();
    if (special_target_source_) {
        input.special_weapon = special_weapon_button(live).target_action;
        input.special_weapon_valid = hovered_ && special_target_valid(
            ui::special_weapon_pick_target(units_[*hovered_].entity, units_[*hovered_].part), live);
    }
    if (ability_target_) {
        const auto kind = sim::tactical::ability_kind(ui::ability_name(ability_target_->ability));
        const auto name = ui::ability_name(ability_target_->ability);
        const bool land_point = name == "PROXIMITY_MINES"
            || name == "RADIOACTIVE_CONTAMINATE";
        const bool point_target = land_point || (live.options().land && ability_target_->ability == ui::ability_index("JET_PACK"))
            || kind == sim::tactical::AbilityKind::barrage
            || kind == sim::tactical::AbilityKind::fow_reveal_ping
            || kind == sim::tactical::AbilityKind::weaken_enemy || kind == sim::tactical::AbilityKind::buzz_droids
            || kind == sim::tactical::AbilityKind::corrupt_systems;
        const bool friendly_target = ui::ability_targets_friendly(ability_target_->ability);
        input.ability = point_target ? ui::CursorTarget::space_position
            : friendly_target ? ui::CursorTarget::friendly : ui::CursorTarget::enemy;
        // CU-09: an object ability's pointer is valid over a hostile contact that the aimed ability's authored
        // target filter and target state (nebula, shields, collision) admit, by the order path's own rule (#7186, WHE-14);
        // range and the source's readiness stay with the simulation.
        const auto hover_target = hovered_ ? (units_[*hovered_].part != sim::invalid_entity_id
            ? units_[*hovered_].part : units_[*hovered_].entity) : sim::invalid_entity_id;
        const auto* hover_instance = friendly_target && hovered_ ? live.snapshot_index().instance(hover_target) : nullptr;
        input.ability_valid = point_target ? pointer_ && ability_point(*pointer_, live).has_value()
            : friendly_target ? hover_instance != nullptr && live.is_ally_of_local(hover_instance->owner)
            : hovered_hostile_ && (hover_target == sim::invalid_entity_id || ability_filter_admits(hover_target, live));
        // CU-12: movement passability must not replace the point ability's invalid pointer.
        if (point_target) input.passable = true;
    }
    if (pointer_ && !ability_target_ && !special_target_source_ && !placing_ && input.mode == ui::OrderMode::none && !input.ctrl && !input.alt) {
        if (const auto reticle = world_ui_->reticle_at(*pointer_))
            input.repair = live.hardpoint_repair_allowed(reticle->entity, reticle->hardpoint);
    }
    input.placing = placing_.has_value();
    input.placement_valid = live.placement_valid();
    // LR8-20: the garrison pointer over a host; aiming, placing and an armed mode keep their own.
    if (hovered_ && live.land_terrain() && !input.hud && !ability_target_ && !special_target_source_ && !placing_
        && input.mode == ui::OrderMode::none && !input.ctrl && !input.alt) {
        const auto garrison = live.land_garrison_pointer(units_[*hovered_], selection_.units());
        input.garrison_in = garrison == sim::tactical::LandGarrisonPointer::enter;
        input.garrison_out = garrison == sim::tactical::LandGarrisonPointer::leave;
    }
    // WR-93, CU-13: the engine keeps a drag on the control it began on, so a unit on the pointer asks the HUD itself. The
    // pool drag shows the command bar's closed hand over the battle and the HUD alike (WR-96), until the left button is up.
    if (const auto* engine = Input::get_singleton(); pool_drag_ && engine && !engine->is_mouse_button_pressed(MOUSE_BUTTON_LEFT))
        pool_drag_ = false;
    if ((placing_ || pool_drag_) && pointer_) input.hud = surface_at(*pointer_) != ui::DropSurface::world;
    input.grabbing = pool_drag_;
    input.can_grab = input.hud && grab_probe_ && grab_probe_();
    if (const auto* viewport = host_->get_viewport()) cursor_.fit(viewport->get_visible_rect().size); // CU-03, CU-15
    const std::string_view id = strike_target_ && !input.hud ? "POINTER_BOMBING_RUN_TARGET"
        : beacon_gate_.armed && !input.hud ? "POINTER_PLACE_BEACON" : ui::battle_cursor(input);
    const std::string_view hover = input.hud ? std::string_view("hud") : std::string_view(cursor_hover_);
    cursor_history_.record(live.shown_frames(), id, hover);
    cursor_.update(id, delta);
    if (pointer_) cursor_.capture_overlay(*host_, Vector2((*pointer_)[0], (*pointer_)[1]), capture);
}

std::optional<sim::math::Vec3> BattleInput::ability_point(
    const std::array<float, 2> at, const LiveSessionView& live) const {
    if (!ability_target_) return std::nullopt;
    const auto aim_ray = ray(at[0], at[1]);
    const auto plane = aim_ray ? ground_point(*aim_ray) : std::nullopt;
    if (!plane) return std::nullopt;
    const auto x = scene::fixed_from_binary32((*plane)[0]);
    const auto y = scene::fixed_from_binary32((*plane)[1]);
    if (!x || !y) return std::nullopt;
    sim::math::Vec3 point{x.value(), y.value(), sim::math::Fixed{}};
    const auto& frame = live.battle_frame();
    if (!frame.latest) return std::nullopt;
    const auto name = ui::ability_name(ability_target_->ability);
    if (name == "RADIOACTIVE_CONTAMINATE") return point; // The simulation checks each holder's authored range.
    const auto instances = frame.latest->instances();
    if (name == "PROXIMITY_MINES") {
        // WLAB-70: a click counts within the Effective_Radius of a squad that lays mines. The squad then walks into range by itself.
        const auto* tables = live.tables();
        bool limited = false;
        if (tables != nullptr) for (const auto entity : ability_target_->units) {
            const auto squad = live.squadron_of().find(entity);
            const auto* source = live.snapshot_index().instance(squad != live.squadron_of().end() ? squad->second : entity);
            const auto* own = live.snapshot_index().instance(entity);
            if (source == nullptr || own == nullptr) continue;
            const units::Ability* row = nullptr;
            const auto find = [&](const std::vector<units::Ability>& rows) {
                if (row != nullptr) return;
                const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& entry) { return entry.type == name; });
                if (found != rows.end()) row = &*found;
            };
            // The team container's row, then the company's, then the single unit's.
            for (const auto& company : tables->land_companies) if (battle::type_id(company.id) == source->type_id) {
                find(company.team_abilities);
                find(company.abilities);
            }
            for (const auto& type : tables->units) if (battle::type_id(type.id) == own->type_id) find(type.abilities);
            const auto reach = row != nullptr ? row->effective_radius.value_or(sim::math::Fixed{}) : sim::math::Fixed{};
            if (reach.raw() <= 0) continue;
            const sim::math::Vec3 position{source->fixed_transform.rows[0][3], source->fixed_transform.rows[1][3], {}};
            if (sim::tactical::within_range(position, point, reach, sim::tactical::RangeMetric::planar)) return point;
            limited = true;
        }
        return limited ? std::nullopt : std::optional{point};
    }
    const auto kind = sim::tactical::ability_kind(ui::ability_name(ability_target_->ability));
    if (live.options().land && ability_target_->ability == ui::ability_index("JET_PACK")) return point; // WLAB-16
    if (kind == sim::tactical::AbilityKind::fow_reveal_ping) return point; // WFP-02: no range or fog admission gate
    if (kind == sim::tactical::AbilityKind::barrage) {
        // WLAB-35. Land aims at the terrain contact. A marker under the field
        // can exceed the gun's depression limit or send shots into the near ground.
        if (live.options().land) {
            const auto height = scene::fixed_from_binary32((*plane)[2]);
            if (!height) return std::nullopt;
            point.z = height.value();
        }
        // BARR-01, CU-12: logical visibility, independent of the presentation reveal switch.
        if (frame.fog) {
            const auto& rules = frame.fog->rules;
            const auto as_double = [](const sim::math::Fixed value) {
                return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale);
            };
            ui::MinimapFogCells cells;
            cells.left = as_double(rules.map_left);
            cells.top = as_double(rules.map_top);
            cells.cell = as_double(rules.cell_size);
            cells.wide = rules.cells_wide;
            cells.tall = rules.cells_tall;
            cells.rows = std::shared_ptr<const std::vector<std::shared_ptr<const std::vector<std::uint8_t>>>>(
                frame.fog, &frame.fog->values);
            return cells.revealed(as_double(point.x), as_double(point.y)) ? std::optional{point} : std::nullopt;
        }
        const auto players = frame.latest->players();
        const auto own = std::find_if(players.begin(), players.end(),
            [&](const auto& player) { return player.player_id == live.local_player(); });
        if (own == players.end()) return std::nullopt;
        for (const auto& observer : instances) {
            if (observer.team != own->team_id || !observer.reveal_range) continue;
            const sim::math::Vec3 position{observer.fixed_transform.rows[0][3],
                observer.fixed_transform.rows[1][3], observer.fixed_transform.rows[2][3]};
            if (sim::tactical::within_range(position, point, *observer.reveal_range, sim::tactical::RangeMetric::planar))
                return point;
        }
        return std::nullopt;
    }
    if (kind == sim::tactical::AbilityKind::corrupt_systems && live.tables() != nullptr) {
        for (const auto entity : ability_target_->units) {
            const auto source = std::find_if(instances.begin(), instances.end(),
                [&](const auto& instance) { return instance.entity_id == entity; });
            if (source == instances.end()) continue;
            const auto& types = live.tables()->units;
            const auto type = std::find_if(types.begin(), types.end(),
                [&](const auto& unit) { return battle::type_id(unit.id) == source->type_id; });
            if (type == types.end()) continue;
            for (const auto& special : type->special_abilities) {
                if (special.kind != sim::tactical::SpecialAbilityKind::corrupt_systems) continue;
                const sim::math::Vec3 position{source->fixed_transform.rows[0][3],
                    source->fixed_transform.rows[1][3], source->fixed_transform.rows[2][3]};
                if (sim::tactical::within_range(position, point, special.corrupt_max_range, sim::tactical::RangeMetric::planar)
                    && (special.corrupt_min_range.raw() <= 0 || !sim::tactical::within_range(position, point,
                        special.corrupt_min_range, sim::tactical::RangeMetric::planar))) return point;
            }
        }
        return std::nullopt;
    }
    if (kind == sim::tactical::AbilityKind::buzz_droids && live.tables() != nullptr) {
        // WAB-70: the point lies within the authored planar reach of a holder (the squadron's
        // team container carries it, AB-60) and outside its minimum.
        for (const auto entity : ability_target_->units) {
            const auto source = std::find_if(instances.begin(), instances.end(),
                [&](const auto& instance) { return instance.entity_id == entity; });
            if (source == instances.end()) continue;
            const auto& types = live.tables()->units;
            const auto type = std::find_if(types.begin(), types.end(),
                [&](const auto& unit) { return battle::type_id(unit.id) == source->type_id; });
            if (type == types.end()) continue;
            const auto& buzz = type->team_buzz_droids ? type->team_buzz_droids : type->buzz_droids;
            if (!buzz) continue;
            const sim::math::Vec3 position{source->fixed_transform.rows[0][3],
                source->fixed_transform.rows[1][3], source->fixed_transform.rows[2][3]};
            const auto minimum = buzz->min_range.value_or(sim::math::Fixed{});
            if (sim::tactical::within_range(position, point, buzz->max_range.value_or(sim::math::Fixed{}),
                    sim::tactical::RangeMetric::planar)
                && (minimum.raw() <= 0 || !sim::tactical::within_range(position, point, minimum, sim::tactical::RangeMetric::planar)))
                return point;
        }
        return std::nullopt;
    }
    if (kind != sim::tactical::AbilityKind::weaken_enemy || live.tables() == nullptr) return std::nullopt;
    // U-10: retain the simulation's authored-radius gate and zero-point owner fallback.
    for (const auto entity : ability_target_->units) {
        const auto source = std::find_if(instances.begin(), instances.end(),
            [&](const auto& instance) { return instance.entity_id == entity; });
        if (source == instances.end()) continue;
        const auto& types = live.tables()->units;
        const auto type = std::find_if(types.begin(), types.end(),
            [&](const auto& unit) { return battle::type_id(unit.id) == source->type_id; });
        if (type == types.end()) continue;
        const auto ability = std::find_if(type->abilities.begin(), type->abilities.end(),
            [](const auto& entry) { return entry.type == "WEAKEN_ENEMY"; });
        if (ability == type->abilities.end()) continue;
        const auto reach = ability->effective_radius.value_or(sim::math::Fixed{});
        const sim::math::Vec3 position{source->fixed_transform.rows[0][3],
            source->fixed_transform.rows[1][3], source->fixed_transform.rows[2][3]};
        if (point == sim::math::Vec3{} || reach.raw() <= 0
            || sim::tactical::within_range(position, point, reach, sim::tactical::RangeMetric::planar)) return point;
    }
    return std::nullopt;
}

void BattleInput::follow(const LiveSessionView& live, BattleCamera& space) {
    const auto& entries = live.options().follow_groups;
    const double tick = live.presented_tick();
    const LiveSessionView::Options::FollowGroup* active = nullptr;
    for (const auto& entry : entries) {
        if (static_cast<double>(entry.tick) <= tick + 1.0e-9) active = &entry;
    }
    if (active == nullptr) return;
    // The centre of the named units still alive; with none left the camera holds.
    double sum_x = 0.0;
    double sum_y = 0.0;
    std::size_t count = 0;
    for (const sim::EntityId entity : active->entities) {
        const auto unit = live.unit_frame(entity);
        if (!unit) continue;
        sum_x += unit->position[0];
        sum_y += unit->position[1];
        ++count;
    }
    if (count == 0) return;
    const std::array<double, 2> wanted{sum_x / static_cast<double>(count), sum_y / static_cast<double>(count)};
    if (!follow_) {
        follow_ = wanted;
    } else {
        // Eases with a time constant of 20 ticks (2/3 s of game time), so the view glides after
        // the group instead of jumping with each tick.
        const double ease = 1.0 - std::exp(-std::max(0.0, tick - follow_tick_) / 20.0);
        (*follow_)[0] += (wanted[0] - (*follow_)[0]) * ease;
        (*follow_)[1] += (wanted[1] - (*follow_)[1]) * ease;
    }
    follow_tick_ = tick;
    ++follow_moves_;
    space.live_camera_focus(static_cast<float>((*follow_)[0]), static_cast<float>((*follow_)[1]));
}

std::optional<std::array<double, 2>> BattleInput::tether_position(const LiveSessionView& live, const sim::EntityId entity) const {
    if (const auto frame = live.unit_frame(entity)) return std::array<double, 2>{frame->position[0], frame->position[1]};
    // A squadron is its container, which draws nothing: it stands where its craft stand (their presented mean).
    double sum_x = 0.0;
    double sum_y = 0.0;
    std::size_t count = 0;
    for (const ui::BattleUnit& unit : units_) {
        if (unit.entity != entity) continue;
        sum_x += static_cast<double>(unit.position[0]);
        sum_y += static_cast<double>(unit.position[1]);
        ++count;
    }
    if (count == 0) return std::nullopt;
    return std::array<double, 2>{sum_x / static_cast<double>(count), sum_y / static_cast<double>(count)};
}

bool BattleInput::update_tether(const LiveSessionView& live, BattleCamera& space) {
    // TT-13: a cinematic, a battlecam shot or the C-key preview owns the camera; the tether keeps its state and waits.
    if (!tether_.active() || space.live_camera_movie()) return false;
    const std::optional<sim::EntityId> tracked = tether_.object();
    const auto unit = tracked ? tether_position(live, *tracked) : std::nullopt;
    const auto object = tether_.frame(selection_.units(), unit.has_value(), space.live_camera_scroll_serial());
    // Keep cancellation checks live, but leave the tactical pose restored on free-flight exit untouched.
    if (object && space.live_camera_free()) return false;
    if (tether_samples_.size() < max_tether_samples) {
        const auto drawn = space.live_camera_frame();
        tether_samples_.push_back({live.presented_tick(), unit ? *unit : std::array<double, 2>{},
                                   drawn ? std::optional(drawn->target) : std::nullopt,
                                   object ? 0 : static_cast<int>(tether_.last_end())});
    }
    if (!object || !unit) return false;
    // TT-7/TT-8: only the look-at X/Y is held; zoom, pitch, yaw and FOV stay the player's.
    space.live_camera_focus(static_cast<float>((*unit)[0]), static_cast<float>((*unit)[1]));
    ++tether_focuses_;
    return true;
}

} // namespace eawr::presentation::godot_backend
