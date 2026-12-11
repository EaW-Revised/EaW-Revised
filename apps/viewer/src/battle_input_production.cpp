#include "battle_input.hpp"

#include "eawr/presentation/ui/command_sink.hpp"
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
std::optional<sim::math::Vec3> plane_point(const std::optional<ui::Vec3f>& point) {
    if (!point) return std::nullopt;
    const auto x = scene::fixed_from_binary32((*point)[0]);
    const auto y = scene::fixed_from_binary32((*point)[1]);
    if (!x || !y) return std::nullopt;
    return sim::math::Vec3{x.value(), y.value(), {}};
}
} // namespace

bool BattleInput::build_click(const std::size_t slot, LiveSessionView& live) {
    refresh_cards(live);
    ++build_clicks_;
    if (pad_palette_.entity()) {
        const auto request = pad_palette_.click(slot, build_buttons_);
        selection_.replace({});
        cards_snapshot_.reset();
        refresh_cards(live);
        const bool issued = request && live.buy(request->first, request->second);
        if (issued) ++buys_;
        note("pad build " + std::to_string(slot) + (issued ? ": dispatched" : ": disabled"));
        return issued;
    }
    if (!production_station_) return false;
    const auto found = std::find_if(build_buttons_.begin(), build_buttons_.end(),
        [slot](const ui::BuildButton& button) { return button.slot == slot; });
    if (found == build_buttons_.end() || !found->enabled) {
        note("build " + std::to_string(slot) + ": disabled");
        return false;
    }
    const bool issued = live.buy(*production_station_, found->type);
    if (issued) ++buys_;
    note("build " + std::to_string(slot) + ": " + (issued ? "buy " : "refused ") + std::to_string(found->type));
    return issued;
}

void BattleInput::placement_right(const std::array<float, 2> point, const bool pressed, LiveSessionView& live) {
    pointer_ = point;
    if (pressed) {
        right_start_ = point;
        right_held_seconds_ = 0.0;
        right_double_click_ = false;
        right_press_ray_.reset();
        right_press_on_selected_ = false;
        right_press_allows_compass_ = false;
        hide_compass();
    } else if (ui::right_click_reaches_battle(surface_at(point))) {
        right_release(point, {}, live);
    } else {
        right_start_.reset();
    }
}

void BattleInput::cancel_placement(LiveSessionView& live) {
    pool_drag_ = false;
    if (!placing_) return;
    live.reinforcement_feedback(LiveSessionView::ReinforcementFeedback::Kind::cancelled, *placing_);
    placing_.reset();
    placement_held_ = false;
    ++placements_cancelled_;
    note("reinforce placement cancelled");
}

void BattleInput::begin_placement(const sim::tactical::TypeId type, LiveSessionView& live) {
    if (live.view_only()) return; // #8182: a watched battle places no reinforcement
    if (placing_) return; // WR-11: only one active drag
    const auto* ledger = live.local_economy();
    if (!live.reinforcement_allowed() || !ledger
        || std::find(ledger->pool.begin(), ledger->pool.end(), type) == ledger->pool.end()) return;
    cancel_special_target("reinforcement placement");
    beacon_gate_.cancel();
    cancel_ability_target("reinforcement placement");
    if (auto* orders = live.order_input()) orders->cancel_mode();
    placing_ = type;
    placement_held_ = false;
    pool_drag_ = true;
    live.reinforcement_feedback(LiveSessionView::ReinforcementFeedback::Kind::placement, type);
    note("reinforce placing " + std::to_string(type));
}

bool BattleInput::deploy_placement(const std::array<float, 2> at, const sim::tactical::TypeId type, LiveSessionView& live) {
    const auto placing_ray = ray(at[0], at[1]);
    const auto point = placing_ray ? ground_point(*placing_ray) : std::nullopt;
    const auto target = plane_point(point);
    if (!target) {
        note("reinforce " + std::to_string(type) + ": no plane point");
        return false;
    }
    const bool issued = live.reinforce(type, *target);
    if (issued) ++placements_;
    char where[96];
    std::snprintf(where, sizeof(where), "%.9g,%.9g,0", static_cast<double>((*point)[0]), static_cast<double>((*point)[1]));
    note("reinforce " + std::to_string(type) + (issued ? " @" : " refused @") + std::string(where));
    return issued;
}

std::optional<sim::math::Vec3> BattleInput::placement_point() const {
    if (!placing_) return std::nullopt;
    if (!hover_point_) return std::nullopt;
    const auto x = scene::fixed_from_binary32((*hover_point_)[0]);
    const auto y = scene::fixed_from_binary32((*hover_point_)[1]);
    if (!x || !y) return std::nullopt;
    return sim::math::Vec3{x.value(), y.value(), {}};
}

std::optional<sim::math::Vec3> BattleInput::cursor_point() const { return plane_point(hover_point_); }

std::optional<sim::math::Vec3> BattleInput::view_centre_point() const {
    const auto centre = ray(viewport_[0] * 0.5F, viewport_[1] * 0.5F);
    return plane_point(centre ? ground_point(*centre) : std::nullopt);
}

} // namespace eawr::presentation::godot_backend
