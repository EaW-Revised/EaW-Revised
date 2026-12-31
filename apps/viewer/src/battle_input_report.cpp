#include "eawr/core/json_text.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/vfs/vfs.hpp"
#include "battle_input.hpp"

#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/ui/ping_arrow.hpp"
#include "eawr/presentation/ui/flash_wave.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/theme_db.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/classes/world2d.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <utility>

namespace eawr::presentation::godot_backend {
using namespace godot;

namespace {
[[nodiscard]] std::string json(const std::string& text) {
    return eawr::core::json_quote_space_controls(text);
}

} // namespace

void BattleInput::draw() {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (rendering == nullptr || !canvas_item_.is_valid()) return;
    rendering->canvas_item_clear(canvas_item_);
    // #424: FoC's selection circles, bars, squadron icons and hardpoint reticles.
    if (live_ != nullptr) {
        WorldUiView::Frame view;
        view.units = &units_;
        view.selection = &selection_;
        view.hovered = hovered_;
        view.hovered_icon = hovered_icon_;
        view.pointer = pointer_;
        view.camera = frame_;
        view.viewport = viewport_;
        view.project = [this](const ui::Vec3f& source) { return project(source); };
        view.scene = scene_;
        view.ray = [this](const std::array<float, 2> screen) { return ray(screen[0], screen[1]); };
        view.live = live_;
        view.abilities = ability_state_ != nullptr ? ability_state_ : &ready_abilities_;
        if (strike_target_ && pointer_) {
            if (const auto aim = strike_point(*pointer_, *live_)) {
                const auto coordinate = [](sim::math::Fixed value) {
                    return static_cast<float>(static_cast<double>(value.raw()) / sim::math::Fixed::scale);
                };
                view.strike_preview = WorldUiView::Frame::StrikePreview{*strike_target_,
                    {coordinate(aim->point.x), coordinate(aim->point.y)}, aim->valid};
            }
        }
        if (ability_target_ && pointer_ && live_->tables() && live_->battle_frame().latest) {
            const auto aim = ray((*pointer_)[0], (*pointer_)[1]);
            const auto point = aim ? ground_point(*aim) : std::nullopt;
            if (point) {
                const auto instances = live_->battle_frame().latest->instances();
                const auto find_preview = [&](const sim::EntityId candidate) {
                    const auto source = std::find_if(instances.begin(), instances.end(),
                        [&](const auto& instance) { return instance.entity_id == candidate; });
                    if (source == instances.end()) return false;
                    const auto& types = live_->tables()->units;
                    const auto type = std::find_if(types.begin(), types.end(),
                        [&](const auto& unit) { return battle::type_id(unit.id) == source->type_id; });
                    if (type == types.end()) return false;
                    const auto ability = std::find_if(type->abilities.begin(), type->abilities.end(),
                        [&](const auto& item) { return item.type == ui::ability_name(ability_target_->ability); });
                    if (ability == type->abilities.end() || !ability->area_effect_decal_distance) return false;
                    const auto distance = *ability->area_effect_decal_distance;
                    if (distance.raw() > 0) view.area_preview = WorldUiView::Frame::AreaPreview{*point,
                        static_cast<float>(static_cast<double>(distance.raw()) / static_cast<double>(sim::math::Fixed::scale))};
                    return true;
                };
                for (const auto entity : ability_target_->units) {
                    bool found = false;
                    if (const auto team = live_->squadron_members().find(entity); team != live_->squadron_members().end())
                        for (const auto member : team->second) if ((found = find_preview(member))) break;
                    if (found || find_preview(entity)) break;
                }
            }
        }
        view.waypoints = (live_->order_input() && live_->order_input()->mode() == ui::OrderMode::waypoint)
            || (Input::get_singleton() && Input::get_singleton()->is_physical_key_pressed(KEY_ALT));
        view.brackets = overview_ui_.unit_brackets;
        view.visible = overview_ui_.world_markers;
        world_ui_->draw(view, canvas_item_);
    }
    ping_hits_.clear();
    if (live_ && overview_ui_.world_markers && viewport_[0] > 0 && viewport_[1] > 0) {
        auto beacons = live_->visible_beacons();
        std::sort(beacons.begin(), beacons.end(), [](const auto& a, const auto& b) {
            return std::pair{a.placed_tick, a.sequence} < std::pair{b.placed_tick, b.sequence};
        });
        const ui::PixelRect view = ping_view_ ? ping_view_() : ui::PixelRect{0, 0, viewport_[0], viewport_[1]};
        const double scale = viewport_[1] / ui::ping_arrow_reference_height;
        std::vector<ui::PingArrow> arrows;
        std::vector<sim::tactical::BeaconState> candidates;
        std::vector<float> alphas;
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        const double seconds = std::chrono::duration<double>(now).count();
        const double elapsed = ping_last_seconds_ > 0 ? std::max(0.0, seconds - ping_last_seconds_) : 0.0;
        ping_last_seconds_ = seconds;
        std::vector<ui::PingBeaconKey> live_keys;
        live_keys.reserve(beacons.size());
        for (const auto& beacon : beacons) live_keys.push_back({beacon.player, beacon.sequence, beacon.placed_tick});
        ping_fades_.retain(live_keys);
        for (const auto& beacon : beacons) {
            const auto real = [](const sim::math::Fixed v) { return static_cast<float>(static_cast<double>(v.raw()) / sim::math::Fixed::scale); };
            const auto point = project_ping({real(beacon.position.x), real(beacon.position.y), real(beacon.position.z)});
            if (!point) continue;
            const auto arrow = ui::ping_arrow(view, {(*point)[0], (*point)[1]}, scale);
            const auto fade = ping_fades_.update({beacon.player, beacon.sequence, beacon.placed_tick}, arrow, elapsed);
            if (!fade) continue;
            arrows.push_back(fade->arrow);
            alphas.push_back(static_cast<float>(fade->alpha));
            candidates.push_back(beacon);
        }
        const auto groups = ui::stack_ping_arrows(arrows, scale);
        const auto owners = live_->observer_owners();
        const float waveform = ui::ping_arrow_min_opacity + (1.0F - ui::ping_arrow_min_opacity) * ui::flash_level(ui::advance_flash(ui::flash_period_seconds, seconds));
        const auto font = ThemeDB::get_singleton()->get_fallback_font();
        for (const auto& group : groups) {
            const auto& beacon = candidates[group.newest];
            const float pulse = waveform * alphas[group.newest];
            const auto rgb = live_->beacon_colour(beacon).value_or(std::array<std::uint8_t, 3>{255, 255, 255});
            const Vector2 centre(static_cast<float>(group.position[0]), static_cast<float>(group.position[1]));
            const Vector2 forward(static_cast<float>(group.direction[0]), static_cast<float>(group.direction[1]));
            const Vector2 side(-forward.y, forward.x);
            const float length = static_cast<float>(ui::ping_arrow_half_length * scale), half = static_cast<float>(ui::ping_arrow_half_width * scale);
            PackedVector2Array points;
            points.push_back(centre + forward * length);
            points.push_back(centre - forward * (length * ui::ping_arrow_tail_fraction) + side * half);
            points.push_back(centre - forward * (length * ui::ping_arrow_notch_fraction));
            points.push_back(centre - forward * (length * ui::ping_arrow_tail_fraction) - side * half);
            PackedColorArray colours;
            colours.push_back(Color(rgb[0] / 255.0F, rgb[1] / 255.0F, rgb[2] / 255.0F, pulse));
            rendering->canvas_item_add_polygon(canvas_item_, points, colours, PackedVector2Array());
            points.push_back(points[0]);
            PackedColorArray outline;
            outline.push_back(Color(1, 1, 1, pulse));
            rendering->canvas_item_add_polyline(canvas_item_, points, outline, static_cast<float>(ui::ping_arrow_outline_width * scale), true);
            const auto sender = live_->beacon_sender(beacon);
            auto owner = std::find_if(owners.begin(), owners.end(), [&](const auto& row) {
                return row.player == beacon.player && row.seat == sender.value_or(sim::SeatId{});
            });
            if (owner == owners.end() && sender) owner = std::find_if(owners.begin(), owners.end(), [&](const auto& row) {
                return row.player == beacon.player && row.seat.value == 0;
            });
            std::string name = owner == owners.end() ? std::string{} : owner->name;
            if (group.count > 1) name += " x" + std::to_string(group.count);
            if (font.is_valid() && !name.empty()) {
                const int pixels = std::max(1, static_cast<int>(std::lround(ui::ping_arrow_font_size * scale)));
                const String label = String::utf8(name.c_str());
                const float width = font->get_string_size(label, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels).x;
                const float label_x = std::clamp(centre.x - width * 0.5F, static_cast<float>(view.x),
                    static_cast<float>(std::max(view.x, view.right() - width)));
                const float label_y = std::clamp(centre.y + half + pixels, static_cast<float>(view.y + pixels),
                    static_cast<float>(std::max(view.y + pixels, view.bottom() - font->get_descent(pixels))));
                font->draw_string_outline(canvas_item_, Vector2(label_x, label_y),
                    label, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels,
                    std::max(1, static_cast<int>(std::lround(ui::ping_arrow_outline_width * scale))), Color(0, 0, 0, pulse));
                font->draw_string(canvas_item_, Vector2(label_x, label_y),
                    label, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels, Color(1, 1, 1, pulse));
            }
            const float extent = static_cast<float>(ui::ping_arrow_hit_extent * scale);
            ping_hits_.push_back({{centre.x - extent, centre.y - extent, extent * 2, extent * 2},
                static_cast<float>(static_cast<double>(beacon.position.x.raw()) / sim::math::Fixed::scale),
                static_cast<float>(static_cast<double>(beacon.position.y.raw()) / sim::math::Fixed::scale)});
        }
    }
    if (live_ && overview_ui_.world_markers && viewport_[0] > 0 && viewport_[1] > 0) {
        const auto pings = live_->spectator_pings();
        const ui::PixelRect view = ping_view_ ? ping_view_() : ui::PixelRect{0, 0, viewport_[0], viewport_[1]};
        const double scale = viewport_[1] / ui::ping_arrow_reference_height;
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const double elapsed = spectator_ping_last_seconds_ > 0 ? std::max(0.0, seconds - spectator_ping_last_seconds_) : 0.0;
        spectator_ping_last_seconds_ = seconds;
        std::vector<ui::PingBeaconKey> spectator_keys;
        spectator_keys.reserve(pings.size());
        for (const auto& ping : pings) spectator_keys.push_back({ping.seat, ping.sequence, 0});
        spectator_ping_fades_.retain(spectator_keys);
        std::vector<ui::PingArrow> arrows;
        std::vector<const LiveSessionView::SpectatorPing*> sources;
        std::vector<float> alphas;
        const float pulse = ui::ping_arrow_min_opacity + (1.0F - ui::ping_arrow_min_opacity)
            * ui::flash_level(ui::advance_flash(ui::flash_period_seconds, seconds));
        for (const auto& ping : pings) {
            const auto projected = project_ping(ping.point);
            if (!projected) continue;
            const auto arrow = ui::ping_arrow(view, {(*projected)[0], (*projected)[1]}, scale);
            if (const auto fade = spectator_ping_fades_.update({ping.seat, ping.sequence, 0}, arrow, elapsed)) {
                arrows.push_back(fade->arrow); sources.push_back(&ping); alphas.push_back(static_cast<float>(fade->alpha));
            }
            if (!arrow) {
                PackedVector2Array ring;
                const Vector2 centre((*projected)[0], (*projected)[1]);
                for (int i = 0; i <= ui::ping_spectator_ring_segments; ++i) {
                    const double angle = 2.0 * std::numbers::pi_v<double> * i / ui::ping_spectator_ring_segments;
                    ring.push_back(centre + Vector2(static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle)))
                        * static_cast<float>(ui::ping_arrow_half_width * scale));
                }
                PackedColorArray white; white.push_back(Color(1, 1, 1, pulse));
                PackedColorArray tint; tint.push_back(Color(ping.colour[0] / 255.0F, ping.colour[1] / 255.0F, ping.colour[2] / 255.0F, pulse));
                rendering->canvas_item_add_polyline(canvas_item_, ring, white, static_cast<float>(ui::ping_arrow_outline_width * 2 * scale), true);
                rendering->canvas_item_add_polyline(canvas_item_, ring, tint, static_cast<float>(ui::ping_arrow_outline_width * scale), true);
            }
        }
        const auto font = ThemeDB::get_singleton()->get_fallback_font();
        for (const auto& group : ui::stack_ping_arrows(arrows, scale)) {
            const auto& ping = *sources[group.newest];
            const float alpha = pulse * alphas[group.newest];
            const Vector2 centre(static_cast<float>(group.position[0]), static_cast<float>(group.position[1]));
            const Vector2 forward(static_cast<float>(group.direction[0]), static_cast<float>(group.direction[1]));
            const Vector2 side(-forward.y, forward.x);
            const float length = static_cast<float>(ui::ping_arrow_half_length * scale), width = static_cast<float>(ui::ping_arrow_half_width * scale);
            PackedVector2Array points;
            points.push_back(centre + forward * length);
            points.push_back(centre - forward * (length * ui::ping_arrow_tail_fraction) + side * width);
            points.push_back(centre - forward * (length * ui::ping_arrow_notch_fraction));
            points.push_back(centre - forward * (length * ui::ping_arrow_tail_fraction) - side * width);
            PackedColorArray tint; tint.push_back(Color(ping.colour[0] / 255.0F, ping.colour[1] / 255.0F, ping.colour[2] / 255.0F, alpha));
            rendering->canvas_item_add_polygon(canvas_item_, points, tint, PackedVector2Array());
            points.push_back(points[0]);
            PackedColorArray white; white.push_back(Color(1, 1, 1, alpha));
            rendering->canvas_item_add_polyline(canvas_item_, points, white, static_cast<float>(ui::ping_arrow_outline_width * scale), true);
            std::string name = ping.name;
            if (group.count > 1) name += " x" + std::to_string(group.count);
            if (font.is_valid() && !name.empty()) {
                const int pixels = std::max(1, static_cast<int>(std::lround(ui::ping_arrow_font_size * scale)));
                const String label = String::utf8(name.c_str());
                const float label_width = font->get_string_size(label, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels).x;
                const float x = std::clamp(centre.x - label_width * 0.5F, static_cast<float>(view.x), static_cast<float>(std::max(view.x, view.right() - label_width)));
                const float y = std::clamp(centre.y + width + pixels, static_cast<float>(view.y + pixels), static_cast<float>(std::max(view.y + pixels, view.bottom() - font->get_descent(pixels))));
                font->draw_string_outline(canvas_item_, Vector2(x, y), label, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels,
                    std::max(1, static_cast<int>(std::lround(ui::ping_arrow_outline_width * scale))), Color(0, 0, 0, alpha));
                font->draw_string(canvas_item_, Vector2(x, y), label, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels, Color(1, 1, 1, alpha));
            }
            const float extent = static_cast<float>(ui::ping_arrow_hit_extent * scale);
            ping_hits_.push_back({{centre.x - extent, centre.y - extent, extent * 2, extent * 2}, ping.point[0], ping.point[1]});
        }
    }
    // FoC's drag box (SelectBoxBorderColor / SelectBoxFillColor): once the drag passes the select
    // distance, or at once while nothing is selected.
    if (overview_ui_.world_markers && left_ && selection_drag(left_->end) != ui::SelectionDrag::none) {
        const ui::ScreenRect rect = ui::drag_rect(left_->start, left_->end);
        const float width = std::max(3.0F, rect.max_x - rect.min_x);
        const float height = std::max(3.0F, rect.max_y - rect.min_y);
        // Legacy #9305: both colours come from the data (the local faction's resolved colour or the neutral UI colour);
        // the fill is drawn at alpha 0.2. Without a faction colour the box is not drawn.
        const auto box = live_ ? live_->drag_box_colour() : std::nullopt;
        if (!box) return;
        const Color fill((*box)[0] / 255.0F, (*box)[1] / 255.0F, (*box)[2] / 255.0F, ui::select_box_fill_alpha);
        const Color border((*box)[0] / 255.0F, (*box)[1] / 255.0F, (*box)[2] / 255.0F, 1.0F);
        rendering->canvas_item_add_rect(canvas_item_, Rect2(rect.min_x + 1.0F, rect.min_y + 1.0F, width - 1.0F, height - 1.0F), fill);
        const Vector2 a(rect.min_x, rect.min_y), b(rect.min_x + width, rect.min_y), c(rect.min_x + width, rect.min_y + height),
            d(rect.min_x, rect.min_y + height);
        rendering->canvas_item_add_line(canvas_item_, a, b, border, 1.0F);
        rendering->canvas_item_add_line(canvas_item_, b, c, border, 1.0F);
        rendering->canvas_item_add_line(canvas_item_, c, d, border, 1.0F);
        rendering->canvas_item_add_line(canvas_item_, d, a, border, 1.0F);
    }
}

void BattleInput::write_report(std::ostream& output, const BattleCamera& space) const {
    output << "  \"battle_input\": {\"events\": " << events_ << ", \"pickable_units\": " << units_.size();
    output << ", \"special_weapon\": {\"fires\": " << special_fires_ << ", \"cancels\": " << special_cancels_
        << ", \"invalid\": " << special_invalid_ << ", \"targeting\": " << (special_target_source_ || strike_target_ ? "true" : "false") << '}';
    output << ", \"cursor\": ";
    cursor_.write_report(output);
    // Legacy #9305: the colour the drag-select box draws in (null: no faction colour, no box).
    output << ", \"drag_box_colour\": ";
    if (const auto box = live_ ? live_->drag_box_colour() : std::nullopt)
        output << '[' << static_cast<int>((*box)[0]) << ", " << static_cast<int>((*box)[1]) << ", " << static_cast<int>((*box)[2]) << ']';
    else output << "null";
    output << ", \"cursor_samples\": [";
    const auto& samples = cursor_history_.samples();
    for (std::size_t index = 0; index < samples.size(); ++index) {
        const auto& sample = samples[index];
        output << (index ? "," : "") << "{\"frame\":" << sample.frame << ",\"id\":" << json(sample.id)
            << ",\"hover\":" << json(sample.hover) << '}';
    }
    output << ']';
    // #665: how many pick volumes carry a collision mesh and an override sphere.
    std::size_t meshes = 0;
    std::size_t spheres = 0;
    for (const ui::BattleUnit& unit : units_) {
        meshes += unit.mesh != nullptr && !unit.mesh->triangles.empty() ? 1U : 0U;
        spheres += unit.sphere_radius > 0.0F ? 1U : 0U;
    }
    // #6992: the pick volumes by entity and content type (a land structure is a pad or a pre-built building, so a case can
    // find the entity to click), capped so a large battle does not flood the report.
    output << ", \"pickable\": [";
    for (std::size_t index = 0; index < units_.size() && index < 1024; ++index) {
        const ui::BattleUnit& unit = units_[index];
        output << (index ? ", " : "") << "{\"entity\": " << unit.entity << ", \"type\": "
               << json(live_ ? live_->unit_type_name(unit.type) : std::string{}) << ", \"own\": " << (unit.own ? "true" : "false")
               << ", \"selectable\": " << (unit.selectable ? "true" : "false")
               << ", \"position\": [" << unit.position[0] << ", " << unit.position[1] << ", " << unit.position[2] << "]}";
    }
    output << "]";
    output << ", \"pick_meshes\": " << meshes << ", \"pick_spheres\": " << spheres << ", \"double_click_candidates\": [";
    for (std::size_t click = 0; click < double_click_candidates_.size(); ++click) {
        output << (click ? ", " : "") << "[";
        const auto& candidates = double_click_candidates_[click];
        for (std::size_t index = 0; index < candidates.size(); ++index) {
            const PickCandidate& candidate = candidates[index];
            const auto number = [](const std::optional<float> value) {
                return value ? std::to_string(*value) : std::string("null");
            };
            output << (index ? ", " : "") << "{\"entity\": " << candidate.entity << ", \"part\": "
                   << (candidate.part == sim::invalid_entity_id ? std::string("null") : std::to_string(candidate.part))
                   << ", \"contact_z\": " << number(candidate.contact_z) << ", \"volume\": "
                   << (candidate.volume != nullptr ? json(candidate.volume) : std::string("null"))
                   << ", \"box_z\": " << number(candidate.box_z) << "}";
        }
        output << "]";
    }
    output << "], \"selected\": [";
    for (std::size_t index = 0; index < selection_.units().size(); ++index) {
        output << (index ? ", " : "") << selection_.units()[index];
    }
    output << "], \"groups\": {";
    bool first = true;
    for (std::size_t group = 0; group < ui::control_group_count; ++group) {
        if (selection_.group(group).empty()) continue;
        output << (first ? "" : ", ") << "\"" << group << "\": [";
        first = false;
        for (std::size_t index = 0; index < selection_.group(group).size(); ++index) {
            output << (index ? ", " : "") << selection_.group(group)[index];
        }
        output << "]";
    }
    output << "}, \"orders\": " << orders_ << ", \"hardpoint_orders\": " << hardpoint_orders_
           << ", \"refused\": " << refused_ << ", \"boxes\": " << boxes_
           << ", \"camera_focuses\": " << focuses_ << ", \"camera_follow_moves\": " << follow_moves_
           << ", \"tether_active\": " << (tether_.active() ? "true" : "false") << ", \"tether_focuses\": " << tether_focuses_
           << ", \"tether_end\": " << static_cast<int>(tether_.last_end()) << ", \"tether_samples\": [";
    for (std::size_t index = 0; index < tether_samples_.size(); ++index) {
        const TetherSample& sample = tether_samples_[index];
        output << (index ? ", " : "") << "{\"tick\": " << sample.tick << ", \"unit\": [" << sample.unit[0] << ", " << sample.unit[1]
               << "], \"drawn_target\": ";
        if (sample.drawn_target) {
            output << "[" << (*sample.drawn_target)[0] << ", " << (*sample.drawn_target)[1] << ", " << (*sample.drawn_target)[2] << "]";
        } else {
            output << "null";
        }
        output << ", \"ended\": " << sample.ended << "}";
    }
    output << "], \"scripted_fired\": " << scripted_fired_
           << ", \"compass_drawn\": " << (compass_drawn_ ? "true" : "false")
           << ", \"compass_frames\": " << compass_frames_
           << ", \"acceptance_attempts\": [";
    for (std::size_t index = 0; index < acceptance_attempts_.size(); ++index) {
        const auto& attempt = acceptance_attempts_[index];
        output << (index ? "," : "") << "{\"tick\":" << attempt.tick << ",\"stage\":" << attempt.stage
            << ",\"result\":" << json(attempt.result) << ",\"candidates\":" << attempt.candidates << '}';
    }
    output << "], \"overview\": " << json(space.live_camera_overview()) << ", \"scripted_points\": [";
    for (std::size_t index = 0; index < scripted_points_.size(); ++index) {
        const ScriptedPoint& point = scripted_points_[index];
        output << (index ? ", " : "") << "{\"kind\": " << json(point.kind) << ", \"tick\": " << point.tick
               << ", \"at\": [" << point.at[0] << ", " << point.at[1] << "]";
        if (point.to) output << ", \"to\": [" << (*point.to)[0] << ", " << (*point.to)[1] << "]";
        output << "}";
    }
    output << "], \"overview_samples\": [";
    for (std::size_t index = 0; index < overview_samples_.size(); ++index) {
        const OverviewSample& sample = overview_samples_[index];
        output << (index ? ", " : "") << "{\"tick\": " << sample.tick
               << ", \"level\": " << json(sample.level) << ", \"circles\": " << sample.drawn.circles
               << ", \"health_bars\": " << sample.drawn.health_bars << ", \"shield_bars\": " << sample.drawn.shield_bars
               << ", \"icons\": " << sample.drawn.icons << ", \"reticles\": " << sample.drawn.reticles
               << ", \"hud\": " << sample.hud << '}';
    }
    output << "], \"log\": [";
    for (std::size_t index = 0; index < log_.size(); ++index) output << (index ? ", " : "") << json(log_[index]);
    output << "], \"camera_samples\": [";
    const auto vector = [&output](const std::array<float, 3>& value) {
        output << "[" << value[0] << ", " << value[1] << ", " << value[2] << "]";
    };
    for (std::size_t index = 0; index < camera_samples_.size(); ++index) {
        const CameraSample& sample = camera_samples_[index];
        output << (index ? ", " : "") << "{\"label\": " << json(sample.label) << ", \"eye\": ";
        vector(sample.frame.eye);
        output << ", \"target\": ";
        vector(sample.frame.target);
        if (sample.label.starts_with("scripted wheel ")) {
            output << ", \"vertical_fov_degrees\": " << sample.frame.vertical_fov_degrees;
        }
        output << "}";
    }
    // #425: the cards the HUD draws for the selection, and the card clicks taken.
    output << "], \"unit_cards\": {\"slots\": " << card_slots_ << ", \"clicks\": " << card_clicks_
           << ", \"groups\": " << card_layout_.groups << ", \"cards\": [";
    for (std::size_t index = 0; index < card_layout_.cards.size(); ++index) {
        const ui::UnitCard& card = card_layout_.cards[index];
        const ui::CardUnit& unit = card_units_[card.unit];
        output << (index ? ", " : "") << "{\"slot\": " << card.slot << ", \"unit\": " << unit.id
               << ", \"type\": " << json(unit.type) << ", \"squadron\": " << (unit.squadron ? "true" : "false")
               << ", \"ability\": " << card.ability << ", \"count\": " << card.count
               << ", \"stacked\": " << (card.stacked ? "true" : "false") << ", \"health_level\": " << card.health_level
               << ", \"shield\": ";
        if (card.shield) output << *card.shield;
        else output << "null";
        output << ", \"members\": [";
        for (std::size_t member = 0; member < unit.members.size(); ++member) {
            output << (member ? ", " : "") << unit.members[member];
        }
        output << "]}";
    }
    output << "], \"borders\": [";
    constexpr std::array<const char*, 4> pieces{"full", "left", "centre", "right"};
    for (std::size_t index = 0; index < card_layout_.borders.size(); ++index) {
        const ui::CardBorder& border = card_layout_.borders[index];
        output << (index ? ", " : "") << "{\"column\": " << border.column << ", \"piece\": \""
               << pieces[static_cast<std::size_t>(border.piece)] << "\"}";
    }
    output << "]}";
    // #454: the ability buttons the HUD draws, and the requests the buttons and keys made.
    output << ", \"ability_bar\": {\"requests\": " << ability_requests_ << ", \"hotkeys\": " << ability_hotkeys_
           << ", \"targeted\": " << ability_targeted_ << ", \"target_cancels\": " << ability_target_cancels_
           << ", \"targeting\": " << (ability_target_ ? "true" : "false")
           << ", \"demo\": " << (ability_demo_ ? "true" : "false") << ", \"buttons\": [";
    for (std::size_t index = 0; index < ability_bar_.buttons.size(); ++index) {
        const ui::AbilityButton& button = ability_bar_.buttons[index];
        output << (index ? ", " : "") << "{\"component\": " << button.component << ", \"ability\": "
               << json(std::string(ui::ability_name(button.ability))) << ", \"units\": " << button.units.size() << "}";
    }
    output << "]}";
    // #530: the station's build buttons while it is the production object, and the clicks.
    const auto producer = production_station();
    output << ", \"production\": {\"station\": " << (producer ? std::to_string(*producer) : "null")
           << ", \"pad\": " << (pad_palette_.entity() ? "true" : "false")
           << ", \"clicks\": " << build_clicks_ << ", \"buys\": " << buys_ << ", \"placing\": "
           << (placing_ ? std::to_string(*placing_) : "null") << ", \"held\": " << (placement_held_ ? "true" : "false")
           << ", \"placements\": " << placements_
           << ", \"placements_cancelled\": " << placements_cancelled_ << ", \"buttons\": [";
    for (std::size_t index = 0; index < build_buttons_.size(); ++index) {
        const ui::BuildButton& button = build_buttons_[index];
        output << (index ? ", " : "") << "{\"slot\": " << button.slot << ", \"type\": " << button.type << ", \"price\": "
               << button.price << ", \"enabled\": " << (button.enabled ? "true" : "false") << ", \"state\": "
               << static_cast<int>(button.state);
        if (button.option < build_diagnostics_.size()) {
            const BuildDiagnostic& why = build_diagnostics_[button.option];
            output << ", \"available\": " << (why.available ? "true" : "false") << ", \"visible\": "
                   << (why.visible ? "true" : "false") << ", \"menu_enabled\": " << (why.enabled ? "true" : "false")
                   << ", \"kind\": " << static_cast<int>(why.kind) << ", \"queue\": " << static_cast<int>(why.queue)
                   << ", \"limits\": [" << why.limits[0] << ", " << why.limits[1] << ", " << why.limits[2] << ", "
                   << why.limits[3] << "], \"prerequisites\": " << why.prerequisites;
        }
        output << "}";
    }
    output << "]}";
    output << ", \"hovered\": ";
    if (hovered_ && *hovered_ < units_.size()) {
        const ui::BattleUnit& unit = units_[*hovered_];
        output << (unit.part != sim::invalid_entity_id ? unit.part : unit.entity);
    } else {
        output << "null";
    }
    output << ", \"hovered_icon\": ";
    if (hovered_icon_) output << *hovered_icon_;
    else output << "null";
    output << "},\n";
    world_ui_->write_report(output);
}

} // namespace eawr::presentation::godot_backend
