#include "live_session_view.hpp"

#include "eawr/data/xml.hpp"
#include "eawr/presentation/live/land_attack_clips.hpp"
#include "eawr/skirmish/start.hpp"

#include <algorithm>
#include <span>
#include <string>

namespace eawr::presentation::godot_backend {
namespace tactical = sim::tactical;
namespace {
// WLAN-22: SPINMOVE in the retail clip table.
constexpr std::size_t spin_move_clip = 104;
static_assert(animation::clip_type_names[spin_move_clip] == "SPINMOVE");
// Cues older than this many ticks behind the newest motion tick are dropped; audio delivers every presented tick.
constexpr std::uint64_t holster_cue_window = 300;

[[nodiscard]] const tactical::TacticalInstance* find_instance(std::span<const tactical::TacticalInstance> rows,
                                                              const sim::EntityId id) {
    const auto row = std::lower_bound(rows.begin(), rows.end(), id,
        [](const auto& unit, const sim::EntityId key) { return unit.entity_id < key; });
    return row == rows.end() || row->entity_id != id ? nullptr : &*row;
}
} // namespace

const animation::HolsterType* LiveSessionView::land_holster_type(const tactical::TypeId id) {
    if (const auto found = land_holster_type_ids_.find(id); found != land_holster_type_ids_.end()) return found->second;
    const animation::HolsterType* type = nullptr;
    if (tables_ && arrival_slots_.catalog) {
        const auto row = std::find_if(tables_->units.begin(), tables_->units.end(),
            [&](const auto& unit) { return skirmish::type_id(unit.id) == id; });
        if (row != tables_->units.end()) {
            auto found = land_holster_types_.find(row->id);
            if (found == land_holster_types_.end()) {
                animation::HolsterType parsed;
                if (const auto object = arrival_slots_.catalog->resolve_shared(row->id, data::Category::game_object))
                    parsed = animation::holster_type(*object.value());
                found = land_holster_types_.emplace(row->id, std::move(parsed)).first;
            }
            if (found->second.holster) type = &found->second;
        }
    }
    land_holster_type_ids_.emplace(id, type);
    return type;
}

// WLAN-26: the weapon of each HOLSTER_WEAPON member, serviced on every committed motion tick in order.
void LiveSessionView::advance_land_holster(const BattleScene& population, const platform::LiveLandMotion& motion) {
    const auto snapshot = snapshot_at(motion.tick);
    if (!snapshot) return;
    const auto rows = snapshot->instances();
    std::erase_if(land_holster_, [&](const auto& entry) {
        return std::none_of(motion.members.begin(), motion.members.end(),
            [&](const platform::LiveLandMemberMotion& member) { return member.entity == entry.first; });
    });
    for (const auto& member : motion.members) {
        const auto* row = find_instance(rows, member.entity);
        const auto* type = row ? land_holster_type(row->type_id) : nullptr;
        if (!type) {
            land_holster_.erase(member.entity);
            continue;
        }
        const auto ship = land_ship_of(member.entity);
        const bool bone = ship && population.land_holster_bone(*ship).has_value();
        auto entry = land_holster_.find(member.entity);
        // WLAN-20: set up once the member's model is composed; a member whose model gains the bone is set up again.
        if (entry == land_holster_.end() || entry->second.type != type || (bone && !entry->second.bone)) {
            land_holster_.erase(member.entity);
            entry = land_holster_.emplace(member.entity, LandHolster{type, animation::HolsterState(*type, bone), bone,
                motion.tick == 0 ? 0 : motion.tick - 1, {}}).first;
        }
        auto& holster = entry->second;
        if (motion.tick <= holster.tick) continue;
        const auto* squad = member.squad_object ? find_instance(rows, member.squad_object) : nullptr;
        const auto playback = land_playback_.find(member.entity);
        const auto clip = playback != land_playback_.end() && playback->second.initialized
            ? std::optional<std::size_t>(playback->second.type) : std::nullopt;
        animation::HolsterInputs inputs;
        inputs.attack_target = row->presentation_attack_target != 0 || (squad && squad->presentation_attack_target != 0);
        inputs.attack_clip = clip && !live::is_duel_clip(*clip)
            && (live::clip_variant_type(*clip) == animation::clip_types::attack || *clip == spin_move_clip);
        inputs.hero_clash = member.duel.has_value();
        inputs.weapon_in_flight = std::ranges::any_of(snapshot->land_runs(), [&](const auto& run) {
            return run.caster == member.entity && run.saber && run.saber->released;
        });
        // D-13: no Berserker rush reaches the view, so that input stays false.
        for (std::uint64_t tick = holster.tick + 1; tick <= motion.tick; ++tick)
            if (const auto cue = holster.state.service(tick, *type, tactical::logical_frames_per_second, inputs))
                holster.cues.push_back(*cue);
        holster.tick = motion.tick;
        std::erase_if(holster.cues, [&](const animation::HolsterCue& cue) { return cue.tick + holster_cue_window < motion.tick; });
    }
}

void LiveSessionView::land_holster_pose(const BattleScene& population, const std::size_t ship, const sim::EntityId entity,
                                        const tactical::TypeId type_id, BattleScene::LiveClipPose& request) {
    const auto bone = population.land_holster_bone(ship);
    if (!bone) return;
    if (const auto entry = land_holster_.find(entity); entry != land_holster_.end()) {
        if (const auto offset = entry->second.state.translation()) {
            request.holster_bone = bone;
            request.holster_offset = *offset;
        }
        return;
    }
    // A member drawn before its first serviced tick shows the setup pose.
    if (const auto* type = land_holster_type(type_id)) {
        request.holster_bone = bone;
        request.holster_offset = type->holstered;
    }
}

std::span<const animation::HolsterCue> LiveSessionView::land_holster_cues_after(const sim::EntityId entity,
                                                                              const std::uint64_t tick) const noexcept {
    const auto entry = land_holster_.find(entity);
    if (entry == land_holster_.end()) return {};
    const auto& cues = entry->second.cues;
    const auto first = std::upper_bound(cues.begin(), cues.end(), tick,
        [](const std::uint64_t value, const animation::HolsterCue& cue) { return value < cue.tick; });
    return {first, cues.end()};
}

bool LiveSessionView::land_engine_loops_blocked(const sim::EntityId entity) const noexcept {
    const auto entry = land_holster_.find(entity);
    return entry != land_holster_.end() && entry->second.state.engine_loops_blocked();
}

} // namespace eawr::presentation::godot_backend
