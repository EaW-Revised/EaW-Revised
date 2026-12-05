#pragma once
// Engine-free (no Godot headers): the shader source of one particle plan.
#include "eawr/presentation/particles/render.hpp"

#include <string>

namespace eawr::presentation::godot_backend {

// The program for a plan: the blend policy's base program, the depth-test flag, heat distortion amount, the map-fog block, and
// the base-level texture filter when plan.base_level_sampling is set (the galaxy backdrop's kites). Empty on a malformed program.
[[nodiscard]] std::string particle_program_source(const particles::EmitterRenderPlan& plan, bool fog, float heat_distortion_amount);

} // namespace eawr::presentation::godot_backend
