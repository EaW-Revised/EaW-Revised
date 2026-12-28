#include "land_overlay_view.hpp"
#include "live_session_view.hpp"

#include <array>
#include <vector>

namespace eawr::presentation::godot_backend {
namespace {

using godot::Color;
using godot::Vector3;
using sim::tactical::LandOverlayPoint;
using sim::tactical::LandOverlaySquadState;

constexpr float lift = 1.5F; // above the ground, world units

struct Lines {
    std::vector<Vector3> positions;
    std::vector<Color> colours;
    const sim::tactical::LandTerrain* terrain{};

    Vector3 at(const LandOverlayPoint& p) const {
        double z = 0.0;
        if (const auto height = terrain->height_at(
                sim::math::Fixed::from_raw(static_cast<std::int64_t>(p.x * sim::math::Fixed::scale)),
                sim::math::Fixed::from_raw(static_cast<std::int64_t>(p.y * sim::math::Fixed::scale))))
            z = static_cast<double>(height->raw()) / static_cast<double>(sim::math::Fixed::scale);
        // Render basis (x, z, -y).
        return Vector3(static_cast<float>(p.x), static_cast<float>(z) + lift, static_cast<float>(-p.y));
    }
    void segment(const LandOverlayPoint& a, const LandOverlayPoint& b, const Color& colour) {
        positions.push_back(at(a)); positions.push_back(at(b));
        colours.push_back(colour); colours.push_back(colour);
    }
    void cross(const LandOverlayPoint& c, double arm, const Color& colour) {
        segment({c.x - arm, c.y - arm}, {c.x + arm, c.y + arm}, colour);
        segment({c.x - arm, c.y + arm}, {c.x + arm, c.y - arm}, colour);
    }
    void dot(const LandOverlayPoint& c, double r, const Color& colour) {
        segment({c.x - r, c.y}, {c.x + r, c.y}, colour);
        segment({c.x, c.y - r}, {c.x, c.y + r}, colour);
    }
};

Color colour_of(LandOverlaySquadState state) {
    switch (state) {
    case LandOverlaySquadState::turning: return Color(1.0F, 0.9F, 0.1F);  // yellow
    case LandOverlaySquadState::yielded: return Color(1.0F, 0.5F, 0.0F);  // orange
    case LandOverlaySquadState::lagging: return Color(1.0F, 0.1F, 0.8F);  // magenta: parent slowed for a lagging member
    case LandOverlaySquadState::moving: return Color(0.2F, 1.0F, 0.3F);   // green
    case LandOverlaySquadState::idle: break;
    }
    return Color(0.7F, 0.7F, 0.7F);
}

} // namespace

LandOverlayView::LandOverlayView(godot::Node3D& host) : mesh_(host, DebugDrawMesh::Kind::lines) {}

void LandOverlayView::set_shown(bool shown) {
    shown_ = shown;
    drawn_tick_ = ~std::uint64_t{0};
    if (!shown_) mesh_.release();
}

void LandOverlayView::frame(const sim::tactical::LandOverlayData* data, const sim::tactical::LandTerrain& terrain,
                            const LiveSessionView& live) {
    if (!shown_ || data == nullptr || data->tick == drawn_tick_ || !mesh_.ready()) return;
    drawn_tick_ = data->tick;
    Lines lines;
    lines.terrain = &terrain;
    for (const auto& squad : data->squads) {
        // Seeing a member does not give the observer its orders or path through fog.
        if (!live.reveal_all()) {
            const auto* root = live.snapshot_index().instance(squad.object);
            if (!root || root->owner != live.local_player()) continue;
        }
        const Color colour = colour_of(squad.state);
        for (std::size_t n = 1; n < squad.path.size(); ++n) {
            // Walked segments dim, the leg being walked and the rest of the path at full colour.
            const bool ahead = n >= squad.next_node;
            lines.segment(squad.path[n - 1], squad.path[n], ahead ? colour : Color(colour.r * 0.35F, colour.g * 0.35F, colour.b * 0.35F));
        }
        if (squad.has_order) {
            lines.cross(squad.order_target, 4.0, Color(1.0F, 1.0F, 1.0F));
            if (squad.next_node < squad.path.size()) {
                lines.dot(squad.path[squad.next_node], 2.0, colour);                      // the current next node
                lines.segment(squad.position, squad.path[squad.next_node], colour);       // parent to next node
            }
            for (std::size_t n = squad.next_node + 1; n < squad.path.size(); ++n) lines.dot(squad.path[n], 0.8, colour);
        }
        lines.cross(squad.position, 1.5, colour);
        for (const auto& member : squad.members) {
            lines.dot(member.slot_target, 1.0, colour);
            lines.segment(member.position, member.slot_target, Color(colour.r * 0.6F, colour.g * 0.6F, colour.b * 0.6F));
        }
    }
    mesh_.upload(lines.positions, lines.colours);
}

} // namespace eawr::presentation::godot_backend
