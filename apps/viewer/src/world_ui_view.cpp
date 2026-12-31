#include "world_ui_view.hpp"

#include "ui/theme_builder.hpp"
#include "settings_store.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/data/ui/command_bar.hpp"
#include "eawr/presentation/ui/height_stalks.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/presentation/ui/tooltip_panel.hpp"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/text_line.hpp>
#include <godot_cpp/classes/theme_db.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/basis.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/rect2.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <utility>

#include "world_ui_internal.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace world_ui_detail;



WorldUiView::WorldUiView(Node3D& host) : host_(&host) {
    highlights_ = std::make_unique<ScriptHighlightView>(host);
    if (host.get_world_3d().is_valid()) scenario_ = host.get_world_3d()->get_scenario();
    if (auto* os = OS::get_singleton()) {
        const auto arguments = os->get_cmdline_user_args();
        for (int64_t index = 0; index < arguments.size(); ++index)
            if (arguments[index] == String("--eawr-debug-height-stalks")) height_stalks_ = true;
    }
    owner_layer_ = memnew(CanvasLayer);
    owner_layer_->set_layer(40); // #5130: above the battle HUD, below modal menus and the cursor.
    host.add_child(owner_layer_);
    if (auto* rendering = RenderingServer::get_singleton()) {
        owner_canvas_ = rendering->canvas_item_create();
        rendering->canvas_item_set_parent(owner_canvas_, owner_layer_->get_canvas());
    }
}

WorldUiView::~WorldUiView() {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (rendering && owner_canvas_.is_valid()) rendering->free_rid(owner_canvas_);
    if (owner_layer_) memdelete(owner_layer_);
    if (rendering == nullptr) return;
    if (area_preview_instance_.is_valid()) rendering->free_rid(area_preview_instance_);
    for (const RID& blob : healing_blob_instances_) if (blob.is_valid()) rendering->free_rid(blob);
    for (const RID& circle : circles_) {
        if (circle.is_valid()) rendering->free_rid(circle);
    }
    for (GroundRing& ring : ground_circles_) ring.release(*rendering);
    for (GroundRing& ring : healing_blob_grounds_) ring.release(*rendering);
    area_ground_.release(*rendering);
    if (strike_instance_.is_valid()) rendering->free_rid(strike_instance_);
    strike_ground_.release(*rendering);
}

void WorldUiView::draw(const Frame& frame, const RID canvas_item) {
    ++icon_frame_;
    bar_geometry_.clear();
    identity_quads_.clear();
    area_preview_side_drawn_.reset();
    strike_preview_valid_.reset();
    draw_owner_name(frame);
    // OPC-18: script highlight markers are objects of the battle, not world UI: a cinematic shows them too.
    if (frame.live) highlights_->draw(*frame.live, frame.camera);
    draw_waypoints(frame, canvas_item);
    if (path_lines_) draw_path_lines(frame);
    const bool stalks_wanted = height_stalks_ && frame.visible && frame.units && frame.project;
    if (stalks_wanted) draw_height_stalks(frame, canvas_item);
    if (!frame.visible) {
        if (auto* rendering = RenderingServer::get_singleton()) {
            for (const RID& circle : circles_) rendering->instance_set_visible(circle, false);
            if (area_preview_instance_.is_valid()) rendering->instance_set_visible(area_preview_instance_, false);
            if (strike_instance_.is_valid()) rendering->instance_set_visible(strike_instance_, false);
            for (const RID& blob : healing_blob_instances_) rendering->instance_set_visible(blob, false);
        }
        healing_blobs_drawn_ = 0;
        healing_blobs_last_.clear();
        circles_drawn_ = health_bars_ = shield_bars_ = reticles_drawn_ = grid_icons_ = 0;
        bar_rows_.clear();
        icon_rows_.clear();
        flag_rows_.clear();
        bracket_flag_rows_.clear();
        icons_.clear();
        ability_rows_.clear();
        group_rows_.clear();
        reticle_rects_.clear();
        tracked_reticles_ = 0;
        tooltip_hit_.reset();
        return;
    }
    if (frame.units == nullptr || frame.selection == nullptr || frame.live == nullptr || !frame.project) return;
    if (auto* rendering = RenderingServer::get_singleton(); rendering && scenario_.is_valid()) {
        bool strike_shown = false;
        if (frame.strike_preview) {
            const auto& aim = *frame.strike_preview;
            const auto& art = aim.kind == sim::tactical::LandStrikeKind::bombardment ? bombardment_art_ : bombing_art_;
            const auto& tint = aim.valid ? art.valid : art.blocked;
            if (const auto terrain = frame.live->land_terrain(); terrain && tint.is_valid()) {
                if (!strike_instance_.is_valid()) {
                    strike_instance_ = rendering->instance_create();
                    rendering->instance_set_scenario(strike_instance_, scenario_);
                }
                strike_shown = strike_ground_.place(*rendering, strike_instance_, tint->get_rid(), *terrain, aim.centre, art.side);
                if (strike_shown) {
                    strike_preview_valid_ = aim.valid;
                    strike_preview_side_ = art.side;
                    rendering->instance_geometry_set_cast_shadows_setting(strike_instance_, RenderingServer::SHADOW_CASTING_SETTING_OFF);
                }
            }
        }
        if (strike_instance_.is_valid()) rendering->instance_set_visible(strike_instance_, strike_shown);
        if (!area_preview_instance_.is_valid() && area_preview_mesh_.is_valid()) {
            area_preview_instance_ = rendering->instance_create2(area_preview_mesh_->get_rid(), scenario_);
            rendering->instance_geometry_set_cast_shadows_setting(area_preview_instance_, RenderingServer::SHADOW_CASTING_SETTING_OFF);
        }
        if (area_preview_instance_.is_valid()) {
            const auto side = frame.area_preview ? ui::area_preview_side(frame.area_preview->radius, area_preview_scale_) : std::nullopt;
            bool shown = side.has_value();
            if (side) {
                const auto& preview = *frame.area_preview;
                if (const auto terrain = frame.live->land_terrain()) { // WU-02a
                    if (area_ground_material_.is_null()) area_ground_material_ = ground_ring_material(area_preview_material_);
                    shown = area_ground_.place(*rendering, area_preview_instance_, area_ground_material_->get_rid(), *terrain,
                        {preview.position[0], preview.position[1]}, *side);
                } else {
                    if (area_ground_.on_instance) {
                        rendering->instance_set_base(area_preview_instance_, area_preview_mesh_->get_rid());
                        area_ground_.on_instance = false;
                    }
                    rendering->instance_set_transform(area_preview_instance_, Transform3D(
                        Basis().scaled(Vector3(*side, 1.0F, *side)),
                        Vector3(preview.position[0], preview.position[2], -preview.position[1])));
                }
                if (shown) area_preview_side_drawn_ = *side;
            }
            rendering->instance_set_visible(area_preview_instance_, shown);
        }
    }
    place_circles(frame);
    place_healing_blobs(frame);
    // The UI reference scale (layout.hpp UI-L1): screen height over 768 at 4:3 and wider.
    const float ui_scale = frame.viewport[1] > 0.0F
        ? std::min(frame.viewport[1] / 768.0F, frame.viewport[0] / 1024.0F * (frame.viewport[0] / frame.viewport[1] >= 4.0F / 3.0F ? 1.0e9F : 1.0F))
        : 1.0F;
    ability_rows_.clear();
    group_rows_.clear();
    ability_rows_.reserve(frame.units->size() * 2);
    group_rows_.reserve(frame.units->size() * 2);
    prepare_digits(icon_group_, ui_scale);
    prepare_digits(bracket_group_, ui_scale);
    if (frame.brackets) {
        draw_bars(frame, canvas_item, ui_scale);
    } else {
        health_bars_ = 0;
        shield_bars_ = 0;
        bar_rows_.clear();
        bracket_flag_rows_.clear();
    }
    draw_reticles(frame, canvas_item);
    draw_icons(frame, canvas_item, ui_scale);
}

void WorldUiView::draw_owner_name(const Frame& frame) {
    auto* rendering = RenderingServer::get_singleton();
    owner_shown_ = nullptr;
    if (!rendering || !owner_canvas_.is_valid()) return;
    rendering->canvas_item_clear(owner_canvas_);
    const auto* settings = ActiveSettings::get();
    if (!frame.visible || !frame.live || !frame.units || !frame.pointer) return;
    const bool enabled = ui::hover_owner_names_enabled(settings ? settings->gameplay : ui::GameplaySettings{},
        frame.live->observer_multiplayer());
    sim::EntityId entity{};
    if (frame.hovered && *frame.hovered < frame.units->size()) {
        const auto& unit = (*frame.units)[*frame.hovered];
        entity = unit.part != sim::invalid_entity_id ? unit.part : unit.entity;
    } else if (frame.hovered_icon) entity = *frame.hovered_icon;
    else return;
    // Exactly one indexed hovered-instance lookup. Picking already uses visible units;
    // recheck current observer visibility so stale hover state cannot leak through fog.
    const auto* instance = frame.live->snapshot_index().instance(entity);
    if (!instance) return;
    const auto& visible = frame.live->snapshot_index().visible();
    const bool seen = std::binary_search(visible.begin(), visible.end(), entity);
    // #8872: the rows follow the live controller policy (it may arrive after the first build, and a seat leaving changes it).
    if (owner_gate_.stale(frame.live->roster_policy())) refresh_owner_roster(*frame.live);
    const auto* owner = ui::display_owner(*instance, owner_roster_, seen, enabled, frame.live->controller_policy_enabled());
    if (!owner || tooltip_font_.is_null()) return;
    // K1202: hover text takes the shared tooltip text factor.
    const int pixels = ui::tooltip_font_pixels({tooltip_points_, false, 1.0},
        static_cast<std::uint32_t>(frame.viewport[1])).em_height;
    if (pixels != owner_pixels_) {
        owner_pixels_ = pixels;
        for (std::size_t index = 0; index < owner_roster_.size(); ++index) {
            auto& line = owner_lines_[index];
            line->clear();
            line->add_string(String::utf8(owner_roster_[index].name.c_str()), tooltip_font_, pixels);
            static_cast<void>(line->get_size()); // Shape once at this font size, before per-frame drawing.
        }
    }
    const auto index = static_cast<std::size_t>(owner - owner_roster_.data());
    const auto& line = owner_lines_[index];
    const auto size = line->get_size();
    const Vector2 origin(std::clamp((*frame.pointer)[0] + 14.0F, 0.0F, std::max(0.0F, frame.viewport[0] - size.x)),
        std::clamp((*frame.pointer)[1] - size.y - 8.0F, 0.0F, std::max(0.0F, frame.viewport[1] - size.y)));
    line->draw(owner_canvas_, origin, colour(owner->colour));
    owner_shown_ = owner;
    owner_entity_ = entity;
}

// PL-02, PL-04: the local player's selected ships that fly a plan, in selection order. Fighters and
// squadron members publish no plan, so they never appear.
void WorldUiView::draw_path_lines(const Frame& frame) {
    path_line_ships_.clear();
    const bool enabled = frame.visible && frame.live && frame.selection;
    if (enabled) {
        const auto& index = frame.live->snapshot_index();
        const auto local = frame.live->local_player();
        const auto& snapshot = frame.live->battle_frame().latest;
        for (const auto id : frame.selection->units()) {
            const auto* instance = index.instance(id);
            if (instance && instance->owner == local) {
                const auto* plan = snapshot ? snapshot->predicted_path(id) : nullptr;
                if (plan) path_line_ships_.push_back({id, plan->path});
            }
        }
    }
    path_lines_->frame(enabled, path_line_ships_, frame.live ? frame.live->presented_tick() : 0.0);
}

// #8454 debug aid, presentation only: a thin stalk from each unit to the battle plane (Z = 0), a small
// cross where it meets the plane and an id, type and "Z +n" label for units off the plane. Cyan above, orange below,
// grey on the plane, magenta for a visible unit that has no drawn model (a script's Hide, or nothing to draw). Reads the
// presented unit positions; nothing reaches the sim.
void WorldUiView::draw_height_stalks(const Frame& frame, const RID canvas_item) {
    auto* rendering = RenderingServer::get_singleton();
    if (!rendering) return;
    const int pixels = tooltip_font_.is_valid()
        ? ui::font_pixels({tooltip_points_, false, 1.0}, static_cast<std::uint32_t>(frame.viewport[1])).em_height : 0;
    std::uint32_t stalks = 0, labels = 0;
    const auto draw = [&](const ui::Vec3f& position, const sim::EntityId entity, const sim::tactical::TypeId type,
                          const ui::HeightStalkMark mark) {
        const auto stalk = ui::height_stalk(position);
        const auto top = frame.project(stalk.top);
        const auto foot = frame.project(stalk.foot);
        if (!top || !foot) return;
        const Color colour = mark != ui::HeightStalkMark::none ? Color(1.0F, 0.35F, 0.9F, 0.9F)
            : stalk.side == ui::HeightStalkSide::above ? Color(0.3F, 0.9F, 1.0F, 0.9F)
            : stalk.side == ui::HeightStalkSide::below ? Color(1.0F, 0.6F, 0.15F, 0.9F) : Color(0.7F, 0.7F, 0.7F, 0.35F);
        const Vector2 a((*top)[0], (*top)[1]), b((*foot)[0], (*foot)[1]);
        rendering->canvas_item_add_line(canvas_item, a, b, colour, 1.0F);
        rendering->canvas_item_add_line(canvas_item, b + Vector2(-3.0F, 0.0F), b + Vector2(3.0F, 0.0F), colour, 1.0F);
        rendering->canvas_item_add_line(canvas_item, b + Vector2(0.0F, -3.0F), b + Vector2(0.0F, 3.0F), colour, 1.0F);
        ++stalks;
        if (!ui::height_stalk_labelled(stalk.side, mark) || pixels <= 0 || labels >= ui::height_stalk_max_labels) return;
        if (stalk_labels_.size() <= labels) {
            Ref<TextLine> line;
            line.instantiate();
            stalk_labels_.push_back(line);
        }
        const auto& line = stalk_labels_[labels++];
        line->clear();
        const std::string name = frame.live ? frame.live->unit_type_name(type) : std::string{};
        line->add_string(String::utf8(ui::height_stalk_label(position[2], entity, name, mark).c_str()), tooltip_font_, pixels);
        line->draw(canvas_item, a + Vector2(4.0F, -static_cast<float>(pixels) - 2.0F), colour);
    };
    // A craft row names its craft, not its squadron: the stalk stands at the craft.
    for (const auto& unit : *frame.units) {
        if (stalks >= ui::height_stalk_max) return;
        const bool craft = unit.part != sim::invalid_entity_id;
        draw(unit.position, craft ? unit.part : unit.entity, craft ? unit.part_type : unit.type, ui::HeightStalkMark::none);
    }
    // The unit list holds what the pointer can hit, so it leaves these out. A squadron container never has a model; its craft do.
    if (!frame.live || !frame.scene) return;
    const auto& index = frame.live->snapshot_index();
    const auto& seen = index.visible();
    const bool all = frame.live->reveal_all() && !frame.live->local_reveal();
    for (const auto& [entity, pose] : frame.live->unit_frames()) {
        if (stalks >= ui::height_stalk_max) return;
        if ((!all && !std::binary_search(seen.begin(), seen.end(), entity)) || frame.live->squadron_members().contains(entity)) continue;
        const auto ship = frame.live->composed_ship(entity);
        const auto mark = index.is_script_hidden(entity) ? ui::HeightStalkMark::script_hidden
            : !ship || !frame.scene->live_ship_drawn(*ship) ? ui::HeightStalkMark::not_drawn : ui::HeightStalkMark::none;
        if (mark == ui::HeightStalkMark::none) continue;
        draw({static_cast<float>(pose.position[0]), static_cast<float>(pose.position[1]), static_cast<float>(pose.position[2])},
             entity, pose.type, mark);
    }
}

void WorldUiView::follow_waypoint_lighting(const GodotRenderer& renderer) {
    if (waypoint_renderer_ && renderer.lighting()) waypoint_renderer_->set_lighting(*renderer.lighting());
    highlights_->follow_lighting(renderer);
}

void WorldUiView::draw_waypoints(const Frame& frame, const RID canvas_item) {
    waypoint_paths_ = waypoint_flags_ = waypoint_lines_ = waypoint_loops_ = 0;
    waypoint_stubs_omitted_ = 0;
    std::vector<sim::RenderInstance> flags;
    const auto* snapshot = frame.live ? frame.live->battle_frame().latest.get() : nullptr;
    const bool shown = frame.visible && frame.waypoints && frame.selection && frame.project && snapshot;
    const double waypoint_phase = waypoint_clock_.sample(shown,
        frame.live ? frame.live->presented_tick() : 0.0, waypoint_velocity_, waypoint_dash_ + waypoint_gap_);
    if (shown && waypoint_renderer_ && !waypoint_assets_.empty()) {
        if (frame.camera) {
            const auto& camera = *frame.camera;
            waypoint_renderer_->set_camera({camera.width, camera.height, camera.vertical_fov_degrees,
                camera.near_plane, camera.far_plane, camera.eye, camera.target, camera.up});
        }
        std::set<sim::EntityId> selected;
        for (const auto id : frame.selection->units()) {
            const auto member = frame.live->squadron_of().find(id);
            selected.insert(member == frame.live->squadron_of().end() ? id : member->second);
        }
        const auto source = [](const sim::math::Vec3& point) {
            return ui::Vec3f{to_float(point.x), to_float(point.y), to_float(point.z)};
        };
        // OF-08: lift the flag and line endpoints, including the formation end.
        // The line between two endpoints stays straight across intervening slopes.
        const auto terrain = frame.live->land_terrain();
        const auto waypoint = [&](sim::math::Vec3 point) {
            if (terrain) {
                if (const auto height = terrain->height_at(point.x, point.y))
                    point.z = sim::math::Fixed::from_raw(height->raw() + sim::math::Fixed::scale);
            }
            return point;
        };
        for (const auto& instance : snapshot->instances()) {
            if (instance.owner != frame.live->local_player() || !selected.contains(instance.entity_id)
                || instance.waypoint_points.empty()) continue;
            const auto unit = frame.live->unit_frame(instance.entity_id);
            if (!unit) continue;
            std::vector<ui::Vec3f> points;
            points.push_back({static_cast<float>(unit->position[0]), static_cast<float>(unit->position[1]),
                static_cast<float>(unit->position[2])});
            if (terrain) {
                const auto x = scene::fixed_from_binary32(points.front()[0]);
                const auto y = scene::fixed_from_binary32(points.front()[1]);
                if (!x || !y) continue;
                points.front() = source(waypoint({x.value(), y.value(), {}}));
            }
            std::optional<std::size_t> repeat;
            for (const auto& point : instance.waypoint_points) {
                if (point.repeat && !repeat) repeat = points.size();
                const auto destination = waypoint(point.position);
                points.push_back(source(destination));
                // OF-05: flag authored destinations once, independently of line-only vertices.
                const auto transform = ui::waypoint_flag_transform(destination);
                for (const auto asset : waypoint_assets_)
                    flags.push_back({static_cast<sim::EntityId>(flags.size() + 1), asset, transform});
                ++waypoint_flags_;
            }
            if (repeat) {
                points.push_back(points[*repeat]);
                ++waypoint_loops_;
                // OF-05: omit the centroid stub when it lies within four units of the closing edge.
                const auto& a = points[points.size() - 2];
                const auto& b = points.back();
                const float dx = b[0] - a[0], dy = b[1] - a[1];
                const float length = std::hypot(dx, dy);
                if (length > 0.0F && std::abs((points[0][0] - a[0]) * dy - (points[0][1] - a[1]) * dx) / length < 4.0F) {
                    points.erase(points.begin());
                    ++waypoint_stubs_omitted_;
                }
            }
            ++waypoint_paths_;
            double phase = waypoint_phase;
            // Retail walks from the tail so dash phase remains continuous across all edges.
            for (std::size_t end = points.size() - 1; end > 0; --end) {
                const auto& a = points[end];
                const auto& b = points[end - 1];
                const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
                const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
                const auto line = [&](const double start, const double finish) {
                    if (length <= 0.0) return;
                    const auto project = [&](const double at) { return frame.project(ui::Vec3f{
                        a[0] + dx * static_cast<float>(at / length), a[1] + dy * static_cast<float>(at / length),
                        a[2] + dz * static_cast<float>(at / length)}); };
                    const auto from = project(start), to = project(finish);
                    if (from && to) {
                        RenderingServer::get_singleton()->canvas_item_add_line(canvas_item,
                            Vector2((*from)[0], (*from)[1]), Vector2((*to)[0], (*to)[1]), waypoint_colour_, 1.0F);
                        ++waypoint_lines_;
                    }
                };
                const double period = waypoint_dash_ + waypoint_gap_;
                if (repeat) {
                    if (waypoint_dash_ > 0.0F && waypoint_gap_ > 0.0F) {
                        const double offset = std::fmod(phase, period);
                        for (double start = -offset; start < length; start += period)
                            if (start + waypoint_dash_ > 0.0) line(std::max(0.0, start), std::min(length, start + waypoint_dash_));
                    }
                } else line(0.0, length);
                phase += length;
            }
        }
    }
    max_waypoint_paths_ = std::max(max_waypoint_paths_, waypoint_paths_);
    max_waypoint_flags_ = std::max(max_waypoint_flags_, waypoint_flags_);
    if (waypoint_renderer_)
        waypoint_renderer_->submit(std::make_shared<const sim::RenderSnapshot>(snapshot ? snapshot->completed_tick() : 0, std::move(flags)));
}

} // namespace eawr::presentation::godot_backend
