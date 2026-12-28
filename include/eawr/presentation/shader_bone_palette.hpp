#pragma once

#include "eawr/assets/effect.hpp"
#include "eawr/core/result.hpp"
#include "eawr/presentation/shader_material.hpp"

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

// SAC-27, SAC-35: the vertex selects a bone through normal.w or blends four indexed transforms by weight.
// Our meshes are posed before the vertex program runs, so every bone it could pick is the
// object's own transform. This step rewrites the program to read the first transform always and drops the arithmetic
// that made the index; what is left is an ordinary vertex program.
namespace eawr::presentation::shader_bone_palette {

inline constexpr std::string_view refusal_code = "EAWR-SHADER-BONES-0001";

struct Posed final {
    std::vector<std::byte> bytes; // the rewritten program
    // Something the program writes out depends on the bone the vertex picks. False for a program that only declares the
    // palette, or whose lookup leads nowhere: it is an ordinary program and does not pose a vertex.
    bool picks_bone{};
    bool weighted{};
};
// The rewritten form of a vertex program that has a bone palette, or nothing for a program that has none.
// A program is accepted only when its own arithmetic, run for every bone number, gives exactly that bone's place in the
// palette, from nothing but the bone number and literals. Everything else is refused, with the reason in the message.
// The size of the program is checked before anything of it is copied.
inline constexpr std::size_t program_bytes = 256U * 1024U, effect_bytes = 1024U * 1024U; // for one program, and for all of an effect
[[nodiscard]] core::Result<std::optional<Posed>> pose_program(
    const assets::EffectView& effect, const assets::EffectProgram& program, std::size_t most_bytes = program_bytes);

// All programs of one effect, by program index: the rewritten form, or why it is refused, or neither.
struct EffectBones final {
    std::vector<std::optional<Posed>> programs;
    std::vector<std::optional<core::Diagnostic>> refused;
    // SAC-34: a program without bones whose fraction instruction is spelled another way; empty for every other program.
    std::vector<std::vector<std::byte>> respelled;
};
[[nodiscard]] EffectBones pose_effect(const assets::EffectView& effect);
// The format names the hardware layout. The same effect can also contain
// ordinary programs for vertices that have already been posed.
enum class VertexFormat { ordinary, packed_skin, weighted_skin, unknown };
[[nodiscard]] VertexFormat declared_format(const assets::EffectView& effect);
[[nodiscard]] bool packed_uv(VertexFormat format, const EffectBones& bones, std::size_t vertex_program);
// The effect with its rewritten and respelled programs, or nothing when there is none. It refers to the bytes in `bones`.
[[nodiscard]] std::optional<assets::EffectView> posed_view(const assets::EffectView& effect, const EffectBones& bones);
// Tells the assembled program what its vertex program does with the bones (Program::bone_inputs, posed_bones).
void mark(shader_material::Program& program, const EffectBones& bones, std::size_t vertex_program);

} // namespace eawr::presentation::shader_bone_palette
