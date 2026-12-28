// The sound a space battle's shot, hit or death plays, and when (docs/behaviour/battle-audio.md BA-14 to BA-18).

#include "eawr/presentation/audio/battle_cues.hpp"

#include <cstdint>
#include <iostream>
#include <map>

namespace {
namespace audio = eawr::presentation::audio;
namespace tactical = eawr::sim::tactical;
using Kind = tactical::ProjectileProfileKind;
using Cue = const audio::SfxEvent*;
using Slots = std::map<std::uint32_t, Cue>;

struct Sounds final {
    Slots detonate, detonate_armor, ability_detonate, ability_detonate_armor, barrage_detonate, barrage_detonate_armor,
        maximum_firepower_detonate, maximum_firepower_detonate_armor, charged_detonate, charged_detonate_armor;
    std::map<tactical::TypeId, Slots> lucky_detonate, lucky_detonate_armor;
    Cue death{}, spin_death{};
};

int failures{};
void expect(const bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    ++failures;
}

[[nodiscard]] tactical::Projectile shot(const std::uint64_t id, const std::uint64_t hidden_until = 0) {
    tactical::Projectile projectile{};
    projectile.id = id;
    projectile.muzzle_delay_until = hidden_until;
    return projectile;
}

void presented_ticks() {
    expect(audio::battle_audio_reach(100, 41.0) == 42 && audio::battle_audio_reach(100, 41.99) == 42,
           "BA-18: a tick is heard on the first frame that reaches it minus one");
    expect(audio::battle_audio_reach(100, 40.99) == 41, "BA-18: not before that frame");
    expect(audio::battle_audio_reach(41, 41.5) == 41, "BA-18: never past the newest completed tick");
    expect(audio::battle_audio_reach(5, -1.0) == 1, "BA-18: a clock before the battle counts as its start");
}

void fire_event() {
    const audio::SfxEvent own, parent;
    expect(audio::hardpoint_fire_sound(&own, &parent) == &own, "BA-14: the hardpoint's own fire event wins");
    expect(audio::hardpoint_fire_sound(nullptr, &parent) == &parent, "BA-14: else its parent type's");
    expect(audio::hardpoint_fire_sound(nullptr, nullptr) == nullptr, "BA-14: neither is silent");
}

void fire_timing() {
    audio::ProjectileFireCues cues;
    const auto plain = cues.observe(shot(7), 100);
    expect(plain.shot && plain.fire, "BA-14: an ordinary shot sounds on its first snapshot");
    const auto again = cues.observe(shot(7), 101);
    expect(!again.shot && !again.fire, "BA-14: and only once");

    for (const std::uint64_t delay : {15U, 30U}) {
        const std::uint64_t id = 10 + delay;
        const auto delayed = shot(id, 200 + delay);
        const auto first = cues.observe(delayed, 201);
        expect(first.shot && !first.fire, "BA-14: a delayed shot is counted at the shot, without its sound");
        std::uint64_t heard = 0;
        int times = 0;
        for (std::uint64_t tick = 202; tick < 260; ++tick) {
            const auto due = cues.observe(delayed, tick);
            expect(!due.shot, "a shot is new once");
            if (due.fire) { heard = tick; ++times; }
        }
        expect(times == 1 && heard == 201 + delay, "WPJ-07: the stored sound plays once, as the projectile appears");
        expect(!audio::projectile_appeared(delayed, heard - 1) && audio::projectile_appeared(delayed, heard),
               "WPJ-07: that is the first snapshot the projectile is drawn in");
    }

    const auto late = cues.observe(shot(60, 210), 300);
    expect(late.shot && late.fire, "a delayed shot first seen after it appeared sounds at once");
    // One that left before it appeared is dropped with the IDs below the oldest in flight.
    static_cast<void>(cues.observe(shot(70, 400), 301));
    cues.retire_before(71);
    expect(cues.observe(shot(70, 400), 401).shot, "a retired ID holds no stored sound");
}

void detonations() {
    const audio::SfxEvent plain, armor, ability, ability_armor, barrage, firepower, charged, lucky, lucky_armor;
    Sounds sounds;
    sounds.detonate = {{0, &plain}, {1, &plain}};
    sounds.detonate_armor = {{0, &armor}, {1, nullptr}};
    sounds.ability_detonate = {{0, &ability}};
    sounds.ability_detonate_armor = {{0, &ability_armor}};
    sounds.barrage_detonate = {{0, &barrage}};
    sounds.maximum_firepower_detonate = {{0, &firepower}};
    sounds.charged_detonate = {{0, &charged}};
    sounds.lucky_detonate = {{9, {{0, &lucky}}}};
    sounds.lucky_detonate_armor = {{9, {{0, &lucky_armor}}}};
    const auto cue = [&](const Kind kind, const std::uint32_t slot, const bool reduced, const tactical::TypeId holder = 0) {
        return audio::detonation_sound(sounds, kind, holder, slot, reduced);
    };
    expect(cue(Kind::ordinary, 0, false) == &plain, "BA-15: the plain detonation");
    expect(cue(Kind::ordinary, 0, true) == &armor, "BA-15: the armor-reduced detonation");
    expect(cue(Kind::ordinary, 1, true) == &plain, "BA-15: a projectile without a reduced cue keeps the plain one");
    expect(cue(Kind::ordinary, 2, true) == nullptr, "an unknown slot borrows no other gun's cue");
    expect(cue(Kind::ability, 0, false) == &ability && cue(Kind::ability, 0, true) == &ability_armor, "an ability shot uses its own projectile's cues");
    expect(cue(Kind::ability, 1, false) == nullptr, "and never the ordinary ones");
    expect(cue(Kind::barrage, 0, true) == &barrage && cue(Kind::maximum_firepower, 0, true) == &firepower,
           "the reduced cue falls back within its own kind");
    expect(cue(Kind::charged_blast, 0, false) == &charged && cue(Kind::charged_blast, 1, false) == &plain,
           "a charged blast without its own cue sounds like the gun");
    expect(cue(Kind::lucky_shot, 0, false, 9) == &lucky && cue(Kind::lucky_shot, 0, true, 9) == &lucky_armor
               && cue(Kind::lucky_shot, 0, false, 8) == nullptr, "a lucky shot's cue belongs to its holder");
}

void deaths() {
    const audio::SfxEvent death, spin, own, prop;
    Sounds sounds;
    sounds.death = &death;
    sounds.spin_death = &spin;
    expect(audio::unit_death_sound(sounds, false) == &death, "BA-16: a death plays Death_SFXEvent_Start_Die");
    expect(audio::unit_death_sound(sounds, true) == &spin, "BA-16: a craft that spins away plays its spin cue first");
    sounds.spin_death = nullptr;
    expect(audio::unit_death_sound(sounds, true) == nullptr, "BA-16: a silent spin does not bring the death cue forward");
    expect(audio::hardpoint_death_sound(&own, &prop) == &own, "BA-17: the hardpoint's own explosion wins");
    expect(audio::hardpoint_death_sound(nullptr, &prop) == &prop, "BA-17: else its breakoff prop's death sound");
}

} // namespace

int main() {
    presented_ticks();
    fire_event();
    fire_timing();
    detonations();
    deaths();
    if (failures == 0) std::cout << "battle cue contracts passed\n";
    return failures == 0 ? 0 : 1;
}
