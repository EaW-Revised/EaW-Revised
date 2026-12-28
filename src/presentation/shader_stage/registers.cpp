#include "internal.hpp"

// What Direct3D 9 allows in a compiled program, as a list for each version. Whatever is not on the list is refused here, before
// any library reads the program. Left out on purpose, although Direct3D has them: subroutines, which the library does not translate.
namespace eawr::presentation::shader_runtime::detail {
namespace {
enum Version : std::uint32_t { vs11 = 1U, vs20 = 2U, vs30 = 4U, ps11 = 8U, ps12 = 16U, ps13 = 32U, ps14 = 64U, ps20 = 128U, ps30 = 256U };
constexpr std::uint32_t vertex = vs11 | vs20 | vs30, early = ps11 | ps12 | ps13, version1 = early | ps14, pixel = version1 | ps20 | ps30,
    every = vertex | pixel, newer = vs20 | vs30 | ps20 | ps30, common = vertex | ps20 | ps30, full = vs30 | ps30;

// The register types of a parameter token. Type 3 is a0 in a vertex program and t# in a pixel program.
enum Register : std::uint32_t {
    temporary, input, constant, address_or_texture, rasterizer_output, attribute_output, output, integer_constant, colour_output,
    depth_output, sampler, boolean_constant = 14U, loop_counter = 15U, miscellaneous = 17U, predicate = 19U, register_types,
};
constexpr std::uint32_t set(const std::initializer_list<Register> types) {
    std::uint32_t out{};
    for (const auto type : types) out |= 1U << type;
    return out;
}
// How many registers of each type a version has, in the order of `Version`. None: the type does not exist there.
constexpr std::array<std::array<std::uint16_t, 9>, register_types> counts{{
    {12, 12, 32, 2, 2, 2, 6, 32, 32},        // r#
    {16, 16, 16, 2, 2, 2, 2, 2, 10},         // v#
    {256, 256, 256, 8, 8, 8, 8, 32, 224},    // c#
    {1, 1, 1, 4, 4, 4, 6, 8, 0},             // a0 or t#
    {3, 3, 0, 0, 0, 0, 0, 0, 0},             // oPos, oFog, oPts
    {2, 2, 0, 0, 0, 0, 0, 0, 0},             // oD#
    {8, 8, 12, 0, 0, 0, 0, 0, 0},            // oT#, or o# in version 3
    {0, 16, 16, 0, 0, 0, 0, 0, 16},          // i#
    {0, 0, 0, 0, 0, 0, 0, 4, 4},             // oC#
    {0, 0, 0, 0, 0, 0, 0, 1, 1},             // oDepth
    {0, 0, 4, 0, 0, 0, 0, 16, 16},           // s#
    {}, {}, {},                              // three further banks of constants, for software only
    {0, 16, 16, 0, 0, 0, 0, 0, 16},          // b#
    {0, 1, 1, 0, 0, 0, 0, 0, 1},             // aL
    {},                                      // half precision, never used
    {0, 0, 0, 0, 0, 0, 0, 0, 2},             // vPos, vFace
    {},                                      // labels
    {0, 0, 1, 0, 0, 0, 0, 0, 1},             // p0
}};

enum Opcode : std::uint32_t {
    nop = 0, mov = 1, mad = 4, rcp = 6, rsq = 7, dp3 = 8, dp4 = 9, exponent = 14, logarithm = 15, lrp = 18, frc = 19, m4x4 = 20, m3x2 = 24,
    loop = 27, ret = 28, endloop = 29, dcl = 31, power = 32, crs = 33, sgn = 34, nrm = 36, sincos = 37, rep = 38, endrep = 39,
    if_true = 40, if_compare = 41, otherwise = 42, endif = 43, break_now = 44, break_compare = 45, mova = 46, defb = 47, defi = 48,
    texcoord = 64, texkill = 65, tex = 66, texbem = 67, texbeml = 68, texreg2ar = 69, texreg2gb = 70, texm3x2pad = 71, texm3x2tex = 72,
    texm3x3pad = 73, texm3x3tex = 74, texm3x3spec = 76, texm3x3vspec = 77, expp = 78, logp = 79, cnd = 80,
    def = 81, texreg2rgb = 82, texdp3tex = 83, texm3x2depth = 84, texdp3 = 85, texm3x3 = 86, texdepth = 87, cmp = 88, bem = 89, texldd = 93, setp = 94, texldl = 95, break_predicate = 96,
    phase = 0xfffdU, comment = 0xfffeU, end = 0xffffU,
};
enum class Group : std::uint8_t { arithmetic, texture, flow, setup };
struct Instruction {
    std::uint32_t op{}, versions{}, sources{};
    Group group{Group::arithmetic};
};
constexpr std::array instructions{
    Instruction{nop, every, 0U}, Instruction{mov, every, 1U}, Instruction{2U, every, 2U}, Instruction{3U, every, 2U}, // add, sub
    Instruction{mad, every, 3U}, Instruction{5U, every, 2U}, Instruction{rcp, common, 1U}, Instruction{rsq, common, 1U}, // mul
    Instruction{dp3, every, 2U}, Instruction{dp4, every & ~ps11, 2U}, Instruction{10U, common, 2U}, Instruction{11U, common, 2U}, // min, max
    Instruction{12U, vertex, 2U}, Instruction{13U, vertex, 2U}, Instruction{exponent, common, 1U}, Instruction{logarithm, common, 1U}, // slt, sge
    Instruction{16U, vertex, 1U}, Instruction{17U, vertex, 2U}, Instruction{lrp, every & ~vs11, 3U}, Instruction{frc, common, 1U}, // lit, dst
    Instruction{20U, common, 2U}, Instruction{21U, common, 2U}, Instruction{22U, common, 2U}, Instruction{23U, common, 2U},
    Instruction{24U, common, 2U}, Instruction{loop, vs20 | full, 2U, Group::flow}, Instruction{ret, vs20 | vs30, 0U, Group::flow},
    Instruction{endloop, vs20 | full, 0U, Group::flow}, Instruction{dcl, common, 0U, Group::setup}, Instruction{power, newer, 2U},
    Instruction{crs, newer, 2U}, Instruction{sgn, vs20, 3U}, Instruction{sgn, vs30, 1U}, Instruction{35U, newer, 1U}, // abs
    Instruction{nrm, newer, 1U}, Instruction{sincos, vs20 | ps20, 3U}, Instruction{sincos, full, 1U}, Instruction{rep, vs20 | full, 1U, Group::flow},
    Instruction{endrep, vs20 | full, 0U, Group::flow}, Instruction{if_true, vs20 | full, 1U, Group::flow},
    Instruction{if_compare, full, 2U, Group::flow}, Instruction{otherwise, vs20 | full, 0U, Group::flow},
    Instruction{endif, vs20 | full, 0U, Group::flow}, Instruction{break_now, full, 0U, Group::flow},
    Instruction{break_compare, full, 2U, Group::flow}, Instruction{mova, vs20 | vs30, 1U}, Instruction{defb, vs20 | full, 1U, Group::setup},
    Instruction{defi, vs20 | full, 4U, Group::setup}, Instruction{texcoord, early, 0U, Group::texture},
    Instruction{texcoord, ps14, 1U, Group::texture}, Instruction{texkill, pixel, 0U, Group::texture},
    Instruction{tex, early, 0U, Group::texture}, Instruction{tex, ps14, 1U, Group::texture}, Instruction{tex, ps20 | ps30, 2U, Group::texture},
    Instruction{texbem, early, 1U, Group::texture}, Instruction{texbeml, early, 1U, Group::texture},
    Instruction{texreg2ar, early, 1U, Group::texture}, Instruction{texreg2gb, early, 1U, Group::texture},
    Instruction{texm3x2pad, early, 1U, Group::texture}, Instruction{texm3x2tex, early, 1U, Group::texture},
    Instruction{texm3x3pad, early, 1U, Group::texture}, Instruction{texm3x3tex, early, 1U, Group::texture},
    Instruction{texm3x3spec, early, 2U, Group::texture}, Instruction{texm3x3vspec, early, 1U, Group::texture}, Instruction{expp, vertex, 1U},
    Instruction{logp, vertex, 1U}, Instruction{cnd, version1, 3U}, Instruction{def, every, 4U, Group::setup},
    Instruction{texreg2rgb, ps12 | ps13, 1U, Group::texture}, Instruction{texdp3tex, ps12 | ps13, 1U, Group::texture},
    Instruction{texm3x2depth, ps13, 1U, Group::texture}, Instruction{texdp3, ps12 | ps13, 1U, Group::texture},
    Instruction{texm3x3, ps12 | ps13, 1U, Group::texture}, Instruction{texdepth, ps14, 0U, Group::texture},
    Instruction{cmp, pixel & ~ps11, 3U}, Instruction{bem, ps14, 2U}, Instruction{90U, ps20 | ps30, 3U}, Instruction{91U, ps30, 1U}, // dp2add, dsx
    Instruction{92U, ps30, 1U}, Instruction{texldd, ps30, 4U, Group::texture}, Instruction{setp, full, 2U}, // dsy
    Instruction{texldl, full, 2U, Group::texture}, Instruction{break_predicate, full, 1U, Group::flow},
};
constexpr auto first_of = [] { // for each instruction number the place of its first row
    std::array<std::uint8_t, break_predicate + 1U> out{};
    out.fill(static_cast<std::uint8_t>(instructions.size()));
    for (std::size_t row = instructions.size(); row-- > 0U;) out[instructions[row].op] = static_cast<std::uint8_t>(row);
    return out;
}();

// The values of the four modifier bits: on a source a change of what is read, on a destination a scale of the result.
enum Modifier : std::uint32_t { none, negate, bias, bias_negate, sign, sign_negate, complement, twice, twice_negate, divide_z, divide_w,
    absolute, absolute_negate, invert };
constexpr std::uint32_t bit(const std::uint32_t value) { return 1U << value; }
constexpr std::uint32_t same = 0xe4U; // the swizzle that changes nothing
constexpr bool one_component(const std::uint32_t swizzle) { return swizzle % 0x55U == 0U; }

struct Operand {
    std::uint32_t type{}, number{}, modifier{}, low{}; // low: a swizzle, or the write mask with saturate, partial precision and centroid
    bool indexed{};
    std::uint32_t mask() const { return low & 15U; }
    bool is(const Operand& other) const { return type == other.type && number == other.number; }
};
[[noreturn]] void outside(const char* message) { refuse(DiagnosticPhase::stage_input, DiagnosticReason::malformed_stage, message); }
void valid(const bool condition, const char* message) {
    if (!condition) outside(message);
}

class Program {
public:
    explicit Program(const std::span<const std::byte> bytes) : bytes_(bytes) {
        const auto version = next();
        const bool is_vertex = version >> 16U == 0xfffeU;
        major_ = (version >> 8U) & 255U;
        index_ = is_vertex ? major_ - 1U : major_ == 1U ? 2U + (version & 255U) : 5U + major_;
        valid(index_ < 9U, "stage version is not on the list");
        version_ = bit(index_);
        // A version 1.4 program may have two phases; then its colours are for the last one only.
        for (std::size_t at = 4U; has(ps14) && !two_phases_ && at + 4U <= bytes_.size(); at += 4U)
            two_phases_ = bytes_[at] == std::byte{0xfd} && bytes_[at + 1U] == std::byte{0xff} && bytes_[at + 2U] == std::byte{0} && bytes_[at + 3U] == std::byte{0};
    }
    void run() {
        for (;;) {
            const auto token = next();
            const auto op = token & 0xffffU;
            if (token == end) break;
            if (op == comment) {
                valid(token >> 31U == 0U, "stage comment token is not on the list");
                for (auto words = token >> 16U; words != 0U; --words) static_cast<void>(next());
                continue;
            }
            valid(!returned_ && ++count_ <= most_instructions(), "stage has more instructions than its version allows");
            if (op == phase) {
                valid(token == phase && has(ps14) && !second_phase_, "stage instruction is not on the list");
                second_phase_ = true; arithmetic_ = false; sampled_ = 0U;
                continue;
            }
            step(token, row(op));
        }
        valid(at_ * 4U == bytes_.size(), "stage words follow the end");
        valid(depth_ == 0U, "stage block is not closed");
    }

private:
    bool has(const std::uint32_t versions) const { return (version_ & versions) != 0U; }
    std::uint32_t next() {
        valid(at_ < bytes_.size() / 4U, "stage words end early");
        std::uint32_t value{};
        for (unsigned part = 0; part < 4U; ++part) value |= std::to_integer<std::uint32_t>(bytes_[at_ * 4U + part]) << (part * 8U);
        ++at_;
        return value;
    }
    std::uint32_t most_instructions() const { return has(vs11) ? 128U : has(vs20) ? 256U : has(full) ? 32768U : has(ps20) ? 256U : 64U; }
    const Instruction& row(const std::uint32_t op) const {
        for (std::size_t at = op < first_of.size() ? first_of[op] : instructions.size(); at < instructions.size() && instructions[at].op == op; ++at)
            if (has(instructions[at].versions)) return instructions[at];
        outside("stage instruction is not on the list");
    }

    Operand operand(const bool destination) {
        const auto word = next();
        const Operand out{((word >> 28U) & 7U) | ((word >> 8U) & 24U), word & 0x7ffU, (word >> 24U) & 15U, (word >> 16U) & 255U, (word & 0x2000U) != 0U};
        valid((word & 0x8000c000U) == 0x80000000U, "stage operand token is not on the list");
        valid(out.type < register_types && out.number < counts[out.type][index_], "stage register number outside its version");
        if (out.indexed) index(out, destination);
        return out;
    }
    // Relative addressing: which registers may be reached through a0 or aL.
    void index(const Operand& base, const bool destination) {
        valid(destination ? has(vs30) && base.type == output
                          : (has(vertex) && base.type == constant) || (has(full) && base.type == input), "stage register may not be indexed");
        if (major_ == 1U) { // no token of its own: always a0.x
            valid(address_written_, "stage index is no address register");
            return;
        }
        const auto word = next();
        const auto type = ((word >> 28U) & 7U) | ((word >> 8U) & 24U);
        const auto swizzle = (word >> 16U) & 255U;
        const bool counter = type == loop_counter && loops_ != 0U && (one_component(swizzle) || swizzle == same);
        const bool address = type == address_or_texture && has(vertex) && !destination && address_written_ && one_component(swizzle);
        valid((word & 0x8f00e7ffU) == 0x80000000U && (counter || address), "stage index is no address register");
    }
    void readable(const Operand& from) const {
        const bool allowed = from.type == temporary || from.type == constant
            || (from.type == input && (has(version1) ? second_phase_ || !two_phases_ : inputs_[from.number] != 0U))
            || (from.type == address_or_texture && (has(early) || (has(ps20) && (textures_ & bit(from.number)) != 0U)))
            || (from.type == miscellaneous && (specials_ & bit(from.number)) != 0U);
        valid(allowed, "stage source register is not declared or not on the list");
    }
    std::uint32_t source_modifiers() const {
        if (has(early)) return bit(none) | bit(negate) | bit(bias) | bit(bias_negate) | bit(sign) | bit(sign_negate) | bit(complement);
        if (has(ps14)) return bit(none) | bit(negate) | bit(bias) | bit(bias_negate) | bit(sign) | bit(sign_negate) | bit(complement) | bit(twice) | bit(twice_negate);
        return has(full) ? bit(none) | bit(negate) | bit(absolute) | bit(absolute_negate) : bit(none) | bit(negate);
    }
    Operand source(const std::uint32_t modifiers) {
        const auto out = operand(false);
        readable(out);
        valid((bit(out.modifier) & modifiers) != 0U, "stage source modifier is not on the list");
        return out;
    }

    void step(const std::uint32_t token, const Instruction& rule) {
        const auto start = at_;
        const auto controls = (token >> 16U) & 255U;
        const bool comparison = rule.op == if_compare || rule.op == break_compare || rule.op == setp;
        const bool project = rule.op == tex && has(ps20 | ps30);
        valid(comparison ? controls >= 1U && controls <= 6U : controls <= (project ? 2U : 0U), "stage instruction controls are not on the list");
        const bool predicated = (token & 0x10000000U) != 0U, paired = (token & 0x40000000U) != 0U;
        valid((token & 0xa0000000U) == 0U && (major_ >= 2U || (token & 0x0f000000U) == 0U), "stage instruction controls are not on the list");
        valid(!predicated || (has(full) && predicate_written_ && rule.op != nop && rule.op != setp
            && (rule.group == Group::arithmetic || rule.group == Group::texture)), "stage instruction may not be predicated");
        valid(!paired || (has(version1) && rule.group == Group::arithmetic && rule.op != nop), "stage instruction may not be paired");
        if (rule.group == Group::setup) {
            valid(!code_, "stage declaration follows an instruction");
            if (rule.op == dcl) declare(); else define(rule);
        } else {
            code_ = true;
            if (rule.group == Group::flow) flow(rule);
            else if (rule.op != nop) operate(rule, predicated, paired);
        }
        valid(major_ == 1U || at_ - start == ((token >> 24U) & 15U), "stage instruction length does not match");
    }

    void define(const Instruction& rule) {
        const auto to = operand(true);
        valid(to.type == (rule.op == def ? constant : rule.op == defi ? integer_constant : boolean_constant) && to.low == 15U && to.modifier == none
            && !to.indexed, "stage definition is not on the list");
        for (std::uint32_t value = 0; value < rule.sources; ++value) static_cast<void>(next());
    }
    void declare() {
        const auto word = next();
        const auto usage = word & 31U, usage_index = (word >> 16U) & 15U, texture = (word >> 27U) & 15U;
        const auto to = operand(true);
        const auto extra = to.low >> 4U;
        valid(word >> 31U != 0U && !to.indexed && to.modifier == none && to.mask() != 0U, "stage declaration is not on the list");
        if (to.type == sampler) {
            valid((word & 0x07ffffffU) == 0U && texture >= 2U && texture <= 4U && to.low == 15U && (samplers_ & bit(to.number)) == 0U,
                "stage declaration is not on the list");
            samplers_ |= bit(to.number);
            return;
        }
        valid((word & 0x7ff0ffe0U) == 0U && usage <= 13U && (extra & ~(has(ps20 | ps30) ? 6U : 0U)) == 0U, "stage declaration is not on the list");
        if (to.type == miscellaneous) {
            valid(usage == 0U && usage_index == 0U && extra == 0U && (specials_ & bit(to.number)) == 0U && (to.number != 0U || to.mask() <= 3U),
                "stage declaration is not on the list");
            specials_ |= bit(to.number);
        } else if (has(ps20)) {
            valid((to.type == input || to.type == address_or_texture) && usage == 0U && usage_index == 0U, "stage declaration is not on the list");
            auto& declared = to.type == input ? inputs_[to.number] : textures_;
            const auto mark = to.type == input ? to.mask() : bit(to.number);
            valid((declared & mark) == 0U, "stage declaration is not on the list");
            declared |= mark;
        } else {
            valid(to.type == input || (has(vs30) && to.type == output), "stage declaration is not on the list");
            auto& declared = to.type == input ? inputs_[to.number] : outputs_[to.number];
            auto& meanings = to.type == input ? input_meanings_[usage] : output_meanings_[usage];
            valid((declared & to.mask()) == 0U && (meanings & bit(usage_index)) == 0U, "stage declaration is not on the list");
            declared |= to.mask();
            meanings |= bit(usage_index);
        }
    }

    // A block is open until its own end. Bit n of `loops_` and `branches_` belongs to the block at depth n.
    void open(std::uint32_t& kind) {
        valid(depth_ < 24U, "stage blocks are nested too deep");
        kind |= bit(depth_++);
    }
    void close(std::uint32_t& kind) {
        valid(depth_ != 0U && (kind & bit(depth_ - 1U)) != 0U, "stage block ends without its begin");
        const auto last = bit(--depth_);
        kind &= ~last;
        others_ &= ~last;
    }
    void condition(const std::uint32_t types) {
        const auto from = operand(false);
        valid((bit(from.type) & types) != 0U && (from.modifier == none || from.modifier == invert)
            && (from.type != predicate || (predicate_written_ && one_component(from.low))), "stage condition is not on the list");
    }
    void counter() { valid(plain(operand(false), integer_constant), "stage loop counter is not on the list"); }
    static bool plain(const Operand& from, const Register type) { return from.type == type && from.modifier == none && from.low == same; }
    void flow(const Instruction& rule) {
        switch (rule.op) {
        case loop:
            valid(plain(operand(false), loop_counter), "stage loop counter is not on the list");
            counter();
            open(loops_);
            valid(std::popcount(loops_) <= (has(vs20) ? 1 : 4), "stage blocks are nested too deep");
            break;
        case rep: counter(); open(repeats_); valid(std::popcount(repeats_) <= (has(vs20) ? 1 : 4), "stage blocks are nested too deep"); break;
        case endloop: close(loops_); break;
        case endrep: close(repeats_); break;
        case if_true: condition(has(full) ? set({boolean_constant, predicate}) : set({boolean_constant})); open(branches_); break;
        case otherwise:
            valid(depth_ != 0U && (branches_ & ~others_ & bit(depth_ - 1U)) != 0U, "stage block ends without its begin");
            others_ |= bit(depth_ - 1U);
            break;
        case endif: close(branches_); break;
        case ret: valid(depth_ == 0U, "stage block is not closed"); returned_ = true; break;
        default: // the breaks, and a branch on a comparison
            if (rule.op == break_predicate) condition(set({predicate}));
            for (std::uint32_t n = 0; n < rule.sources && rule.op != break_predicate; ++n)
                valid(one_component(source(source_modifiers()).low), "stage condition is not on the list");
            if (rule.op == if_compare) open(branches_);
            else valid((loops_ | repeats_) != 0U, "stage break outside a loop");
        }
    }

    // Which registers an instruction may write, and which parts of them.
    void destination(const Instruction& rule, const Operand& to, const bool paired) {
        const auto mask = to.mask();
        std::uint32_t types{}, masks = 0xfffeU; // bit n: the mask n is allowed
        if (has(vs11 | vs20)) types = set({temporary, rasterizer_output, attribute_output, output});
        else if (has(vs30)) types = set({temporary, output});
        else if (has(ps30)) types = set({temporary, colour_output, depth_output});
        else types = has(early) ? set({temporary, address_or_texture}) : set({temporary});
        if (has(early)) masks = bit(7U) | bit(8U) | bit(15U);
        const bool scaled = has(version1) && rule.group == Group::arithmetic && rule.op != bem;
        auto extras = has(ps20 | ps30) ? 2U : 0U; // partial precision
        if (rule.group == Group::arithmetic && rule.op != frc && rule.op != sincos && has(pixel | vs30) && (!has(ps20) || to.type == temporary)) extras |= 1U;
        if (rule.group == Group::texture) {
            if (!has(full)) masks = bit(15U);
            types = has(early) ? set({address_or_texture}) : has(ps30) && rule.op != texkill ? set({temporary, colour_output}) : set({temporary});
            if (rule.op == texcoord && has(ps14)) masks = bit(3U) | bit(7U);
            if (rule.op == texkill) {
                extras = 0U;
                if (!has(early)) types = has(ps30) ? set({temporary, input}) : set({temporary, address_or_texture});
            }
        }
        switch (rule.op) {
        case mov:
            if (has(vs11) && to.type == address_or_texture) { types = set({address_or_texture}); masks = bit(1U); }
            if (has(ps20)) types = set({temporary, colour_output, depth_output});
            break;
        case mova: types = set({address_or_texture}); extras = 0U; break;
        case setp: types = set({predicate}); extras = 0U; break;
        case dp3: if (has(early)) masks = bit(7U) | bit(15U); break;
        case frc: if (has(vs11)) masks = bit(2U) | bit(3U); break;
        case crs: types = set({temporary}); masks = 0xfeU; break;
        case nrm: types = set({temporary}); masks = bit(7U) | bit(15U); break;
        case sincos: types = set({temporary}); masks = bit(1U) | bit(2U) | bit(3U); break;
        case bem: masks = bit(3U); extras = 0U; break;
        default: break;
        }
        if (rule.op >= m4x4 && rule.op <= m3x2) masks = bit((1U << rows(rule.op)) - 1U);
        valid((bit(to.type) & types) != 0U, "stage destination register is not on the list");
        if ((to.type == rasterizer_output && to.number != 0U) || to.type == depth_output || (has(ps20) && to.type == colour_output)) masks &= bit(15U);
        valid((bit(mask) & masks) != 0U, "stage write mask is not on the list");
        constexpr std::uint32_t scales = bit(0U) | bit(1U) | bit(2U) | bit(15U); // as it is, x2, x4, d2
        valid((bit(to.modifier) & (scaled ? has(ps14) ? scales | bit(3U) | bit(13U) | bit(14U) : scales : 1U)) != 0U, "stage result scale is not on the list");
        valid(((to.low >> 4U) & ~extras) == 0U, "stage result modifier is not on the list");
        valid(to.type != output || !has(vs30) || outputs_[to.number] != 0U, "stage output is not declared");
        if (rule.op == texkill && has(ps20 | ps30)) readable(to);
        if (has(version1)) order(rule, to, paired);
        if (to.type == address_or_texture && has(vertex)) address_written_ = true;
        if (to.type == predicate) predicate_written_ = true;
    }
    // Version 1: texture instructions come before the arithmetic ones, each stage once; a pair is one of colour and one of alpha.
    void order(const Instruction& rule, const Operand& to, const bool paired) {
        if (rule.group == Group::texture) {
            valid(!arithmetic_, "stage texture instruction follows arithmetic");
            valid(rule.op != texdepth || (to.number == 5U && (second_phase_ || !two_phases_)), "stage destination register is not on the list");
            valid(rule.op != texkill || second_phase_ || !two_phases_, "stage instruction is not on the list");
            matrix_rows(rule.op, to.number);
            const auto stage = bit(to.number);
            valid(rule.op == texkill || rule.op == texdepth || (sampled_ & stage) == 0U, "stage texture is read twice");
            if (rule.op != texkill && rule.op != texdepth) sampled_ |= stage;
            return;
        }
        const auto mask = to.mask();
        valid(row_count_ == 0U, "stage matrix rows do not follow each other");
        valid(!paired || (arithmetic_ && !paired_ && rule.op != dp4 && ((mask == 8U && last_mask_ <= 7U) || (mask <= 7U && last_mask_ == 8U))),
            "stage instruction may not be paired");
        arithmetic_ = true;
        paired_ = paired;
        last_mask_ = mask;
    }
    // The rows of a matrix stand in consecutive stages, directly behind each other: one or two, then the instruction that uses them.
    void matrix_rows(const std::uint32_t op, const std::uint32_t stage) {
        const bool last_of_two = op == texm3x2tex || op == texm3x2depth;
        const bool last_of_three = op == texm3x3tex || op == texm3x3spec || op == texm3x3vspec || op == texm3x3;
        const auto wanted = last_of_two ? 1U : last_of_three ? 2U : op == texm3x3pad && row_count_ == 1U ? 1U : 0U;
        valid(row_count_ == wanted && (wanted == 0U || (stage == row_stage_ + 1U && row_op_ == (last_of_two ? texm3x2pad : texm3x3pad))),
            "stage matrix rows do not follow each other");
        row_count_ = op == texm3x2pad || op == texm3x3pad ? row_count_ + 1U : 0U;
        row_stage_ = stage;
        row_op_ = op;
    }
    static std::uint32_t rows(const std::uint32_t op) { // 4x4, 4x3, 3x4, 3x3 and 3x2: one source register for each row
        constexpr std::array<std::uint32_t, 5> out{4U, 3U, 4U, 3U, 2U};
        return out[op - m4x4];
    }

    void operate(const Instruction& rule, const bool predicated, const bool paired) {
        const auto to = operand(true);
        if (predicated) {
            const auto by = operand(false);
            valid(by.type == predicate && (by.modifier == none || by.modifier == invert) && (one_component(by.low) || by.low == same),
                "stage condition is not on the list");
        }
        std::array<Operand, 4> from;
        for (std::uint32_t n = 0; n < rule.sources; ++n) from[n] = rule.group == Group::texture ? texture_source(rule, to, n) : arithmetic_source(rule, to, n);
        destination(rule, to, paired);
        valid(rule.op != sincos || rule.sources != 3U || !from[1].is(from[2]), "stage source register is not on the list");
        valid(rule.op != sgn || rule.sources != 3U || !from[1].is(from[2]), "stage source register is not on the list");
    }
    Operand arithmetic_source(const Instruction& rule, const Operand& to, const std::uint32_t n) {
        const bool matrix = rule.op >= m4x4 && rule.op <= m3x2;
        const auto out = source(matrix && n == 1U ? bit(none) : source_modifiers());
        valid(!has(ps14) || out.type != constant || out.modifier == none, "stage source modifier is not on the list");
        if (matrix && n == 1U) // one register for each row, and each of them must be there
            for (auto row = out; row.number < out.number + rows(rule.op); ++row.number) {
                valid(row.number < counts[row.type][index_] && row.low == same && (row.type == constant || row.type == temporary || row.type == input),
                    "stage matrix operands do not match");
                valid(!row.is(to), "stage source register is its own destination");
                readable(row);
            }
        if (matrix || rule.op == crs || rule.op == nrm) valid(!out.is(to), "stage source register is its own destination");
        if (rule.op == crs) valid(out.low == same, "stage swizzle is not on the list");
        if (rule.op == rcp || rule.op == rsq || rule.op == exponent || rule.op == logarithm || rule.op == expp || rule.op == logp || rule.op == power
            || (rule.op == sincos && n == 0U)) valid(major_ == 1U || one_component(out.low), "stage swizzle is not on the list");
        if (n != 0U && rule.op == sincos) valid(out.type == constant && !out.indexed, "stage source register is not on the list");
        if (n != 0U && rule.op == sgn) valid(out.type == temporary, "stage source register is not on the list");
        if (rule.op == bem) valid(n == 0U ? out.type == temporary || out.type == constant : out.type == temporary, "stage source register is not on the list");
        if (has(ps20)) valid(one_component(out.low) || out.low == same || out.low == 0xc9U || out.low == 0xd2U || out.low == 0x1bU, "stage swizzle is not on the list");
        return out;
    }
    Operand texture_source(const Instruction& rule, const Operand& to, const std::uint32_t n) {
        const char* message = "stage texture coordinates are not on the list";
        if (rule.op == texm3x3spec && n == 1U) { // the direction of the eye
            const auto out = source(bit(none));
            valid(out.type == constant && out.low == same, message);
            return out;
        }
        if (n == 1U) {
            const auto out = operand(false);
            valid(out.type == sampler && out.modifier == none && (out.low == same || has(full)) && (samplers_ & bit(out.number)) != 0U,
                "stage texture read without a declared sampler");
            return out;
        }
        if (has(ps14)) { // t#, or in the second phase also r#; divided by its third or fourth part
            const auto out = operand(false);
            valid(out.type == address_or_texture || (out.type == temporary && rule.op == tex && second_phase_), message);
            valid(out.modifier == none || out.modifier == divide_z || (out.modifier == divide_w && out.type == address_or_texture), message);
            return out;
        }
        if (has(early)) { // what an earlier stage gave
            const bool matrix = rule.op >= texm3x2pad && rule.op <= texm3x3vspec, moved = rule.op >= texreg2ar && rule.op <= texreg2gb;
            const auto out = source(bit(none) | ((matrix || !has(ps11)) && !moved && rule.op != texreg2rgb ? bit(sign) : 0U));
            valid(out.type == address_or_texture && out.number < to.number && out.low == same, message);
            return out;
        }
        const auto out = source(has(full) ? source_modifiers() : bit(none));
        valid(has(full) || ((out.type == temporary || out.type == address_or_texture) && out.low == same), message);
        return out;
    }

    std::span<const std::byte> bytes_;
    std::size_t at_{};
    std::uint32_t major_{}, index_{}, version_{}, count_{};
    bool code_{}, returned_{}, two_phases_{}, second_phase_{}, arithmetic_{}, paired_{}, address_written_{}, predicate_written_{};
    std::uint32_t sampled_{}, last_mask_{}, row_count_{}, row_stage_{}, row_op_{}, samplers_{}, textures_{}, specials_{};
    std::uint32_t depth_{}, loops_{}, repeats_{}, branches_{}, others_{};
    std::array<std::uint32_t, 16> inputs_{}, outputs_{};
    std::array<std::uint32_t, 14> input_meanings_{}, output_meanings_{};
};
} // namespace
void check_registers(const std::span<const std::byte> bytes) { Program(bytes).run(); }
} // namespace eawr::presentation::shader_runtime::detail
