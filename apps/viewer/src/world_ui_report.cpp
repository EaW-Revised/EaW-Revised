#include "world_ui_view.hpp"
#include "camera_input.hpp"

#include "ui/theme_builder.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/data/ui/command_bar.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/pads.hpp"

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

std::optional<sim::EntityId> WorldUiView::icon_at(const std::array<float, 2> point) const {
    std::optional<sim::EntityId> found;
    for (const Icon& icon : icons_) {
        if (point[0] >= icon.min_x && point[0] <= icon.max_x && point[1] >= icon.min_y && point[1] <= icon.max_y) {
            found = icon.squadron;
        }
    }
    return found;
}

std::optional<std::array<float, 2>> WorldUiView::icon_centre(const sim::EntityId squadron) const {
    for (const Icon& icon : icons_) {
        if (icon.squadron == squadron) return std::array<float, 2>{0.5F * (icon.min_x + icon.max_x), 0.5F * (icon.min_y + icon.max_y)};
    }
    return std::nullopt;
}

std::vector<ui::BattleUnit> WorldUiView::icon_units() const {
    std::vector<ui::BattleUnit> units;
    units.reserve(icons_.size());
    for (const Icon& icon : icons_) {
        ui::BattleUnit unit;
        unit.entity = icon.squadron;
        unit.type = icon.type;
        unit.own = icon.own;
        unit.hostile = icon.hostile;
        unit.selectable = icon.selectable;
        unit.screen = std::array<float, 2>{0.5F * (icon.min_x + icon.max_x), 0.5F * (icon.min_y + icon.max_y)};
        units.push_back(unit);
    }
    return units;
}

std::vector<ui::SquadronIcon> WorldUiView::box_icons() const {
    std::vector<ui::SquadronIcon> result;
    result.reserve(icons_.size());
    for (const Icon& icon : icons_) {
        result.push_back({icon.squadron, icon.own, icon.selectable, {icon.min_x, icon.min_y, icon.max_x, icon.max_y}});
    }
    return result;
}

std::optional<ui::BattleUnit> WorldUiView::icon_hit(const std::array<float, 2> point) const {
    std::optional<ui::BattleUnit> found;
    for (const Icon& icon : icons_) {
        if (point[0] >= icon.min_x && point[0] <= icon.max_x && point[1] >= icon.min_y && point[1] <= icon.max_y) {
            ui::BattleUnit unit;
            unit.entity = icon.squadron;
            unit.type = icon.type;
            unit.own = icon.own;
            unit.hostile = icon.hostile;
            found = unit;
        }
    }
    return found;
}

void WorldUiView::write_report(std::ostream& output) const {
    const auto list = [&output](const std::vector<std::string>& rows) {
        output << "[";
        for (std::size_t index = 0; index < rows.size(); ++index) output << (index ? ", " : "") << "\"" << rows[index] << "\"";
        output << "]";
    };
    output << "  \"world_ui\": {\"ring\": \"" << ring_source_ << "\", \"ring_loaded\": " << (ring_.is_valid() ? "true" : "false")
           << ", \"atlas_loaded\": " << (atlas_.is_valid() ? "true" : "false") << ", \"types\": " << types_.size()
           << ", \"waypoint_paths\": " << waypoint_paths_ << ", \"waypoint_flags\": " << waypoint_flags_
           << ", \"waypoint_lines\": " << waypoint_lines_ << ", \"waypoint_loops\": " << waypoint_loops_
           << ", \"waypoint_stubs_omitted\": " << waypoint_stubs_omitted_
           << ", \"max_waypoint_paths\": " << max_waypoint_paths_ << ", \"max_waypoint_flags\": " << max_waypoint_flags_
           << ", \"waypoint_surfaces\": " << waypoint_assets_.size()
           << ", \"path_lines\": " << (path_lines_ ? "true" : "false")
           << ", \"path_line_ships\": " << (path_lines_ ? path_lines_->stats().ships : 0U)
           << ", \"path_line_segments\": " << (path_lines_ ? path_lines_->drawn_segments() : 0U)
           << ", \"path_line_rebuilds\": " << (path_lines_ ? path_lines_->stats().rebuilds : 0U)
           << ", \"path_line_uploads\": " << (path_lines_ ? path_lines_->uploads() : 0U)
           << ", \"path_line_usable\": " << (!path_lines_ || path_lines_->usable() ? "true" : "false")
           << ", \"healing_blobs\": " << healing_blobs_drawn_
           << ", \"healing_blob_art\": [";
    for (std::size_t i = 0; i < healing_blobs_last_.size(); ++i) {
        const auto& blob = healing_blobs_last_[i];
        output << (i ? "," : "") << "{\"material\":" << eawr::viewer::camera_input::json_string_literal(blob.material)
               << ",\"diameter\":" << blob.diameter << ",\"colour\":["
               << static_cast<unsigned>(blob.colour[0]) << "," << static_cast<unsigned>(blob.colour[1]) << ","
               << static_cast<unsigned>(blob.colour[2]) << "," << static_cast<unsigned>(blob.colour[3]) << "]}";
    }
    // WU-02a: the circles lying on land ground, and the largest height difference under one.
    std::size_t draped = 0;
    float draped_span = 0.0F;
    for (std::size_t index = 0; index < std::min(circles_drawn_, ground_circles_.size()); ++index) {
        if (!ground_circles_[index].on_instance) continue;
        ++draped;
        draped_span = std::max(draped_span, ground_circles_[index].height_span);
    }
    output << "]" << ", \"land_ring_material\": "
           << eawr::viewer::camera_input::json_string_literal(land_ring_fallback_ ? std::string{} : land_ring_source_)
           << ", \"land_ring_texture\": "
           << eawr::viewer::camera_input::json_string_literal(land_ring_fallback_ ? std::string{} : land_ring_texture_)
           << ", \"land_ring_uses_fallback\": " << (land_ring_fallback_ ? "true" : "false")
           << ", \"circles\": " << circles_drawn_ << ", \"circles_draped\": " << draped
           << ", \"circle_height_span\": " << draped_span << ", \"max_circles\": " << max_circles_
           << ", \"health_bars\": " << health_bars_ << ", \"shield_bars\": " << shield_bars_
           << ", \"max_health_bars\": " << max_health_bars_ << ", \"reticles\": " << reticles_drawn_
           << ", \"reticle_flashes\": " << flashes_started_
           << ", \"tracked_reticles\": " << tracked_reticles_ << ", \"max_reticles\": " << max_reticles_
           << ", \"reticle_size\": [" << reticle_size_[0] << ", " << reticle_size_[1] << "]"
           << ", \"area_preview_side\": ";
    if (area_preview_side_drawn_) output << *area_preview_side_drawn_;
    else output << "null";
    output << ", \"area_preview_on_ground\": " << (area_preview_side_drawn_ && area_ground_.on_instance ? "true" : "false")
           << ", \"area_preview_height_span\": " << (area_preview_side_drawn_ && area_ground_.on_instance ? area_ground_.height_span : 0.0F);
    if (strike_preview_valid_)
        output << ", \"strike_preview\": {\"valid\": " << (*strike_preview_valid_ ? "true" : "false")
               << ", \"side\": " << strike_preview_side_ << "}";
    // Current drawn hit rectangles only. Flash-only markers are not targets.
    output << ", \"reticle_hits\": [";
    for (std::size_t i = 0; i < reticle_rects_.size(); ++i) {
        const auto& hit = reticle_rects_[i];
        output << (i ? ", " : "") << "{\"entity\": " << hit.entity << ", \"hardpoint\": " << hit.hardpoint
               << ", \"rect\": [" << hit.min_x << ", " << hit.min_y << ", " << hit.max_x << ", " << hit.max_y << "]}";
    }
    output << "], \"hardpoint_tooltip\": ";
    if (tooltip_hit_) {
        output << "{\"entity\": " << tooltip_hit_->entity << ", \"hardpoint\": " << tooltip_hit_->hardpoint
               << ", \"text\": " << eawr::viewer::camera_input::json_string_literal(tooltip_text_)
               << ", \"health\": " << tooltip_health_ << ", \"rect\": [" << tooltip_rect_[0] << ", "
               << tooltip_rect_[1] << ", " << tooltip_rect_[2] << ", " << tooltip_rect_[3] << "]}";
    } else output << "null";
    output << ", \"hover_owner\": ";
    if (owner_shown_) {
        output << "{\"entity\": " << owner_entity_ << ", \"name\": "
            << eawr::viewer::camera_input::json_string_literal(owner_shown_->name)
            << ", \"colour\": [" << static_cast<int>(owner_shown_->colour[0]) << ','
            << static_cast<int>(owner_shown_->colour[1]) << ',' << static_cast<int>(owner_shown_->colour[2]) << "]}";
    } else output << "null";
    output
           << ", \"icons\": " << icons_.size() << ", \"grid_icons\": " << grid_icons_
           << ", \"max_grid_icons\": " << max_grid_icons_ << ", \"combat_cells\": " << grid_.cells().size()
           << ", \"bar_rows\": ";
    list(bar_rows_);
    output << ", \"icon_rows\": ";
    list(icon_rows_);
    output << ", \"identity_art\": [";
    for (std::size_t i = 0; i < identity_quads_.size(); ++i) {
        const auto& quad = identity_quads_[i];
        output << (i ? "," : "") << "{\"role\":" << eawr::viewer::camera_input::json_string_literal(quad.role)
            << ",\"texture\":" << eawr::viewer::camera_input::json_string_literal(quad.texture) << ",\"rect\":["
            << quad.rect[0] << ',' << quad.rect[1] << ',' << quad.rect[2] << ',' << quad.rect[3] << "]}";
    }
    output << "], \"bar_geometry\": [";
    for (std::size_t i = 0; i < bar_geometry_.size(); ++i) {
        const auto& bar = bar_geometry_[i];
        output << (i ? "," : "") << "{\"entity\":" << bar.entity << ",\"rect\":["
            << bar.x << ',' << bar.y << ',' << bar.width << ',' << bar.height << "],\"lift\":" << bar.lift
            << ",\"spacing\":" << bar.spacing << "}";
    }
    output << "]";
    output << ", \"identity_geometry\": [";
    for (std::size_t index = 0; index < identity_geometry_.size(); ++index) {
        const auto& geometry = identity_geometry_[index];
        output << (index ? ", " : "") << "{\"entity\": " << geometry.entity
               << ", \"centre\": [" << geometry.centre[0] << ", " << geometry.centre[1] << "]";
        const auto rect = [&](const char* name, const ui::SquadronIconRect& value) {
            output << ", \"" << name << "\": [" << value.x << ", " << value.y << ", "
                   << value.width << ", " << value.height << "]";
        };
        rect("frame", geometry.frame);
        rect("inner", geometry.inner);
        output << ", \"tint\": [" << int{geometry.tint[0]} << ", " << int{geometry.tint[1]} << ", "
               << int{geometry.tint[2]} << "], \"owner\": " << geometry.owner << ", \"icon_tint\": ["
               << int{geometry.icon_tint[0]} << ", " << int{geometry.icon_tint[1]} << ", " << int{geometry.icon_tint[2]} << "]}";
    }
    output << "]";
    output << ", \"gripper_points\": [";
    bool first_gripper = true;
    for (const auto& [squadron, gripper] : grippers_) {
        output << (first_gripper ? "" : ", ") << "{\"squadron\": " << squadron
               << ", \"position\": [" << gripper.motion.position[0] << ", " << gripper.motion.position[1]
               << ", " << gripper.motion.position[2] << "], \"speed\": " << gripper.motion.speed
               << ", \"idle\": " << (gripper.idle ? "true" : "false")
               << ", \"idle_grid\": " << (gripper.idle ? "true" : "false")
               << ", \"desired\": [" << gripper.desired[0] << ", " << gripper.desired[1] << ", " << gripper.desired[2] << "]"
               << ", \"arrival_samples_dropped\": " << gripper.arrival_samples_dropped << ", \"arrival_samples\": [";
        for (std::size_t index = 0; index < gripper.arrival_sample_count; ++index) {
            const auto& sample = gripper.arrival_samples[index];
            output << (index ? ", " : "") << "{\"tick\": " << sample.tick
                   << ", \"arriving\": " << (sample.arriving ? "true" : "false")
                   << ", \"drawn\": " << (sample.drawn ? "true" : "false");
            const auto position = [&](const char* name, const auto& at) {
                output << ", \"" << name << "\": [" << at[0] << ", " << at[1] << ", " << at[2] << "]";
            };
            position("desired", sample.desired);
            position("craft_centre", sample.craft_centre);
            position("anchor", sample.anchor);
            output << "}";
        }
        output << "], \"grid_samples\": [";
        const auto first = gripper.grid_sample_count > gripper.grid_samples.size()
            ? gripper.grid_sample_count - gripper.grid_samples.size() : 0;
        for (auto index = first; index < gripper.grid_sample_count; ++index) {
            const auto& sample = gripper.grid_samples[index % gripper.grid_samples.size()];
            output << (index == first ? "" : ", ") << "{\"tick\": " << sample.tick
                   << ", \"cell\": [" << sample.cell.x << ", " << sample.cell.y
                   << "], \"screen\": [" << sample.screen[0] << ", " << sample.screen[1] << "]}";
        }
        output << "], \"icon_samples\": [";
        const auto first_icon = gripper.icon_sample_count > gripper.icon_samples.size()
            ? gripper.icon_sample_count - gripper.icon_samples.size() : 0;
        for (auto index = first_icon; index < gripper.icon_sample_count; ++index) {
            const auto& sample = gripper.icon_samples[index % gripper.icon_samples.size()];
            output << (index == first_icon ? "" : ", ") << "{\"frame\": " << sample.frame
                   << ", \"tick\": " << sample.tick << ", \"drawn\": " << (sample.drawn ? "true" : "false")
                   << ", \"grid\": " << (sample.grid ? "true" : "false")
                   << ", \"resumed\": " << (sample.resumed ? "true" : "false")
                   << ", \"admitted\": " << (sample.admitted ? "true" : "false")
                   << ", \"anchor\": [" << sample.anchor[0] << ", " << sample.anchor[1] << ", " << sample.anchor[2] << "]"
                   << ", \"desired\": [" << sample.desired[0] << ", " << sample.desired[1] << ", " << sample.desired[2] << "]"
                   << ", \"screen\": [" << sample.screen[0] << ", " << sample.screen[1] << "]}";
        }
        output << "]}";
        first_gripper = false;
    }
    output << "]";
    // #632: the flags drawn last frame (squadron:x=,y= of the flag's corner), and every squadron that ever showed one.
    output << ", \"flag_rows\": ";
    list(flag_rows_);
    output << ", \"flags_seen\": ";
    list(std::vector<std::string>(flags_seen_.begin(), flags_seen_.end()));
    // #6931: the flag on a marked ally's unit bracket (unit:x=,y=), last frame, and every unit that ever showed one.
    output << ", \"bracket_flag_rows\": ";
    list(bracket_flag_rows_);
    output << ", \"bracket_flags_seen\": ";
    list(std::vector<std::string>(bracket_flags_seen_.begin(), bracket_flags_seen_.end()));
    output << ", \"ability_overlays\": [";
    for (std::size_t index = 0; index < ability_rows_.size(); ++index) {
        const auto& row = ability_rows_[index];
        output << (index ? ", " : "") << "{\"entity\": " << row.entity << ", \"squadron\": "
               << (row.squadron ? "true" : "false") << ", \"ability\": \"" << ui::ability_name(row.ability)
               << "\", \"icon\": \"" << row.icon << "\", \"centre\": [" << row.x << ", " << row.y
               << "], \"size\": [" << row.width << ", " << row.height << "]}";
    }
    output << "], \"control_groups\": [";
    for (std::size_t index = 0; index < group_rows_.size(); ++index) {
        const auto& row = group_rows_[index];
        output << (index ? ", " : "") << "{\"entity\": " << row.entity << ", \"squadron\": "
               << (row.squadron ? "true" : "false") << ", \"number\": " << row.group
               << ", \"centre\": [" << row.x << ", " << row.y << "]}";
    }
    output << "]";
    output << ", \"unresolved\": ";
    std::vector<std::string> unresolved;
    for (const std::string& row : unresolved_) {
        std::string clean;
        for (const char character : row) clean += character == '"' || character == '\\' ? '\'' : character;
        unresolved.push_back(clean);
    }
    list(unresolved);
    output << "},\n";
    highlights_->write_report(output);
}

} // namespace eawr::presentation::godot_backend
