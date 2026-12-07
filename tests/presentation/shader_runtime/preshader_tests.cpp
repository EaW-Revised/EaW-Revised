#include "eawr/presentation/shader_preshader.hpp"
#include "../../support/check.hpp"
#include "preshader_builder.hpp"

#include <cmath>
#include <iostream>

namespace {
using namespace eawr;
using namespace presentation;
namespace pre = shader_preshader;
namespace tb = tests::preshader;
testing::Checker checks;
void check(bool value, std::string_view message) { checks.check(value, message, std::cerr); }
constexpr std::uint32_t literal = 1U, input = 2U, output = 4U, scratch = 7U;
const assets::Source source{"invented/preshader.fxo", "invented", {}};

// Every program below is the word stream a Windows effect compile emits for the invented HLSL named in the comment, with
// the parameters (a, b, c as float4, s, t as float) laid out at the register numbers its CTAB gave them.
bool run(tb::Builder& builder, const std::vector<double>& in, std::vector<double>& out, core::Diagnostic* error = nullptr) {
    auto parsed = pre::parse(source, builder.build());
    if (!parsed) { if (error) *error = parsed.error(); return false; }
    auto workspace = pre::make_workspace(parsed.value());
    for (std::size_t i = 0U; i < in.size() && i < workspace.input.size(); ++i) workspace.input[i] = in[i];
    if (!pre::evaluate(source, parsed.value(), workspace)) return false;
    out = workspace.output; return true;
}
bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

void arithmetic() {
    std::vector<double> out;
    { // return c * (a + b)
        tb::Builder b; b.code = {{0x20400004U, {{input, 0U}, {input, 4U}, {output, 0U}}}};
        check(run(b, {1, 2, 3, 4, 10, 20, 30, 40}, out) && out == std::vector<double>{11, 22, 33, 44}, "add");
    }
    { // a * b, then a * s (scalar-first)
        tb::Builder b; b.code = {{0x20500004U, {{input, 0U}, {input, 4U}, {output, 0U}}},
                                 {0xa0500004U, {{input, 8U}, {input, 0U}, {output, 4U}}}};
        check(run(b, {1, 2, 3, 4, 2, 3, 4, 5, 0.5}, out) && out == std::vector<double>{2, 6, 12, 20, 0.5, 1, 1.5, 2},
            "multiply and scalar-first multiply");
    }
    { // dot(v3, w3) and dot(a, b)
        tb::Builder b; b.code = {{0x50000003U, {{input, 0U}, {input, 4U}, {output, 0U}}}, {0x50000004U, {{input, 0U}, {input, 4U}, {output, 1U}}}};
        check(run(b, {1, 2, 3, 4, 4, 5, 6, 7}, out) && out == std::vector<double>{32, 60}, "dot3 and dot4 write one element");
    }
    { // a - b: neg then add
        tb::Builder b; b.code = {{0x10100004U, {{input, 4U}, {scratch, 0U}}}, {0x20400004U, {{scratch, 0U}, {input, 0U}, {output, 0U}}}};
        check(run(b, {5, 5, 5, 5, 1, 2, 3, 4}, out) && out == std::vector<double>{4, 3, 2, 1}, "subtract through negate and add");
    }
    { // min(a,b) and max(a,b): d = a - b; select(d >= 0, b, a) / select(d >= 0, a, b)
        tb::Builder lo; lo.code = {{0x10100004U, {{input, 4U}, {scratch, 0U}}}, {0x20400004U, {{scratch, 0U}, {input, 0U}, {scratch, 4U}}},
                                   {0x30000004U, {{scratch, 4U}, {input, 4U}, {input, 0U}, {output, 0U}}}};
        check(run(lo, {1, 9, 3, -3, 2, 5, 3, -4}, out) && out == std::vector<double>{1, 5, 3, -4}, "min by select");
        tb::Builder hi; hi.code = {{0x10100004U, {{input, 4U}, {scratch, 0U}}}, {0x20400004U, {{scratch, 0U}, {input, 0U}, {scratch, 4U}}},
                                   {0x30000004U, {{scratch, 4U}, {input, 0U}, {input, 4U}, {output, 0U}}}};
        check(run(hi, {1, 9, 3, -3, 2, 5, 3, -4}, out) && out == std::vector<double>{2, 9, 3, -3}, "max by select, ties take the first");
    }
    { // two-source min and max against a literal: saturate(a)
        tb::Builder b; b.literals = {0.0, 1.0};
        b.code = {{0xa0100004U, {{literal, 0U}, {input, 0U}, {scratch, 0U}}}, {0xa0000004U, {{literal, 1U}, {scratch, 0U}, {output, 0U}}}};
        check(run(b, {-1, 0.25, 1, 7}, out) && out == std::vector<double>{0, 0.25, 1, 1}, "saturate is max then min against literals");
    }
    { // unary: reciprocal square root, reciprocal, fraction, exp2, log2 on one component each
        tb::Builder b; b.code = {{0x10700001U, {{input, 0U}, {output, 0U}}}, {0x10300001U, {{input, 1U}, {output, 1U}}},
            {0x10400001U, {{input, 2U}, {output, 2U}}}, {0x10500001U, {{input, 3U}, {output, 3U}}}, {0x10600001U, {{input, 3U}, {output, 4U}}},
            {0x10000002U, {{input, 4U}, {output, 5U}}}, {0x10100001U, {{input, 4U}, {output, 7U}}}};
        check(run(b, {4, 4, 2.75, 3, 8, 9}, out) && near(out[0], 0.5) && near(out[1], 0.25) && near(out[2], 0.75) && near(out[3], 8.0)
            && near(out[4], std::log2(3.0)) && near(out[5], 8) && near(out[6], 9) && near(out[7], -8), "unary operations, move width and negate");
    }
    { // the reciprocal square root takes the magnitude, as the system effect runtime does (recorded in preshader_oracle_cases.inc)
        tb::Builder b; b.code = {{0x10700001U, {{input, 0U}, {output, 0U}}}};
        check(run(b, {-4.0}, out) && near(out[0], 0.5), "reciprocal square root of a negative reads its magnitude");
    }
    { // sin and cos of the reduced angle
        tb::Builder b; b.code = {{0x10800001U, {{input, 0U}, {output, 0U}}}, {0x10900001U, {{input, 0U}, {output, 1U}}}};
        check(run(b, {1.0}, out) && near(out[0], std::sin(1.0)) && near(out[1], std::cos(1.0)), "sine and cosine");
    }
    { // ternary: (s > t) ? a : b through t - s >= 0
        tb::Builder b; b.code = {{0x10100001U, {{input, 8U}, {scratch, 0U}}}, {0xa0400001U, {{scratch, 0U}, {input, 12U}, {scratch, 4U}}},
            {0x30000001U, {{scratch, 4U}, {input, 4U}, {input, 0U}, {output, 0U}}}};
        check(run(b, {1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 5}, out) && out[0] == 2.0, "s <= t picks b");
        check(run(b, {1, 0, 0, 0, 2, 0, 0, 0, 5, 0, 0, 0, 5}, out) && out[0] == 2.0, "s == t picks b");
        check(run(b, {1, 0, 0, 0, 2, 0, 0, 0, 6, 0, 0, 0, 5}, out) && out[0] == 1.0, "s > t picks a");
    }
    { // the shadow-volume shape: extrusion * light vector into output register 6 (element 24)
        tb::Builder b; b.code = {{0xa0500003U, {{input, 4U}, {input, 0U}, {output, 24U}}}};
        auto parsed = pre::parse(source, b.build());
        check(bool(parsed) && parsed.value().written == std::vector<std::uint32_t>{24U, 25U, 26U}
            && parsed.value().read == std::vector<std::uint32_t>{0U, 1U, 2U, 4U} && parsed.value().output_floats == 27U, "written and read elements are recorded");
        check(run(b, {1, 2, 3, 0, 2.5}, out) && out[24] == 2.5 && out[25] == 5.0 && out[26] == 7.5 && out[23] == 0.0, "scalar times vector lands at its output register");
    }
    { // overlapping source and destination in one instruction reads before it writes
        tb::Builder b; b.code = {{0x10000003U, {{input, 0U}, {scratch, 0U}}}, {0x10000003U, {{scratch, 0U}, {scratch, 1U}}}, {0x10000004U, {{scratch, 0U}, {output, 0U}}}};
        check(run(b, {1, 2, 3}, out) && out == std::vector<double>{1, 1, 2, 3}, "overlapping move copies the old values");
    }
}
void refusals() {
    const auto base = [] { tb::Builder b; b.code = {{0x20400004U, {{input, 0U}, {input, 4U}, {output, 0U}}}}; return b; };
    auto ok = base(); std::vector<double> out;
    check(run(ok, {}, out), "the base program parses");
    { auto b = base(); b.terminator = false; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::structure, "missing terminator refuses"); }
    { auto b = base(); b.version = 0x46580300U; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::unsupported, "unknown version refuses"); }
    { auto b = base(); b.prsi_dwords = 10U; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::structure, "short PRSI refuses"); }
    { auto b = base(); b.first_tag = 0x12345678U; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::structure, "section order refuses"); }
    { auto b = base(); b.code[0].operands[0].bank = 3U; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::unsupported, "unknown bank refuses"); }
    { auto b = base(); b.code[0].operands[0].relative = 1U; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::unsupported, "relative addressing refuses"); }
    { auto b = base(); b.code[0].op = 0x20700004U; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::unsupported, "unknown opcode refuses"); }
    { auto b = base(); b.code.push_back({0x20700004U, {{input, 0U}, {input, 4U}, {output, 4U}}});
      core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::unsupported, "an unknown opcode refuses even when the rest is qualified"); }
    { auto b = base(); b.code[0].op = 0x20400005U; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::unsupported, "component count five refuses"); }
    { auto b = base(); b.code[0].op = 0x90400004U; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::unsupported, "scalar flag on a non-binary class refuses"); }
    { auto b = base(); b.code[0].operands.pop_back(); core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::structure, "argument count disagreement refuses"); }
    { auto b = base(); b.code[0].operands[0] = {literal, 0U}; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::structure, "literal read past the table refuses"); }
    { auto b = base(); b.code[0].operands[0] = {output, 0U}; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::unsupported, "output read refuses"); }
    { auto b = base(); b.code[0].operands[2] = {input, 0U}; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::unsupported, "writing the input file refuses"); }
    { auto b = base(); b.code[0].operands[2] = {output, 5000U}; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::limit, "register file budget is bounded"); }
    { auto b = base(); b.literals = {std::nan("")}; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::unsupported, "a non-finite literal refuses"); }
    { auto b = base(); auto expr = b.build(); expr.sections.pop_back();
      check(!pre::parse(source, expr), "a missing code section refuses");
      expr = b.build(); const auto truncated = expr.sections[3].bytes.first(expr.sections[3].bytes.size() - 4U); expr.sections[3].bytes = truncated;
      check(!pre::parse(source, expr), "a truncated stream refuses"); }
    { auto b = base(); pre::Limits limits; limits.instructions = 0U; check(!pre::parse(source, b.build(), limits), "instruction budget is bounded"); }
    { // a stray dword after the terminator
      auto b = base(); auto expr = b.build();
      std::vector<std::byte> longer(expr.sections[3].bytes.begin(), expr.sections[3].bytes.end()); longer.resize(longer.size() + 4U);
      expr.sections[3].bytes = longer; check(!pre::parse(source, expr), "bytes after the terminator refuse"); }
    { // evaluate refuses a workspace that does not match its program
      auto b = base(); auto parsed = pre::parse(source, b.build()); auto workspace = pre::make_workspace(parsed.value()); workspace.input.pop_back();
      check(!pre::evaluate(source, parsed.value(), workspace), "mismatched workspace refuses"); }
}
// PRSI lists the output-register runs a program writes: one pair for a contiguous write, two (a 13-dword block) when the writes leave a gap.
void prsi_ranges() {
    const auto two_runs = [] { tb::Builder b; b.code = {{0x10000004U, {{input, 0U}, {output, 0U}}}, {0x10000004U, {{input, 4U}, {output, 12U}}}}; return b; };
    std::vector<double> out;
    { auto b = two_runs(); check(run(b, {1, 2, 3, 4, 5, 6, 7, 8}, out) && out.size() == 16U && out[0] == 1.0 && out[12] == 5.0 && out[15] == 8.0, "a two-run PRSI parses and evaluates"); }
    { auto b = two_runs(); const auto expr = b.build(); check(expr.sections[1].bytes.size() == 4U + 13U * 4U, "two separate writes make a 13-dword PRSI block"); }
    { auto b = two_runs(); b.prsi_ranges = {{0U, 1U}, {2U, 3U}}; check(run(b, {1, 2, 3, 4, 5, 6, 7, 8}, out), "declared runs may cover more than the code writes"); }
    { auto b = two_runs(); b.prsi_ranges = {{0U, 1U}}; core::Diagnostic e;
      check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::structure, "a write outside the declared runs refuses"); }
    { auto b = two_runs(); b.prsi_dwords = 12U; core::Diagnostic e; check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::structure, "an even PRSI size refuses"); }
    { auto b = two_runs(); b.prsi_ranges = {{0U, 1U}, {1U, 3U}}; core::Diagnostic e;
      check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::structure, "touching runs refuse"); }
    { auto b = two_runs(); b.prsi_ranges = {{3U, 1U}, {0U, 1U}}; core::Diagnostic e;
      check(!run(b, {}, out, &e) && e.code == pre::diagnostic_codes::structure, "unordered runs refuse"); }
    const auto patched = [&](std::size_t dword, std::uint32_t value) {
        auto b = two_runs(); auto expr = b.build();
        std::vector<std::byte> bytes(expr.sections[1].bytes.begin(), expr.sections[1].bytes.end());
        for (unsigned i = 0U; i < 4U; ++i) bytes[4U + dword * 4U + i] = static_cast<std::byte>((value >> (8U * i)) & 255U);
        expr.sections[1].bytes = bytes;
        auto parsed = pre::parse(source, expr);
        return !parsed && parsed.error().code == pre::diagnostic_codes::structure;
    };
    check(patched(6U, 3U), "a range count that disagrees with the size refuses");
    check(patched(6U, 0U), "a zero range count refuses");
    check(patched(3U, 9U), "a span that disagrees with the runs refuses");
    check(patched(0U, 1U), "a first dword that is not the first run's start refuses");
    check(patched(1U, 1U), "a nonzero header dword refuses");
    check(patched(12U, 1U), "a nonzero tail dword refuses");
}
} // namespace
int main() { arithmetic(); refusals(); prsi_ranges(); return checks.finish(); }
