#include "eawr/presentation/lighting/effect_fog.hpp"

#include "eawr/presentation/shader_preshader.hpp"
#include "eawr/assets/effect_file.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <utility>

namespace eawr::presentation::lighting {
namespace {

constexpr std::string_view fog_semantic = "FOG_VALS";
constexpr double tolerance = 1e-4;

// Direct3D 9 shader token fields (public format).
enum class Register : std::uint32_t { temporary = 0U, constant = 2U, rasterizer = 4U, output = 6U };
constexpr std::uint32_t fog_rasterizer_index = 1U, fog_usage = 11U;
constexpr std::uint32_t end_token = 0x0000ffffU, comment_opcode = 0xfffeU;
enum Opcode : std::uint32_t {
    op_mov = 1U, op_add = 2U, op_sub = 3U, op_mad = 4U, op_mul = 5U, op_rcp = 6U, op_rsq = 7U, op_dp3 = 8U,
    op_min = 10U, op_max = 11U, op_exp = 14U, op_def = 81U
};

[[nodiscard]] Register register_type(const std::uint32_t token) noexcept {
    return static_cast<Register>(((token >> 28U) & 7U) | ((token >> 8U) & 0x18U));
}
[[nodiscard]] std::uint32_t register_index(const std::uint32_t token) noexcept { return token & 0x7ffU; }

struct Instruction final {
    std::uint32_t opcode{};
    bool predicated{};
    std::span<const std::uint32_t> operands; // destination first, then the sources
};

[[nodiscard]] bool flow_control(const std::uint32_t opcode) noexcept {
    return (opcode >= 25U && opcode <= 30U) || (opcode >= 38U && opcode <= 45U) || opcode == 96U;
}

[[nodiscard]] bool reads_fog(const assets::EffectView& effect, const assets::EffectConstant& constant) {
    if (!constant.parameter || *constant.parameter >= effect.parameters.size()) return false;
    const std::size_t value = effect.parameters[*constant.parameter].value;
    if (value >= effect.values.size() || effect.values[value].type >= effect.types.size()) return false;
    return effect.types[effect.values[value].type].semantic == fog_semantic
        && constant.register_set == assets::EffectRegisterSet::floating4 && constant.register_count == 1U;
}

struct Vals final { double x{}, y{}; };

// One vertex program's fog output as a function of the eye distance. Only the values the output depends on are evaluated;
// anything outside the small scalar set below refuses. The self dot product of a vector is the squared eye distance.
class FogProgram final {
public:
    FogProgram(const assets::EffectView& effect, const assets::EffectProgram& program) : program_(program) {
        for (const auto& constant : program.constants) {
            if (reads_fog(effect, constant)) fog_register_ = constant.register_index;
        }
        for (const auto& expression : program.preshaders) {
            const bool fogged = std::any_of(expression.inputs.begin(), expression.inputs.end(),
                [&](const auto& input) { return reads_fog(effect, input); });
            if (!fogged) continue;
            auto parsed = shader_preshader::parse(program.source, expression);
            if (!parsed || preshader_) { broken_ = true; return; }
            preshader_ = std::move(parsed).value();
            for (const auto& input : expression.inputs) if (reads_fog(effect, input)) preshader_input_ = input.register_index;
        }
        // Nothing is copied or decoded for a program without the fog values, nor for one above the limit.
        const std::size_t size = program.bytes.size();
        if (!reads_fog_values() || size % 4U != 0U || size < 8U || size > fog_program_limit) return;
        words_.resize(size / 4U);
        std::memcpy(words_.data(), program.bytes.data(), size);
        parsed_ = decode();
    }

    [[nodiscard]] bool reads_fog_values() const noexcept { return broken_ || fog_register_ || preshader_; }

    // The fog output at one distance, clamped to 0..1 like the interpolated output; nullopt when it cannot be followed.
    [[nodiscard]] std::optional<double> evaluate(const Vals& vals, const double distance) {
        if (broken_ || !parsed_) return std::nullopt;
        vals_ = vals;
        distance_ = distance;
        work_ = 0U;
        outputs_.clear();
        if (preshader_ && !precompute()) return std::nullopt;
        for (std::size_t at = instructions_.size(); at-- > 0U;) {
            const auto& instruction = instructions_[at];
            if (instruction.operands.empty() || instruction.opcode == op_def || !writes_fog(instruction.operands[0U])) continue;
            const std::uint32_t mask = (instruction.operands[0U] >> 16U) & 15U;
            if (mask == 0U) return std::nullopt;
            const auto value = result(at, static_cast<unsigned>(std::countr_zero(mask)));
            if (!value || !std::isfinite(*value)) return std::nullopt;
            return std::clamp(*value, 0.0, 1.0);
        }
        return std::nullopt;
    }

private:
    // The constants the program's preshader computes. It may compute others beside the fog ones from parameters that are
    // not known here: run with two different fillings, a result that moves with them is unknown.
    [[nodiscard]] bool precompute() {
        const auto run = [&](const double filling) -> std::optional<std::vector<double>> {
            auto workspace = shader_preshader::make_workspace(*preshader_);
            std::fill(workspace.input.begin(), workspace.input.end(), filling);
            const std::size_t base = std::size_t{preshader_input_} * 4U;
            if (base < workspace.input.size()) workspace.input[base] = vals_.x;
            if (base + 1U < workspace.input.size()) workspace.input[base + 1U] = vals_.y;
            if (!shader_preshader::evaluate(program_.source, *preshader_, workspace)) return std::nullopt;
            return std::move(workspace.output);
        };
        auto first = run(0.375);
        const auto second = run(1.625);
        if (!first || !second || first->size() != second->size()) return false;
        outputs_ = std::move(*first);
        for (std::size_t i = 0U; i < outputs_.size(); ++i) {
            if (!(std::fabs(outputs_[i] - (*second)[i]) <= 0.0)) outputs_[i] = std::numeric_limits<double>::quiet_NaN();
        }
        return true;
    }

    [[nodiscard]] bool decode() {
        const std::uint32_t major = (words_[0U] >> 8U) & 0xffU;
        std::size_t at = 1U;
        while (at < words_.size()) {
            const std::uint32_t token = words_[at];
            if (token == end_token) return true;
            const std::uint32_t opcode = token & 0xffffU;
            if (opcode == comment_opcode) { at += 1U + ((token >> 16U) & 0x7fffU); continue; }
            if (flow_control(opcode)) return false;
            std::size_t length = 0U;
            if (opcode == op_def) length = 5U;
            else if (major >= 2U) length = (token >> 24U) & 15U;
            else while (at + 1U + length < words_.size() && (words_[at + 1U + length] >> 31U) != 0U) ++length;
            if (at + 1U + length > words_.size()) return false;
            instructions_.push_back({opcode, major >= 2U && ((token >> 28U) & 1U) != 0U,
                std::span<const std::uint32_t>(words_).subspan(at + 1U, length)});
            at += 1U + length;
        }
        return false;
    }

    [[nodiscard]] bool writes_fog(const std::uint32_t destination) const {
        const Register type = register_type(destination);
        if (type == Register::rasterizer) return register_index(destination) == fog_rasterizer_index;
        if (type != Register::output) return false;
        return std::any_of(program_.declarations.begin(), program_.declarations.end(), [&](const auto& declared) {
            return declared.usage == fog_usage && declared.register_type == static_cast<std::uint32_t>(Register::output)
                && declared.register_index == register_index(destination);
        });
    }

    [[nodiscard]] std::optional<double> constant(const std::uint32_t index, const unsigned lane) const {
        for (const auto& instruction : instructions_) {
            if (instruction.opcode == op_def && register_index(instruction.operands[0U]) == index)
                return static_cast<double>(std::bit_cast<float>(instruction.operands[1U + lane]));
        }
        if (fog_register_ && *fog_register_ == index && lane < 2U) return lane == 0U ? vals_.x : vals_.y;
        const std::uint32_t element = index * 4U + lane;
        if (preshader_ && element < outputs_.size() && !std::isnan(outputs_[element])
            && std::binary_search(preshader_->written.begin(), preshader_->written.end(), element)) return outputs_[element];
        return std::nullopt;
    }

    // `component` is the lane of the result; a source's swizzle picks the lane it reads.
    [[nodiscard]] std::optional<double> source(const std::size_t before, const std::uint32_t token, const unsigned component) {
        if (((token >> 13U) & 1U) != 0U) return std::nullopt; // relative addressing
        const unsigned lane = (token >> (16U + 2U * component)) & 3U;
        std::optional<double> value;
        if (register_type(token) == Register::constant) value = constant(register_index(token), lane);
        else if (register_type(token) == Register::temporary) value = temporary(before, register_index(token), lane);
        if (!value) return std::nullopt;
        switch ((token >> 24U) & 15U) {
        case 0U: return value;
        case 1U: return -*value;
        case 11U: return std::fabs(*value);
        case 12U: return -std::fabs(*value);
        default: return std::nullopt;
        }
    }

    [[nodiscard]] std::optional<double> temporary(const std::size_t before, const std::uint32_t index, const unsigned lane) {
        for (std::size_t at = before; at-- > 0U;) {
            const auto& instruction = instructions_[at];
            if (instruction.operands.empty() || instruction.opcode == op_def) continue;
            const std::uint32_t destination = instruction.operands[0U];
            if (register_type(destination) != Register::temporary || register_index(destination) != index
                || (((destination >> 16U) & 15U) & (1U << lane)) == 0U) continue;
            return result(at, lane);
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<double> result(const std::size_t at, const unsigned lane) {
        const auto& instruction = instructions_[at];
        if (instruction.predicated || ++work_ > 1024U) return std::nullopt;
        const auto& operands = instruction.operands;
        std::array<double, 3U> in{};
        const auto read = [&](const std::size_t count, const bool scalar) {
            if (operands.size() != count + 1U) return false;
            for (std::size_t i = 0U; i < count; ++i) {
                const auto value = source(at, operands[i + 1U], scalar ? 0U : lane);
                if (!value) return false;
                in[i] = *value;
            }
            return true;
        };
        std::optional<double> value;
        switch (instruction.opcode) {
        case op_mov: if (read(1U, false)) value = in[0U]; break;
        case op_add: if (read(2U, false)) value = in[0U] + in[1U]; break;
        case op_sub: if (read(2U, false)) value = in[0U] - in[1U]; break;
        case op_mul: if (read(2U, false)) value = in[0U] * in[1U]; break;
        case op_mad: if (read(3U, false)) value = in[0U] * in[1U] + in[2U]; break;
        case op_min: if (read(2U, false)) value = std::min(in[0U], in[1U]); break;
        case op_max: if (read(2U, false)) value = std::max(in[0U], in[1U]); break;
        case op_rcp: if (read(1U, true) && in[0U] != 0.0) value = 1.0 / in[0U]; break;
        case op_rsq: if (read(1U, true) && in[0U] != 0.0) value = 1.0 / std::sqrt(std::fabs(in[0U])); break;
        case op_exp: if (read(1U, true)) value = std::exp2(in[0U]); break;
        case op_dp3: if (operands.size() == 3U && operands[1U] == operands[2U]) value = distance_ * distance_; break;
        default: break;
        }
        if (value && ((operands[0U] >> 20U) & 1U) != 0U) value = std::clamp(*value, 0.0, 1.0); // saturate
        return value;
    }

    const assets::EffectProgram& program_;
    std::vector<std::uint32_t> words_;
    std::vector<Instruction> instructions_;
    std::optional<std::uint32_t> fog_register_;
    std::optional<shader_preshader::Program> preshader_;
    std::uint32_t preshader_input_{};
    std::vector<double> outputs_;
    Vals vals_{};
    double distance_{};
    std::size_t work_{};
    bool broken_{}, parsed_{};
};

struct Range final { double near_distance{}, far_distance{}; };
constexpr std::array<Range, 3U> ranges{{{100.0, 1100.0}, {500.0, 3500.0}, {2000.0, 22000.0}}};
constexpr std::array<double, 6U> positions{0.05, 0.2, 0.35, 0.6, 0.9, 1.3}; // of the range; and one point before `near`

[[nodiscard]] Vals vals_of(const Range& range) noexcept {
    const double slope = 1.0 / (range.near_distance - range.far_distance);
    return {slope, -range.far_distance * slope};
}

template <class Expected>
[[nodiscard]] bool matches(FogProgram& program, const Expected& expected) {
    for (const Range& range : ranges) {
        const double length = range.far_distance - range.near_distance;
        const auto agrees = [&](const double distance) {
            const auto value = program.evaluate(vals_of(range), distance);
            return value && std::fabs(*value - expected(range, distance)) <= tolerance;
        };
        if (!agrees(range.near_distance * 0.5)) return false;
        for (const double position : positions) if (!agrees(range.near_distance + position * length)) return false;
    }
    return true;
}

[[nodiscard]] std::optional<FogCurve> program_curve(FogProgram& program) {
    if (matches(program, [](const Range& range, const double distance) {
            return std::clamp((range.far_distance - distance) / (range.far_distance - range.near_distance), 0.0, 1.0);
        })) return FogCurve{};
    // exp(-decay * (distance - near) / (range length - offset)): the decay rates of two ranges give both numbers.
    const auto rate = [&](const Range& range) -> std::optional<double> {
        const double step = 0.35 * (range.far_distance - range.near_distance);
        const auto value = program.evaluate(vals_of(range), range.near_distance + step);
        if (!value || !(*value > 0.0) || !(*value < 1.0)) return std::nullopt;
        return -std::log(*value) / step;
    };
    const auto first = rate(ranges.front()), last = rate(ranges.back());
    if (!first || !last || *first == *last) return std::nullopt;
    const double first_length = ranges.front().far_distance - ranges.front().near_distance;
    const double last_length = ranges.back().far_distance - ranges.back().near_distance;
    double offset = (*first * first_length - *last * last_length) / (*first - *last);
    if (std::fabs(offset - std::round(offset)) < 1e-3) offset = std::round(offset) + 0.0;
    const double decay = *first * (first_length - offset);
    if (!std::isfinite(offset) || !std::isfinite(decay) || !(decay > 0.0)) return std::nullopt;
    if (!matches(program, [&](const Range& range, const double distance) {
            return std::min(1.0, std::exp(-decay * (distance - range.near_distance)
                / (range.far_distance - range.near_distance - offset)));
        })) return std::nullopt;
    return FogCurve{static_cast<float>(decay), static_cast<float>(offset)};
}

[[nodiscard]] bool same(const FogCurve& a, const FogCurve& b) noexcept {
    return std::fabs(a.decay - b.decay) <= 1e-3F && std::fabs(a.range_offset - b.range_offset) <= 1e-2F;
}

// Fogged programs that only the ground and the water planes of a land map use.
constexpr std::array<std::string_view, 5U> ground_programs{
    "terrainrenderbump", "terrainfogofwar", "terrainwater", "terrainlava", "terrainice"};

struct MountedEffect final { std::string path; std::uint64_t size{}; };

[[nodiscard]] std::optional<MountedEffect> mounted_effect(const vfs::Vfs& filesystem, const std::string_view program) {
    auto file = assets::find_compiled_effect(filesystem, fog_program_key(program));
    return file ? std::optional(MountedEffect{std::move(file->canonical_path), file->size}) : std::nullopt;
}

} // namespace

std::optional<FogCurve> effect_fog_curve(const assets::EffectView& effect) {
    std::optional<FogCurve> found;
    for (const auto& program : effect.programs) {
        if (program.stage != assets::EffectProgramStage::vertex) continue;
        FogProgram fog(effect, program);
        if (!fog.reads_fog_values()) continue;
        const auto curve = program_curve(fog);
        if (!curve || (found && !same(*found, *curve))) return std::nullopt;
        if (!found) found = curve;
    }
    return found;
}

std::string mounted_effect_path(const vfs::Vfs& filesystem, const std::string_view program) {
    auto found = mounted_effect(filesystem, program);
    return found ? std::move(found->path) : std::string{};
}

EffectFogCurves EffectFogCurves::read(const vfs::Vfs& filesystem, const std::span<const std::string_view> ground) {
    EffectFogCurves result;
    for (const std::string_view name : fogged_program_names()) {
        if (std::find(ground_programs.begin(), ground_programs.end(), name) != ground_programs.end()
            && std::none_of(ground.begin(), ground.end(), [&](const auto used) { return fog_program_key(used) == name; })) continue;
        const auto mounted = mounted_effect(filesystem, name);
        if (!mounted) {
            result.missing_.push_back(std::string(name) + ".fxo");
            continue;
        }
        if (mounted->size > effect_file_limit) {
            result.unrecognised_.push_back(std::string(name) + ".fxo (too large, not read)");
            continue;
        }
        const std::string& path = mounted->path;
        const auto bytes = filesystem.open(path);
        std::optional<FogCurve> curve;
        if (bytes) {
            assets::Source source;
            source.logical_path = path;
            if (const auto effect = assets::read_compiled_effect(bytes.value(), std::move(source))) curve = effect_fog_curve(effect.value());
        }
        if (!curve) result.unrecognised_.push_back(std::string(name) + ".fxo");
        else if (*curve != FogCurve{}) result.curves_.emplace(name, *curve);
    }
    return result;
}

FogCurve EffectFogCurves::curve(const std::string_view program) const {
    const auto found = curves_.find(fog_program_key(program));
    return found == curves_.end() ? FogCurve{} : found->second;
}

} // namespace eawr::presentation::lighting
