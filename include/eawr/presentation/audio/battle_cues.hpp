#pragma once

// Which sound event a space battle's shot, hit or death plays, and when (docs/behaviour/battle-audio.md BA-14 to
// BA-18). The viewer looks the events up and plays them; the choices live here, where a unit test can pin them.

#include "eawr/presentation/audio/projectile_history.hpp"
#include "eawr/presentation/audio/sfx.hpp"
#include "eawr/sim/tactical/snapshot.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <set>

namespace eawr::presentation::audio {

// BA-18: the last tick whose sounds are due when `presented_tick` is drawn: a tick is heard on the first frame that
// reaches it minus one, and never before the session completed it.
[[nodiscard]] inline std::uint64_t battle_audio_reach(const std::uint64_t latest, const double presented_tick) noexcept {
    return std::min<std::uint64_t>(latest, static_cast<std::uint64_t>(std::max(0.0, std::floor(presented_tick))) + 1U);
}

// BA-14: a hardpoint's own Fire_SFXEvent, else its parent type's SFXEvent_Fire.
[[nodiscard]] inline const SfxEvent* hardpoint_fire_sound(const SfxEvent* own, const SfxEvent* parent) noexcept {
    return own != nullptr ? own : parent;
}

// WPJ-07: a projectile with a muzzle delay is hidden up to and including the snapshot of its deadline.
[[nodiscard]] inline bool projectile_appeared(const sim::tactical::Projectile& projectile,
                                              const std::uint64_t completed_tick) noexcept {
    return projectile.muzzle_delay_until == 0 || completed_tick > projectile.muzzle_delay_until;
}

// BA-14: each projectile is a new shot once and has one fire cue, due on the first snapshot that shows it. The two
// differ only for a gun with Projectile_Appearance_Delay_Frames, whose stored cue waits for the projectile.
class ProjectileFireCues final {
    ProjectileHistory seen_;
    std::set<std::uint64_t> waiting_;

public:
    struct Due final {
        bool shot{}; // first sight of this projectile
        bool fire{}; // its fire cue is due now
    };
    [[nodiscard]] Due observe(const sim::tactical::Projectile& projectile, const std::uint64_t completed_tick) {
        if (seen_.first_seen(projectile.id)) {
            const bool appeared = projectile_appeared(projectile, completed_tick);
            if (!appeared) waiting_.insert(projectile.id);
            return {true, appeared};
        }
        if (waiting_.empty() || !projectile_appeared(projectile, completed_tick)) return {};
        return {false, waiting_.erase(projectile.id) != 0};
    }
    // Every projectile below the oldest in flight has left the battle, one that never appeared included.
    void retire_before(const std::uint64_t oldest) {
        seen_.retire_before(oldest);
        waiting_.erase(waiting_.begin(), waiting_.lower_bound(oldest));
    }
};

// BA-15: the detonation of a projectile fired from `slot` with the profile `kind` (`holder` names a lucky shot's
// ability type): the armor-reduced cue when the hull armor took enough and the projectile names one, else the plain
// one. A charged blast without cues of its own sounds like the gun's ordinary projectile.
template<class Sounds>
[[nodiscard]] const SfxEvent* detonation_sound(const Sounds& sounds, const sim::tactical::ProjectileProfileKind kind,
                                               const sim::tactical::TypeId holder, const std::uint32_t slot,
                                               const bool armor_reduced) {
    using Kind = sim::tactical::ProjectileProfileKind;
    const auto cue = [slot](const auto& cues) -> const SfxEvent* {
        const auto found = cues.find(slot);
        return found == cues.end() ? nullptr : found->second;
    };
    const auto choose = [&](const auto& plain, const auto& armor) {
        const SfxEvent* reduced = armor_reduced ? cue(armor) : nullptr;
        return reduced != nullptr ? reduced : cue(plain);
    };
    const auto held = [&](const auto& by_holder) -> const SfxEvent* {
        const auto found = by_holder.find(holder);
        return found == by_holder.end() ? nullptr : cue(found->second);
    };
    switch (kind) {
    case Kind::lucky_shot: {
        const SfxEvent* reduced = armor_reduced ? held(sounds.lucky_detonate_armor) : nullptr;
        return reduced != nullptr ? reduced : held(sounds.lucky_detonate);
    }
    case Kind::ability: return choose(sounds.ability_detonate, sounds.ability_detonate_armor);
    case Kind::barrage: return choose(sounds.barrage_detonate, sounds.barrage_detonate_armor);
    case Kind::maximum_firepower: return choose(sounds.maximum_firepower_detonate, sounds.maximum_firepower_detonate_armor);
    case Kind::charged_blast:
        return choose(sounds.charged_detonate.contains(slot) ? sounds.charged_detonate : sounds.detonate,
                      sounds.charged_detonate_armor.contains(slot) ? sounds.charged_detonate_armor : sounds.detonate_armor);
    default: return choose(sounds.detonate, sounds.detonate_armor);
    }
}

// BA-16: a unit that starts to spin away plays its spin cue (attached to the moving copy); the ordinary death cue
// follows when the spin ends. Every other death plays the ordinary cue at once.
template<class Sounds>
[[nodiscard]] const SfxEvent* unit_death_sound(const Sounds& sounds, const bool spin_started) noexcept {
    return spin_started ? sounds.spin_death : sounds.death;
}

// BA-17: a hardpoint's own Death_Explosion_SFXEvent, else its breakoff prop's Death_SFXEvent_Start_Die.
[[nodiscard]] inline const SfxEvent* hardpoint_death_sound(const SfxEvent* own, const SfxEvent* breakoff_prop) noexcept {
    return own != nullptr ? own : breakoff_prop;
}

} // namespace eawr::presentation::audio
