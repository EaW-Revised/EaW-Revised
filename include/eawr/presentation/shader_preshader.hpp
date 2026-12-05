#pragma once

#include "eawr/assets/effect.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

// Legacy #3824: effect preshaders. A preshader is the parameter-only part of a stage's arithmetic; the effect
// compiler lifts it out and its runtime runs it on the CPU before it fills the stage's constant registers.
// docs/behaviour/shader-preshader-research.md has the envelope, the opcode table (measured on project-authored
// effects) and the units. Nothing here knows a parameter or a material: it parses one preshader body and runs it.
// Any word outside the qualified table refuses with a located diagnostic, so the effect stays on its hand adapter.
namespace eawr::presentation::shader_preshader {

inline constexpr std::uint32_t policy_version = 1U;

enum class Operation : std::uint8_t {
    move, negate, reciprocal, fraction, exp2, log2, reciprocal_square_root, sine, cosine, // one source
    minimum, maximum, less, greater_equal, add, multiply,                                                // two sources
    select,                                                                                 // three sources
    dot,                                                                                    // two sources, one result
};
// How the stream names its register files (the first field of every operand triple is always zero).
enum class Bank : std::uint8_t { literal = 1U, input = 2U, output = 4U, scratch = 7U };

struct Operand final { Bank bank{}; std::uint32_t index{}; };
struct Instruction final {
    Operation operation{};
    std::uint8_t width{};        // components of the result (and of every source, except a scalar-first one)
    bool scalar_first{};         // the first source is read at one element and replicated across the width
    std::uint8_t source_count{};
    std::array<Operand, 3U> sources{};
    Operand destination{};
};
struct Limits final {
    std::size_t instructions{4096U}, literals{4096U}, floats{4096U};
};
struct Program final {
    std::uint32_t version{policy_version};
    std::vector<Instruction> instructions;
    std::vector<double> literals;
    // Sizes of the register files in elements (inputs and outputs are float4 registers laid out flat: register * 4 + lane).
    std::size_t input_floats{}, output_floats{}, scratch_floats{};
    std::vector<std::uint32_t> written; // ascending, unique output elements the program writes
    std::vector<std::uint32_t> read;    // ascending, unique input elements the program reads
};

// Accepts exactly the framed envelope (CTAB, PRSI, CLIT, FXLC in that order, exact consumption, both terminators) and only
// qualified opcode words. Source is used for diagnostics only.
[[nodiscard]] core::Result<Program> parse(const assets::Source& source, const assets::EffectExpression& expression,
    Limits limits = {});

struct Workspace final {
    std::vector<double> input, output, scratch;
};
[[nodiscard]] Workspace make_workspace(const Program& program);
// No allocation. Zeroes the output and scratch files, then runs the instructions in order. Inputs are read as given.
// Every result is plain IEEE double arithmetic; narrowing to float is the caller's one rounding point.
[[nodiscard]] core::Result<void> evaluate(const assets::Source& source, const Program& program, Workspace& workspace);

namespace diagnostic_codes {
inline constexpr std::string_view structure = "EAWR-SHADER-PRE-0001";
inline constexpr std::string_view unsupported = "EAWR-SHADER-PRE-0002";
inline constexpr std::string_view limit = "EAWR-SHADER-PRE-0003";
inline constexpr std::string_view workspace = "EAWR-SHADER-PRE-0004";
}
} // namespace eawr::presentation::shader_preshader
