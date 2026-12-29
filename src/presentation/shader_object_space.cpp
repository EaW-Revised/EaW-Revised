#include "eawr/presentation/shader_object_space.hpp"

#include "eawr/presentation/shader_material.hpp"
#include "shader_vertex_tokens.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace eawr::presentation::shader_object_space {
namespace {
using namespace shader_vertex_tokens;
using Input = shader_bindings::EngineInput;

// What one part of a register holds.
// number: the program itself holds it. point: part `lane` of the untouched position. row: part `lane` of row `screen` of the whole
// transform to the screen. placed: that position taken through all of row `screen`. open: anything else. Rows count from 1.
// The same in two steps, as every program for meshes with bones does it: world_row: a row of the object's own transform.
// in_world: part `lane` of the position taken through it. view_row: a row of the transform from the world to the screen.
struct Part final {
    enum class Kind : std::uint8_t { open, number, point, row, placed, world_row, in_world, view_row } kind{};
    std::uint32_t lane{}, screen{};
    float number{};
};
using Kind = Part::Kind;
using Register = std::array<Part, 4U>;

class Check final {
public:
    bool engine_position{};

    void run(const std::vector<Instruction>& instructions, const shader_evaluation::Plan& plan) {
        constants(plan);
        for (const auto& item : instructions) {
            const auto opcode = item.opcode_token & 0xffffU;
            if (opcode == 31U) declare(item);
            if (opcode == 81U) {
                Register value;
                for (std::size_t lane = 0U; lane < 4U; ++lane) value[lane] = literal(std::bit_cast<float>(item.raw[1U + lane]));
                constants_[register_index(item.raw[0U])] = value;
            }
        }
        Register position{};
        for (const auto& item : instructions) {
            if (item.reads == Reads::declaration) continue;
            const auto type = register_type(item.destination), index = register_index(item.destination);
            if (type == address) continue; // a read through it is open
            const auto made = calculate(item);
            for (std::uint32_t lane = 0U; lane < 4U; ++lane) {
                if (!(write_mask(item.destination) >> lane & 1U)) continue;
                const auto value = changed(item.destination, made[lane]);
                if (type == temporary && index < temporaries_.size()) temporaries_[index][lane] = value;
                else if (type >= 4U && type <= 6U) { // position, fog and size; colours; texture coordinates
                    if (type == position_type_ && index == position_register_) position[lane] = value;
                } else return;
            }
        }
        engine_position = true;
        for (std::uint32_t lane = 0U; lane < 4U; ++lane)
            engine_position = engine_position && position[lane].kind == Kind::placed && position[lane].screen == lane + 1U;
    }

private:
    std::map<std::uint32_t, Register> constants_;
    std::array<Register, 32U> temporaries_{}, inputs_{};
    std::uint32_t position_type_{4U}, position_register_{}; // where the position goes to

    static Part literal(const float value) { return {Kind::number, 0U, 0U, value}; }
    static Register vector(const Kind kind, const std::uint32_t screen, const std::uint32_t lanes) {
        Register result;
        for (std::uint32_t lane = 0U; lane < lanes; ++lane) result[lane] = {kind, lane, screen, 0.0F};
        return result;
    }

    void constants(const shader_evaluation::Plan& plan) {
        for (const auto& uniform : plan.uniforms) {
            const auto& binding = uniform.binding;
            if (binding.register_set != assets::EffectRegisterSet::floating4) continue;
            const auto& shape = binding.shape;
            // Packed by columns, a register makes one part of the result from the whole vertex. Another input behind the same name is
            // not known. The table of bones holds the object's own transform in each of its places, in three rows, because the
            // vertices are posed before the program runs (SAC-27).
            const bool bones = binding.engine_input == Input::skin_palette, whole = shape.elements == 1U && shape.columns == 4U;
            const auto kind = binding.engine_input == Input::world_view_projection && whole ? Kind::row
                : binding.engine_input == Input::view_projection && whole ? Kind::view_row
                : (binding.engine_input == Input::world && whole) || (bones && shape.columns == 3U) ? Kind::world_row : Kind::open;
            const bool rows = kind != Kind::open && shape.rows == 4U && shape.value_class == assets::EffectValueCategory::column_matrix
                && std::ranges::all_of(uniform.operand.parameters,
                    [&](const auto& item) { return !item.engine_input || item.engine_input == binding.engine_input; });
            for (std::uint32_t index = 0U; index < binding.register_count; ++index)
                constants_[binding.first_register + index] = rows ? vector(kind, (bones ? index % 3U : index) + 1U, 4U) : Register{};
        }
        for (const auto& preshader : plan.preshaders)
            for (const auto& target : preshader.targets) for (const auto& uniform : plan.uniforms) {
                if (uniform.binding.register_set != assets::EffectRegisterSet::floating4
                    || target.word < uniform.offset || target.word - uniform.offset >= uniform.words) continue;
                const auto word = static_cast<std::uint32_t>(target.word - uniform.offset);
                constants_[uniform.binding.first_register + word / 4U][word % 4U] = {};
            }
    }
    void declare(const Instruction& item) {
        const auto usage = item.raw[0U] & 31U, number = (item.raw[0U] >> 16U) & 15U, index = register_index(item.raw[1U]);
        if (register_type(item.raw[1U]) == 6U && usage == shader_material::usage_position && number == 0U) { // model 3 names its outputs
            position_type_ = 6U;
            position_register_ = index;
        }
        if (register_type(item.raw[1U]) != vertex_input || index >= inputs_.size()) return;
        auto& value = inputs_[index];
        value = {};
        if (number == 0U && usage == shader_material::usage_position) {
            value = vector(Kind::point, 0U, 3U);
            value[3U] = literal(1.0F);
        }
    }

    static Part minus(const Part& part) { return part.kind == Kind::number ? literal(-part.number) : Part{}; }
    static bool is(const Part& part, const float value) { return part.kind == Kind::number && part.number == value; }
    static Part times(const Part& a, const Part& b) {
        if (is(a, 0.0F) || is(b, 0.0F)) return literal(0.0F);
        if (is(a, 1.0F)) return b;
        if (is(b, 1.0F)) return a;
        return a.kind == Kind::number && b.kind == Kind::number ? literal(a.number * b.number) : Part{};
    }
    static Part plus(const Part& a, const Part& b) {
        if (is(a, 0.0F)) return b;
        if (is(b, 0.0F)) return a;
        return a.kind == Kind::number && b.kind == Kind::number ? literal(a.number + b.number) : Part{};
    }
    static Part dot(const Register& a, const Register& b, const std::uint32_t count) {
        // The three parts of the position, each once and with its own part of one row, and the shift of that row once.
        const auto through = [&](const Register& row, const Kind rows, const Register& held, const Kind position) {
            std::uint32_t lanes{};
            for (std::size_t lane = 0U; lane < 3U; ++lane) {
                if (row[lane].kind != rows || row[lane].screen != row[0U].screen || held[lane].kind != position
                    || held[lane].lane != row[lane].lane) return false;
                lanes |= 1U << row[lane].lane;
            }
            // The fourth part of a position in the world is 1 too, also when the fourth row of the object's transform made it.
            const bool one = is(held[3U], 1.0F) || (held[3U].kind == Kind::in_world && position == Kind::in_world && held[3U].lane == 3U);
            return lanes == 7U && row[3U].kind == rows && row[3U].screen == row[0U].screen && row[3U].lane == 3U && one;
        };
        if (count == 4U) for (const auto& [row, held] : {std::pair{&a, &b}, std::pair{&b, &a}}) {
            if (through(*row, Kind::row, *held, Kind::point) || through(*row, Kind::view_row, *held, Kind::in_world))
                return {Kind::placed, 0U, (*row)[0U].screen, 0.0F};
            if (through(*row, Kind::world_row, *held, Kind::point)) return {Kind::in_world, (*row)[0U].screen - 1U, 0U, 0.0F};
        }
        Part sum = times(a[0U], b[0U]);
        for (std::size_t lane = 1U; lane < count; ++lane) sum = plus(sum, times(a[lane], b[lane]));
        return sum;
    }

    Part read_part(const Source& source, const std::uint32_t lane) const {
        if (source.relative) return {};
        const auto type = register_type(source.token), index = register_index(source.token);
        const auto from = (source.token >> (16U + lane * 2U)) & 3U, modifier = (source.token >> 24U) & 15U;
        Part value;
        if (type == temporary && index < temporaries_.size()) value = temporaries_[index][from];
        else if (type == vertex_input && index < inputs_.size()) value = inputs_[index][from];
        else if (type == constant) {
            const auto found = constants_.find(index);
            if (found != constants_.end()) value = found->second[from];
        }
        return modifier == 0U ? value : modifier == 1U ? minus(value) : Part{};
    }
    static Part changed(const std::uint32_t destination, const Part& value) {
        // A shift, or a clamp, makes another number of it; the other mark only asks for less precision.
        return ((destination >> 24U) & 15U) != 0U || ((destination >> 20U) & 13U) != 0U ? Part{} : value;
    }
    Register calculate(const Instruction& item) const {
        const auto opcode = item.opcode_token & 0xffffU;
        std::array<Register, 3U> from{};
        if (item.sources.empty() || item.sources.size() > from.size()) return {};
        for (std::size_t index = 0U; index < item.sources.size(); ++index)
            for (std::uint32_t lane = 0U; lane < 4U; ++lane) from[index][lane] = read_part(item.sources[index], lane);
        const auto& [a, b, c] = from;
        Register result;
        const auto each = [&](const auto& make) { for (std::uint32_t lane = 0U; lane < 4U; ++lane) result[lane] = make(lane); };
        switch (opcode) {
        case 1U: return a;
        case 2U: each([&](const auto lane) { return plus(a[lane], b[lane]); }); return result;
        case 3U: each([&](const auto lane) { return plus(a[lane], minus(b[lane])); }); return result;
        case 4U: each([&](const auto lane) { return plus(times(a[lane], b[lane]), c[lane]); }); return result;
        case 5U: each([&](const auto lane) { return times(a[lane], b[lane]); }); return result;
        case 8U: case 9U: result.fill(dot(a, b, opcode == 8U ? 3U : 4U)); return result;
        default: return {}; // no other instruction leaves a position as it is
        }
    }
};
} // namespace

namespace {
Check examine(const assets::EffectProgram& program, const shader_evaluation::Plan& plan) {
    Check result;
    if (program.stage != assets::EffectProgramStage::vertex || program.major > 3U || program.bytes.size() < 8U
        || program.bytes.size() % 4U != 0U) return result;
    try {
        result.run(read(words(program.bytes), program.major >= 2U), plan);
    } catch (const Failure&) { // an instruction that is not in the table: the check never ran
    }
    return result;
}
} // namespace
bool places_like_engine(const assets::EffectProgram& program, const shader_evaluation::Plan& plan) {
    return examine(program, plan).engine_position;
}
} // namespace eawr::presentation::shader_object_space
