// The console's draw-only overlays of a battle (#12420): `collision` and `navmesh`. Both read copies the live session hands out;
// nothing here reaches the simulation, a replay or a save.
#include "map_mode_types.hpp"

#include <algorithm>
#include <sstream>

namespace eawr::presentation::godot_backend {

namespace {

sim::tactical::CollisionOverlayFilter filter_of(const presentation::console::CollisionDraw& draw) {
    return {draw.hull, draw.route, draw.parking};
}

} // namespace

bool MapMode::State::set_collision_draw(const presentation::console::CollisionDraw& draw) {
    if (!live_session || pointer_host == nullptr) return false;
    collision_draw = draw;
    // A new view has drawn no tick yet, so the next frame draws the new choice even in a paused battle.
    collision_overlay = draw.any() ? std::make_unique<CollisionOverlayView>(*pointer_host) : nullptr;
    return true;
}

std::optional<std::string> MapMode::State::set_navmesh_draw(const presentation::console::NavmeshDraw& draw) {
    if (!draw.shown) { nav_draw = draw; nav_overlay.reset(); return std::string{}; }
    const auto terrain = live_session ? live_session->land_terrain() : nullptr;
    if (terrain == nullptr || pointer_host == nullptr) return std::nullopt;
    std::optional<sim::tactical::LandNavLayer> layer;
    if (draw.follow) {
        follow_nav_selection(true);
        layer = nav_last_selected;
    } else if (draw.unit != 0) {
        layer = live_session->land_nav_layer(draw.unit);
    } else if (const auto mask = terrain->movement_mask(draw.layer)) {
        layer = {*mask, draw.radius};
    }
    if (!layer && !draw.follow) return std::nullopt;
    nav_draw = draw;
    nav_layer = layer;
    nav_overlay = std::make_unique<LandNavOverlayView>(*pointer_host);
    if (!layer || (!draw.follow && draw.unit == 0)) return draw.layer;
    // A unit knows its class as a mask; classes that admit the same ground share one.
    std::string names;
    for (const auto& authored : terrain->movement_masks())
        if (authored.bits == layer->mask) names += (names.empty() ? "" : " / ") + authored.name;
    return names;
}

void MapMode::State::follow_nav_selection(const bool wait) {
    if (!battle || battle->selection() == nav_selection) return;
    // A busy session answers a later frame.
    if (live_session->follow_land_nav_layer(battle->selection(), wait, nav_last_selected)) nav_selection = battle->selection();
}

void MapMode::State::sync_debug_draw() {
    if (!live_session) return;
    const auto terrain = live_session->land_terrain();
    if (collision_overlay)
        if (const auto data = live_session->collision_overlay(filter_of(collision_draw), collision_overlay->drawn_tick()))
            collision_overlay->frame(*data, terrain.get(), *live_session);
    if (!terrain) return;
    follow_nav_selection(false);
    if (!nav_overlay) return;
    if (nav_draw.follow && nav_layer != nav_last_selected) {
        nav_layer = nav_last_selected;
        nav_overlay->redraw();
    }
    if (nav_layer)
        if (const auto data = live_session->land_nav_overlay(*nav_layer, nav_overlay->drawn_revision()))
            nav_overlay->frame(*data, *terrain);
}

std::string MapMode::State::debug_draw_json() const {
    using Use = sim::tactical::CollisionOverlayUse;
    using Cell = sim::tactical::LandNavCell;
    std::ostringstream out;
    out << "{\"collision\": ";
    if (collision_overlay) {
        const auto& drawn = collision_overlay->drawn();
        const auto count = [&](const Use use) { const auto at = drawn.find(use); return at == drawn.end() ? std::size_t{0} : at->second; };
        out << "{\"tick\": " << collision_overlay->drawn_tick().value_or(0) << ", \"hull\": " << count(Use::hull)
            << ", \"hardpoint\": " << count(Use::hardpoint) << ", \"grown\": " << count(Use::grown)
            << ", \"route\": " << count(Use::route) << ", \"extents\": " << count(Use::extents)
            << ", \"blocked\": " << count(Use::blocked) << ", \"parking\": " << count(Use::parking) << '}';
    } else {
        out << "null";
    }
    out << ", \"navmesh\": ";
    if (nav_overlay && nav_layer) {
        const auto& drawn = nav_overlay->drawn();
        const auto count = [&](const Cell cell) { const auto at = drawn.find(cell); return at == drawn.end() ? std::size_t{0} : at->second; };
        out << "{\"mask\": " << nav_layer->mask << ", \"radius\": "
            << static_cast<double>(nav_layer->radius.raw()) / static_cast<double>(sim::math::Fixed::scale)
            << ", \"revision\": " << nav_overlay->drawn_revision().value_or(0) << ", \"open\": " << count(Cell::open)
            << ", \"tight\": " << count(Cell::tight) << ", \"object\": " << count(Cell::object)
            << ", \"terrain\": " << count(Cell::terrain) << '}';
    } else {
        out << "null";
    }
    out << '}';
    return out.str();
}

} // namespace eawr::presentation::godot_backend
