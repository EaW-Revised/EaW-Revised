#pragma once

#include "eawr/presentation/audio/sfx.hpp"
#include "eawr/sim/tactical/snapshot.hpp"

#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <utility>

namespace eawr::presentation::audio {

// BA-L-01: the cursor belongs to the battle, independent of music and render frames.
// Consume paused deliveries without starting them or replaying a burst on resume.
inline bool advance_land_sfx(std::optional<std::uint64_t>& through, const std::uint64_t tick,
                             const bool paused) noexcept {
    if (through && tick <= *through) return false;
    through = tick;
    return !paused;
}

// The mask is indexed by the player's row, not their lobby number. Never use
// a fading pose, remembered sighting or observer reveal as a visibility grant.
[[nodiscard]] inline std::uint64_t land_listener_bit(const sim::tactical::TacticalSnapshot& snapshot,
                                                      const sim::tactical::PlayerId local) noexcept {
    std::uint64_t bit = 1;
    for (const auto& player : snapshot.players()) {
        if (player.player_id == local) return bit;
        bit <<= 1;
    }
    return 0;
}

[[nodiscard]] inline bool land_sound_visible(const sim::tactical::TacticalInstance* unit,
                                              const std::uint64_t bit) noexcept {
    return unit && (unit->visible_to & bit) && !unit->script_hidden && !unit->arrival_hidden()
        && !unit->stealth_invisible;
}

// A kill removes the body from the completed snapshot. Only its immediately
// preceding visible pose may stand in for it. A surviving fogged body wins.
[[nodiscard]] inline const sim::tactical::TacticalInstance* land_sound_body(
    const sim::tactical::TacticalInstance* before, const sim::tactical::TacticalInstance* after,
    const std::uint64_t bit, const bool destroyed) noexcept {
    const auto* body = after ? after : destroyed ? before : nullptr;
    return land_sound_visible(body, bit) ? body : nullptr;
}

template<class Cues>
[[nodiscard]] const SfxEvent* land_slot_sound(const Cues& cues, const std::uint32_t slot) {
    const auto found = cues.find(slot);
    return found == cues.end() ? nullptr : found->second;
}

// WRB-08: reflection changes the shooter but keeps the original gun's
// profile and slot. The contact names the pre-step position (BP-64).
[[nodiscard]] inline sim::tactical::TypeId land_launcher_type(
    const sim::tactical::CombatEvent& event, const sim::tactical::TypeId shooter,
    const std::span<const sim::tactical::Projectile> projectiles) {
    using namespace sim::tactical;
    for (const auto& shot : projectiles) {
        if (shot.shooter != event.shooter || shot.weapon != event.weapon) continue;
        if ((event.kind == CombatEventKind::projectile_hit && shot.position == event.origin)
            || (event.kind == CombatEventKind::projectile_expired && shot.id == event.target))
            return shot.profile_key ? shot.profile_key->type : shooter;
    }
    return shooter;
}

// WRB-12, WABS-07: a redirected hit's sound, in space and on land. A block plays the defender's block cue; an absorb
// plays its own cue when the health rose and nothing at full health.
[[nodiscard]] inline const SfxEvent* deflection_sound(const sim::tactical::CombatEvent& event, const SfxEvent* block,
                                                      const SfxEvent* absorb) noexcept {
    if (event.absorbed_full) return nullptr;
    return (event.outcome & sim::tactical::hit_outcome_absorbed) != 0U ? absorb : block;
}

// BA-14/15. Preparation has already resolved each hardpoint's own fire cue
// and its parent fallback. An unknown slot must never borrow another gun.
template<class Sounds>
[[nodiscard]] const SfxEvent* land_weapon_sound(const Sounds& sounds, const sim::tactical::CombatEvent& event,
                                               const bool target_visible, const SfxEvent* block = nullptr,
                                               const SfxEvent* absorb = nullptr) {
    using namespace sim::tactical;
    if (event.kind == CombatEventKind::weapon_fired) return land_slot_sound(sounds.fire, event.weapon);
    if (event.kind != CombatEventKind::projectile_hit || !target_visible) return nullptr;
    if (event.outcome & hit_outcome_redirected) return deflection_sound(event, block, absorb);
    if (event.outcome & hit_outcome_armor_reduced) {
        if (const auto* armor = land_slot_sound(sounds.detonate_armor, event.weapon)) return armor;
    }
    return land_slot_sound(sounds.detonate, event.weapon);
}

// WPJ-35/37: match the actual particle receipt, in the same precision as
// the drawn pose. Two shots can share both the projectile type and point.
using LandTerminals = std::multiset<std::pair<sim::tactical::TypeId, Vec3>>;
[[nodiscard]] inline bool take_land_terminal(LandTerminals& created, const sim::tactical::TypeId projectile,
                                              Vec3 point) {
    for (auto& axis : point) axis = static_cast<float>(axis);
    const auto receipt = created.find({projectile, point});
    if (receipt == created.end()) return false;
    created.erase(receipt);
    return true;
}

// WLAB-23, WSD-11: the object a land SELF_DESTRUCT blows up as, empty when the type has none. The simulation applies its
// blast without creating it, so only this name leads to its Projectile_SFXEvent_Detonate.
template<class Type>
[[nodiscard]] std::string_view land_self_destruct_object(const Type& type) {
    for (const auto& ability : type.abilities) {
        if (ability.type == "SELF_DESTRUCT" && ability.land_payload && ability.land_payload->object)
            return ability.spawned_object;
    }
    return {};
}

// `before` is the destroyed body in the last snapshot that held it. The blast comes in the tick that ends the countdown,
// also when a shot takes the body in that same tick. A body lost earlier, or after a cancel, makes no blast.
template<class Sounds>
[[nodiscard]] const SfxEvent* land_self_destruct_sound(const Sounds& sounds, const sim::tactical::TacticalInstance& before) {
    for (const auto& status : before.abilities) {
        if (status.kind == sim::tactical::AbilityKind::self_destruct)
            return status.active && status.total_frames && !status.remaining_frames ? sounds.self_destruct_blast : nullptr;
    }
    return nullptr;
}

// Land snapshots publish body motion, not the space locomotor's speed.
// Ignore turning in place, terrain height changes and initial placement.
template<class Sounds>
[[nodiscard]] const SfxEvent* land_engine_sound(const Sounds& sounds,
    const sim::tactical::TacticalInstance* previous, const sim::tactical::TacticalInstance& current) {
    if (current.durability && !current.durability->engines_online) return nullptr;
    const auto& now = current.fixed_transform.rows;
    const bool moving = previous && previous->type_id == current.type_id
        && (previous->fixed_transform.rows[0][3] != now[0][3] || previous->fixed_transform.rows[1][3] != now[1][3]);
    return moving ? sounds.engine_moving : sounds.engine_idle;
}

template<class StopLoop, class StartLoop>
void switch_land_loop(const SfxEvent*& active, const SfxEvent* next, StopLoop stop, StartLoop start) {
    if (active == next) return;
    if (active) stop(active);
    active = next; // Authored absence or admission refusal is not a request every frame.
    if (active) start(active);
}

} // namespace eawr::presentation::audio
