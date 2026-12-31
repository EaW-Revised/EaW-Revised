#pragma once

#include "tutorial_arrow_list.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/animation/animation.hpp"

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/texture2d.hpp>

#include <cstdint>
#include <optional>

namespace eawr::presentation::godot_backend {

// WST-124: the tutorial cursor. FLASH_GUI, FLASH_PLANET_GUI and FLASH_PRODUCTION_CHOICE put the animated tutorial arrow model on
// a command-bar button, a planet control or a build button; HIDE_TUTORIAL_CURSOR takes one away. There are ten places
// for arrows, drawn additively over the HUD as the model's idle animation turns them.
struct TutorialArrowsState {
    godot::Control* layer{};
    std::optional<assets::Model> model;
    std::optional<presentation::animation::Player> player;
    godot::Ref<godot::Texture2D> texture;
    bool loaded{}, load_failed{};
    viewer::galactic::TutorialArrowList arrows;
    std::uint64_t started_msec{};
};

} // namespace eawr::presentation::godot_backend
