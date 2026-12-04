#pragma once

// #9412 (WHE-46, WHE-74): the hero tray's highlight is a particle effect, not a texture. While a hero's
// automatic ability is on, the tray plays the hero-glow particle model at the slot's bone; otherwise the
// slot's copy of the model stays hidden. The model's file name is a literal of the debug build (one model for
// every faction's tray, good and evil alike); it is not read from any data table.
//
// HeroGlow is the engine-free half: it owns one effect per active slot, advances them with game time (a
// frozen clock, a paused game, advances nothing) and keeps each emitter's last stream in the particle
// basis. The tray draws those streams as quads around the slot.

#include "eawr/presentation/particles/render.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::particles {

// WHE-74: the debug build loads this one model for every hero slot of both trays (resolved like any authored model
// name, so a mod that ships its own file overrides it).
inline constexpr std::string_view hero_glow_model_name = "p_hero_empire_fx";

// One emitter's draw for one slot: vertices in the particle basis (x to the right, z up), relative to the slot.
struct HeroGlowDraw final {
    std::string texture;
    Blend blend{Blend::alpha};
    std::vector<ParticleVertex> vertices;
    std::vector<std::uint32_t> indices;
};

class HeroGlow final {
public:
    explicit HeroGlow(SystemDefinition system);
    ~HeroGlow();
    HeroGlow(const HeroGlow&) = delete;
    HeroGlow& operator=(const HeroGlow&) = delete;

    // `active[slot]` is the slot's WHE-46 state. `game_seconds` is the battle's game clock: it only moves
    // while the game runs. A slot that turns on starts a fresh effect at this time; one that turns off
    // drops it. A clock that goes backwards restarts the running effects.
    void update(std::span<const bool> active, double game_seconds);
    [[nodiscard]] bool playing(std::size_t slot) const noexcept;
    // The slot's drawable emitters now (empty while the slot is off).
    [[nodiscard]] std::vector<HeroGlowDraw> draws(std::size_t slot) const;
    // Seconds of game time the slot's effect has run.
    [[nodiscard]] double age(std::size_t slot) const noexcept;
    [[nodiscard]] std::size_t live_slots() const noexcept { return live_.size(); }

private:
    class Backend;
    struct Live final {
        EffectHandle handle{};
        double age{};
    };
    void start(std::size_t slot);
    void stop(std::size_t slot);

    SystemDefinition system_;
    std::unique_ptr<Backend> backend_;
    std::unique_ptr<EffectRegistry> registry_;
    std::map<std::size_t, Live> live_;
    double clock_{};
    bool clock_set_{};
    std::uint32_t seed_{1};
};

} // namespace eawr::presentation::particles
