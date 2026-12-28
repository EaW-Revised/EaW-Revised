#include "eawr/presentation/shader_preshader.hpp"
#include "shader_diagnostic.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace eawr::presentation::shader_preshader {
namespace {
using namespace diagnostic_codes;
using assets::EffectCommentKind;
struct Failure final { std::string_view code; std::string message; std::size_t offset; };
[[noreturn]] void fail(std::string_view code, std::string message, std::size_t offset) { throw Failure{code, std::move(message), offset}; }

constexpr std::uint32_t tag_prsi = 0x49535250U;      // "PRSI"
constexpr std::uint32_t version_a = 0x46580200U, version_b = 0x46580201U;
constexpr std::uint32_t terminator_a = 0xf0f0f0f0U, terminator_b = 0x0f0f0f0fU;
// PRSI is a header of nine dwords, a range count n and n (first register, register count) pairs, then two zero dwords: 9 + 2n
// dwords after the tag (SH-PRE-02). Stock effects carry one range (11 dwords); a program that writes two separate register
// runs carries two (13 dwords).
constexpr std::size_t prsi_fixed_dwords = 9U;
constexpr std::size_t prsi_count_dword = 6U;

std::uint32_t word(std::span<const std::byte> bytes, std::size_t at) {
    std::uint32_t bits{};
    for (unsigned i = 0U; i < 4U; ++i) bits |= std::to_integer<std::uint32_t>(bytes[at + i]) << (8U * i);
    return bits;
}
double real(std::span<const std::byte> bytes, std::size_t at) {
    std::uint64_t bits{};
    for (unsigned i = 0U; i < 8U; ++i) bits |= std::to_integer<std::uint64_t>(bytes[at + i]) << (8U * i);
    double value; std::memcpy(&value, &bits, sizeof value); return value;
}

struct Opcode final { Operation operation; std::uint8_t sources; };
// Measured: each row is one word class (bits 30..28), one operation number (bits 27..16) and what the effect
// compiler emits for it (research note SH-PRE-03/05).
bool decode(std::uint32_t word_value, Opcode& out) {
    const auto cls = (word_value >> 28U) & 7U, number = (word_value >> 16U) & 0xfffU;
    const auto one = [&](Operation operation) { out = {operation, 1U}; return true; };
    const auto two = [&](Operation operation) { out = {operation, 2U}; return true; };
    switch (cls) {
    case 1U:
        switch (number) {
        case 0x000U: return one(Operation::move);
        case 0x010U: return one(Operation::negate);
        case 0x030U: return one(Operation::reciprocal);
        case 0x040U: return one(Operation::fraction);
        case 0x050U: return one(Operation::exp2);
        case 0x060U: return one(Operation::log2);
        case 0x070U: return one(Operation::reciprocal_square_root);
        case 0x080U: return one(Operation::sine);
        case 0x090U: return one(Operation::cosine);
        default: return false;
        }
    case 2U:
        switch (number) {
        case 0x000U: return two(Operation::minimum);
        case 0x010U: return two(Operation::maximum);
        case 0x020U: return two(Operation::less);
        case 0x030U: return two(Operation::greater_equal);
        case 0x040U: return two(Operation::add);
        case 0x050U: return two(Operation::multiply);
        default: return false;
        }
    case 3U: if (number != 0x000U) return false; out = {Operation::select, 3U}; return true;
    case 5U: if (number != 0x000U) return false; return two(Operation::dot);
    default: return false;
    }
}
void grow(std::size_t& size, std::size_t index, std::size_t count, std::size_t budget, std::size_t offset) {
    if (index > budget || count > budget - index) fail(diagnostic_codes::limit, "preshader register file exceeds its budget", offset);
    size = std::max(size, index + count);
}
// The output-register runs a stage preshader declares (vec4 registers). The evaluator sizes its files from FXLC; PRSI is read
// to prove the block has the measured shape and to cross-check what FXLC writes.
std::vector<std::pair<std::size_t, std::size_t>> read_prsi(std::span<const std::byte> bytes, std::size_t at) {
    const auto dwords = bytes.size() / 4U - 1U;
    const bool framed = bytes.size() % 4U == 0U && bytes.size() >= 4U && dwords >= prsi_fixed_dwords + 2U && (dwords - prsi_fixed_dwords) % 2U == 0U;
    const auto bad = [&](const char* why) {
        fail(structure, std::string("preshader PRSI block is not qualified: ") + why + " (" + std::to_string(bytes.size()) + " bytes)", at);
    };
    if (!framed) bad("unexpected size");
    const auto dword = [&](std::size_t i) { return word(bytes, 4U + i * 4U); };
    const auto count = std::size_t{dword(prsi_count_dword)};
    if (count == 0U || dwords != prsi_fixed_dwords + 2U * count) bad("range count disagrees with its size");
    std::vector<std::pair<std::size_t, std::size_t>> ranges;
    ranges.reserve(count);
    std::size_t end = 0U;
    for (std::size_t i = 0U; i < count; ++i) {
        const auto first = std::size_t{dword(7U + 2U * i)}, size = std::size_t{dword(8U + 2U * i)};
        if (size == 0U || first > 0xffffU || size > 0xffffU || (i != 0U && first <= end)) bad("ranges are empty, unordered or touching");
        ranges.emplace_back(first, size);
        end = first + size;
    }
    if (dword(0U) != ranges.front().first || dword(3U) != end - ranges.front().first || dword(1U) != 0U || dword(2U) != 0U
        || dword(4U) != 0U || dword(5U) != 0U || dword(dwords - 2U) != 0U || dword(dwords - 1U) != 0U)
        bad("header disagrees with its ranges");
    return ranges;
}
} // namespace

core::Result<Program> parse(const assets::Source& source, const assets::EffectExpression& expression, Limits limits) {
    std::size_t at_offset = expression.byte_offset;
    try {
        const auto& sections = expression.sections;
        // A stage preshader carries PRSI between its constant table and literals; an effect-level expression (a state or
        // parameter initializer) has the same envelope without it.
        const bool stage_form = sections.size() == 4U;
        const std::size_t clit_index = stage_form ? 2U : 1U, code_index = stage_form ? 3U : 2U;
        if ((sections.size() != 4U && sections.size() != 3U) || sections[0].kind != EffectCommentKind::constant_table
            || (stage_form && sections[1].tag != tag_prsi) || sections[clit_index].kind != EffectCommentKind::literal_table
            || sections[code_index].kind != EffectCommentKind::expression_code)
            fail(structure, "preshader sections are not CTAB, [PRSI,] CLIT, FXLC in order", at_offset);
        if (expression.version != version_a && expression.version != version_b)
            fail(unsupported, "preshader version is unsupported", at_offset);
        std::vector<std::pair<std::size_t, std::size_t>> ranges;
        if (stage_form) ranges = read_prsi(sections[1].bytes, sections[1].byte_offset);
        Program program;
        // CLIT: tag, count, count doubles; nothing else.
        const auto clit = sections[clit_index].bytes; const auto clit_at = sections[clit_index].byte_offset;
        if (clit.size() < 8U) fail(structure, "preshader literal table is truncated", clit_at);
        const auto literals = std::size_t{word(clit, 4U)};
        if (literals > limits.literals) fail(diagnostic_codes::limit, "preshader literal budget exceeded", clit_at);
        if (clit.size() != 8U + literals * 8U) fail(structure, "preshader literal table size disagrees with its count", clit_at);
        program.literals.reserve(literals);
        for (std::size_t i = 0U; i < literals; ++i) {
            const auto value = real(clit, 8U + i * 8U);
            if (!std::isfinite(value)) fail(unsupported, "preshader literal is not finite", clit_at + 8U + i * 8U);
            program.literals.push_back(value);
        }
        // FXLC: tag, count, instructions, the two terminator dwords; nothing else.
        const auto code = sections[code_index].bytes; const auto code_at = sections[code_index].byte_offset;
        if (code.size() < 8U) fail(structure, "preshader code is truncated", code_at);
        const auto count = std::size_t{word(code, 4U)};
        if (count > limits.instructions) fail(diagnostic_codes::limit, "preshader instruction budget exceeded", code_at);
        std::size_t at = 8U;
        program.instructions.reserve(count);
        for (std::size_t i = 0U; i < count; ++i) {
            const auto here = code_at + at;
            if (code.size() - at < 8U) fail(structure, "preshader instruction is truncated", here);
            const auto op = word(code, at); const auto arguments = std::size_t{word(code, at + 4U)};
            Opcode opcode{};
            const bool scalar_first = (op >> 31U) != 0U;
            const auto width = op & 0xffffU;
            if (!decode(op & 0x7fffffffU, opcode)) fail(unsupported, "preshader opcode is not qualified", here);
            if (width < 1U || width > 4U) fail(unsupported, "preshader component count is unsupported", here);
            if (scalar_first && (((op >> 28U) & 7U) != 2U)) fail(unsupported, "preshader scalar flag is only qualified on two-source arithmetic", here);
            if (arguments != opcode.sources) fail(structure, "preshader argument count disagrees with its opcode", here);
            const auto triples = (arguments + 1U) * 12U;
            if (code.size() - at - 8U < triples) fail(structure, "preshader operands are truncated", here);
            Instruction instruction{}; instruction.operation = opcode.operation; instruction.width = static_cast<std::uint8_t>(width);
            instruction.scalar_first = scalar_first; instruction.source_count = opcode.sources;
            const auto operand = [&](std::size_t k) {
                const auto base = at + 8U + k * 12U;
                if (word(code, base) != 0U) fail(unsupported, "preshader relative addressing is not qualified", code_at + base);
                const auto bank = word(code, base + 4U), index = word(code, base + 8U);
                if (bank != 1U && bank != 2U && bank != 4U && bank != 7U) fail(unsupported, "preshader register bank is unknown", code_at + base + 4U);
                return Operand{static_cast<Bank>(bank), index};
            };
            for (std::size_t k = 0U; k < opcode.sources; ++k) {
                const auto o = operand(k);
                if (o.bank == Bank::output) fail(unsupported, "preshader reads its output file", code_at + at + 8U + k * 12U + 4U);
                const auto elements = (k == 0U && scalar_first) ? 1U : std::size_t{width};
                const auto here_operand = code_at + at + 8U + k * 12U + 8U;
                if (o.bank == Bank::literal) {
                    if (o.index > program.literals.size() || elements > program.literals.size() - o.index)
                        fail(structure, "preshader literal read is out of range", here_operand);
                } else if (o.bank == Bank::input) {
                    grow(program.input_floats, o.index, elements, limits.floats, here_operand);
                    for (std::size_t e = 0U; e < elements; ++e) program.read.push_back(static_cast<std::uint32_t>(o.index + e));
                } else grow(program.scratch_floats, o.index, elements, limits.floats, here_operand);
                instruction.sources[k] = o;
            }
            const auto d = operand(opcode.sources);
            const auto dest_at = code_at + at + 8U + opcode.sources * 12U + 4U;
            if (d.bank != Bank::output && d.bank != Bank::scratch) fail(unsupported, "preshader destination bank is not writable", dest_at);
            const auto elements = opcode.operation == Operation::dot ? 1U : std::size_t{width};
            if (d.bank == Bank::output) {
                grow(program.output_floats, d.index, elements, limits.floats, dest_at);
                for (std::size_t e = 0U; e < elements; ++e) program.written.push_back(static_cast<std::uint32_t>(d.index + e));
            } else grow(program.scratch_floats, d.index, elements, limits.floats, dest_at);
            instruction.destination = d;
            program.instructions.push_back(instruction);
            at += 8U + triples;
        }
        if (code.size() - at != 8U || word(code, at) != terminator_a || word(code, at + 4U) != terminator_b)
            fail(structure, "preshader code does not end in its terminator pair", code_at + at);
        std::ranges::sort(program.written); program.written.erase(std::ranges::unique(program.written).begin(), program.written.end());
        if (stage_form) {
            // Every output register FXLC writes lies in a declared run.
            for (const auto floats : program.written) {
                const auto reg = std::size_t{floats} / 4U;
                const bool inside = std::ranges::any_of(ranges, [&](const auto& r) { return reg >= r.first && reg - r.first < r.second; });
                if (!inside) fail(structure, "preshader writes an output register outside its PRSI ranges", sections[1].byte_offset);
            }
        }
        std::ranges::sort(program.read); program.read.erase(std::ranges::unique(program.read).begin(), program.read.end());
        return core::Result<Program>::success(std::move(program));
    } catch (const Failure& failure) {
        return core::Result<Program>::failure(shader_detail::diagnostic(source, failure.code, failure.message, failure.offset));
    }
}

Workspace make_workspace(const Program& program) {
    Workspace result;
    result.input.assign(program.input_floats, 0.0); result.output.assign(program.output_floats, 0.0);
    result.scratch.assign(program.scratch_floats, 0.0);
    return result;
}

core::Result<void> evaluate(const assets::Source& source, const Program& program, Workspace& workspace) {
    if (program.version != policy_version || workspace.input.size() != program.input_floats
        || workspace.output.size() != program.output_floats || workspace.scratch.size() != program.scratch_floats)
        return core::Result<void>::failure(shader_detail::diagnostic(source, diagnostic_codes::workspace,
            "preshader workspace does not match its program", 0U));
    std::ranges::fill(workspace.output, 0.0); std::ranges::fill(workspace.scratch, 0.0);
    const auto file = [&](Bank bank) -> const double* {
        switch (bank) {
        case Bank::literal: return program.literals.data();
        case Bank::input: return workspace.input.data();
        default: return workspace.scratch.data();
        }
    };
    for (const auto& instruction : program.instructions) {
        std::array<std::array<double, 4U>, 3U> value{};
        // Decode admits at most 3 sources of at most 4 lanes; the bounds also tell GCC's -Warray-bounds so.
        const std::size_t sources = std::min<std::size_t>(instruction.source_count, value.size());
        const std::size_t lanes = std::min<std::size_t>(instruction.width, value[0].size());
        for (std::size_t k = 0U; k < sources; ++k) {
            const auto* base = file(instruction.sources[k].bank) + instruction.sources[k].index;
            const bool scalar = k == 0U && instruction.scalar_first;
            for (std::size_t lane = 0U; lane < lanes; ++lane) value[k][lane] = scalar ? base[0] : base[lane];
        }
        std::array<double, 4U> result{};
        double reduced = 0.0;
        for (std::size_t lane = 0U; lane < lanes; ++lane) {
            const auto a = value[0][lane], b = value[1][lane];
            switch (instruction.operation) {
            case Operation::move: result[lane] = a; break;
            case Operation::negate: result[lane] = -a; break;
            case Operation::reciprocal: result[lane] = 1.0 / a; break;
            case Operation::fraction: result[lane] = a - std::floor(a); break;
            case Operation::exp2: result[lane] = std::exp2(a); break;
            // SH-PRE-09: the original's effect runtime takes the magnitude, and its logarithm of zero is zero.
            case Operation::log2: result[lane] = a == 0.0 ? 0.0 : std::log2(std::fabs(a)); break;
            case Operation::reciprocal_square_root: result[lane] = 1.0 / std::sqrt(std::fabs(a)); break;
            case Operation::sine: result[lane] = std::sin(a); break;
            case Operation::cosine: result[lane] = std::cos(a); break;
            case Operation::minimum: result[lane] = std::min(a, b); break;
            case Operation::maximum: result[lane] = std::max(a, b); break;
            case Operation::less: result[lane] = a < b ? 1.0 : 0.0; break;
            case Operation::greater_equal: result[lane] = a >= b ? 1.0 : 0.0; break;
            case Operation::add: result[lane] = a + b; break;
            case Operation::multiply: result[lane] = a * b; break;
            case Operation::select: result[lane] = a >= 0.0 ? b : value[2][lane]; break;
            case Operation::dot: reduced += a * b; break;
            }
        }
        auto* destination = (instruction.destination.bank == Bank::output ? workspace.output.data() : workspace.scratch.data())
            + instruction.destination.index;
        if (instruction.operation == Operation::dot) destination[0] = reduced;
        else for (std::size_t lane = 0U; lane < lanes; ++lane) destination[lane] = result[lane];
    }
    return core::Result<void>::success();
}
} // namespace eawr::presentation::shader_preshader
