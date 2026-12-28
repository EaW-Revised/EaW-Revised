#include "eawr/presentation/shader_bone_palette.hpp"

#include "eawr/presentation/shader_bindings.hpp"
#include "shader_diagnostic.hpp"
#include "shader_vertex_tokens.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <map>
#include <span>
#include <string_view>

namespace eawr::presentation::shader_bone_palette {
namespace {
using namespace shader_vertex_tokens;
using Bytes = std::vector<std::byte>;
using Result = core::Result<std::optional<Posed>>;
// The registers of one bone transform, and the shader token layout (public Direct3D 9 shader format).
constexpr std::uint32_t transform_registers = 3U, most_bones = 24U;
// Instructions calculated for the proof of the bone number, for all bones together. The effects of the game need under 1,500.
constexpr std::size_t calculation_limit = 8192U;
constexpr std::uint32_t frc_opcode = 19U, dcl_opcode = 31U, expp_opcode = 78U, def_opcode = 81U, normal_usage = 3U;
constexpr std::uint32_t bone_number_part = 3U; // the vertex holds its bone number in the fourth part of the normal

constexpr std::string_view unproven = "the effect does not show that it takes the bone its vertex names";
struct Palette final { std::uint32_t first{}, count{}; };

std::optional<Palette> palette_of(const assets::EffectView& effect, const assets::EffectProgram& program) {
    std::optional<Palette> found;
    for (const auto& item : program.constants) {
        if (item.register_set != assets::EffectRegisterSet::floating4) continue;
        for (std::size_t index = 0U; index < effect.parameters.size(); ++index) {
            const auto value = effect.parameters[index].value;
            if (value >= effect.values.size() || effect.values[value].type >= effect.types.size()
                || effect.types[effect.values[value].type].name != item.name) continue;
            const auto input = shader_bindings::parameter_engine_input(effect, index);
            if (!input || input.value() != shader_bindings::EngineInput::skin_palette) continue;
            if (found) fail("a vertex program with two bone palettes is not supported");
            found = Palette{item.register_index, item.register_count};
        }
    }
    return found;
}
// Both rewrites only replace or drop words. Size the buffer once to avoid reallocating
// while writing a token, which triggers a false free-nonheap-object warning on GCC 14.
void put(Bytes& out, std::size_t& written, const std::uint32_t token) {
    for (unsigned part = 0U; part < 4U; ++part) out.at(written++) = static_cast<std::byte>((token >> (part * 8U)) & 255U);
}
// SAC-34: in shader model 1 the second part of `expp` is the fraction of its operand, and compilers write every fraction so.
// The translator's library has no output for `expp`; `frc` gives the same number. Nothing when there is nothing to replace.
Bytes with_fractions(const std::span<const std::byte> bytes) {
    auto tokens = words(bytes);
    bool changed{};
    for (std::size_t at = 1U; at < tokens.size() && tokens[at] != end_token;) {
        const auto opcode = tokens[at] & 0xffffU;
        if (opcode == comment_opcode) { at += 1U + ((tokens[at] >> 16U) & 0x7fffU); continue; }
        if (opcode == def_opcode) { at += 6U; continue; } // its numbers can look like anything
        const auto begin = at++;
        while (at < tokens.size() && (tokens[at] & parameter_bit)) ++at;
        if (opcode != expp_opcode || at - begin != 3U || write_mask(tokens[begin + 1U]) != 2U) continue;
        const auto parts = (tokens[begin + 2U] >> 16U) & 255U;
        if (parts != (parts & 3U) * 0x55U) continue; // one component, given to all
        tokens[begin] = (tokens[begin] & ~0xffffU) | frc_opcode;
        changed = true;
    }
    if (!changed) return {};
    Bytes out(bytes.size());
    std::size_t written{};
    for (const auto token : tokens) put(out, written, token);
    return out;
}
// The components of a source register that matter when only `mask` of the result is wanted.
std::uint32_t read_mask(const Reads reads, const std::uint32_t token, const std::uint32_t mask) {
    std::uint32_t result{};
    for (std::uint32_t lane = 0U; lane < 4U; ++lane) {
        const bool wanted = reads == Reads::per_component ? (mask >> lane & 1U) != 0U : reads == Reads::three ? lane < 3U : true;
        if (wanted) result |= 1U << ((token >> (16U + lane * 2U)) & 3U);
    }
    return result;
}
using Parts = std::array<std::uint32_t, 32U>; // one component mask per register
void need(Parts& temporaries_read, Parts& inputs_read, const Instruction& item, const std::uint32_t wanted) {
    for (const auto& source : item.sources) {
        const auto type = register_type(source.token), index = register_index(source.token);
        if (type != temporary && type != vertex_input) continue;
        if (index >= temporaries_read.size()) fail("a register of the vertex program is out of range");
        (type == temporary ? temporaries_read : inputs_read)[index] |= read_mask(item.reads, source.token, wanted);
    }
}
// The parts of the vertex the bone number is made from.
Parts bone_number(const std::vector<Instruction>& instructions, const std::size_t lookup) {
    Parts wanted{}, inputs{};
    need(wanted, inputs, instructions[lookup], write_mask(instructions[lookup].destination));
    for (std::size_t index = lookup; index-- > 0U;) {
        const auto& item = instructions[index];
        if (item.reads == Reads::declaration || register_type(item.destination) != temporary) continue;
        if (register_index(item.destination) >= wanted.size()) fail("a register of the vertex program is out of range");
        auto& open = wanted[register_index(item.destination)];
        const auto made = write_mask(item.destination) & open;
        if (made == 0U) continue;
        open &= ~made;
        need(wanted, inputs, item, made);
    }
    return inputs;
}
// Whether an indexed read uses the very part of the index register that this instruction writes.
bool reads_index(const Source& source, const std::uint32_t written) {
    const auto lane = static_cast<std::uint32_t>(std::countr_zero(write_mask(written)));
    if (register_index(source.index) != register_index(written) || ((source.index >> 24U) & 15U) != 0U || (source.index & relative_bit)) return false;
    for (std::uint32_t part = 0U; part < 4U; ++part) if (((source.index >> (16U + part * 2U)) & 3U) != lane) return false;
    return true;
}
using Literals = std::map<std::uint32_t, std::array<float, 4U>>; // the numbers the program holds itself, by register
Literals literals_of(const std::vector<Instruction>& instructions) {
    Literals result;
    for (const auto& item : instructions) {
        if ((item.opcode_token & 0xffffU) != def_opcode) continue;
        std::array<float, 4U> value{};
        for (std::size_t part = 0U; part < value.size(); ++part) value[part] = std::bit_cast<float>(item.raw[1U + part]);
        result.emplace(register_index(item.raw[0U]), value);
    }
    return result;
}
using Value = std::optional<float>; // nothing: not known
// The address the lookup gets when the vertex holds this bone number. Known are the number and the literals of the program;
// every other input, constant and unlisted instruction is unknown, and so is all that is made from them.
Value lookup_address(const std::vector<Instruction>& instructions, const Literals& literals, const std::size_t lookup,
    const std::uint32_t input, const float number) {
    std::array<std::array<Value, 4U>, 32U> registers{};
    const auto literal = [&](const std::uint32_t index, const std::uint32_t part) -> Value {
        const auto found = literals.find(index);
        return found == literals.end() ? Value{} : Value{found->second[part]};
    };
    const auto known = [&](const Source& source, const std::uint32_t lane) -> Value {
        const auto type = register_type(source.token), index = register_index(source.token);
        const auto part = (source.token >> (16U + lane * 2U)) & 3U, modifier = (source.token >> 24U) & 15U;
        if (source.relative || modifier > 1U) return {}; // 1 is the minus sign
        Value value;
        if (type == vertex_input && index == input && part == bone_number_part) value = number;
        else if (type == constant) value = literal(index, part);
        else if (type == temporary && index < registers.size()) value = registers[index][part];
        return value && modifier == 1U ? Value{-*value} : value;
    };
    const auto calculate = [&](const Instruction& item, const std::uint32_t lane) -> Value {
        if ((item.destination >> 20U) & 0xffU) return {}; // a changed result
        const auto opcode = item.opcode_token & 0xffffU;
        std::array<float, 3U> from{};
        if (item.sources.empty() || item.sources.size() > from.size()) return {};
        for (std::size_t index = 0U; index < item.sources.size(); ++index) {
            const auto value = known(item.sources[index], opcode == 78U ? 3U : lane);
            if (!value) return {};
            from[index] = *value;
        }
        switch (opcode) {
        case 1U: case 46U: return from[0U];
        case 2U: return from[0U] + from[1U];
        case 3U: return from[0U] - from[1U];
        case 4U: return from[0U] * from[1U] + from[2U];
        case 5U: return from[0U] * from[1U];
        case 10U: return std::min(from[0U], from[1U]);
        case 11U: return std::max(from[0U], from[1U]);
        case 12U: return from[0U] < from[1U] ? 1.0F : 0.0F;
        case 13U: return from[0U] >= from[1U] ? 1.0F : 0.0F;
        case 19U: return from[0U] - std::floor(from[0U]);
        case 35U: return std::fabs(from[0U]);
        case 78U: return lane == 1U ? Value{from[0U] - std::floor(from[0U])} : Value{}; // its second part is the fraction
        default: return {};
        }
    };
    for (std::size_t index = 0U; index <= lookup; ++index) {
        const auto& item = instructions[index];
        if (item.reads == Reads::declaration) continue;
        std::array<Value, 4U> made{};
        for (std::uint32_t lane = 0U; lane < 4U; ++lane)
            if (write_mask(item.destination) >> lane & 1U) made[lane] = calculate(item, lane);
        if (index == lookup) return made[static_cast<std::size_t>(std::countr_zero(write_mask(item.destination)))];
        if (register_type(item.destination) != temporary) continue;
        const auto to = register_index(item.destination);
        if (to >= registers.size()) return {};
        for (std::uint32_t lane = 0U; lane < 4U; ++lane)
            if (write_mask(item.destination) >> lane & 1U) registers[to][lane] = made[lane];
    }
    return {};
}
// Whether the lookup lands on the vertex's own bone, for every bone the palette holds.
bool finds_own_bone(const std::vector<Instruction>& instructions, const std::size_t lookup, const std::uint32_t bones) {
    std::optional<std::uint32_t> normal;
    for (const auto& item : instructions)
        if ((item.opcode_token & 0xffffU) == dcl_opcode && (item.raw[0U] & 31U) == normal_usage && ((item.raw[0U] >> 16U) & 15U) == 0U)
            normal = register_index(item.raw[1U]);
    if (!normal) return false;
    if ((lookup + 1U) * bones > calculation_limit) fail("the effect takes too many steps to make its bone number");
    const auto literals = literals_of(instructions);
    for (std::uint32_t bone = 0U; bone < bones; ++bone) {
        const auto address_value = lookup_address(instructions, literals, lookup, *normal, static_cast<float>(bone));
        if (!address_value || *address_value != static_cast<float>(bone * transform_registers)) return false;
    }
    return true;
}
// SAC-35. The B4I4 formats store four normalized byte indices in colour order. Check that the
// program restores their order and rounds each to the first register of its own transform.
constexpr std::uint32_t operand(std::uint32_t type, std::uint32_t number, std::uint32_t components) {
    return parameter_bit | (type << 28U) | (components << 16U) | number;
}
constexpr std::uint32_t all_parts = 15U, xyzw = 0xe4U, zyxw = 0xc6U;
constexpr std::string_view bad_blend = "the effect does more than blend the four bones of its vertex";
void fold_weighted_rows(std::vector<Instruction>& code, const std::size_t lookup, const Palette palette) {
    std::optional<std::uint32_t> position, weights, indices;
    Parts declared{};
    for (auto& item : code) {
        if ((item.opcode_token & 0xffffU) != dcl_opcode || register_type(item.raw[1U]) != vertex_input) continue;
        const auto input = register_index(item.raw[1U]);
        if (input >= declared.size() || declared[input]) fail(bad_blend);
        const auto usage = item.raw[0U] & 31U;
        // Only colours and texture coordinates are unchanged by the renderer's skeleton.
        // In particular a blended direction can have lost its original length.
        declared[input] = usage == 5U || usage == 10U ? 1U : 2U;
        if (usage == 0U) {
            if (position || item.raw[0U] != parameter_bit || item.raw[1U] != operand(vertex_input, input, all_parts))
                fail(bad_blend);
            position = input;
        }
        if (usage != 1U && usage != 2U) continue; // BLENDWEIGHT and BLENDINDICES
        auto& slot = usage == 1U ? weights : indices;
        if (slot || item.raw[0U] != (parameter_bit | usage)
            || item.raw[1U] != operand(vertex_input, input, all_parts)) fail(bad_blend);
        slot = input;
        item.dropped = true;
    }
    if (!position || !weights || !indices || !lookup) fail(bad_blend);
    const auto& scale = code[lookup - 1U];
    const auto& move = code[lookup];
    const auto temp = register_index(scale.destination);
    if (scale.opcode_token != 0x03000005U || scale.destination != operand(temporary, temp, all_parts)
        || scale.sources[0U].token != operand(vertex_input, *indices, zyxw)
        || move.opcode_token != 0x0200002eU || move.destination != operand(address, 0U, all_parts)
        || move.sources[0U].token != operand(temporary, temp, xyzw)) fail(bad_blend);
    const auto factor = scale.sources[1U].token;
    const auto number = register_index(factor);
    if (factor != operand(constant, number, 0U) || (number >= palette.first && number - palette.first < palette.count))
        fail(bad_blend);
    std::optional<float> multiplier;
    for (const auto& item : code) {
        if ((item.opcode_token & 0xffffU) != def_opcode) continue;
        const auto reg = register_index(item.raw.front());
        if (reg >= palette.first && reg - palette.first < palette.count) fail(bad_blend);
        if (reg != number) continue;
        if (multiplier || item.raw.front() != operand(constant, number, all_parts)) fail(bad_blend);
        multiplier = std::bit_cast<float>(item.raw[1U]);
    }
    if (!multiplier) fail(bad_blend);
    for (std::uint32_t bone = 0U; bone < palette.count / transform_registers; ++bone) {
        const auto value = static_cast<float>(bone) / 255.0F * *multiplier;
        if (!(std::abs(value - static_cast<float>(bone * transform_registers)) < 0.5F)) fail(bad_blend);
    }

    // Four consecutive terms must each multiply the same row by the weight of the indexing
    // lane, exactly once. After posing, the four rows are identical and the weights sum to one.
    std::uint32_t rows{};
    Parts unavailable{};
    for (std::size_t at = 0U; at < code.size(); ++at) {
        auto& item = code[at];
        if (at == lookup - 1U || at == lookup || item.reads == Reads::declaration) continue;
        if (item.sources.size() < 2U || !item.sources[1U].relative) {
            for (const auto& src : item.sources) {
                const auto type = register_type(src.token), reg = register_index(src.token);
                if (src.relative || (type == vertex_input && (reg >= declared.size() || declared[reg] != 1U))) fail(bad_blend);
                if (type == temporary && (reg >= unavailable.size()
                    || (read_mask(item.reads, src.token, write_mask(item.destination)) & unavailable[reg]))) fail(bad_blend);
            }
            if (register_type(item.destination) == temporary) {
                const auto reg = register_index(item.destination);
                if (reg >= unavailable.size()) fail(bad_blend);
                unavailable[reg] &= ~write_mask(item.destination);
            }
            continue;
        }
        const auto row = register_index(item.sources[1U].token) - palette.first;
        const auto dest = register_index(item.destination);
        if (at <= lookup || code.size() - at < 5U || dest >= unavailable.size()
            || row >= transform_registers || (rows & (1U << row))) fail(bad_blend);
        rows |= 1U << row;
        std::uint32_t lanes{};
        for (std::size_t term = 0U; term < 4U; ++term) {
            auto& op = code[at + term];
            if (op.opcode_token != (term ? 0x05000004U : 0x04000005U)
                || op.destination != operand(temporary, dest, all_parts)) fail(bad_blend);
            const auto lane = (op.sources[0U].token >> 16U) & 3U;
            const auto swizzle = lane * 0x55U;
            if ((lanes & (1U << lane)) || op.sources[0U].token != operand(vertex_input, *weights, swizzle)
                || op.sources[1U].token != (operand(constant, palette.first + row, xyzw) | relative_bit)
                || op.sources[1U].index != operand(address, 0U, swizzle)
                || (term && op.sources[2U].token != operand(temporary, dest, xyzw))) fail(bad_blend);
            lanes |= 1U << lane;
            if (term) op.dropped = true;
        }
        // The entire row must go straight into a position dot. No other instruction may
        // observe it, including a later read of a component the dot did not overwrite.
        const auto& dot = code[at + 4U];
        if (dot.opcode_token != 0x03000009U || dot.sources[0U].token != operand(vertex_input, *position, xyzw)
            || dot.sources[1U].token != operand(temporary, dest, xyzw)
            || write_mask(dot.destination) != (1U << row) || ((dot.destination >> 20U) & 255U)) fail(bad_blend);
        unavailable[dest] = all_parts;
        if (register_type(dot.destination) == temporary) {
            const auto reg = register_index(dot.destination);
            if (reg >= unavailable.size()) fail(bad_blend);
            unavailable[reg] &= ~write_mask(dot.destination);
        } else if (dot.destination != operand(4U, 0U, 1U << row)) fail(bad_blend); // oPos
        item.opcode_token = 0x02000001U; // mov the selected row, preserving its origin for the liveness check
        item.sources = {item.sources[1U]};
        at += 4U;
    }
    if (rows != 7U) fail(bad_blend);
}
Result pose_with_format(const assets::EffectView& effect, const assets::EffectProgram& program,
    const std::size_t most_bytes, const VertexFormat format) {
    try {
        if (program.stage != assets::EffectProgramStage::vertex) return Result::success(std::nullopt);
        const auto palette = palette_of(effect, program);
        if (!palette) return Result::success(std::nullopt);
        if (palette->count == 0U || palette->count % transform_registers != 0U) fail("the bone palette is not made of three-register transforms");
        if (palette->count > most_bones * transform_registers) fail("the bone palette holds more than 24 bones");
        if (program.bytes.size() > most_bytes) fail("the vertex programs with bones are too large");
        if (program.major > 2U || program.bytes.size() < 8U || program.bytes.size() % 4U != 0U) fail("a bone palette in this shader model is not supported");
        const auto tokens = words(program.bytes);
        auto instructions = read(tokens, program.major >= 2U);
        std::optional<std::size_t> lookup;
        for (std::size_t index = 0U; index < instructions.size(); ++index) {
            if (instructions[index].reads == Reads::declaration || register_type(instructions[index].destination) != address) continue;
            if (lookup) fail("the effect blends two or more bones");
            lookup = index;
        }
        const bool weighted = lookup && format == VertexFormat::weighted_skin;
        if (weighted) {
            if (program.major != 2U) fail(bad_blend);
            fold_weighted_rows(instructions, *lookup, *palette);
        } else if (lookup && std::popcount(write_mask(instructions[*lookup].destination)) != 1)
            fail("the effect blends two or more bones");
        const auto selector = lookup ? bone_number(instructions, *lookup) : Parts{};
        const bool own_bone = weighted || (lookup && finds_own_bone(instructions, *lookup, palette->count / transform_registers));
        // Every bone is the first bone: row 0, 1 or 2 of the picked transform is that row of the first one.
        for (auto& item : instructions) for (auto& source : item.sources) {
            if (!source.relative) {
                if (register_type(source.token) == address) fail("the effect uses the bone number for something else than the lookup");
                continue;
            }
            const auto index = register_index(source.token);
            if (register_type(source.token) != constant || index < palette->first || index - palette->first >= palette->count)
                fail("a computed index reads another constant than the bone palette");
            if (index - palette->first >= transform_registers) fail("the effect blends two or more bones");
            if (!weighted && lookup && !reads_index(source, instructions[*lookup].destination)) fail(unproven);
            source.token &= ~relative_bit;
        }
        // Then nothing needs the index, nor what was calculated only for it. Straight-line code: one pass from the end.
        Parts live{}, inputs{};
        bool picks_bone{}, before_lookup{};
        for (auto item = instructions.rbegin(); item != instructions.rend(); ++item) {
            if (item->dropped || item->reads == Reads::declaration) continue;
            const auto type = register_type(item->destination), index = register_index(item->destination);
            auto wanted = write_mask(item->destination);
            if (type == address) { item->dropped = true; continue; }
            if (type == temporary) {
                if (index >= live.size()) fail("a register of the vertex program is out of range");
                wanted &= live[index];
                if (wanted == 0U) { item->dropped = true; continue; }
                live[index] &= ~wanted;
                if (item->reads == Reads::per_component) item->destination = (item->destination & ~0x000f0000U) | (wanted << 16U);
                else live[index] &= ~write_mask(item->destination);
            }
            need(live, inputs, *item, wanted);
            for (const auto& source : item->sources) {
                if (source.relative) { // only palette rows are indexed, checked above
                    picks_bone = true;
                    before_lookup = before_lookup || !lookup || static_cast<std::size_t>(instructions.rend() - item) <= *lookup;
                    continue;
                }
                const auto row = register_index(source.token);
                if (register_type(source.token) == constant && row >= palette->first && row - palette->first < palette->count)
                    fail("the effect reads a bone at a fixed place, not the one its vertex picks");
            }
        }
        for (std::size_t index = 0U; index < inputs.size(); ++index)
            if (inputs[index] & selector[index]) fail("the effect uses the bone number for something else than the lookup");
        if (picks_bone && (!own_bone || before_lookup)) fail(unproven);
        Bytes out(program.bytes.size());
        std::size_t written{};
        put(out, written, tokens.front());
        for (const auto& item : instructions) {
            if (item.dropped) continue;
            const auto length = static_cast<std::uint32_t>(1U + item.sources.size());
            put(out, written, item.reads == Reads::declaration || program.major < 2U ? item.opcode_token
                : (item.opcode_token & ~0x0f000000U) | (length << 24U));
            for (const auto token : item.comment) put(out, written, token);
            for (const auto token : item.raw) put(out, written, token);
            if (item.reads == Reads::declaration) continue;
            put(out, written, item.destination);
            for (const auto& source : item.sources) put(out, written, source.token);
        }
        put(out, written, end_token);
        out.resize(written);
        return Result::success(Posed{std::move(out), picks_bone, weighted});
    } catch (const Failure& failure) {
        return Result::failure(shader_detail::diagnostic(program.source.logical_path.empty() ? effect.source : program.source,
            refusal_code, failure.message, program.byte_offset));
    }
}
} // namespace

Result pose_program(const assets::EffectView& effect, const assets::EffectProgram& program, const std::size_t most_bytes) {
    return pose_with_format(effect, program, most_bytes, declared_format(effect));
}
EffectBones pose_effect(const assets::EffectView& effect) {
    EffectBones result;
    const auto format = declared_format(effect);
    std::size_t left = effect_bytes;
    result.programs.resize(effect.programs.size()); result.refused.resize(effect.programs.size());
    result.respelled.resize(effect.programs.size());
    for (std::size_t index = 0U; index < effect.programs.size() && index < 4096U; ++index) {
        auto posed = pose_with_format(effect, effect.programs[index], std::min(program_bytes, left), format);
        if (posed) {
            result.programs[index] = std::move(posed).value();
            if (result.programs[index]) left -= effect.programs[index].bytes.size();
        } else result.refused[index] = posed.error();
        const auto& program = effect.programs[index];
        auto& own = result.programs[index];
        if (program.stage != assets::EffectProgramStage::vertex || program.major != 1U || result.refused[index]
            || program.bytes.size() % 4U != 0U || (!own && program.bytes.size() > std::min(program_bytes, left))) continue;
        auto respelled = with_fractions(own ? std::span<const std::byte>(own->bytes) : program.bytes);
        if (respelled.empty()) continue;
        if (own) own->bytes = std::move(respelled);
        else { left -= program.bytes.size(); result.respelled[index] = std::move(respelled); }
    }
    return result;
}
std::optional<assets::EffectView> posed_view(const assets::EffectView& effect, const EffectBones& bones) {
    std::optional<assets::EffectView> result;
    for (std::size_t index = 0U; index < bones.programs.size(); ++index) {
        const auto& bytes = bones.programs[index] ? bones.programs[index]->bytes : bones.respelled[index];
        if (bytes.empty()) continue;
        if (!result) result = effect;
        result->programs[index].bytes = bytes;
    }
    return result;
}
VertexFormat declared_format(const assets::EffectView& effect) {
    // A group can repeat a reference to the same text. Bound each comparison by the longest
    // supported spelling, including its terminating zero.
    constexpr std::size_t max_layout_bytes = sizeof("alD3dVertRSkinNU2U3U3");
    std::optional<std::string_view> declared;
    const auto accept = [&](const std::size_t index) {
        if (index >= effect.values.size()) return false;
        const auto& value = effect.values[index];
        if (value.type >= effect.types.size()) return false;
        const auto& type = effect.types[value.type];
        if (type.name != "_ALAMO_VERTEX_TYPE") return true;
        if (type.kind != assets::EffectValueKind::text || type.value_class != assets::EffectValueCategory::object
            || type.array_count || value.initializer || value.object_slots.size() != 1U) return false;
        const auto slot = value.object_slots.front();
        if (!slot || slot >= effect.objects.size()) return false;
        const auto& object = effect.objects[slot];
        if (object.kind != assets::EffectValueKind::text || !object.has_payload || object.initializer || object.program
            || object.expression || (object.resolved_object && *object.resolved_object != slot)
            || object.bytes.empty() || object.bytes.size() > max_layout_bytes || object.bytes.back() != std::byte{}) return false;
        const std::string_view name{reinterpret_cast<const char*>(object.bytes.data()), object.bytes.size() - 1U};
        if (declared && *declared != name) return false;
        declared = name;
        return true;
    };
    for (const auto& parameter : effect.parameters) {
        if (!accept(parameter.value)) return VertexFormat::unknown;
        const auto& type = effect.types[effect.values[parameter.value].type];
        if (type.name == "_ALAMO_STRING_GROUP") {
            for (const auto index : parameter.annotations)
                if (!accept(index)) return VertexFormat::unknown;
        }
    }
    if (!declared) return VertexFormat::ordinary;
    const auto name = *declared;
    if (name == "alD3dVertRSkinNU2") return VertexFormat::packed_skin;
    if (name == "alD3dVertB4I4NU2U3U3" || name == "alD3dVertB4I4NU2C") return VertexFormat::weighted_skin;
    if (name == "alD3dVertNU2" || name == "alD3dVertNU2C" || name == "alD3dVertNU2U3U3"
        || name == "alD3dVertRSkinNU2U3U3" || name == "alD3dVertGrass") return VertexFormat::ordinary;
    return VertexFormat::unknown;
}
bool packed_uv(VertexFormat format, const EffectBones& bones, const std::size_t vertex_program) {
    const auto& posed = bones.programs[vertex_program];
    return format == VertexFormat::packed_skin && posed && posed->picks_bone;
}
void mark(shader_material::Program& program, const EffectBones& bones, const std::size_t vertex_program) {
    const auto& posed = bones.programs[vertex_program];
    program.bone_inputs = posed.has_value();
    program.posed_bones = posed && posed->picks_bone;
    program.weighted_bones = posed && posed->weighted && posed->picks_bone;
}
} // namespace eawr::presentation::shader_bone_palette
