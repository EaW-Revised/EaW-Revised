#include "eawr/assets/effect.hpp"
#include "eawr/presentation/shader_preshader.hpp"
#include "../../support/check.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// SH-PRE-08 (a): the preshader results the system effect runtime produced for invented parameter-only expressions
// (capture_preshader_oracle.py on a GPU host, recorded in preshader_oracle_cases.inc) against shader_preshader run on
// the same compiled effect bytes with the same parameter values. The pixel shader of each case only moves the folded
// expression into the colour, so the first output register is what the runtime computed.
namespace {
using namespace eawr;
namespace pre = presentation::shader_preshader;
testing::Checker checks;
void check(bool value, std::string_view message) { checks.check(value, message, std::cerr); }

struct Param { const char* name; std::vector<double> values; };
struct Case { std::size_t effect; const char* expression; std::vector<Param> params; std::array<std::uint32_t, 4> expected; };
#include "preshader_oracle_cases.inc"
struct StateCase { std::size_t effect; const char* expression; std::vector<Param> params; std::uint32_t expected; };
#include "preshader_oracle_state_cases.inc"

std::vector<std::byte> unhex(const char* text) {
    std::vector<std::byte> bytes;
    const auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (; text[0] != 0 && text[1] != 0; text += 2) bytes.push_back(static_cast<std::byte>(nibble(text[0]) * 16 + nibble(text[1])));
    return bytes;
}
// Distance in representable floats, so one number says how far apart two results are whatever their size.
std::uint64_t ulps(float a, float b) {
    // Any NaN matches any NaN: the sign and payload of a generated NaN are the CPU's choice (0 * inf gives 0xFFC00000 on
    // x86 and 0x7FC00000 on ARM64), not a property of the preshader.
    if (std::isnan(a) && std::isnan(b)) return 0U;
    const auto key = [](float v) { const auto bits = std::bit_cast<std::uint32_t>(v);
        return (bits & 0x80000000U) ? 0x80000000ULL - (bits & 0x7fffffffULL) : 0x80000000ULL + bits; };
    const auto x = key(a), y = key(b);
    return x > y ? x - y : y - x;
}
} // namespace

int main() {
    std::vector<std::vector<std::byte>> storage;
    std::vector<assets::EffectView> views;
    storage.reserve(std::size(kEffects)); views.reserve(std::size(kEffects));
    for (const char* hex : kEffects) {
        storage.push_back(unhex(hex));
        auto view = assets::read_compiled_effect(storage.back(), {"invented/oracle.fxo", "invented", {}});
        check(bool(view), "captured effect reads");
        if (!view) return 1;
        views.push_back(std::move(view.value()));
    }
    std::uint64_t worst = 0U; std::size_t compared = 0U, over = 0U;
    for (const auto& item : kCases) {
        const auto& view = views[item.effect];
        const assets::EffectExpression* expression = nullptr;
        for (const auto& program : view.programs)
            if (program.stage == assets::EffectProgramStage::pixel && !program.preshaders.empty()) expression = &program.preshaders.front();
        if (expression == nullptr) { check(false, "case has a pixel preshader"); std::cerr << item.expression << "\n"; continue; }
        auto parsed = pre::parse({"invented/oracle.fxo", "invented", {}}, *expression);
        if (!parsed) { check(false, "preshader parses"); std::cerr << item.expression << ": " << parsed.error().message << "\n"; continue; }
        auto workspace = pre::make_workspace(parsed.value());
        for (const auto& input : expression->inputs)
            for (const auto& param : item.params)
                if (input.name == param.name)
                    for (std::size_t i = 0U; i < param.values.size(); ++i)
                        if (input.register_index * 4U + i < workspace.input.size()) workspace.input[input.register_index * 4U + i] = param.values[i];
        if (!pre::evaluate({"invented/oracle.fxo", "invented", {}}, parsed.value(), workspace)) { check(false, "preshader evaluates"); continue; }
        std::uint64_t distance = 0U;
        for (std::size_t lane = 0U; lane < 4U; ++lane)
            distance = std::max(distance, ulps(static_cast<float>(workspace.output[lane]), std::bit_cast<float>(item.expected[lane])));
        ++compared; worst = std::max(worst, distance);
        if (distance > kUlpLimit) {
            ++over;
            std::cerr << "MISMATCH " << item.expression << " ulps " << distance << " ours";
            for (std::size_t lane = 0U; lane < 4U; ++lane) std::cerr << ' ' << static_cast<float>(workspace.output[lane]);
            std::cerr << " runtime";
            for (std::size_t lane = 0U; lane < 4U; ++lane) std::cerr << ' ' << std::bit_cast<float>(item.expected[lane]);
            std::cerr << "\n";
        }
    }
    // Effect-level state expressions: the runtime leaves the expression's float result in the state as a truncated integer.
    std::vector<std::vector<std::byte>> state_storage; std::vector<assets::EffectView> state_views;
    state_storage.reserve(std::size(kStateEffects)); state_views.reserve(std::size(kStateEffects));
    for (const char* hex : kStateEffects) {
        state_storage.push_back(unhex(hex));
        auto view = assets::read_compiled_effect(state_storage.back(), {"invented/oracle_state.fxo", "invented", {}});
        check(bool(view), "captured state effect reads");
        if (!view) return 1;
        state_views.push_back(std::move(view.value()));
    }
    std::size_t state_compared = 0U;
    for (const auto& item : kStateCases) {
        const auto& view = state_views[item.effect];
        if (view.expressions.empty()) { check(false, "state case has an effect expression"); continue; }
        const auto& expression = view.expressions.front();
        auto parsed = pre::parse({"invented/oracle_state.fxo", "invented", {}}, expression);
        if (!parsed) { check(false, "state expression parses"); std::cerr << item.expression << ": " << parsed.error().message << "\n"; continue; }
        auto workspace = pre::make_workspace(parsed.value());
        for (const auto& input : expression.inputs)
            for (const auto& param : item.params)
                if (input.name == param.name)
                    for (std::size_t i = 0U; i < param.values.size(); ++i)
                        if (input.register_index * 4U + i < workspace.input.size()) // the program reads only part of a wider constant
                            workspace.input[input.register_index * 4U + i] = static_cast<double>(static_cast<float>(param.values[i]));
        if (!pre::evaluate({"invented/oracle_state.fxo", "invented", {}}, parsed.value(), workspace)) { check(false, "state expression evaluates"); continue; }
        const auto result = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<float>(workspace.output[parsed.value().written.front()])));
        ++state_compared;
        if (result != item.expected) {
            check(false, "state expression matches the runtime");
            std::cerr << "STATE MISMATCH " << item.expression << " ours " << result << " runtime " << item.expected << "\n";
        }
    }
    std::cerr << "state oracle compared " << state_compared << "\n";
    check(state_compared == std::size(kStateCases), "every recorded state case compared");
    std::cerr << "oracle compared " << compared << " worst ulps " << worst << " over limit " << over << "\n";
    check(compared == std::size(kCases), "every recorded case compared");
    check(over == 0U, "every case within the ulp limit");
    return checks.finish();
}
