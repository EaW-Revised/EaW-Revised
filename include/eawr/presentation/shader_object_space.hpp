#pragma once

#include "eawr/assets/effect.hpp"
#include "eawr/presentation/shader_evaluation.hpp"

// SAC-39: whether the engine may place the vertex.
namespace eawr::presentation::shader_object_space {

// True when the vertex program puts the vertex exactly where the engine would: every part of the position it writes is the
// untouched position of the vertex taken through the row of the whole transform that belongs to that part. A program that
// moves a vertex in any way answers false, and so does one that goes to the screen in several steps. `plan` says what fills
// each register. Everything this check does not know answers false.
[[nodiscard]] bool places_like_engine(const assets::EffectProgram& program, const shader_evaluation::Plan& plan);

} // namespace eawr::presentation::shader_object_space
