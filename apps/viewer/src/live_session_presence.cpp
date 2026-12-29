#include "live_session_view.hpp"

#include "eawr/data/xml.hpp"
#include "eawr/presentation/animation/land_locomotion_clips.hpp"
#include "eawr/skirmish/start.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {
namespace tactical = sim::tactical;
namespace {
[[nodiscard]] double fixed_value(const sim::math::Fixed value) {
    return static_cast<double>(value.raw()) / sim::math::Fixed::scale;
}
[[nodiscard]] std::array<double, 3> instance_position(const tactical::TacticalInstance& instance) {
    const auto& rows = instance.fixed_transform.rows;
    return {fixed_value(rows[0][3]), fixed_value(rows[1][3]), fixed_value(rows[2][3])};
}
[[nodiscard]] const tactical::TacticalInstance* find_instance(std::span<const tactical::TacticalInstance> rows,
                                                              const sim::EntityId id) {
    const auto row = std::lower_bound(rows.begin(), rows.end(), id,
        [](const auto& unit, const sim::EntityId key) { return unit.entity_id < key; });
    return row == rows.end() || row->entity_id != id ? nullptr : &*row;
}
} // namespace

const animation::PresenceType* LiveSessionView::land_presence_type(const std::string& name) {
    if (const auto found = land_presence_types_.find(name); found != land_presence_types_.end()) return &found->second;
    animation::PresenceType type;
    if (arrival_slots_.catalog)
        if (const auto object = arrival_slots_.catalog->resolve_shared(name, data::Category::game_object))
            type = animation::presence_type(*object.value());
    return &land_presence_types_.emplace(name, std::move(type)).first->second;
}

const animation::PresenceType* LiveSessionView::land_presence_type(const tactical::TypeId id) {
    if (const auto found = land_presence_type_ids_.find(id); found != land_presence_type_ids_.end()) return found->second;
    const animation::PresenceType* type = nullptr;
    if (tables_) {
        const auto row = std::find_if(tables_->units.begin(), tables_->units.end(),
            [&](const auto& unit) { return skirmish::type_id(unit.id) == id; });
        if (row != tables_->units.end()) type = land_presence_type(row->id);
    }
    land_presence_type_ids_.emplace(id, type);
    return type;
}

// WLAN-19: bound when the clone appears, from the last snapshot that still holds the unit, whoever is near it then
// and whichever clone its death chose.
void LiveSessionView::bind_presence_owner(ActiveClone& active) const {
    const auto last = active.death_tick ? snapshot_at(active.death_tick - 1) : nullptr;
    for (const auto* snapshot : {last.get(), ability_snapshot_.get()}) {
        if (!snapshot) continue;
        if (const auto* unit = find_instance(snapshot->instances(), active.unit)) {
            active.owner = unit->owner;
            return;
        }
    }
}

void LiveSessionView::advance_land_presence(const platform::LiveLandMotion& motion,
                                            const tactical::TacticalSnapshot* snapshot) {
    if (!snapshot || (land_presence_tick_ && motion.tick <= *land_presence_tick_)) return;
    std::uint64_t first = land_presence_tick_ ? *land_presence_tick_ + 1 : motion.tick;
    land_presence_tick_ = motion.tick;
    land_presence_wanted_.clear();
    const auto relaxation = animation::presence_relaxation_ticks(land_presence_relaxation_,
        tactical::logical_frames_per_second);
    // WLAN-19: no record outlasts a gap longer than the relaxation time.
    if (motion.tick - first > static_cast<std::uint64_t>(std::max(relaxation, 0))) {
        land_presence_.clear();
        first = motion.tick;
    }

    struct Source {
        std::uint64_t key{};
        const animation::PresenceType* type{};
        std::string_view name;
        std::array<double, 3> position{};
        tactical::PlayerId owner{};
    };
    std::vector<Source> sources;
    const auto rows = snapshot->instances();
    std::vector<std::pair<const platform::LiveLandMemberMotion*, const animation::PresenceType*>> reacting;
    for (const auto& member : motion.members) {
        const auto* row = find_instance(rows, member.entity);
        const auto* type = row ? land_presence_type(row->type_id) : nullptr;
        if (type && type->reacts()) reacting.emplace_back(&member, type);
    }
    if (reacting.empty()) {
        land_presence_.clear();
        land_presence_held_.clear();
        land_presence_playing_.clear();
        return;
    }
    for (const auto& row : rows) {
        if (row.arrival_hidden() || (row.durability && row.durability->hull.raw() <= 0)) continue;
        const auto* type = land_presence_type(row.type_id);
        if (!type || !type->source()) continue;
        const auto unit = std::find_if(tables_->units.begin(), tables_->units.end(),
            [&](const auto& candidate) { return skirmish::type_id(candidate.id) == row.type_id; });
        sources.push_back({row.entity_id, type, unit->id, instance_position(row), row.owner});
    }
    for (const std::vector<ActiveClone>* clones : {&active_clones_, &retiring_clones_}) {
        for (const auto& active : *clones) {
            const auto clone = death_clones_.find(active.unit);
            if (clone == death_clones_.end()) continue;
            const auto* type = land_presence_type(clone->second.type);
            if (!type->source() || !active.owner) continue;
            const auto& at = active.pose.position;
            sources.push_back({std::numeric_limits<sim::EntityId>::max() - active.unit, type, clone->second.type,
                {fixed_value(at.x), fixed_value(at.y), fixed_value(at.z)}, *active.owner});
        }
    }
    std::sort(sources.begin(), sources.end(), [](const Source& a, const Source& b) { return a.key < b.key; });

    std::map<sim::EntityId, animation::PresenceMemory> kept;
    for (const auto& [member, type] : reacting) {
        const auto* row = find_instance(rows, member->entity);
        const auto* squad = member->squad_object ? find_instance(rows, member->squad_object) : nullptr;
        const bool moving = member->state != tactical::LandWalkState::stopped || member->speed.raw() != 0;
        const bool targeted = row->presentation_attack_target != 0 || (squad && squad->presentation_attack_target != 0);
        auto memory = std::move(land_presence_[member->entity]);
        const auto position = instance_position(*row);
        for (std::uint64_t tick = first; tick <= motion.tick; ++tick) {
            for (const auto& source : sources) {
                if (!animation::presence_service_due(tick, source.key)) continue;
                if (!animation::presence_clip_type(type->animations, source.name)) continue;
                if (!animation::presence_reaches(source.position, source.type->range, position)) continue;
                memory.react(source.key, relaxation, moving, targeted);
            }
            memory.service(moving, targeted);
        }
        const auto choice = animation::presence_choice(memory, [&](const std::uint64_t key) -> std::optional<bool> {
            const auto found = std::lower_bound(sources.begin(), sources.end(), key,
                [](const Source& source, const std::uint64_t value) { return source.key < value; });
            if (found == sources.end() || found->key != key) return std::nullopt;
            return tactical::players_allied(snapshot->players(), row->owner, found->owner);
        });
        if (choice) {
            const auto source = std::lower_bound(sources.begin(), sources.end(), *choice,
                [](const Source& item, const std::uint64_t value) { return item.key < value; });
            if (const auto clip = animation::presence_clip_type(type->animations, source->name))
                land_presence_wanted_.emplace(member->entity, *clip);
        }
        if (!memory.records.empty()) kept.emplace(member->entity, std::move(memory));
    }
    land_presence_ = std::move(kept);
    const auto gone = [&](const auto& entry) {
        return std::none_of(motion.members.begin(), motion.members.end(),
            [&](const platform::LiveLandMemberMotion& member) { return member.entity == entry; });
    };
    std::erase_if(land_presence_held_, gone);
    std::erase_if(land_presence_playing_, [&](const auto& entry) { return gone(entry.first); });
}


bool LiveSessionView::land_presence_idle(const BattleScene& population, const std::size_t ship, const sim::EntityId entity,
    LandPlayback& playback, animation::LandClipChoice& choice, std::size_t& selected, const bool finished,
    const bool idle_wrapped) {
    namespace types = animation::clip_types;
    const auto playing_type = land_presence_playing_.find(entity);
    const bool playing = playing_type != land_presence_playing_.end() && playback.initialized
        && playback.type == playing_type->second;
    if (!playing) land_presence_playing_.erase(entity);
    if (choice.kind != animation::LandClip::idle || selected != types::idle) {
        land_presence_held_.erase(entity);
        land_presence_playing_.erase(entity);
        return false;
    }
    const bool held = land_presence_held_.contains(entity);
    const auto wanted = land_presence_wanted_.find(entity);
    const std::size_t want = wanted == land_presence_wanted_.end() ? types::idle : wanted->second;
    const bool ordinary = playback.initialized && playback.type == types::idle && !held;
    const bool ended = playing ? finished : ordinary ? idle_wrapped : true;
    const auto start = animation::presence_idle_start(want, playing ? playback.type : types::idle, ended);
    if (!start) {
        if (!playing) return false;
        selected = playback.type;
        choice.rate = 1;
        choice.loop = false;
        choice.blend_seconds = 0;
        return false;
    }
    if (start->type == types::idle) {
        if (!playing && !held) return false;
        land_presence_held_.erase(entity);
        land_presence_playing_.erase(entity);
        // WLAN-18: IDLE starts again from its first frame, on its own clock.
        playback.returned_to_idle = true;
        choice.blend_seconds = start->blend_seconds;
        choice.start_frame = animation::LandStartFrame::zero;
        if (held) playback.position = 0;
        return true;
    }
    if (population.land_clip(ship, start->type)) {
        land_presence_held_.erase(entity);
        land_presence_playing_[entity] = start->type;
        selected = start->type;
        choice.rate = 1;
        choice.loop = false;
        choice.blend_seconds = start->blend_seconds;
        choice.start_frame = animation::LandStartFrame::zero;
        if (playback.type == selected) playback.position = 0;
        return true;
    }
    // WLAN-18: the clip does not start, and the idle that ended holds its last pose.
    land_presence_held_.insert(entity);
    land_presence_playing_.erase(entity);
    const auto* idle = population.land_clip(ship, types::idle);
    const auto end = idle ? static_cast<std::uint64_t>(idle->playable_frames()) * animation::land_clip_subdivisions : 0U;
    if (playback.type == types::idle) playback.position = end ? end - 1 : 0;
    return true;
}

} // namespace eawr::presentation::godot_backend
