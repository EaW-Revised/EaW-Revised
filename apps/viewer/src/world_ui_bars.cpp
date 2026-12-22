#include "world_ui_view.hpp"
#include "land_hardpoint_ui.hpp"

#include "ui/theme_builder.hpp"
#include "settings_store.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/data/ui/command_bar.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/presentation/ui/tooltip_panel.hpp"

#include <godot_cpp/classes/image.hpp>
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

namespace {

[[nodiscard]] Vec3 sub(const Vec3& a, const Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
[[nodiscard]] Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
[[nodiscard]] Vec3 normalized(const Vec3& value) {
    const float length = std::sqrt(value[0] * value[0] + value[1] * value[1] + value[2] * value[2]);
    if (!(length > 1.0e-6F)) return {0.0F, 0.0F, 1.0F};
    return {value[0] / length, value[1] / length, value[2] / length};
}

// The camera's up axis in the source basis (+Z up); the render basis is source (x, z, -y).
[[nodiscard]] Vec3 camera_up_source(const camera::TacticalFrame& frame) {
    const Vec3 forward = normalized(sub(frame.target, frame.eye));
    const Vec3 right = normalized(cross(forward, frame.up));
    const Vec3 up = cross(right, forward);
    return {up[0], -up[2], up[1]};
}

// The world-space bounds of a unit's pick box (FoC: the model's world-space bounds).
struct Bounds final {
    Vec3 centre{};
    Vec3 half{};
};
[[nodiscard]] Bounds world_bounds(const ui::UnitBox& box) {
    Vec3 low{1.0e30F, 1.0e30F, 1.0e30F};
    Vec3 high{-1.0e30F, -1.0e30F, -1.0e30F};
    const auto& m = box.model_to_world;
    for (int corner = 0; corner < 8; ++corner) {
        // #8313: the hull's own bounds when known; the pick box also holds the (larger) shield bubble.
        const auto& lo = box.has_hull ? box.hull_low : box.low;
        const auto& hi = box.has_hull ? box.hull_high : box.high;
        const Vec3 local{(corner & 1) ? hi[0] : lo[0], (corner & 2) ? hi[1] : lo[1], (corner & 4) ? hi[2] : lo[2]};
        for (std::size_t row = 0; row < 3; ++row) {
            const float world = m[row * 4] * local[0] + m[row * 4 + 1] * local[1] + m[row * 4 + 2] * local[2] + m[row * 4 + 3];
            low[row] = std::min(low[row], world);
            high[row] = std::max(high[row], world);
        }
    }
    Bounds bounds;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        bounds.centre[axis] = 0.5F * (low[axis] + high[axis]);
        bounds.half[axis] = 0.5F * (high[axis] - low[axis]);
    }
    return bounds;
}
} // namespace

// WU-21 / CARD-4: native atlas quads; only the smooth overlay narrows, with its left edge fixed.
void WorldUiView::draw_identity_bar(const RID canvas_item, const std::array<float, 2> centre,
                                     const float fraction, const float ui_scale) {
    if (identity_bar_.scale <= 0.0F || identity_bar_.max_level < 0) return;
    const float health = std::isfinite(fraction) ? std::clamp(fraction, 0.0F, 1.0F) : 0.0F;
    const auto level = static_cast<std::size_t>(std::ceil(static_cast<double>(health) * identity_bar_.max_level));
    const Vector2 origin(centre[0] + identity_bar_.offset[0] * ui_scale,
                         centre[1] - identity_bar_.offset[1] * ui_scale);
    const auto draw = [&](const std::vector<std::string>& names, std::size_t index, bool overlay) {
        if (names.empty()) return;
        const auto region = atlas_region(names[std::min(index, names.size() - 1)]);
        if (!region) return;
        Vector2 size = region->size * (identity_bar_.scale * ui_scale);
        Rect2 quad(origin - size * 0.5F, size);
        if (identity_bar_.pixel_align) {
            quad.position.x = std::floor(quad.position.x);
            quad.position.y = std::ceil(quad.position.y);
        }
        // WSU-60: the outline stays one display pixel, independently of UI/bar scale.
        if (!overlay) RenderingServer::get_singleton()->canvas_item_add_rect(canvas_item,
            Rect2(quad.position - Vector2(1, 1), quad.size + Vector2(2, 2)), Color(0, 0, 0, 1));
        if (overlay && identity_bar_.smooth) quad.size.x *= health;
        if (quad.size.x > 0.0F && quad.size.y > 0.0F) {
            RenderingServer::get_singleton()->canvas_item_add_texture_rect_region(canvas_item, quad, art_texture(names[std::min(index, names.size() - 1)]), *region);
            identity_quads_.push_back({overlay ? "bar_overlay" : "bar_back", names[std::min(index, names.size() - 1)],
                {quad.position.x, quad.position.y, quad.size.x, quad.size.y}});
        }
    };
    draw(identity_bar_.back, static_cast<std::size_t>(identity_bar_.max_level), false);
    draw(identity_bar_.overlay, level, true);
}

void WorldUiView::draw_bars(const Frame& frame, const RID canvas_item, const float ui_scale) {
    health_bars_ = 0;
    shield_bars_ = 0;
    bar_rows_.clear();
    bar_geometry_.clear();
    bracket_flag_rows_.clear();
    if (!frame.camera || !settings_.health_bar_scale || !settings_.min_health_bar_scale
        || !settings_.health_bar_spacing) return;
    const auto snapshot = frame.live->battle_frame().latest;
    const auto& squadron_of = frame.live->squadron_of();
    // WU-16 (#502): the unit under the pointer (for a squadron, the craft), then the selection.
    // Hovering a squadron's icon adds none of its craft (its own bar, drawn with the icon, already
    // shows the squadron's health).
    struct Candidate final {
        const ui::BattleUnit* unit{};
        sim::EntityId entity{};
        const ui::LandBarGroup* group{};
        bool hovered_group{}; // an unselected land squad under the pointer
    };
    std::vector<Candidate> candidates;
    const auto add = [&candidates](const ui::BattleUnit& unit, const sim::EntityId entity) {
        if (std::none_of(candidates.begin(), candidates.end(), [entity](const Candidate& c) { return c.entity == entity; })) {
            candidates.push_back({&unit, entity});
        }
    };
    const auto& units = *frame.units;
    const bool land = frame.live->land_terrain() != nullptr;
    const auto groups = land ? ui::land_bar_groups(units, *frame.selection) : std::vector<ui::LandBarGroup>{};
    ui::LandBarGroup hovered_group;
    if (frame.hovered && *frame.hovered < units.size()) {
        const ui::BattleUnit& unit = units[*frame.hovered];
        // A selected land squad already has a bracket. Moving across its bodies
        // must neither replace it with a hovered trooper nor draw both.
        if (std::none_of(groups.begin(), groups.end(), [&](const auto& group) { return group.root == unit.entity; })) {
            // WU-16a: pointing at any body of an unselected land squad shows the squad's one bracket.
            if (land && unit.part != sim::invalid_entity_id && land_team_bars_.contains(unit.type)) {
                hovered_group.root = unit.entity;
                for (std::size_t slot = 0; slot < units.size(); ++slot)
                    if (units[slot].entity == unit.entity && units[slot].part != sim::invalid_entity_id)
                        hovered_group.slots.push_back(slot);
            } else {
                add(unit, unit.part != sim::invalid_entity_id ? unit.part : unit.entity);
            }
        }
    }
    for (const ui::BattleUnit& unit : units) {
        // WU-16 (#502): only these reach the bar rules; an unhovered, unselected unit shows none
        // even at critical health, and hovering a squadron's icon adds none of its craft.
        const bool craft = unit.part != sim::invalid_entity_id;
        const bool selected = !craft && frame.selection->contains(unit.entity);
        if (ui::bar_candidate(false, selected)) add(unit, craft ? unit.part : unit.entity);
    }
    const auto add_group = [&](const ui::LandBarGroup& group, const bool hovered) {
        if (frame.live->snapshot_index().is_script_hidden(group.root)) return;
        // A mixed squad can have a non-durable body first. Choose a real
        // contributor without changing the order used to average its members.
        for (const auto slot : group.slots) {
            const auto& member = units[slot];
            const auto* body = frame.live->snapshot_index().instance(member.part);
            if (!body || !body->durability || !types_.contains(body->type_id)) continue;
            candidates.push_back({&member, member.part, &group, hovered});
            break;
        }
    };
    for (const auto& group : groups) add_group(group, false);
    if (!hovered_group.slots.empty()) add_group(hovered_group, true);
    const Vec3 up = camera_up_source(*frame.camera);
    const Vec3 eye{frame.camera->eye[0], -frame.camera->eye[2], frame.camera->eye[1]};
    for (const Candidate& candidate : candidates) {
        const ui::BattleUnit& unit = *candidate.unit;
        const auto* instance = instance_of(snapshot.get(), candidate.entity);
        if (instance == nullptr) continue;
        const auto type = types_.find(instance->type_id);
        if (type == types_.end()) continue;
        const auto* pad = frame.live->pad_view(candidate.entity);
        const bool capturing = pad && pad->state.progress.raw() > 0;
        const auto* construction = frame.live->pad_construction(candidate.entity);
        if (!instance->durability && !capturing) continue;
        const sim::tactical::InstanceDurability empty{};
        const auto& durability = instance->durability ? *instance->durability : empty;
        const bool craft = !candidate.group && squadron_of.contains(candidate.entity);
        ui::BarUnit rules;
        rules.neutral = unit.neutral;
        rules.admitted = type->second.bar_admitted;
        rules.selected = !candidate.hovered_group
            && (candidate.group != nullptr || (!craft && frame.selection->contains(candidate.entity)));
        rules.hovered = candidate.hovered_group || (frame.hovered && *frame.hovered < units.size()
            && (units[*frame.hovered].part != sim::invalid_entity_id ? units[*frame.hovered].part : units[*frame.hovered].entity)
                == candidate.entity);
        // WU-17 is about fighter craft. On land every body with a shield pool shows it under the pointer.
        const bool ground = frame.live->land_terrain() != nullptr;
        rules.squadron_member = craft && !ground;
        const float max_hull = to_float(durability.max_hull);
        rules.has_health = max_hull > 0.0F;
        // WSU-52: the display health (the lesser of hull and hardpoints for a type dying with them).
        const sim::tactical::DurabilityTable* table = frame.live->world_durability();
        rules.health = rules.has_health
            ? ui::display_health(durability, table != nullptr ? table->find(instance->type_id) : nullptr) : 0.0F;
        rules.shielded = type->second.shielded && show_shield_pool(ground, durability);
        rules.hide_health_bar = type->second.hide_health_bar;
        Bounds bounds = world_bounds(unit.box);
        auto size = type->second.bar;
        const auto team = candidate.group ? land_team_bars_.find(unit.type) : land_team_bars_.end();
        const bool land_team = candidate.group && (team != land_team_bars_.end() || candidate.group->slots.size() > 1);
        if (land_team) {
            // A land wrapper has no hull. Mirror the card's mean, restricted to
            // the actual visible pick bodies. Never walk the full cargo/roster.
            const auto style = team == land_team_bars_.end() ? LandTeamStyle{} : team->second;
            size = style.size;
            rules.hide_health_bar = style.hide_health_bar;
            // Only a lone physical shield pool has an unambiguous owner here.
            rules.shielded = rules.shielded && candidate.group->slots.size() == 1;
            std::vector<float> health;
            bounds.centre = {};
            for (const auto slot : candidate.group->slots) {
                const auto& member = units[slot];
                const auto* body = frame.live->snapshot_index().instance(member.part);
                if (!body || !body->durability || body->durability->max_hull.raw() <= 0) continue;
                const auto member_type = types_.find(body->type_id);
                if (member_type == types_.end() || !member_type->second.bar_admitted) continue;
                health.push_back(ui::display_health(*body->durability, table ? table->find(body->type_id) : nullptr));
                const auto centre = world_bounds(member.box).centre;
                for (std::size_t axis = 0; axis < 3; ++axis) bounds.centre[axis] += centre[axis];
            }
            if (health.empty()) continue;
            for (auto& axis : bounds.centre) axis /= static_cast<float>(health.size());
            rules.admitted = true;
            rules.has_health = true;
            rules.health = ui::squadron_health(health);
        }
        const ui::BarVisibility shown = ui::bar_visibility(rules);
        if (!shown.health && !shown.shield && !capturing && !construction) continue;
        // WU-18: the anchor over the unit's bounds along the camera's up axis. A craft of a
        // squadron uses its own pick volume.
        const bool team_lift = land ? land_team : type->second.team;
        if (team_lift && !settings_.team_offset) continue;
        const float lift = ui::bar_anchor_lift(bounds.half, up, type->second.bounds_scale,
            team_lift ? settings_.team_offset : std::nullopt);
        const Vec3 anchor{bounds.centre[0] + up[0] * lift, bounds.centre[1] + up[1] * lift, bounds.centre[2] + up[2] * lift};
        auto screen = frame.project(anchor);
        if (!screen) continue;
        if ((*screen)[0] < 0.0F || (*screen)[0] > frame.viewport[0]
            || (*screen)[1] < 0.0F || (*screen)[1] > frame.viewport[1]) continue;
        (*screen)[0] = std::trunc((*screen)[0]);
        (*screen)[1] = std::trunc((*screen)[1]);
        const auto delta = sub(land_team ? bounds.centre : unit.position, eye);
        const float distance = std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
        const float native_width = ui::bar_width(size);
        float zoom = ui::bar_scale(distance, *settings_.health_bar_scale, *settings_.min_health_bar_scale);
        // Presentation policy: keep close land squads compact at their native
        // reference width, respecting a larger authored minimum.
        if (land && unit.part != sim::invalid_entity_id)
            zoom = std::min(zoom, std::max(1.0F, *settings_.min_health_bar_scale));
        const float scale = ui::bounded_bar_scale(zoom * ui_scale, native_width, frame.viewport[0]);
        const float width = native_width * scale;
        const float height = ui::bar_height * scale;
        float y = (*screen)[1];
        const auto bracket_id = candidate.group ? candidate.group->root : candidate.entity;
        bar_geometry_.push_back({bracket_id, (*screen)[0], y, width, height, lift, *settings_.health_bar_spacing});
        std::string row = std::to_string(bracket_id) + ":";
        if (shown.shield) {
            const float max_shields = to_float(*durability.max_shields);
            const float shields = durability.shields ? to_float(*durability.shields) / max_shields : 0.0F;
            bar(canvas_item, (*screen)[0], y, width, height, shields, ui::shield_bar_colour);
            y += height * *settings_.health_bar_spacing;
            ++shield_bars_;
            row += "s" + std::to_string(ui::bar_level(shields));
        }
        if (shown.health) {
            const int level = ui::bar_level(rules.health);
            bar(canvas_item, (*screen)[0], y, width, height, rules.health, ui::health_bar_colour(level));
            ++health_bars_;
            row += "h" + std::to_string(level);
            y += height * *settings_.health_bar_spacing;
        }
        if (land && shown.health && rules.selected && frame.live->is_ally_of_local(instance->owner)) {
            const auto slots = frame.live->land_host_slots(instance->type_id);
            const auto off = slots ? atlas_region(slot_empty_) : std::nullopt;
            const auto on = slots ? atlas_region(slot_filled_) : std::nullopt;
            if (off && on && off->size.x > 0 && slot_scale_ > 0.0F && ui_scale > 0.0F) {
                std::uint64_t used = 0;
                for (const auto& passenger : snapshot->land_passengers())
                    if (passenger.host == candidate.entity) used += passenger.slots;
                const auto size_px = off->size * (slot_scale_ * ui_scale);
                const float left = (*screen)[0] - size_px.x * static_cast<float>(slots) * 0.5F;
                // Clip the loop as well as the drawing for wide modded hosts.
                const auto first = static_cast<std::uint64_t>(std::max(0.0F, std::floor(-left / size_px.x)));
                for (auto i = first; i < slots && left + static_cast<float>(i) * size_px.x < frame.viewport[0]; ++i) {
                    const Rect2 rect(Vector2(left + static_cast<float>(i) * size_px.x, y), size_px);
                    RenderingServer::get_singleton()->canvas_item_add_texture_rect_region(canvas_item, rect,
                        art_texture(i < used ? slot_filled_ : slot_empty_), i < used ? *on : *off);
                }
                row += "g" + std::to_string(used) + "/" + std::to_string(slots);
                y += size_px.y;
            }
        }
        if (!land_team && frame.live->show_energy_bars() && (shown.health || shown.shield)) {
          if (const auto energy = ui::energy_bar_fraction(durability)) {
            bar(canvas_item, (*screen)[0], y, width, height, *energy, ui::energy_bar_colour);
            y += height * *settings_.health_bar_spacing;
            row += "e" + std::to_string(ui::bar_level(*energy));
          }
        }
        // WBP-37: reuse world-bar geometry; exact stock capture artwork remains U-BP-7. #3150: retail's health
        // bars are white-tinted texture bars (no owner colour); the capture tint is the model colour (WBP-52).
        if (capturing) {
            const bool neutralizing = instance->owner != frame.live->economy().pads.neutral;
            const double progress = static_cast<double>(pad->state.progress.raw()) / sim::math::Fixed::scale;
            const auto tint = frame.live->model_colour_of_type(neutralizing ? instance->owner : pad->state.target, instance->type_id)
                .value_or(ui::Rgb{255, 255, 255});
            bar(canvas_item, (*screen)[0], y, width, height,
                static_cast<float>(ui::capture_fill(progress, neutralizing)), tint);
            row += "c" + std::to_string(progress);
        } else if (construction) {
            const double progress = ui::pad_time_progress(frame.live->presented_tick(), construction->start_frame,
                                                         construction->finish_frame);
            const auto tint = frame.live->model_colour_of_type(construction->builder, instance->type_id).value_or(ui::Rgb{255, 255, 255});
            bar(canvas_item, (*screen)[0], y, width, height, static_cast<float>(progress), tint);
            row += "b" + std::to_string(progress);
        }
        const std::array<float, 2> bracket{std::trunc((*screen)[0]), std::trunc((*screen)[1])};
        if (land_team) {
            // WU-44: the squad's bracket carries its active ability, like any other allied bracket.
            draw_abilities(frame, canvas_item, bracket_id, type->second,
                frame.live->is_ally_of_local(instance->owner), bracket, false, height, ui_scale);
            draw_group(frame, canvas_item, bracket_id, bracket, false, ui_scale);
            // WU-39a: the team's bracket carries it too (LC-104: the starting squads are the free garrison).
            const bool marked = std::any_of(candidate.group->slots.begin(), candidate.group->slots.end(), [&](const auto slot) {
                const auto* body = frame.live->snapshot_index().instance(units[slot].part);
                return body && body->garrison_unit;
            });
            if (!candidate.hovered_group
                && ui::bracket_garrison_flag_shown(marked, frame.live->is_ally_of_local(instance->owner)))
                draw_garrison_flag(canvas_item, bracket_id, bracket, width,
                    team != land_team_bars_.end() ? team->second.bounds_scale : type->second.bounds_scale, ui_scale);
            bar_rows_.push_back(std::move(row));
            continue;
        }
        const auto parent = squadron_of.find(candidate.entity);
        const bool ally = frame.live->is_ally_of_local(instance->owner);
        draw_abilities(frame, canvas_item, candidate.entity, type->second, ally, bracket, false, height, ui_scale);
        // WU-39a (#6931): a marked ally's bracket carries the garrison flag, single ships included.
        if (ui::bracket_garrison_flag_shown(instance->garrison_unit, ally))
            draw_garrison_flag(canvas_item, candidate.entity, bracket, width, type->second.bounds_scale, ui_scale);
        // WU-45: tactical text occupies the foreground layer despite earlier submission.
        draw_group(frame, canvas_item, parent != squadron_of.end() ? parent->second : candidate.entity,
                   bracket, false, ui_scale);
        bar_rows_.push_back(std::move(row));
    }
    max_health_bars_ = std::max(max_health_bars_, health_bars_);
}

std::optional<ui::Vec3f> WorldUiView::land_anchor(const LiveSessionView& live, const BattleScene& scene,
    const ui::BattleUnit& unit, const HardpointUi& part, const std::size_t slot) const {
    const auto host = reticle_host(unit);
    const auto& index = live.snapshot_index();
    if (!part.targetable || !part.land_bone || index.is_script_hidden(unit.entity)
        || !land_reticle_standing(unit, index.instance(host), slot))
        return std::nullopt;
    const auto world = scene.live_hardpoint_anchor(host, slot, *part.land_bone, part.land_bind);
    if (!world) return std::nullopt;
    return ui::Vec3f{to_float(world->x), to_float(world->y), to_float(world->z)};
}

void WorldUiView::refresh_land_reticles(const LiveSessionView& live, const BattleScene& scene,
                                       const std::vector<ui::BattleUnit>& units) {
    // Clicks and hover use the last drawn rectangles. Revalidate against this
    // frame's visible picks before any input, including a scripted click.
    if (reticle_rects_.empty()) return;
    const auto& first = reticle_rects_.front(); // only the hovered host publishes hit rectangles
    const auto unit = std::find_if(units.begin(), units.end(), [&](const auto& candidate) {
        return matches_reticle(candidate, first.selection, first.entity);
    });
    if (unit == units.end()) {
        reticle_rects_.clear();
        return;
    }
    const auto type = types_.find(unit->part == sim::invalid_entity_id ? unit->type : unit->part_type);
    std::erase_if(reticle_rects_, [&](const Reticle& rect) {
        return type == types_.end() || rect.hardpoint >= type->second.hardpoints.size()
            || !land_anchor(live, scene, *unit, type->second.hardpoints[rect.hardpoint], rect.hardpoint);
    });
}

void WorldUiView::draw_garrison_flag(const RID canvas_item, const sim::EntityId entity, const std::array<float, 2> bracket,
                                     const float width, const float bounds_scale, const float ui_scale) {
    if (!art_texture(garrison_icon_).is_valid()) return;
    const auto region = atlas_region(garrison_icon_);
    if (!region) return;
    const float flag_scale = bounds_scale * ui_scale;
    const ui::BracketFlagRect flag{bracket[0] + width * 0.5F + region->size.x * flag_scale * 0.5F,
        bracket[1], region->size.x * flag_scale, region->size.y * flag_scale};
    const float flag_x = flag.centre_x - flag.width * 0.5F;
    const float flag_y = flag.centre_y - flag.height * 0.5F;
    RenderingServer::get_singleton()->canvas_item_add_texture_rect_region(
        canvas_item, Rect2(flag_x, flag_y, flag.width, flag.height), art_texture(garrison_icon_), *region);
    const std::string flagged = std::to_string(entity);
    bracket_flag_rows_.push_back(flagged + ":x=" + std::to_string(std::lround(flag_x))
                                 + ",y=" + std::to_string(std::lround(flag_y)));
    bracket_flags_seen_.insert(flagged);
}

void WorldUiView::draw_reticles(const Frame& frame, const RID canvas_item) {
    reticles_drawn_ = 0;
    tracked_reticles_ = 0;
    const auto previous_reticles = std::move(reticle_rects_);
    reticle_rects_.clear();
    tooltip_hit_.reset();
    tooltip_rect_ = {};
    if (!reticle_sizes_) return;
    // The unit whose reticles show: the one under the pointer (WU-30), and the unit of a reticle that
    // is still flashing from an order (WU-42), which shows only that reticle.
    struct Shown final {
        const ui::BattleUnit* unit{};
        bool only_flash{};
    };
    std::vector<Shown> shown;
    const bool land = frame.live->land_terrain() != nullptr;
    if (frame.hovered && *frame.hovered < frame.units->size()) {
        const ui::BattleUnit& hovered = (*frame.units)[*frame.hovered];
        if ((land || hovered.part == sim::invalid_entity_id) && hovered.selectable && !hovered.neutral) {
            shown.push_back({&hovered, false}); // WU-30, WSU-63: no space craft or neutral props
        }
    }
    if (flash_) {
        const bool listed = std::any_of(
            shown.begin(), shown.end(), [&](const Shown& entry) { return reticle_host(*entry.unit) == flash_->entity; });
        if (!listed) {
            for (const ui::BattleUnit& unit : *frame.units) {
                if (reticle_host(unit) == flash_->entity && (land || unit.part == sim::invalid_entity_id)) {
                    shown.push_back({&unit, true});
                    break;
                }
            }
        }
    }
    const auto snapshot = frame.live->battle_frame().latest;
    RenderingServer* rendering = RenderingServer::get_singleton();
    for (const Shown& entry_unit : shown) {
        const ui::BattleUnit& unit = *entry_unit.unit;
        if (unit.neutral || !unit.selectable) continue;
        const auto host = reticle_host(unit);
        const auto* instance = instance_of(snapshot.get(), host);
        const auto view = frame.live->unit_frame(host);
        const auto type = types_.find(unit.part == sim::invalid_entity_id ? unit.type : unit.part_type);
        if (instance == nullptr || !instance->durability || !view || type == types_.end()) continue;
        const Vec3 position{static_cast<float>(view->position[0]), static_cast<float>(view->position[1]),
                            static_cast<float>(view->position[2])};
        struct Placed final {
            std::size_t index{};
            Rect2 rect;
            bool flashing{};
        };
        std::vector<Placed> placed;
        const auto& statuses = instance->durability->hardpoints;
        for (std::size_t index = 0; index < type->second.hardpoints.size() && index < statuses.size(); ++index) {
            const HardpointUi& hardpoint = type->second.hardpoints[index];
            const bool flashing = flash_ && flash_->entity == host && flash_->hardpoint == index;
            if (entry_unit.only_flash && !flashing) continue;
            // WU-30: every targetable hardpoint that still stands.
            if (!hardpoint.targetable
                || statuses[index].state == sim::tactical::HardpointState::destroyed
                || (unit.hostile && !statuses[index].enabled)) {
                continue;
            }
            const auto& art = hardpoint.art;
            if (art.enemy.empty() && art.enemy_tracked.empty() && art.friendly.empty() && art.friendly_tracked.empty()
                && art.repairing.empty() && art.disabled.empty() && art.disabled_tracked.empty()) continue;
            // WU-34: on the attachment point as the ship is drawn, bank and pitch included.
            Vec3 world;
            if (land) {
                if (!frame.scene) continue;
                const auto anchor = land_anchor(*frame.live, *frame.scene, unit, hardpoint, index);
                if (!anchor) continue;
                world = *anchor;
            } else {
                world = ui::hardpoint_reticle_anchor(position, static_cast<float>(view->yaw_degrees),
                    static_cast<float>(view->pitch_degrees), static_cast<float>(view->roll_degrees), hardpoint.local);
            }
            const auto screen = frame.project(world);
            if (!screen) continue;
            // WU-31: a fixed share of the screen, whatever the camera distance.
            const bool appearing = std::none_of(previous_reticles.begin(), previous_reticles.end(), [&](const Reticle& old) {
                return old.entity == host && old.hardpoint == index;
            });
            // WU-31: friendly share at appearance, enemy share on every subsequent service.
            const float share = appearing && !unit.hostile ? reticle_sizes_->friendly : reticle_sizes_->enemy;
            const ui::ReticleRect base = ui::hardpoint_reticle_rect(*screen, frame.viewport, share);
            // WU-42: a flashing reticle starts at half size and toggles every third render service.
            const float scale = flashing && (flash_->services / 3U) % 2U == 0U ? 0.5F : 1.0F;
            placed.push_back({index,
                Rect2(base.x + base.width * (1.0F - scale) * 0.5F, base.y + base.height * (1.0F - scale) * 0.5F,
                    base.width * scale, base.height * scale),
                flashing});
        }
        // WU-32: the hardpoint under the pointer shows the tracked art (the last reticle drawn over
        // the pointer, as the later one is on top). WU-41 picks by the same rectangles.
        std::optional<std::size_t> tracked;
        if (frame.pointer && !entry_unit.only_flash) {
            for (const Placed& entry : placed) {
                if (entry.rect.has_point(Vector2((*frame.pointer)[0], (*frame.pointer)[1]))) tracked = entry.index;
            }
        }
        for (const Placed& entry : placed) {
            const HardpointUi& hardpoint = type->second.hardpoints[entry.index];
            const bool is_tracked = (tracked && *tracked == entry.index) || entry.flashing;
            const auto& status = statuses[entry.index];
            const float maximum = land ? to_float(status.max_health) : hardpoint.max_health;
            const float health = maximum > 0.0F ? to_float(status.health) / maximum : 1.0F;
            const bool repairing = std::find(status.repairing_players.begin(), status.repairing_players.end(),
                frame.live->local_player()) != status.repairing_players.end();
            const auto name = ui::hardpoint_reticle_texture(hardpoint.art, health, unit.hostile,
                is_tracked, !status.enabled, repairing);
            const auto texture = reticles_.find(std::string(name));
            if (texture == reticles_.end() || texture->second.is_null()) continue;
            rendering->canvas_item_add_texture_rect(canvas_item, entry.rect, texture->second->get_rid(), false,
                                                    colour(ui::hardpoint_reticle_tint(health, !statuses[entry.index].enabled)));
            ++reticles_drawn_;
            if (is_tracked) ++tracked_reticles_;
            if (!entry.flashing) reticle_size_ = {entry.rect.size.x, entry.rect.size.y};
            if (!entry_unit.only_flash) {
                reticle_rects_.push_back({host, static_cast<std::uint32_t>(entry.index), entry.rect.position.x,
                    entry.rect.position.y, entry.rect.position.x + entry.rect.size.x,
                    entry.rect.position.y + entry.rect.size.y, unit.entity});
            }
            // WU-51: the actual hover, never an attack-order flash, owns the tooltip.
            if (tracked && *tracked == entry.index && !hardpoint.tooltip.empty()) {
                tooltip_hit_ = ReticleHit{host, static_cast<std::uint32_t>(entry.index), unit.entity};
                tooltip_health_ = maximum > 0.0F ? std::clamp(health, 0.0F, 1.0F) : 0.0F;
                const int percent = static_cast<int>(std::floor(tooltip_health_ * 100.0F + 0.5F));
                // K1202: hover text takes the shared tooltip text factor.
                const int pixels = ui::tooltip_font_pixels({tooltip_points_, false, 1.0},
                    static_cast<std::uint32_t>(frame.viewport[1])).em_height;
                if (tooltip_line_.is_null()) tooltip_line_.instantiate();
                if (&hardpoint != tooltip_source_ || percent != tooltip_percent_ || pixels != tooltip_pixels_) {
                    tooltip_source_ = &hardpoint;
                    tooltip_percent_ = percent;
                    tooltip_text_ = hardpoint.tooltip + " - " + std::to_string(percent) + "%";
                    tooltip_pixels_ = pixels;
                    tooltip_line_->clear();
                    tooltip_line_->add_string(String::utf8(tooltip_text_.c_str()), tooltip_font_, pixels);
                    static_cast<void>(tooltip_line_->get_size());
                }
            }
        }
    }
    // WU-52/53: one cached text line and health bar, positioned after the reticle pass.
    if (tooltip_hit_ && frame.pointer && tooltip_font_.is_valid()) {
        // K1202: the box shrinks with its text, so the padding takes the same factor.
        const Vector2 padding(ui::tooltip_scaled_length(frame.viewport[0] * 0.0035F), ui::tooltip_scaled_length(frame.viewport[1] * 0.0035F));
        const Vector2 text_size = tooltip_line_->get_size();
        const int small_pixels = ui::tooltip_font_pixels({tooltip_small_points_, false, 1.0},
            static_cast<std::uint32_t>(frame.viewport[1])).em_height;
        const float row_height = tooltip_small_font_->get_height(small_pixels);
        const float bar_width = frame.viewport[0] * 0.1F;
        const Vector2 content_size(std::max(text_size.x, bar_width), text_size.y + row_height);
        const Vector2 size = content_size + 2.0F * padding;
        // WU-53: clamp content extents; the frame adds padding after placement.
        const Vector2 origin(std::min((*frame.pointer)[0], frame.viewport[0] * 0.98F - content_size.x),
                             std::min((*frame.pointer)[1] + 32.0F, frame.viewport[1] * 0.98F - content_size.y));
        const Rect2 rect(origin, size);
        rendering->canvas_item_add_rect(canvas_item, rect, colour({15, 25, 45}, 240.0F / 255.0F));
        const float edge = frame.viewport[1] * 0.0014F;
        const Color border = colour({51, 113, 190}, 200.0F / 255.0F);
        rendering->canvas_item_add_rect(canvas_item, Rect2(origin, Vector2(size.x, edge)), border);
        rendering->canvas_item_add_rect(canvas_item, Rect2(origin.x, origin.y + size.y - edge, size.x, edge), border);
        rendering->canvas_item_add_rect(canvas_item, Rect2(origin, Vector2(edge, size.y)), border);
        rendering->canvas_item_add_rect(canvas_item, Rect2(origin.x + size.x - edge, origin.y, edge, size.y), border);
        tooltip_line_->draw(canvas_item, origin + padding, colour({51, 113, 190}));
        const Vector2 bar_origin = origin + padding + Vector2(0.0F, text_size.y + row_height * 0.3F);
        rendering->canvas_item_add_rect(canvas_item, Rect2(bar_origin, Vector2(bar_width, row_height * 0.4F)), colour({112, 0, 0}));
        if (tooltip_health_ > 0.0F) rendering->canvas_item_add_rect(canvas_item,
            Rect2(bar_origin, Vector2(bar_width * tooltip_health_, row_height * 0.4F)), colour({24, 168, 42}));
        tooltip_rect_ = {origin.x, origin.y, size.x, size.y};
    }
    max_reticles_ = std::max(max_reticles_, reticles_drawn_);
}

std::optional<WorldUiView::ReticleHit> WorldUiView::reticle_at(const std::array<float, 2> point) const {
    // The last reticle drawn over the point is the one on top (WU-32); the hit is its hardpoint's unit.
    std::optional<ReticleHit> found;
    for (const Reticle& reticle : reticle_rects_) {
        if (point[0] >= reticle.min_x && point[0] < reticle.max_x && point[1] >= reticle.min_y && point[1] < reticle.max_y) {
            found = ReticleHit{reticle.entity, reticle.hardpoint, reticle.selection};
        }
    }
    return found;
}

std::optional<std::array<float, 2>> WorldUiView::reticle_centre(const sim::EntityId entity, const std::uint32_t hardpoint) const {
    for (const Reticle& reticle : reticle_rects_) {
        // 0xffffffff asks for the first reticle drawn on the unit (the lowest hardpoint index).
        if (reticle.entity == entity && (reticle.hardpoint == hardpoint || hardpoint == 0xffffffffU)) {
            return std::array<float, 2>{0.5F * (reticle.min_x + reticle.max_x), 0.5F * (reticle.min_y + reticle.max_y)};
        }
    }
    return std::nullopt;
}

void WorldUiView::flash_reticle(const sim::EntityId entity, const std::uint32_t hardpoint) {
    // WU-42: FoC's flash lasts 60 render services.
    flash_ = Flash{entity, hardpoint, 0U};
    ++flashes_started_;
}

void WorldUiView::service() {
    if (!flash_) return;
    if (++flash_->services >= flash_frames) flash_.reset();
}

} // namespace eawr::presentation::godot_backend
