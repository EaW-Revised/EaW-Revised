#include "render_test_support.hpp"

#include "eawr/presentation/particles/hero_glow.hpp"

namespace particle_render_contracts {

namespace {

particles::SystemDefinition glow_system() {
    particles::SystemDefinition system;
    system.emitters.push_back(spray_emitter());
    return system;
}

std::uint64_t fingerprint(const std::vector<particles::HeroGlowDraw>& draws) {
    std::uint64_t hash = 1469598103934665603ULL;
    const auto mix = [&](const std::uint64_t value) { hash = (hash ^ value) * 1099511628211ULL; };
    for (const auto& draw : draws) {
        for (const auto& vertex : draw.vertices) {
            mix(std::bit_cast<std::uint32_t>(vertex.position.x));
            mix(std::bit_cast<std::uint32_t>(vertex.position.z));
            mix(std::bit_cast<std::uint32_t>(vertex.color.w));
        }
        for (const auto index : draw.indices) mix(index);
    }
    return hash;
}

} // namespace

// #9412 (WHE-46/74): the hero tray's glow is a particle effect on the active slots, advanced by game time.
void test_hero_glow() {
    constexpr std::array<bool, 3> off{false, false, false};
    constexpr std::array<bool, 3> slot_one{false, true, false};
    constexpr std::array<bool, 3> slots_zero_one{true, true, false};

    // Inactive: nothing plays and nothing draws.
    {
        particles::HeroGlow glow(glow_system());
        glow.update(off, 0.0);
        glow.update(off, 2.0);
        expect(glow.live_slots() == 0, "hero glow: no slot plays while no automatic ability is on");
        expect(glow.draws(0).empty() && glow.draws(1).empty(), "hero glow: an inactive slot draws the plain tray");
    }
    // Active: the effect plays on that slot only, and its frames advance with game time.
    {
        particles::HeroGlow glow(glow_system());
        glow.update(slot_one, 10.0);
        expect(glow.playing(1) && !glow.playing(0) && !glow.playing(2), "hero glow: only the active slot plays");
        expect(glow.draws(0).empty(), "hero glow: a neighbouring inactive slot draws nothing");
        const auto first = fingerprint(glow.draws(1));
        for (int step = 1; step <= 30; ++step) glow.update(slot_one, 10.0 + step / 30.0);
        const auto later = fingerprint(glow.draws(1));
        expect(close(static_cast<float>(glow.age(1)), 1.0F, 0.001F), "hero glow: the effect ages with game seconds");
        expect(later != first, "hero glow: the ring frames advance while game time runs");
        expect(!glow.draws(1).empty() && !glow.draws(1).front().vertices.empty(), "hero glow: the running effect has quads");
        for (const auto& draw : glow.draws(1)) {
            expect(!draw.texture.empty(), "hero glow: each draw names the emitter's texture");
        }
    }
    // Paused: the game clock does not move, so neither does the ring, however often the tray updates.
    {
        particles::HeroGlow glow(glow_system());
        glow.update(slot_one, 5.0);
        for (int step = 1; step <= 20; ++step) glow.update(slot_one, 5.0 + step / 30.0);
        const auto frozen = fingerprint(glow.draws(1));
        const double age = glow.age(1);
        for (int redraw = 0; redraw < 60; ++redraw) glow.update(slot_one, 5.0 + 20.0 / 30.0);
        expect(fingerprint(glow.draws(1)) == frozen, "hero glow: a paused game freezes the ring");
        expect(glow.age(1) == age, "hero glow: a paused game does not age the effect");
        glow.update(slot_one, 5.0 + 25.0 / 30.0);
        expect(fingerprint(glow.draws(1)) != frozen, "hero glow: the ring moves again when the game resumes");
    }
    // The same clock sequence draws the same frames (no wall-clock input).
    {
        particles::HeroGlow a(glow_system());
        particles::HeroGlow b(glow_system());
        for (int step = 0; step <= 45; ++step) {
            a.update(slots_zero_one, step / 30.0);
            b.update(slots_zero_one, step / 30.0);
        }
        expect(fingerprint(a.draws(0)) == fingerprint(b.draws(0)) && fingerprint(a.draws(1)) == fingerprint(b.draws(1)),
               "hero glow: frames follow the game clock alone");
    }
    // A slot that turns off drops its effect; turning on again starts a fresh one.
    {
        particles::HeroGlow glow(glow_system());
        glow.update(slots_zero_one, 0.0);
        for (int step = 1; step <= 15; ++step) glow.update(slots_zero_one, step / 30.0);
        glow.update(slot_one, 0.5);
        expect(!glow.playing(0) && glow.draws(0).empty(), "hero glow: a slot whose ability ended goes back to the plain tray");
        expect(glow.playing(1) && glow.age(1) > 0.4, "hero glow: the other slot keeps running");
        glow.update(slots_zero_one, 0.5);
        expect(glow.playing(0) && glow.age(0) == 0.0, "hero glow: a slot that turns on again starts a new effect");
    }
}

} // namespace particle_render_contracts
