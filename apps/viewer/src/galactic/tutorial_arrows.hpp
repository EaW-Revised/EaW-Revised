#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/animation/animation.hpp"

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/texture2d.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {

// WST-124: the tutorial cursor. FLASH_GUI, FLASH_PLANET_GUI and FLASH_PRODUCTION_CHOICE put the animated tutorial arrow model on
// a command-bar button, a planet control or a build button; HIDE_TUTORIAL_CURSOR takes one away. At most ten arrows show, drawn
// additively over the HUD as the model's idle animation turns them.
struct TutorialArrowsState {
    enum class Target : std::uint8_t { button, planet, build };
    // The planet controls an arrow can point at (FLASH_PLANET_GUI's region keyword).
    enum class Region : std::uint8_t { planet, fleet, troops };
    struct Arrow {
        Target target{};
        std::string name;   // the button, the planet's location type, or the build choice's object type
        Region region{};
        std::uint8_t fleet{}; // the orbit slot for Region::fleet
        std::string label;  // the name HIDE_TUTORIAL_CURSOR removes it by; empty when the story gave none
        bool keep{};        // a planet arrow the story asked to keep through a battle
    };
    static constexpr std::size_t capacity = 10;
    godot::Control* layer{};
    std::optional<assets::Model> model;
    std::optional<presentation::animation::Player> player;
    godot::Ref<godot::Texture2D> texture;
    bool loaded{}, load_failed{};
    std::vector<Arrow> arrows; // oldest first
    std::uint64_t started_msec{};

    void add(Arrow arrow) {
        if (arrows.size() < capacity) arrows.push_back(std::move(arrow));
    }
    // The first arrow whose label matches (an empty label matches an arrow the story gave no label).
    void remove(const std::string& label) {
        for (auto at = arrows.begin(); at != arrows.end(); ++at)
            if (at->label == label) { arrows.erase(at); return; }
    }
    // A battle drops every arrow but a kept one.
    void leave_galaxy() {
        std::erase_if(arrows, [](const Arrow& arrow) { return !arrow.keep; });
    }
};

} // namespace eawr::presentation::godot_backend
