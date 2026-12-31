#include "battle_input.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/sim/tactical/fog_cells.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/presentation/ui/hud_shell.hpp"

#include <algorithm>

namespace eawr::presentation::godot_backend {

// HCB-46a: both buttons target terrain without inspecting the selection. Only a
// published ready row can arm one, including when a faction has no support type.
ui::SpecialWeaponButton BattleInput::strike_button(const LiveSessionView& live, const sim::tactical::LandStrikeKind kind) const {
    ui::SpecialWeaponButton view;
    const auto& snapshot = live.battle_frame().latest;
    if (!snapshot || live.view_only() || live.phase() != LiveSessionView::Phase::running) return view;
    for (const auto& row : snapshot->land_strikes()) {
        if (row.player != live.local_player() || row.kind != kind) continue;
        ui::TacticalIntent request;
        request.verb = ui::TacticalVerb::land_strike;
        request.strike = kind;
        view.permitted = true;
        view.targeting = strike_target_ == kind;
        if (row.charged) view.readiness = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
        view.availability = row.ready && !live.command_pending(request)
            ? ui::SpecialWeaponAvailability::ready : ui::SpecialWeaponAvailability::unavailable;
        break;
    }
    return view;
}

bool BattleInput::strike_click(LiveSessionView& live, const sim::tactical::LandStrikeKind kind) {
    if (strike_target_ == kind) { cancel_special_target("same button"); return true; }
    if (!strike_button(live, kind).enabled()) return false;
    cancel_ability_target("land strike");
    if (placing_) cancel_placement(live);
    if (auto* orders = live.order_input()) orders->cancel_mode();
    cancel();
    strike_target_ = kind;
    note("land strike: pick a point");
    return true;
}

std::optional<BattleInput::StrikePoint> BattleInput::strike_point(const std::array<float, 2> at,
    const LiveSessionView& live) const {
    const auto& frame = live.battle_frame();
    if (!strike_target_ || !frame.latest || surface_at(at) != ui::DropSurface::world) return std::nullopt;
    const auto aim = ray(at[0], at[1]);
    const auto ground = aim ? ground_point(*aim) : std::nullopt;
    if (!ground) return std::nullopt;
    const auto x = scene::fixed_from_binary32((*ground)[0]);
    const auto y = scene::fixed_from_binary32((*ground)[1]);
    const auto z = scene::fixed_from_binary32((*ground)[2]);
    if (!x || !y || !z) return std::nullopt;
    const sim::math::Vec3 point{x.value(), y.value(), z.value()};
    // LC-62/63/65: the reveal switch affects drawing only. LBS-06 includes allied domes.
    const bool clear = (!frame.fog || frame.fog->revealed_all || sim::tactical::fog_point_revealed(frame.fog->rules, frame.fog->values, point))
        && std::none_of(frame.latest->land_base_shields().begin(), frame.latest->land_base_shields().end(),
            [&](const auto& shield) { return shield.covers(point); })
        && !live.land_strike_prevented({*strike_target_, point});
    return StrikePoint{point, clear};
}

ui::SpecialWeaponButton BattleInput::special_weapon_button(const LiveSessionView& live) const {
    if (live.options().land) return strike_button(live, sim::tactical::LandStrikeKind::bombing_run);
    ui::SpecialWeaponButton view;
    const auto& snapshot = live.battle_frame().latest;
    const auto* economy = live.local_economy();
    if (!snapshot || !live.combat()) return view;
    const bool running = live.phase() == LiveSessionView::Phase::running;
    view.permitted = economy && economy->special_weapons_enabled;
    // WSW-28: setup/permission removal clears the button binding and its readiness.
    if (!running || !view.permitted) return view;
    // WSW-28: own planetary identity, otherwise the first allied station's manual gun.
    for (const auto& instance : snapshot->instances()) {
        if (!instance.planetary_weapon || instance.owner != live.local_player()) continue;
        view.source = instance.entity_id;
        view.target_action = instance.planetary_weapon->target_action;
        view.readiness = instance.planetary_weapon->readiness;
        view.pulses_left = instance.planetary_weapon->state.pulses_left;
        break;
    }
    if (!view.source && ui::hud_faction_from(live.local_faction()) == ui::HudFaction::underworld)
        for (const auto& instance : snapshot->instances()) {
        if (!live.is_ally_of_local(instance.owner)) continue;
        const auto* profile = live.combat()->find(instance.type_id);
        if (!profile || !profile->star_base) continue;
        view.source = instance.entity_id;
        const auto weapon = std::find_if(profile->weapons.begin(), profile->weapons.end(),
            [](const auto& gun) { return gun.requires_manual_target; });
        if (weapon == profile->weapons.end()) break;
        const bool intact = !instance.manual_weapons.empty() && instance.manual_weapons.front().available;
        if (intact) {
            view.readiness = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
            for (const auto& [player, clock] : snapshot->manual_clocks())
                if (player == live.local_player()) view.readiness = sim::tactical::manual_readiness(clock, snapshot->completed_tick());
        }
        break;
    }
    ui::TacticalIntent pending; pending.verb = ui::TacticalVerb::special_fire; pending.units = {view.source};
    if (live.command_pending(pending)) view.readiness = {};
    view.availability = ui::special_weapon_availability(running, view.source != 0, view.permitted, view.readiness);
    view.targeting = special_target_source_ && *special_target_source_ == view.source;
    return view;
}

bool BattleInput::special_weapon_click(LiveSessionView& live) {
    if (special_target_source_) { cancel_special_target("same button"); return true; }
    const auto button = special_weapon_button(live);
    if (!button.enabled()) { negative_feedback(); return false; }
    beacon_gate_.cancel();
    cancel_ability_target("special weapon");
    if (placing_) cancel_placement(live);
    if (auto* orders = live.order_input()) orders->cancel_mode();
    special_target_source_ = button.source;
    note("special weapon: pick a target");
    return true;
}

ui::SuperweaponSwitchView BattleInput::superweapon_switch(const LiveSessionView& live, const ui::SuperweaponSwitchArt art) {
    const auto& snapshot = live.battle_frame().latest;
    if (!snapshot || live.phase() != LiveSessionView::Phase::running) return {};
    ui::SuperweaponSwitchInput input;
    input.rows = snapshot->tsw_views();
    input.local_player = live.local_player();
    input.completed_tick = snapshot->completed_tick();
    input.fired = ds_fired_;
    input.art = art;
    auto view = ui::superweapon_switch_view(input);
    // The sequence running (a script, or another seat's click) latches the lever for the rest of the battle.
    ui::superweapon_switch_observe(ds_fired_, view, input.completed_tick);
    if (ds_fired_ != input.fired) {
        input.fired = ds_fired_;
        view = ui::superweapon_switch_view(input);
    }
    return view;
}

bool BattleInput::superweapon_click(LiveSessionView& live, const ui::SuperweaponSwitchArt art) {
    const auto view = superweapon_switch(live, art);
    const auto click = ui::superweapon_switch_click(view);
    if (click.feedback == ui::SuperweaponSwitchFeedback::none) return false; // hidden, disabled or not ours: retail does nothing
    if (click.send && live.superweapon_request(click.unit, click.stage)) {
        // No latch here: a request that is only queued can still be refused by the simulation at execution, and that must
        // leave the switch usable. The lever goes down on the first snapshot that shows the sequence running
        // (superweapon_switch_observe, one tick later). Retail latches on any click: fidelity list in the behaviour note.
        Acknowledgement ack;
        if (const auto* instance = live.snapshot_index().instance(click.unit)) ack.tsw_press = instance->type_id;
        acknowledgements_.push_back(std::move(ack));
        ++orders_;
        note("super weapon switch: power-up requested for " + std::to_string(click.unit));
        return true;
    }
    ++refused_;
    negative_feedback();
    return false;
}

void BattleInput::cancel_special_target(const char* why) {
    if (!special_target_source_ && !strike_target_) return;
    strike_target_.reset();
    special_target_source_.reset();
    ++special_cancels_;
    note(std::string("special weapon targeting cancelled: ") + why);
}

bool BattleInput::ability_filter_admits(const sim::EntityId target, const LiveSessionView& live) const {
    if (!ability_target_ || live.tables() == nullptr) return true;
    const auto* victim = live.snapshot_index().instance(target);
    if (victim == nullptr) return true;
    const auto state = ui::ability_target_state(*victim, live.combat(), live.motion());
    const auto& types = live.tables()->units;
    bool resolved = false;
    for (const auto entity : ability_target_->units) {
        const auto* source = live.snapshot_index().instance(entity);
        if (source == nullptr) continue;
        const auto type = std::find_if(types.begin(), types.end(),
            [&](const auto& unit) { return battle::type_id(unit.id) == source->type_id; });
        if (type == types.end()) continue;
        resolved = true;
        // A squadron's container holds its team handlers (AB-60); any aiming unit that admits the target is enough.
        if (ui::ability_target_admitted(type->special_abilities, ability_target_->ability, state)
            && ui::ability_target_admitted(type->team_special_abilities, ability_target_->ability, state))
            return true;
    }
    return !resolved;
}

bool BattleInput::special_target_valid(const sim::EntityId target, const LiveSessionView& live) const {
    if (!special_target_source_) return false;
    const auto button = special_weapon_button(live);
    if (!button.enabled() || button.source != *special_target_source_) return false;
    const auto* source = live.snapshot_index().instance(button.source);
    const auto* victim = live.snapshot_index().instance(target);
    if (!source || !victim || !live.combat()) return false;
    const auto& snapshot = live.battle_frame().latest;
    const auto admitted = sim::tactical::manual_special_fire_admission(*snapshot, button.source, target, false);
    return admitted && admitted.value().has_value();
}
} // namespace eawr::presentation::godot_backend
