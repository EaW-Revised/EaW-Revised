#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

// The instructions of a vertex program as its token stream holds them (public Direct3D 9 shader format), for the steps that
// decide what a program does with its vertex: shader_bone_palette and shader_object_space.
namespace eawr::presentation::shader_vertex_tokens {
inline constexpr std::uint32_t end_token = 0x0000ffffU, comment_opcode = 0xfffeU, relative_bit = 0x2000U, parameter_bit = 0x80000000U;
inline constexpr std::uint32_t temporary = 0U, vertex_input = 1U, constant = 2U, address = 3U; // register types
inline constexpr std::size_t instruction_limit = 4096U;
struct Failure final { std::string_view message; };
[[noreturn]] inline void fail(std::string_view message) { throw Failure{message}; }

// How many components of each source an instruction reads.
enum class Reads : std::uint8_t { per_component, scalar, three, four, declaration };
struct Operation final { std::uint32_t opcode; std::uint8_t parameters; Reads reads; };
inline constexpr std::array operations{
    Operation{1U, 2U, Reads::per_component},   // mov
    Operation{2U, 3U, Reads::per_component},   // add
    Operation{3U, 3U, Reads::per_component},   // sub
    Operation{4U, 4U, Reads::per_component},   // mad
    Operation{5U, 3U, Reads::per_component},   // mul
    Operation{6U, 2U, Reads::scalar},          // rcp
    Operation{7U, 2U, Reads::scalar},          // rsq
    Operation{8U, 3U, Reads::three},           // dp3
    Operation{9U, 3U, Reads::four},            // dp4
    Operation{10U, 3U, Reads::per_component},  // min
    Operation{11U, 3U, Reads::per_component},  // max
    Operation{12U, 3U, Reads::per_component},  // slt
    Operation{13U, 3U, Reads::per_component},  // sge
    Operation{14U, 2U, Reads::scalar},         // exp
    Operation{15U, 2U, Reads::scalar},         // log
    Operation{16U, 2U, Reads::four},           // lit
    Operation{17U, 3U, Reads::four},           // dst
    Operation{18U, 4U, Reads::per_component},  // lrp
    Operation{19U, 2U, Reads::per_component},  // frc
    Operation{31U, 2U, Reads::declaration},    // dcl
    Operation{32U, 3U, Reads::scalar},         // pow
    Operation{33U, 3U, Reads::three},          // crs
    Operation{35U, 2U, Reads::per_component},  // abs
    Operation{36U, 2U, Reads::four},           // nrm
    Operation{46U, 2U, Reads::per_component},  // mova
    Operation{78U, 2U, Reads::scalar},         // expp
    Operation{79U, 2U, Reads::scalar},         // logp
    Operation{81U, 5U, Reads::declaration},    // def
};
constexpr std::uint32_t register_type(std::uint32_t token) { return ((token >> 28U) & 7U) | ((token >> 8U) & 0x18U); }
constexpr std::uint32_t register_index(std::uint32_t token) { return token & 0x7ffU; }
constexpr std::uint32_t write_mask(std::uint32_t token) { return (token >> 16U) & 15U; }

// relative: indexed in the program as it was read, by `index`, the operand for the index register.
struct Source final { std::uint32_t token{}; bool relative{}; std::uint32_t index{}; };
// Shader model 1 does not write the operand: it is always a0.x.
inline constexpr std::uint32_t implied_index = parameter_bit | (address << 28U);
struct Instruction final {
    std::uint32_t opcode_token{};
    Reads reads{};
    std::vector<std::uint32_t> raw;  // a declaration's parameters
    std::uint32_t destination{};
    std::vector<Source> sources;
    std::vector<std::uint32_t> comment; // the tokens of a comment that stands here
    bool dropped{};
};
inline std::vector<std::uint32_t> words(std::span<const std::byte> bytes) {
    std::vector<std::uint32_t> result(bytes.size() / 4U);
    for (std::size_t index = 0U; index < result.size(); ++index)
        for (unsigned part = 0U; part < 4U; ++part)
            result[index] |= std::to_integer<std::uint32_t>(bytes[index * 4U + part]) << (part * 8U);
    return result;
}
// The instructions of the program. Shader model 1 gives no lengths and holds the index register in a bit alone; later
// models give both the length and a token for the index register.
inline std::vector<Instruction> read(const std::vector<std::uint32_t>& tokens, const bool lengths) {
    std::vector<Instruction> result;
    std::size_t at = 1U;
    for (;;) {
        if (at >= tokens.size()) fail("the vertex program has no end");
        const auto token = tokens[at];
        if (token == end_token) return result;
        if (result.size() >= instruction_limit) fail("the vertex program is too long");
        const auto opcode = token & 0xffffU;
        Instruction item; item.opcode_token = token;
        ++at;
        if (opcode == comment_opcode) {
            const std::size_t size = (token >> 16U) & 0x7fffU;
            if (size > tokens.size() - at) fail("a comment of the vertex program is cut off");
            item.comment.assign(tokens.begin() + static_cast<std::ptrdiff_t>(at), tokens.begin() + static_cast<std::ptrdiff_t>(at + size));
            item.reads = Reads::declaration;
            at += size; result.push_back(std::move(item)); continue;
        }
        if (opcode == 0U) continue; // nop
        const auto known = std::ranges::find(operations, opcode, &Operation::opcode);
        if (known == operations.end()) fail("the vertex program holds an instruction the bone step does not know");
        if (token & 0x10000000U) fail("a predicated instruction is not supported beside a bone palette");
        item.reads = known->reads;
        const auto begin = at;
        const auto next = [&] { if (at >= tokens.size()) fail("an instruction of the vertex program is cut off"); return tokens[at++]; };
        if (item.reads == Reads::declaration) {
            for (std::uint8_t index = 0U; index < known->parameters; ++index) item.raw.push_back(next());
        } else {
            item.destination = next();
            if (!(item.destination & parameter_bit) || (item.destination & relative_bit)) fail("a written register is not supported beside a bone palette");
            for (std::uint8_t index = 1U; index < known->parameters; ++index) {
                Source source{next()};
                if (!(source.token & parameter_bit)) fail("a read register of the vertex program is malformed");
                if (source.token & relative_bit) {
                    source.relative = true;
                    source.index = lengths ? next() : implied_index;
                    if (register_type(source.index) != address) fail("a constant is indexed by something other than the bone index");
                }
                item.sources.push_back(source);
            }
        }
        if (lengths && at - begin != ((token >> 24U) & 15U)) fail("an instruction of the vertex program has another length than it says");
        result.push_back(std::move(item));
    }
}
} // namespace eawr::presentation::shader_vertex_tokens
