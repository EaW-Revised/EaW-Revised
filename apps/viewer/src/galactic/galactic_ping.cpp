#include "eawr/core/perf_diag/feed_writer.hpp"
#include "../frame_diag.hpp"
#include "../camera_input.hpp"
#include "../root_resize_settle.hpp"
#include "../match_chat_overlay.hpp"
#include "../key_map_input.hpp"
#include "eawr/net/match_chat_hub.hpp"
#include "eawr/presentation/ui/ping_arrow.hpp"
#include "eawr/presentation/ui/flash_wave.hpp"
#include "../edge_pointer.hpp"
#include "../polled_pointer.hpp"
#include "../viewer_load_notes.hpp"
#include "../viewer_profile_arguments.hpp"
#include "../texture_census_journal.hpp"
#include "live_battle_bounty.hpp"
#include "galactic_mode_internal.hpp"
#include "save_dialog_model.hpp"
#include <thread>
#include "galactic_error_log.hpp"
#include "render_profile_viewport.hpp"
#include "capture_viewport.hpp"
#include "viewer_path.hpp"
#include "live_battle_dialog_view.hpp"
#include "galactic_mode_seats.hpp"
#include "galactic_reveal.hpp"
#include "no_fog_option.hpp"
#include "galactic_launch.hpp"
#include "galactic_lobby_backend.hpp"
#include "galaxy_asset_ahead.hpp"
#include "ui/input_routing.hpp"
#include "settings_store.hpp"

#include "eawr/campaign/setup_plan.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/ui/selection.hpp"

#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/theme_db.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cmath>
#include <numbers>
#include <fstream>
#include <limits>
#include <utility>

using namespace godot;

namespace eawr::presentation::godot_backend {

using namespace galactic_detail;

void GalacticMode::State::draw_ping_markers() {
    auto* rendering = RenderingServer::get_singleton();
    if (!rendering || !world_overlays || !galaxy || !content || !marker_catalog || !camera.width || !camera.height) return;
    if (!ping_canvas.is_valid()) {
        ping_canvas = rendering->canvas_item_create();
        rendering->canvas_item_set_parent(ping_canvas, world_overlays->get_canvas_item());
    }
    rendering->canvas_item_clear(ping_canvas);
    rendering->canvas_item_set_visible(ping_canvas, !tactical);
    for (std::size_t i = 0; i < radar_controls.size(); ++i) {
        if (!radar_controls[i]) continue;
        if (!ping_radar_canvas[i].is_valid()) {
            ping_radar_canvas[i] = rendering->canvas_item_create();
            rendering->canvas_item_set_parent(ping_radar_canvas[i], radar_controls[i]->get_canvas_item());
            rendering->canvas_item_set_z_index(ping_radar_canvas[i], galactic_view::ping_radar_z_index);
        }
        rendering->canvas_item_clear(ping_radar_canvas[i]);
        rendering->canvas_item_set_visible(ping_radar_canvas[i], !tactical);
    }
    ping_hits.clear();
    if (tactical) return;
    const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    auto hub = net::ActiveMatchChat::current();
    auto messages = hub ? hub->ping_snapshot() : local_pings;
    if (messages.empty()) { ping_fades.clear(); return; } // the usual frame
    const auto chat = hub ? hub->snapshot() : std::shared_ptr<const net::ChatSnapshot>{};
    const auto rows = options.lan_match ? lan_roster_view(options.lan_match->view()) : std::vector<galactic_view::LanRosterRow>{};
    std::vector<galactic_view::KnownPingObject> planets, fleets;
    for (const auto& planet : galaxy->planets) planets.push_back({planet.id, {planet.position.x, planet.position.y, planet.position.z}});
    for (const auto& fleet : galaxy->fleets) if (fleet.fleet)
        fleets.push_back({fleet.fleet, {fleet.position.x, fleet.position.y, fleet.position.z}});
    const Vector3 eye(camera.eye[0], camera.eye[1], camera.eye[2]);
    const Vector3 forward = (Vector3(camera.target[0], camera.target[1], camera.target[2]) - eye).normalized();
    const Vector3 right = forward.cross(Vector3(0, 1, 0)).normalized();
    const Vector3 up = right.cross(forward);
    const double tangent = std::tan(camera.vertical_fov_degrees * std::numbers::pi_v<double> / 360.0);
    if (!(tangent > 0.0)) return;
    const auto scale = static_cast<double>(camera.height) / presentation::ui::ping_arrow_reference_height;
    std::vector<presentation::ui::PixelRect> occupied;
    if (command_bar && command_bar->is_visible_in_tree()) for (const auto& mesh : command_bar->meshes()) {
        float left = std::numeric_limits<float>::max(), right_edge = std::numeric_limits<float>::lowest();
        float bottom = std::numeric_limits<float>::max(), top = std::numeric_limits<float>::lowest();
        for (const auto& triangle : mesh.triangles) for (const auto& vertex : triangle.vertices) {
            left = std::min(left, vertex.position.x); right_edge = std::max(right_edge, vertex.position.x);
            bottom = std::min(bottom, vertex.position.y); top = std::max(top, vertex.position.y);
        }
        if (right_edge > left && top > bottom)
            occupied.push_back(presentation::ui::shell_to_screen({left, bottom, right_edge - left, top - bottom}, command_bar->placement()));
    }
    const auto free = presentation::ui::ping_free_view({0, 0, static_cast<double>(camera.width), static_cast<double>(camera.height)}, occupied);
    struct Marker { galactic_view::Vec3 point; Color colour; std::string name; float alpha{}; };
    std::vector<Marker> arrows_source;
    std::vector<presentation::ui::PingArrow> arrows;
    std::set<std::tuple<std::uint64_t, std::uint64_t, std::uint64_t>> live_fades;
    const auto font = ThemeDB::get_singleton()->get_fallback_font();
    const auto waveform = presentation::ui::ping_arrow_min_opacity + (1.0F - presentation::ui::ping_arrow_min_opacity)
        * presentation::ui::flash_level(presentation::ui::advance_flash(presentation::ui::flash_period_seconds, now / 1000.0));
    for (const auto& entry : messages) {
        const auto& payload = entry.message.payload;
        if (payload.target == net::MatchPingTarget::battle_attribution || payload.target == net::MatchPingTarget::battle_spectator) continue;
        const auto* faction = galactic_view::affiliation_for_owner(*content, entry.player);
        auto lifetime = ping_lifetime;
        if (faction) {
            auto [cached, inserted] = ping_lifetimes.try_emplace(faction->faction);
            if (inserted) cached->second = galactic_view::galactic_ping_lifetime(*marker_catalog, faction->faction);
            lifetime = cached->second;
        }
        if (!lifetime || entry.received_ms > now || (now - entry.received_ms) / 1000.0 >= *lifetime) continue;
        const auto target = payload.target == net::MatchPingTarget::planet ? galactic_view::GalacticPingTarget::planet
            : payload.target == net::MatchPingTarget::fleet ? galactic_view::GalacticPingTarget::fleet : galactic_view::GalacticPingTarget::hyperlane;
        bool lane_visible = false;
        std::array<double, 3> lane_point{payload.point[0], payload.point[1], payload.point[2]};
        if (target == galactic_view::GalacticPingTarget::hyperlane) {
            const auto route = std::find_if(galaxy->routes.begin(), galaxy->routes.end(), [&](const auto& row) { return row.id == payload.object; });
            if (route != galaxy->routes.end()) {
                const auto a = std::find_if(galaxy->planets.begin(), galaxy->planets.end(), [&](const auto& row) { return row.id == route->from; });
                const auto b = std::find_if(galaxy->planets.begin(), galaxy->planets.end(), [&](const auto& row) { return row.id == route->to; });
                lane_visible = a != galaxy->planets.end() && b != galaxy->planets.end() && route_discovered(*a, *b);
                const Vector3 start(route->a.x, route->a.y, route->a.z), end(route->b.x, route->b.y, route->b.z);
                const Vector3 delta = end - start, requested(payload.point[0], payload.point[1], payload.point[2]);
                const float length = delta.length_squared();
                if (length > 0.0F) {
                    const Vector3 point = start + delta * std::clamp((requested - start).dot(delta) / length, 0.0F, 1.0F);
                    lane_point = {point.x, point.y, point.z};
                } else lane_visible = false;
            }
        }
        const auto point = galactic_view::ping_position(target, payload.object, lane_point, lane_visible, planets, fleets);
        if (!point) continue;
        const auto stamp = std::pair{entry.message.sequence, entry.received_ms};
        const auto heard = ping_heard.find(entry.message.seat);
        if (heard == ping_heard.end() || heard->second != stamp) {
            ping_heard.insert_or_assign(entry.message.seat, stamp);
            if (audio && faction) {
                const auto sound = galactic_view::galactic_ping_sound(*marker_catalog, faction->faction);
                if (!sound.empty()) audio->ui_sound(sound);
            }
        }
        const galactic_view::Vec3 world{static_cast<float>((*point)[0]), static_cast<float>((*point)[1]), static_cast<float>((*point)[2])};
        const auto rendered = galactic_view::render_point(world);
        const Vector3 offset = Vector3(rendered[0], rendered[1], rendered[2]) - eye;
        const double depth = offset.dot(forward);
        const double projection = camera.height / (2.0 * std::max(std::abs(depth), 1.0e-3) * tangent);
        const double direction = depth > camera.near_plane ? 1.0 : -1.0;
        std::array<double, 2> screen{camera.width * 0.5 + direction * offset.dot(right) * projection,
                                     camera.height * 0.5 - direction * offset.dot(up) * projection};
        if (depth <= camera.near_plane) {
            double dx = screen[0] - camera.width * 0.5, dy = screen[1] - camera.height * 0.5;
            const double length = std::hypot(dx, dy);
            if (length > 0.0) { dx /= length; dy /= length; }
            else { dx = 0.0; dy = -1.0; }
            const double distance = std::max(camera.width, camera.height) * presentation::ui::ping_arrow_behind_distance;
            screen = {camera.width * 0.5 + dx * distance, camera.height * 0.5 + dy * distance};
        }
        Color colour(1, 1, 1, waveform);
        std::string name;
        const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& value) { return value.seat.value == entry.seat_id; });
        if (row != rows.end()) {
            colour = Color(row->colour[0] / 255.0F, row->colour[1] / 255.0F, row->colour[2] / 255.0F, waveform);
            name = row->name;
        } else if (faction) colour = Color(faction->secondary.r, faction->secondary.g, faction->secondary.b, waveform);
        if (name.empty() && chat && entry.message.seat < chat->seats.size()) name = chat->seats[entry.message.seat].name;
        if (entry.spectator) name = "[Spec] " + name;
        if (target == galactic_view::GalacticPingTarget::planet) {
            for (std::size_t i = 0; i < radar_controls.size(); ++i) {
                auto* radar = radar_controls[i];
                if (!radar || !ping_radar_canvas[i].is_valid() || !radar->is_visible_in_tree()) continue;
                const auto size = radar->get_size();
                const auto point = galactic_view::world_to_radar(world, size.x, size.y, radar_frame);
                if (!point) continue;
                const Vector2 centre(size.x * 0.5F + point->x, size.y * 0.5F - point->y);
                PackedVector2Array ring;
                for (int n = 0; n <= galactic_view::ping_marker_segments; ++n) {
                    const double angle = 2.0 * std::numbers::pi_v<double> * n / galactic_view::ping_marker_segments;
                    ring.push_back(centre + Vector2(static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle)))
                        * static_cast<float>(galactic_view::ping_radar_radius * scale));
                }
                PackedColorArray white; white.push_back(Color(1, 1, 1, waveform));
                PackedColorArray tint; tint.push_back(colour);
                rendering->canvas_item_add_polyline(ping_radar_canvas[i], ring, white,
                    static_cast<float>(galactic_view::ping_marker_outline * 2 * scale), true);
                rendering->canvas_item_add_polyline(ping_radar_canvas[i], ring, tint,
                    static_cast<float>(galactic_view::ping_marker_outline * scale), true);
            }
        }
        const auto slot = entry.spectator ? (std::uint64_t{1} << 63U) | entry.seat_id : entry.player;
        const auto key = std::tuple{slot, entry.message.sequence, entry.received_ms};
        live_fades.insert(key);
        const auto arrow = presentation::ui::ping_arrow(free, screen, scale);
        auto fade = ping_fades.find(key);
        if (arrow && fade == ping_fades.end()) fade = ping_fades.emplace(key, PingFade{*arrow, 0.0, now / 1000.0}).first;
        if (fade != ping_fades.end()) {
            const double seconds = now / 1000.0;
            const double elapsed = std::max(0.0, seconds - fade->second.seconds);
            fade->second.seconds = seconds;
            if (arrow) {
                fade->second.arrow = *arrow;
                fade->second.alpha = std::min(1.0, fade->second.alpha + elapsed / presentation::ui::ping_arrow_fade_seconds);
            } else fade->second.alpha = std::max(0.0, fade->second.alpha - elapsed / presentation::ui::ping_arrow_fade_seconds);
            if (fade->second.alpha > 0.0) {
                arrows.push_back(fade->second.arrow);
                arrows_source.push_back({world, colour, name, static_cast<float>(fade->second.alpha)});
            }
        }
        if (arrow) {
            continue;
        }
        const Vector2 centre(static_cast<float>(screen[0]), static_cast<float>(screen[1]));
        PackedVector2Array outline;
        const int steps = target == galactic_view::GalacticPingTarget::hyperlane ? 4 : galactic_view::ping_marker_segments;
        for (int i = 0; i <= steps; ++i) {
            const double angle = 2.0 * std::numbers::pi_v<double> * i / steps - std::numbers::pi_v<double> * 0.5;
            outline.push_back(centre + Vector2(static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle)))
                * static_cast<float>(galactic_view::ping_marker_radius * scale));
        }
        PackedColorArray white; white.push_back(Color(1, 1, 1, waveform));
        PackedColorArray tint; tint.push_back(colour);
        rendering->canvas_item_add_polyline(ping_canvas, outline, white, static_cast<float>(galactic_view::ping_marker_outline * 2 * scale), true);
        rendering->canvas_item_add_polyline(ping_canvas, outline, tint, static_cast<float>(galactic_view::ping_marker_outline * scale), true);
        if (target == galactic_view::GalacticPingTarget::planet) {
            const auto label = planet_labels.find(payload.object);
            if (label != planet_labels.end() && label->second && label->second->is_visible_in_tree()) {
                const auto rect = label->second->get_global_rect();
                const float radius = static_cast<float>(galactic_view::ping_label_marker_radius * scale);
                const Vector2 marker(rect.position.x - radius * 2.0F, rect.position.y + rect.size.y * 0.5F);
                PackedVector2Array diamond;
                diamond.push_back(marker + Vector2(0, -radius));
                diamond.push_back(marker + Vector2(radius, 0));
                diamond.push_back(marker + Vector2(0, radius));
                diamond.push_back(marker + Vector2(-radius, 0));
                rendering->canvas_item_add_polygon(ping_canvas, diamond, tint, PackedVector2Array());
            }
        }
    }
    std::erase_if(ping_fades, [&](const auto& entry) { return !live_fades.contains(entry.first); });
    for (const auto& arrow : presentation::ui::stack_ping_arrows(arrows, scale)) {
        const auto& marker = arrows_source[arrow.newest];
        const float pulse = waveform * marker.alpha;
        const Vector2 centre(static_cast<float>(arrow.position[0]), static_cast<float>(arrow.position[1]));
        const Vector2 forward2(static_cast<float>(arrow.direction[0]), static_cast<float>(arrow.direction[1]));
        const Vector2 side(-forward2.y, forward2.x);
        const float length = static_cast<float>(presentation::ui::ping_arrow_half_length * scale);
        const float width = static_cast<float>(presentation::ui::ping_arrow_half_width * scale);
        PackedVector2Array points;
        points.push_back(centre + forward2 * length);
        points.push_back(centre - forward2 * (length * presentation::ui::ping_arrow_tail_fraction) + side * width);
        points.push_back(centre - forward2 * (length * presentation::ui::ping_arrow_notch_fraction));
        points.push_back(centre - forward2 * (length * presentation::ui::ping_arrow_tail_fraction) - side * width);
        Color colour = marker.colour; colour.a = pulse;
        PackedColorArray fill; fill.push_back(colour);
        rendering->canvas_item_add_polygon(ping_canvas, points, fill, PackedVector2Array());
        points.push_back(points[0]);
        PackedColorArray white; white.push_back(Color(1, 1, 1, pulse));
        rendering->canvas_item_add_polyline(ping_canvas, points, white, static_cast<float>(presentation::ui::ping_arrow_outline_width * scale), true);
        std::string name = marker.name;
        if (arrow.count > 1) name += " x" + std::to_string(arrow.count);
        if (font.is_valid() && !name.empty()) {
            const int pixels = std::max(1, static_cast<int>(std::lround(presentation::ui::ping_arrow_font_size * scale)));
            const String label = String::utf8(name.c_str());
            const float label_width = font->get_string_size(label, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels).x;
            const float x = std::clamp(centre.x - label_width * 0.5F, static_cast<float>(free.x),
                static_cast<float>(std::max(free.x, free.right() - label_width)));
            const float y = std::clamp(centre.y + width + pixels, static_cast<float>(free.y + pixels),
                static_cast<float>(std::max(free.y + pixels, free.bottom() - font->get_descent(pixels))));
            font->draw_string_outline(ping_canvas, Vector2(x, y), label, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels,
                std::max(1, static_cast<int>(std::lround(presentation::ui::ping_arrow_outline_width * scale))), Color(0, 0, 0, pulse));
            font->draw_string(ping_canvas, Vector2(x, y), label, HORIZONTAL_ALIGNMENT_LEFT, -1, pixels, Color(1, 1, 1, pulse));
        }
        const float extent = static_cast<float>(presentation::ui::ping_arrow_hit_extent * scale);
        ping_hits.push_back({Rect2(centre - Vector2(extent, extent), Vector2(extent * 2, extent * 2)), marker.point});
    }
}

void GalacticMode::State::place_ping(Vector2 position, const galactic_view::PlanetView* picked) {
    const Vector3 eye(camera.eye[0], camera.eye[1], camera.eye[2]);
    const Vector3 target(camera.target[0], camera.target[1], camera.target[2]);
    const Vector3 forward = (target - eye).normalized();
    const Vector3 right = forward.cross(Vector3(0, 1, 0)).normalized();
    const Vector3 up = right.cross(forward);
    const float tangent = std::tan(camera.vertical_fov_degrees * std::numbers::pi_v<float> / 360.0F);
    const auto project = [&](const galactic_view::Vec3& source) -> std::optional<std::array<double, 3>> {
        const auto point = galactic_view::render_point(source);
        const Vector3 offset = Vector3(point[0], point[1], point[2]) - eye;
        const float depth = offset.dot(forward);
        if (depth <= camera.near_plane || !(tangent > 0.0F)) return std::nullopt;
        const float scale = static_cast<float>(camera.height) / (2.0F * depth * tangent);
        return std::array<double, 3>{camera.width * 0.5 + offset.dot(right) * scale,
            camera.height * 0.5 - offset.dot(up) * scale, depth};
    };
    const double ui_scale = static_cast<double>(camera.height) / presentation::ui::ping_arrow_reference_height;
    std::optional<net::MatchPingPayload> payload;
    double fleet_distance = galactic_view::ping_fleet_pick_radius * ui_scale;
    fleet_distance *= fleet_distance;
    for (const auto& fleet : galaxy->fleets) {
        if (!fleet.fleet) continue;
        const auto screen = project(fleet.position);
        if (!screen) continue;
        const double dx = position.x - (*screen)[0], dy = position.y - (*screen)[1];
        const double distance = dx * dx + dy * dy;
        if (distance >= fleet_distance) continue;
        fleet_distance = distance;
        payload = net::MatchPingPayload{net::MatchPingTarget::fleet, fleet.fleet,
            {fleet.position.x, fleet.position.y, fleet.position.z}};
    }
    if (!payload && picked) payload = net::MatchPingPayload{net::MatchPingTarget::planet, picked->id,
        {picked->position.x, picked->position.y, picked->position.z}};
    if (!payload) {
        std::vector<galactic_view::PingRouteProjection> routes;
        for (const auto& route : galaxy->routes) {
            const auto from = std::find_if(galaxy->planets.begin(), galaxy->planets.end(),
                [&](const auto& planet) { return planet.id == route.from; });
            const auto to = std::find_if(galaxy->planets.begin(), galaxy->planets.end(),
                [&](const auto& planet) { return planet.id == route.to; });
            if (from == galaxy->planets.end() || to == galaxy->planets.end()
                || !route_discovered(*from, *to)) continue;
            const auto a = project(route.a), b = project(route.b);
            if (!a || !b) continue;
            routes.push_back({route.id, {(*a)[0], (*a)[1]}, {(*b)[0], (*b)[1]}, (*a)[2], (*b)[2],
                {route.a.x, route.a.y, route.a.z}, {route.b.x, route.b.y, route.b.z}});
        }
        if (const auto route = galactic_view::pick_ping_route(routes, {position.x, position.y}, ui_scale))
            payload = net::MatchPingPayload{net::MatchPingTarget::hyperlane, route->id,
                {static_cast<float>(route->point[0]), static_cast<float>(route->point[1]), static_cast<float>(route->point[2])}};
    }
    if (payload) {
        bool submitted = false;
        if (auto hub = net::ActiveMatchChat::current()) submitted = hub->submit_ping(*payload);
        else {
            const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
            local_pings = {{{1, 0, *payload}, now, galaxy->local.player, galaxy->local.seat}};
            submitted = true;
        }
        if (submitted) static_cast<void>(ping_gate.place());
    }
}

} // namespace eawr::presentation::godot_backend
