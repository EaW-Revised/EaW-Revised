#include "world_ui_view.hpp"

#include "ui/theme_builder.hpp"
#include "settings_store.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/data/ui/command_bar.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/pads.hpp"

#include "eawr/sim/tactical/land_terrain.hpp"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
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
#include <limits>
#include <set>
#include <utility>

#include "world_ui_internal.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace world_ui_detail;

// #7191: world units the draped land circle floats above the ground. The ground sampler is bilinear
// and the drawn terrain is two triangles per cell, so the lift also covers their small difference.
constexpr float draped_circle_lift = 0.4F;

namespace world_ui_detail {

// WU-12, WU-14: a one-pixel outlined bar: the black back over the full width, the
// filled part from the left, and a black outline around the back.
void bar(const RID item, const float centre_x, const float centre_y, const float width, const float height,
         const float fraction, const ui::Rgb& fill) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    const float left = centre_x - width * 0.5F;
    const float top = centre_y - height * 0.5F;
    const Color black(0.0F, 0.0F, 0.0F, 1.0F);
    rendering->canvas_item_add_rect(item, Rect2(left - 1.0F, top - 1.0F, width + 2.0F, height + 2.0F), black);
    const float filled = width * std::clamp(fraction, 0.0F, 1.0F);
    if (filled > 0.0F) rendering->canvas_item_add_rect(item, Rect2(left, top, filled, height), colour(fill));
}
} // namespace world_ui_detail

void WorldUiView::set_group_fonts(Ref<Font> icon, Ref<Font> bracket) {
    if (icon.is_valid()) icon_group_.font = std::move(icon);
    if (bracket.is_valid()) bracket_group_.font = std::move(bracket);
    icon_group_.pixels = bracket_group_.pixels = 0;
}

void WorldUiView::prepare_digits(GroupText& text, const float ui_scale) {
    const int pixels = ui::font_pixels({text.points, false, 1.0}, static_cast<std::uint32_t>(768.0F * ui_scale)).em_height;
    if (pixels == text.pixels || text.font.is_null()) return;
    text.pixels = pixels;
    // Shape ten cached digits only when the font or viewport size changes, never per unit.
    for (std::size_t group = 0; group < text.digits.size(); ++group) {
        if (text.digits[group].is_null()) text.digits[group].instantiate();
        text.digits[group]->clear();
        text.digits[group]->add_string(String::num_int64(static_cast<std::int64_t>(group)), text.font, pixels);
        static_cast<void>(text.digits[group]->get_size());
    }
}

void WorldUiView::draw_group(const Frame& frame, const RID canvas_item, const sim::EntityId entity,
                            const std::array<float, 2> anchor, const bool squadron, const float ui_scale) {
    const auto group = frame.selection->group_of(entity);
    if (!group) return;
    const GroupText& text = squadron ? icon_group_ : bracket_group_;
    const auto& digit = text.digits[*group];
    if (digit.is_null()) return;
    // XML +Y points up; reference offsets are relative to the component centre.
    const Vector2 centre(anchor[0] + text.offset[0] * ui_scale, anchor[1] - text.offset[1] * ui_scale);
    const Vector2 position = centre - digit->get_size() * 0.5F;
    if (text.outline) digit->draw_outline(canvas_item, position, 1, Color(0, 0, 0, 1));
    digit->draw(canvas_item, position, text.colour);
    group_rows_.push_back({entity, *group, squadron, centre.x, centre.y});
}

void WorldUiView::draw_abilities(const Frame& frame, const RID canvas_item, const sim::EntityId entity,
                                const TypeUi& type, const bool ally, const std::array<float, 2> anchor,
                                const bool squadron, const float bar_height_pixels, const float ui_scale) {
    if (!ability_art_enabled_ || frame.abilities == nullptr || atlas_.is_null()) return;
    const auto shown = ui::world_ability_overlays({entity, type.abilities, ally, true, true, squadron, !squadron},
                                                 *frame.abilities);
    const float scale = (squadron ? 1.0F : bracket_icon_scale_) * ui_scale;
    // WU-44: the additional lower effect is behind the primary icon.
    for (std::size_t draw = 0; draw < shown.size(); ++draw) {
        const std::size_t slot = shown.size() - 1 - draw;
        if (shown[slot] == ui::ability_none || !type.ability_regions[slot]) continue;
        const Rect2& region = *type.ability_regions[slot];
        const float height = region.size.y * scale;
        auto centre = anchor;
        std::array<float, 2> offset{};
        if (squadron) {
            offset = squadron_ability_offset_;
        } else {
            // Both quads share the primary icon's component point when both slots are active.
            const float primary_height = slot == 1 && shown[0] != ui::ability_none && type.ability_regions[0]
                ? type.ability_regions[0]->size.y * scale : height;
            centre[1] = ui::bracket_ability_y(centre[1], bar_height_pixels, primary_height, ui_scale);
            if (slot == 1 && shown[0] != ui::ability_none) {
                offset = second_ability_offset_;
            }
        }
        const auto rect = ui::world_ability_rect(centre, {region.size.x, region.size.y}, offset,
                                                squadron ? 1.0F : bracket_icon_scale_, ui_scale);
        RenderingServer::get_singleton()->canvas_item_add_texture_rect_region(canvas_item,
            Rect2(rect.x, rect.y, rect.width, rect.height), type.ability_textures[slot], region);
        ability_rows_.push_back({entity, shown[slot], squadron, rect.x + rect.width * 0.5F,
                                rect.y + rect.height * 0.5F, rect.width, rect.height, type.ability_icons[slot]});
    }
}

void WorldUiView::place_circles(const Frame& frame) {
    auto& circles = circle_scratch_;
    circles.clear();
    if (ring_material_.is_valid()) {
        const auto& squadrons = frame.live->squadron_members();
        for (const sim::EntityId selected : frame.selection->units()) {
            // A selected squadron: every craft carries its own small circle (WU-03).
            const bool squadron = squadrons.contains(selected);
            for (const ui::BattleUnit& unit : *frame.units) {
                if (unit.entity != selected) continue;
                // Land companies are placed below.
                if (frame.live->land_terrain() && unit.part != sim::invalid_entity_id) continue;
                sim::tactical::TypeId type = unit.type;
                if (squadron) {
                    const auto view = frame.live->unit_frame(unit.part);
                    if (!view) continue;
                    type = view->type;
                }
                const auto found = types_.find(type);
                if (found == types_.end() || !found->second.circle_side) continue;
                Vec3 at = unit.position;
                if (squadron) {
                    const auto view = frame.live->unit_frame(unit.part);
                    at = {static_cast<float>(view->position[0]), static_cast<float>(view->position[1]),
                          static_cast<float>(view->position[2])};
                }
                circles.push_back({at, *found->second.circle_side, false});
            }
        }
        // WU-02b: a land company with a team has one ring round the team; one without has a ring per body.
        if (frame.live->land_terrain()) {
            for (const auto& group : ui::land_bar_groups(*frame.units, *frame.selection)) {
                if (frame.live->snapshot_index().is_script_hidden(group.root)) continue;
                const auto team = land_team_bars_.find((*frame.units)[group.slots.front()].type);
                Circle whole;
                std::size_t members = 0;
                for (const auto slot : group.slots) {
                    const ui::BattleUnit& member = (*frame.units)[slot];
                    const auto* body = frame.live->snapshot_index().instance(member.part);
                    if (!body) continue;
                    if (team != land_team_bars_.end()) {
                        for (std::size_t axis = 0; axis < 3; ++axis) whole.at[axis] += member.position[axis];
                        whole.garrison = whole.garrison || body->garrison_unit;
                        ++members;
                        continue;
                    }
                    const auto found = types_.find(body->type_id);
                    if (found != types_.end() && found->second.circle_side)
                        circles.push_back({member.position, *found->second.circle_side, body->garrison_unit});
                }
                if (members == 0 || !team->second.circle_side) continue;
                for (auto& axis : whole.at) axis /= static_cast<float>(members);
                whole.side = *team->second.circle_side;
                circles.push_back(whole);
            }
        }
    }
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (rendering == nullptr || !scenario_.is_valid() || ring_mesh_.is_null()) {
        circles.clear();
    } else {
        while (circles_.size() < circles.size()) {
            const RID instance = rendering->instance_create2(ring_mesh_->get_rid(), scenario_);
            if (!instance.is_valid()) break;
            rendering->instance_geometry_set_cast_shadows_setting(instance, RenderingServer::SHADOW_CASTING_SETTING_OFF);
            circles_.push_back(instance);
        }
        draped_circles_.resize(circles_.size());
        // #7191: on land the ring is draped on the ground (a flat plane is cut by rising ground).
        const auto terrain = frame.live->land_terrain();
        for (std::size_t index = 0; index < circles_.size(); ++index) {
            if (index >= circles.size()) {
                rendering->instance_set_visible(circles_[index], false);
                continue;
            }
            const auto& [at, side, garrison] = circles[index];
            DrapedCircleSlot& slot = draped_circles_[index];
            if (terrain) {
                if (!slot.mesh.is_valid()) slot.mesh = rendering->mesh_create();
                const float spacing = to_float(terrain->spacing());
                if (!slot.draped) slot.samples.reset();
                const bool rebuild = slot.samples.update(at[0], at[1], side, spacing);
                const auto anchor = slot.samples.anchor;
                if (rebuild) {
                    const auto ground = [&terrain](const float x, const float y) -> std::optional<float> {
                        const auto height = terrain->height_at(
                            sim::math::Fixed::from_raw(static_cast<std::int64_t>(x * sim::math::Fixed::scale)),
                            sim::math::Fixed::from_raw(static_cast<std::int64_t>(y * sim::math::Fixed::scale)));
                        if (!height) return std::nullopt;
                        return to_float(*height);
                    };
                    const auto draped = ui::draped_selection_circle({anchor[0], anchor[1], at[2]}, side,
                        ui::draped_circle_segments(side, spacing), ground, draped_circle_lift);
                    PackedVector3Array positions;
                    PackedVector2Array uvs;
                    PackedInt32Array indices;
                    positions.resize(static_cast<int64_t>(draped.positions.size()));
                    uvs.resize(static_cast<int64_t>(draped.uvs.size()));
                    indices.resize(static_cast<int64_t>(draped.indices.size()));
                    float lowest = std::numeric_limits<float>::max();
                    float highest = std::numeric_limits<float>::lowest();
                    for (std::size_t n = 0; n < draped.positions.size(); ++n) {
                        lowest = std::min(lowest, draped.positions[n][1]);
                        highest = std::max(highest, draped.positions[n][1]);
                        positions.set(static_cast<int64_t>(n), Vector3(draped.positions[n][0], draped.positions[n][1], draped.positions[n][2]));
                        uvs.set(static_cast<int64_t>(n), Vector2(draped.uvs[n][0], draped.uvs[n][1]));
                    }
                    for (std::size_t n = 0; n < draped.indices.size(); ++n) indices.set(static_cast<int64_t>(n), static_cast<int32_t>(draped.indices[n]));
                    Array arrays;
                    arrays.resize(Mesh::ARRAY_MAX);
                    arrays[Mesh::ARRAY_VERTEX] = positions;
                    arrays[Mesh::ARRAY_TEX_UV] = uvs;
                    arrays[Mesh::ARRAY_INDEX] = indices;
                    rendering->mesh_clear(slot.mesh);
                    rendering->mesh_add_surface_from_arrays(slot.mesh, RenderingServer::PRIMITIVE_TRIANGLES, arrays);
                    slot.material = RID();
                    slot.height_span = draped.positions.empty() ? 0.0F : highest - lowest;
                }
                const Ref<ShaderMaterial>& art = garrison && land_garrison_material_.is_valid()
                    ? land_garrison_material_ : land_ring_material_;
                const RID material = art.is_valid() ? art->get_rid() : ring_material_->get_rid();
                if (slot.material != material && rendering->mesh_get_surface_count(slot.mesh) > 0) {
                    rendering->mesh_surface_set_material(slot.mesh, 0, material);
                    slot.material = material;
                }
                if (!slot.draped) {
                    rendering->instance_set_base(circles_[index], slot.mesh);
                    slot.draped = true;
                }
                // The mesh carries sampled world positions; translate smoothly inside the sample cell.
                rendering->instance_set_transform(circles_[index], Transform3D(Basis(),
                    Vector3(at[0] - anchor[0], 0.0F, -(at[1] - anchor[1]))));
            } else {
                if (slot.draped) {
                    rendering->instance_set_base(circles_[index], ring_mesh_->get_rid());
                    slot.draped = false;
                }
                // WU-02: flat at the unit's position (render basis: source x, z, -y), side x side.
                const Transform3D transform(Basis().scaled(Vector3(side, 1.0F, side)), Vector3(at[0], at[2], -at[1]));
                rendering->instance_set_transform(circles_[index], transform);
            }
            rendering->instance_set_visible(circles_[index], true);
        }
        circles.resize(std::min(circles.size(), circles_.size()));
    }
    circles_drawn_ = circles.size();
    max_circles_ = std::max(max_circles_, circles_drawn_);
}

void WorldUiView::place_healing_blobs(const Frame& frame) {
    auto* rendering = RenderingServer::get_singleton();
    if (!rendering || !scenario_.is_valid()) return;
    std::size_t count = 0;
    healing_blobs_last_.clear();
    std::set<sim::EntityId> seen;
    for (const auto& unit : *frame.units) {
        if (!unit.own || !frame.selection->contains(unit.entity) || !seen.insert(unit.entity).second) continue;
        const auto type = types_.find(unit.type);
        if (type == types_.end()) continue;
        for (const auto& blob : type->second.healing_blobs) {
            if (blob.mesh.is_null()) continue;
            if (count == healing_blob_instances_.size()) {
                const RID instance = rendering->instance_create2(blob.mesh->get_rid(), scenario_);
                if (!instance.is_valid()) continue;
                rendering->instance_geometry_set_cast_shadows_setting(instance, RenderingServer::SHADOW_CASTING_SETTING_OFF);
                healing_blob_instances_.push_back(instance);
            }
            const RID instance = healing_blob_instances_[count++];
            rendering->instance_set_base(instance, blob.mesh->get_rid());
            auto at = unit.position;
            if (frame.live->squadron_members().contains(unit.entity)) {
                if (const auto source = frame.live->unit_frame(unit.entity))
                    at = {static_cast<float>(source->position[0]), static_cast<float>(source->position[1]),
                          static_cast<float>(source->position[2])};
            }
            rendering->instance_set_transform(instance, Transform3D(
                Basis().scaled(Vector3(blob.diameter, 1.0F, blob.diameter)), Vector3(at[0], at[2], -at[1])));
            rendering->instance_set_visible(instance, true);
            healing_blobs_last_.push_back(blob);
        }
    }
    healing_blobs_drawn_ = count;
    for (; count < healing_blob_instances_.size(); ++count)
        rendering->instance_set_visible(healing_blob_instances_[count], false);
}

void WorldUiView::update_grid(const Frame& frame) {
    // WU-25 (#457): the sim flies the dogfights over its combat cells (space-fighters FD-01 to
    // FD-03) and publishes the cell each squadron records; the joined ones hold their icons, in
    // ascending squadron ID (the sim's service order). The grid starts at the map box's low corner (WDF-05).
    const auto snapshot = frame.live->battle_frame().latest;
    std::vector<ui::CombatGrid::Record> records;
    if (snapshot != nullptr) {
        for (const sim::tactical::SquadronTarget& row : snapshot->squadron_targets()) {
            if (row.recorded) records.push_back({row.squadron, ui::CombatCell{row.cell_x, row.cell_y}, row.joined});
        }
    }
    grid_.adopt(records);
    std::vector<ui::CombatIconGrid::Cell> cells;
    for (const auto& occupied : grid_.cells()) {
        float height = 0.0F;
        const auto members = frame.live->squadron_members().find(occupied.squadrons.front());
        if (members != frame.live->squadron_members().end()) {
            for (const auto member : members->second) {
                const auto* craft = instance_of(snapshot.get(), member);
                if (craft == nullptr) continue;
                if (const auto type = types_.find(craft->type_id); type != types_.end()) height = type->second.layer_z;
                break;
            }
        }
        cells.push_back({occupied.cell, occupied.squadrons, height});
    }
    icon_grid_.update(cells);
}

void WorldUiView::draw_identity(const Frame& frame, const RID canvas_item, const sim::EntityId entity,
                                const TypeUi& type, const sim::tactical::PlayerId owner, const bool hostile,
                                const std::array<float, 2> screen, const float fraction, const float ui_scale) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    const bool selected = frame.selection->contains(entity);
    const bool hovered = frame.hovered_icon && *frame.hovered_icon == entity;
    const int level = ui::bar_level(fraction);
    const std::string& frame_name = selected && !identity_selected_.empty() ? identity_selected_
        : hovered && !identity_hover_.empty() ? identity_hover_ : identity_blank_;
    const auto frame_region = atlas_region(frame_name);
    if (!frame_region || identity_scale_ <= 0.0F) return;
    const auto icon_region = atlas_region(type.icon.empty() ? identity_fallback_icon_ : type.icon);
    const float x = screen[0], y = screen[1];
    // WSU-60: retain native-size scaling before viewport scaling; snapping can expose float roundoff.
    const auto frame_size = frame_region->size * identity_scale_ * ui_scale;
    const auto inner_size = icon_region ? icon_region->size * identity_scale_ * ui_scale : Vector2{};
    const auto rectangle = [&](Vector2 size) {
        const auto aligned = ui::squadron_icon_rect(screen, size.x, identity_pixel_align_);
        const auto vertical = ui::squadron_icon_rect(screen, size.y, identity_pixel_align_);
        return ui::SquadronIconRect{aligned.x, vertical.y, aligned.width, vertical.height};
    };
    const auto aligned_frame = rectangle(frame_size);
    const auto aligned_inner = rectangle(inner_size);
    // WU-21: the gripper frame tinted by the owner's lobby colour (else its faction's `Color`, #3076),
    // or the yellow select frame while selected or under the pointer; the entity's icon inside it.
    // WU-21a (#9033): the icon image is multiplied by the same owner colour, also while selected or
    // hovered (only the select frame is untinted); Tweaks "frame colour only" keeps it unmodulated.
    const auto snapshot = frame.live->battle_frame().latest;
    const auto* instance = instance_of(snapshot.get(), entity);
    const ui::Rgb original_tint = instance
        ? frame.live->participant_colour(instance->controller_seat, owner).value_or(ui::Rgb{255, 255, 255})
        : frame.live->owner_ui_colour(owner).value_or(ui::Rgb{255, 255, 255});
    const ui::Rgb tint = ui::tactical_world_icon(original_tint, frame.live->tactical_colour_input(owner));
    const auto* settings = ActiveSettings::get();
    const ui::Rgb icon_tint = ui::unit_icon_modulate(ui::UnitIconSurface::battle_world,
        settings ? settings->gameplay.unit_icon_colours : ui::GameplaySettings{}.unit_icon_colours, tint);
    identity_geometry_.push_back({entity, screen, aligned_frame, aligned_inner, tint, owner, icon_tint});
    const Rect2 frame_rect(aligned_frame.x, aligned_frame.y, aligned_frame.width, aligned_frame.height);
    if (art_texture(frame_name).is_valid()) {
        rendering->canvas_item_add_texture_rect_region(canvas_item, frame_rect, art_texture(frame_name), *frame_region,
                                                       colour(ui::unit_icon_frame_modulate(selected || hovered, tint)));
        identity_quads_.push_back({"frame", frame_name, {frame_rect.position.x, frame_rect.position.y,
            frame_rect.size.x, frame_rect.size.y}});
        if (icon_region) rendering->canvas_item_add_texture_rect_region(canvas_item,
            Rect2(aligned_inner.x, aligned_inner.y, aligned_inner.width, aligned_inner.height),
            art_texture(type.icon.empty() ? identity_fallback_icon_ : type.icon), *icon_region, colour(icon_tint));
    }
    draw_identity_bar(canvas_item, {x, y}, fraction, ui_scale);
    icons_.push_back({entity, battle::type_id(type.name), owner == frame.live->local_player() && frame.live->can_control(entity), hostile,
                      type.selectable && !frame.live->snapshot_index().script_unselectable_contains(entity), frame_rect.position.x, frame_rect.position.y,
                      frame_rect.position.x + frame_rect.size.x, frame_rect.position.y + frame_rect.size.y});
    icon_rows_.push_back(std::to_string(entity) + ":" + (selected ? "selected" : hovered ? "hovered" : "normal")
                         + ":" + std::to_string(level) + ":y=" + std::to_string(std::lround(y)));
}

void WorldUiView::draw_icons(const Frame& frame, const RID canvas_item, const float ui_scale) {
    icons_.clear();
    identity_geometry_.clear();
    identity_quads_.clear();
    icon_rows_.clear();
    flag_rows_.clear();
    RenderingServer* rendering = RenderingServer::get_singleton();
    const auto snapshot = frame.live->battle_frame().latest;
    const sim::tactical::PlayerId local = frame.live->local_player();
    std::erase_if(grippers_, [&](const auto& row) { return instance_of(snapshot.get(), row.first) == nullptr; });
    update_grid(frame);
    grid_icons_ = 0;
    // Retain missing draws too: grid-only samples cannot reveal a one-frame dropout.
    const auto sample_icon = [&](Gripper& gripper) -> IconSample& {
        const auto shown = frame.live->shown_frames();
        auto count = gripper.icon_sample_count;
        if (count == 0 || gripper.icon_samples[(count - 1) % gripper.icon_samples.size()].frame != shown) {
            ++gripper.icon_sample_count;
            ++count;
        }
        auto& sample = gripper.icon_samples[(count - 1) % gripper.icon_samples.size()];
        sample = {shown, frame.live->presented_tick(), {}, false, false, {}, {}, false, false};
        return sample;
    };
    for (auto& [squadron, gripper] : grippers_) {
        static_cast<void>(squadron);
        sample_icon(gripper);
    }
    const auto& squadrons = frame.live->squadron_members();
    if (!squadrons.empty()) squadron_picks_.rebuild(*frame.units);
    std::vector<const tactical::TacticalInstance*> live_members;
    std::vector<float> craft_health;
    for (const auto& [squadron, members] : squadrons) {
        // WU-20: every squadron the local player sees has its icon; the pointer can grab it.
        const auto seen = squadron_picks_.slots(squadron);
        if (seen.empty()) continue;
        const auto& first_pick = (*frame.units)[seen.front()];
        Vec3 at{};
        if (const auto container = frame.live->unit_frame(squadron)) {
            at = {static_cast<float>(container->position[0]), static_cast<float>(container->position[1]),
                  static_cast<float>(container->position[2])};
        } else {
            for (const auto slot : seen) {
                const auto* unit = &(*frame.units)[slot];
                for (std::size_t axis = 0; axis < 3; ++axis) at[axis] += unit->position[axis] / static_cast<float>(seen.size());
            }
        }
        const auto* container = instance_of(snapshot.get(), squadron);
        auto [anchor, inserted] = grippers_.try_emplace(squadron);
        auto& gripper = anchor->second;
        auto& icon_sample = sample_icon(gripper);
        icon_sample.admitted = true;
        const bool resumed = inserted || gripper.last_drawn_frame + 1 != icon_frame_;
        if (inserted) gripper.motion.position = at;
        const auto cell = grid_.cell_of(squadron);
        const bool idle_grid = container != nullptr && container->squadron_idle_anchor.has_value();
        Vec3 desired = at;
        if (idle_grid) {
            const auto& idle = *container->squadron_idle_anchor;
            desired = {to_float(idle.x), to_float(idle.y), to_float(idle.z)};
        }
        // WU-62: never resume the visible slide from an anchor retained through
        // fog, cinematic UI suppression or screen culling. Reuse this icon pass.
        if (resumed) {
            gripper.motion.position = desired;
            gripper.motion.speed = 0.0F;
        }
        std::optional<Vec3> landing;
        if (container != nullptr && container->arrival_exit) {
            const auto& exit = *container->arrival_exit;
            landing = Vec3{to_float(exit.x), to_float(exit.y), to_float(exit.z)};
        }
        const bool arrival_owns_anchor = ui::place_squadron_arrival_icon(gripper.motion, landing, at);
        std::optional<std::array<float, 2>> grid_screen;
        std::string gridded;
        if (!cell || (gripper.settled_cell && *gripper.settled_cell != *cell)) gripper.settled_cell.reset();
        if (cell && !arrival_owns_anchor) {
            // WSU-36 project policy: retain this slot and the initial anchor
            // height until the cell empties; a leave/rejoin never repacks it.
            const auto place = icon_grid_.position(*cell, squadron).value();
            const auto box = frame.live->map_box();
            const auto point = ui::combat_cell_point(*cell, {to_float(box.min_x), to_float(box.min_y)});
            if (const auto base = frame.project({point[0], point[1], place.height})) {
                const auto slot = place.offset;
                // WSU-36: truncate the cell projection before laying out the reference-pixel slots.
                const std::array<float, 2> target{std::trunc((*base)[0]) + slot[0] * ui_scale,
                                                 std::trunc((*base)[1]) + slot[1] * ui_scale};
                const std::array<float, 2> anchor_screen{std::trunc(target[0]),
                    std::trunc(target[1] - ui::squadron_icon_screen_offset(frame.viewport[1]))};
                if (frame.scene && frame.ray) {
                    const auto pick = frame.ray(anchor_screen);
                    if (const auto world = pick ? frame.scene->point_at_height(*pick, at[2]) : std::nullopt) {
                        desired = *world;
                        if (resumed) gripper.motion.position = desired;
                        if (ui::settle_squadron_icon(gripper.motion, desired, gripper_snap_distance_,
                                                    gripper.settled_cell.has_value())) {
                            gripper.settled_cell = cell;
                            grid_screen = target;
                            gridded = ":grid" + std::to_string(cell->x) + "," + std::to_string(cell->y);
                            ++grid_icons_;
                        }
                    }
                }
            }
        }
        gripper.desired = desired;
        gripper.idle = idle_grid;
        // Motion and health use the full live roster in member order, independently
        // of visibility. Resolve it once, skipping culled icons that need neither.
        const auto collect_members = [&] {
            live_members.clear();
            live_members.reserve(members.size());
            for (const sim::EntityId member : members) {
                if (const auto* craft = instance_of(snapshot.get(), member)) live_members.push_back(craft);
            }
        };
        // WSU-34: one step per drawn frame. An order or selection input redraws the battle UI again
        // within the frame (#10723), and that redraw shows the point where it already is.
        const bool stepped = gripper.slid_frame == frame.live->live_frames();
        gripper.slid_frame = frame.live->live_frames();
        const bool sliding = !arrival_owns_anchor && !resumed && !stepped;
        if (sliding) {
            collect_members();
            float fastest = 0.0F;
            float thrust = 0.0F;
            bool leader = true;
            for (const auto* craft : live_members) {
                if (leader) {
                    if (const auto type = types_.find(craft->type_id); type != types_.end()) thrust = type->second.max_thrust;
                    leader = false;
                }
                if (craft->craft_velocity_per_frame) {
                    const auto& velocity = *craft->craft_velocity_per_frame;
                    const Vector3 vector(to_float(velocity.x), to_float(velocity.y), to_float(velocity.z));
                    fastest = std::max(fastest, static_cast<float>(vector.length()));
                }
            }
            ui::slide_squadron_icon(gripper.motion, desired, thrust, fastest, idle_grid || cell.has_value(),
                                   frame.live->time().state() == ui::TimeState::fast_forward);
        }
        const bool arriving = container != nullptr && container->arrival.has_value();
        ArrivalIconSample* arrival_sample = nullptr;
        if (arriving) gripper.last_arrival_tick = snapshot->completed_tick();
        if (gripper.last_arrival_tick != 0 && snapshot->completed_tick() <= gripper.last_arrival_tick + 60) {
            // Bounded per-frame arrival evidence uses storage allocated with the identity.
            Vec3 centre{};
            for (const auto slot : seen) {
                const auto* unit = &(*frame.units)[slot];
                for (std::size_t axis = 0; axis < 3; ++axis) centre[axis] += unit->position[axis] / static_cast<float>(seen.size());
            }
            if (gripper.arrival_sample_count < gripper.arrival_samples.size()) {
                gripper.arrival_samples[gripper.arrival_sample_count++] = {
                    frame.live->presented_tick(), at, centre, gripper.motion.position, arriving};
                arrival_sample = &gripper.arrival_samples[gripper.arrival_sample_count - 1];
            } else {
                ++gripper.arrival_samples_dropped;
            }
        }
        auto screen = grid_screen ? grid_screen : frame.project(gripper.motion.position);
        if (!screen) continue;
        // WSU-35/36: the sliding world anchor has the screen offset; a joined
        // dogfight icon is placed exactly at its fixed grid slot.
        if (gridded.empty()) (*screen)[1] += ui::squadron_icon_screen_offset(frame.viewport[1]);
        if ((*screen)[0] < -64.0F || (*screen)[0] > frame.viewport[0] + 64.0F
            || (*screen)[1] < -64.0F || (*screen)[1] > frame.viewport[1] + 64.0F) continue;
        if (grid_screen) {
            const double tick = frame.live->presented_tick();
            const auto count = gripper.grid_sample_count;
            if (count == 0 || gripper.grid_samples[(count - 1) % gripper.grid_samples.size()].tick != tick) {
                gripper.grid_samples[count % gripper.grid_samples.size()] = {tick, *cell, *screen};
                ++gripper.grid_sample_count;
            }
        }
        // WSU-32 (WU-22): the mean display health of the craft still standing; a lost craft leaves
        // the mean.
        if (!sliding) collect_members();
        craft_health.clear();
        craft_health.reserve(live_members.size());
        const sim::tactical::DurabilityTable* table = frame.live->durability();
        for (const auto* craft : live_members) {
            if (!craft->durability) continue;
            craft_health.push_back(ui::display_health(*craft->durability, table != nullptr ? table->find(craft->type_id) : nullptr));
        }
        const float fraction = ui::squadron_health(craft_health);
        const float x = (*screen)[0];
        const float y = (*screen)[1];
        const sim::tactical::PlayerId owner = container != nullptr ? container->owner : local;
        // WU-43: lower-effect art is behind the frame and its identity image.
        if (container != nullptr) {
            auto ability_type = types_.find(container->type_id);
            // Match the cards: a container without an ability takes its live craft's type.
            if (ability_type != types_.end() && ability_type->second.abilities[0] == ui::ability_none) {
                const auto* craft = instance_of(snapshot.get(), first_pick.part);
                if (craft != nullptr) ability_type = types_.find(craft->type_id);
            }
            if (ability_type != types_.end()) {
                draw_abilities(frame, canvas_item, squadron, ability_type->second, frame.live->is_ally_of_local(owner),
                               {x, y}, true, 0.0F, ui_scale);
            }
        }
        if (container != nullptr) {
            const auto identity = types_.find(container->type_id);
            if (identity != types_.end()) {
                draw_identity(frame, canvas_item, squadron, identity->second, owner, first_pick.hostile,
                              {x, y}, fraction, ui_scale);
                if (!icon_rows_.empty()) icon_rows_.back() += gridded;
                icon_sample.screen = *screen;
                icon_sample.drawn = true;
                icon_sample.grid = grid_screen.has_value();
                icon_sample.anchor = gripper.motion.position;
                icon_sample.desired = desired;
                icon_sample.resumed = resumed;
                gripper.last_drawn_frame = icon_frame_;
                if (arrival_sample != nullptr) arrival_sample->drawn = true;
            }
        }
        draw_group(frame, canvas_item, squadron, {x, y}, true, ui_scale);
        // WU-37, WU-38 (#632): a launched squadron's icon carries FoC's small white flag, on an
        // ally's icon only.
        if (container && container->garrison_unit && frame.live->is_ally_of_local(owner) && art_texture(garrison_icon_).is_valid()) {
            if (const auto region = atlas_region(garrison_icon_)) {
                const float flag_w = region->size.x * ui_scale;
                const float flag_h = region->size.y * ui_scale;
                const float flag_x = x + identity_upper_offset_[0] * ui_scale - flag_w * 0.5F;
                const float flag_y = y - identity_upper_offset_[1] * ui_scale - flag_h * 0.5F;
                rendering->canvas_item_add_texture_rect_region(canvas_item, Rect2(flag_x, flag_y, flag_w, flag_h),
                                                               art_texture(garrison_icon_), *region);
                identity_quads_.push_back({"garrison", garrison_icon_, {flag_x, flag_y, flag_w, flag_h}});
                flag_rows_.push_back(std::to_string(squadron) + ":x=" + std::to_string(std::lround(flag_x))
                                     + ",y=" + std::to_string(std::lround(flag_y)));
            }
        }
    }
    // WU-47/48: visible standalone heroes use the same frame, health and hit rectangle.
    // Team members already belong to their squadron identity; they never add a second icon.
    for (const ui::BattleUnit& unit : *frame.units) {
        if (unit.part != sim::invalid_entity_id || frame.live->squadron_members().contains(unit.entity)) continue;
        const auto type = types_.find(unit.type);
        if (type == types_.end() || !type->second.hero_head) continue;
        const auto* instance = instance_of(snapshot.get(), unit.entity);
        if (instance == nullptr) continue;
        auto screen = frame.project(unit.position);
        if (!screen) continue;
        (*screen)[1] += ui::squadron_icon_screen_offset(frame.viewport[1]);
        if ((*screen)[0] < -64.0F || (*screen)[0] > frame.viewport[0] + 64.0F
            || (*screen)[1] < -64.0F || (*screen)[1] > frame.viewport[1] + 64.0F) continue;
        const sim::tactical::DurabilityTable* table = frame.live->durability();
        const float health = instance->durability
            ? ui::display_health(*instance->durability, table != nullptr ? table->find(instance->type_id) : nullptr) : 1.0F;
        draw_abilities(frame, canvas_item, unit.entity, type->second, frame.live->is_ally_of_local(instance->owner),
                       *screen, true, 0.0F, ui_scale);
        draw_identity(frame, canvas_item, unit.entity, type->second, instance->owner, unit.hostile,
                      *screen, health, ui_scale);
    }
    // WGT-21 / WHE-45/47: the rider has no independent model or order target.
    // Display the first admitted head at its carrier; multiple-head layout
    // remains separate. Health, visibility and selection belong to the carrier.
    std::set<sim::EntityId> carried_heads;
    for (const ui::BattleUnit& unit : *frame.units) {
        // WU-47: squadron pick volumes share the team's identity above, including
        // any hidden hero carried by that team. Their craft positions are not carriers.
        if (unit.part != sim::invalid_entity_id || frame.live->squadron_members().contains(unit.entity)) continue;
        if (!carried_heads.insert(unit.entity).second) continue;
        const auto* instance = instance_of(snapshot.get(), unit.entity);
        if (instance == nullptr || instance->contained.empty()) continue;
        const auto head = [&](auto&& self, const auto& objects) -> const tactical::CarriedObject* {
            for (const auto& rider : objects) {
                const auto type = types_.find(rider.type_id);
                if (type != types_.end() && type->second.hero_head) return &rider;
                if (const auto* nested = self(self, rider.members)) return nested;
            }
            return nullptr;
        };
        const auto* rider = head(head, instance->contained);
        if (rider == nullptr) continue;
        auto screen = frame.project(unit.position);
        if (!screen) continue;
        (*screen)[1] += ui::squadron_icon_screen_offset(frame.viewport[1]);
        if ((*screen)[0] < -64.0F || (*screen)[0] > frame.viewport[0] + 64.0F
            || (*screen)[1] < -64.0F || (*screen)[1] > frame.viewport[1] + 64.0F) continue;
        const auto* table = frame.live->durability();
        const float health = instance->durability ? ui::display_health(*instance->durability,
            table != nullptr ? table->find(instance->type_id) : nullptr) : 1.0F;
        draw_identity(frame, canvas_item, unit.entity, types_.at(rider->type_id), instance->owner,
            unit.hostile, *screen, health, ui_scale);
        // Missing frame art disables this identity, including its hit rectangle.
        if (icons_.empty() || icons_.back().squadron != unit.entity) continue;
        // Portrait identity is display-only; type selection still uses the carrier.
        icons_.back().type = unit.type;
        if (const auto carrier = types_.find(unit.type); carrier != types_.end())
            icons_.back().selectable = carrier->second.selectable
                && !frame.live->snapshot_index().script_unselectable_contains(unit.entity);
        if (!icon_rows_.empty()) icon_rows_.back() += ":rider=" + std::to_string(rider->entity_id)
            + ":type=" + types_.at(rider->type_id).name;
    }
    max_grid_icons_ = std::max(max_grid_icons_, grid_icons_);
    for (const std::string& row : flag_rows_) flags_seen_.insert(row.substr(0, row.find(':')));
}

} // namespace eawr::presentation::godot_backend
