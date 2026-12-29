#include "eawr/presentation/shader_object_space.hpp"
#include "../../support/check.hpp"

#include <bit>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string_view>
#include <vector>

// SAC-39: which vertex programs put the vertex exactly where the engine would. The programs are invented; the tokens are the public
// Direct3D 9 shader format.
namespace {
using namespace eawr;
namespace eval = presentation::shader_evaluation;
using Input = presentation::shader_bindings::EngineInput;
using Class = assets::EffectValueCategory;
testing::Checker checks;
void check(bool value, std::string_view message) { checks.check(value, message, std::cerr); }
using Words = std::vector<std::uint32_t>;

constexpr std::uint32_t parameter = 0x80000000U, end = 0xffffU, minus = 0x01000000U, clamped = 0x00100000U;
constexpr std::uint32_t x = 1U, y = 2U, z = 4U, w = 8U, xyz = 7U, xyzw = 15U;
constexpr std::uint32_t same = 0xe4U, only_x = 0x00U, only_z = 0xaaU, xyzx = 0x24U;
constexpr std::uint32_t token(std::uint32_t type, std::uint32_t index, std::uint32_t part) {
    return parameter | ((type & 7U) << 28U) | (part << 16U) | index;
}
constexpr std::uint32_t r(std::uint32_t index, std::uint32_t part) { return token(0U, index, part); }
constexpr std::uint32_t v(std::uint32_t index, std::uint32_t swizzle = same) { return token(1U, index, swizzle); }
constexpr std::uint32_t c(std::uint32_t index, std::uint32_t swizzle = same) { return token(2U, index, swizzle); }
constexpr std::uint32_t clip(std::uint32_t part) { return token(4U, 0U, part); }
constexpr std::uint32_t uv(std::uint32_t index, std::uint32_t part) { return token(6U, index, part); }
constexpr std::uint32_t mov = 1U, add = 2U, mad = 4U, mul = 5U, dp3 = 8U, dp4 = 9U,
    frc = 19U, dcl = 31U, sincos = 37U, def = 81U;

// Registers: 0-3 the whole transform to the screen, 4-7 the world, 8 the eye and 9 the sun in the object's space, 10 a colour
// of the material, 11 the clock, 12 numbers of the program, 14-17 the world packed by rows, 18 the eye in the world, 20-23 the
// transform from the world to the screen, 24-95 the table of 24 bones.
struct Inputs final {
    eval::Plan plan;
    void add(std::uint32_t first, std::uint32_t count, std::optional<Input> input, std::uint32_t rows, std::uint32_t columns,
        Class packing = Class::vector) {
        eval::Uniform item;
        item.binding.register_set = assets::EffectRegisterSet::floating4;
        item.binding.first_register = first; item.binding.register_count = count;
        item.binding.shape = {assets::EffectValueKind::floating, packing, rows, columns, 1U};
        item.binding.engine_input = input;
        if (input) item.operand.parameters.push_back({plan.uniforms.size(), input});
        item.offset = plan.words; item.words = std::size_t{count} * 4U;
        plan.words += item.words;
        plan.uniforms.push_back(item);
    }
    Inputs() {
        add(0U, 4U, Input::world_view_projection, 4U, 4U, Class::column_matrix);
        add(4U, 4U, Input::world, 4U, 4U, Class::column_matrix);
        add(8U, 1U, Input::eye_object_position, 1U, 4U);
        add(9U, 1U, Input::sun_object_direction, 1U, 4U);
        add(10U, 1U, std::nullopt, 1U, 4U);
        add(11U, 1U, Input::time, 1U, 1U, Class::scalar);
        add(14U, 4U, Input::world, 4U, 4U, Class::row_matrix);
        add(18U, 1U, Input::eye_position, 1U, 4U);
        add(20U, 4U, Input::view_projection, 4U, 4U, Class::column_matrix);
        add(24U, 72U, Input::skin_palette, 4U, 3U, Class::column_matrix);
        plan.uniforms.back().binding.shape.elements = 24U;
    }
};
bool engine_in(const eval::Plan& plan, const Words& body, const std::uint32_t model = 0xfffe0101U) {
    const bool sized = (model >> 8U & 255U) >= 2U;
    const auto one = std::bit_cast<std::uint32_t>(1.0F), half = std::bit_cast<std::uint32_t>(0.5F);
    Words words{model};
    // v0 position, v1 normal, v2 tangent, v3 binormal, v4 texture coordinate, v5 colour, v6 blend weights
    const std::uint32_t length = sized ? 2U << 24U : 0U;
    std::uint32_t index{};
    for (const auto usage : {0U, 3U, 6U, 7U, 5U, 10U, 1U}) words.insert(words.end(), {dcl | length, parameter | usage, v(index++, xyzw)});
    words.insert(words.end(), {def | (sized ? 5U << 24U : 0U), c(12U, xyzw), one, 0U, half, std::bit_cast<std::uint32_t>(2.0F)});
    words.insert(words.end(), body.begin(), body.end());
    words.push_back(end);
    std::vector<std::byte> bytes;
    for (const auto word : words) for (unsigned part = 0U; part < 4U; ++part)
        bytes.push_back(static_cast<std::byte>((word >> (part * 8U)) & 255U));
    assets::EffectProgram program;
    program.stage = assets::EffectProgramStage::vertex;
    program.major = static_cast<std::uint16_t>(model >> 8U & 255U); program.minor = static_cast<std::uint16_t>(model & 255U);
    program.bytes = bytes;
    return presentation::shader_object_space::places_like_engine(program, plan);
}
bool engine(const Words& body, const std::uint32_t model = 0xfffe0101U) { return engine_in(Inputs{}.plan, body, model); }
Words join(const Words& a, const Words& b) { Words result = a; result.insert(result.end(), b.begin(), b.end()); return result; }

const Words placed{dp4, clip(x), v(0U), c(0U), dp4, clip(y), v(0U), c(1U), dp4, clip(z), v(0U), c(2U), dp4, clip(w), v(0U), c(3U)};

// SAC-39: the vertex is where the engine would put it.
void engine_places() {
    check(engine(placed), "the four rows of the whole transform, each in its part");
    check(engine({mad, r(0U, xyzw), v(0U, xyzx), c(12U, 0x40U), c(12U, 0x15U), dp4, r(1U, x), r(0U, same), c(0U), dp4, r(1U, y), c(1U), r(0U, same),
        dp4, r(1U, z), r(0U, same), c(2U), dp4, r(1U, w), r(0U, same), c(3U), mov, clip(xyzw), r(1U, same)}),
        "a written fourth part, exchanged factors and a detour through a register change nothing");
    check(engine(join(placed, {mov, uv(0U, xyz), v(1U)})), "what else the program writes does not matter for the position");
    const auto bad = [](const Words& body, std::string_view why) { check(!engine(body), why); };
    const Words rows{dp4, clip(x), r(0U, same), c(0U), dp4, clip(y), r(0U, same), c(1U), dp4, clip(z), r(0U, same), c(2U), dp4, clip(w), r(0U, same), c(3U)};
    bad({mov, uv(0U, xyzw), v(4U)}, "no position at all");
    check(engine(join({add, r(0U, xyzw), v(0U), c(12U, 0x55U) | minus}, rows)), "a position less nothing");
    bad(join({mov, r(0U, xyzw), v(0U) | minus}, rows), "a mirrored position");
    bad(join({mad, r(0U, xyzw), v(0U), c(10U), c(12U, 0x55U)}, rows), "a position times a colour");
    bad({dp4, clip(x), v(0U), c(0U), dp4, clip(y), v(0U), c(1U), dp4, clip(z), v(0U), c(2U)}, "a part of the position is missing");
    bad({dp4, clip(x), v(0U), c(1U), dp4, clip(y), v(0U), c(0U), dp4, clip(z), v(0U), c(2U), dp4, clip(w), v(0U), c(3U)}, "two rows exchanged");
    bad({dp4, clip(x), v(0U), c(4U), dp4, clip(y), v(0U), c(5U), dp4, clip(z), v(0U), c(6U), dp4, clip(w), v(0U), c(7U)}, "the world transform alone");
    bad(join(placed, {add, clip(z), c(10U), c(12U)}), "a depth that is written again");
    // One number of the matrix in the place of a finished part, for each part and each number, directly and through a register.
    for (std::uint32_t lane = 0U; lane < 4U; ++lane) for (std::uint32_t number = 0U; number < 4U; ++number) {
        const auto part = 1U << lane, from = number * 0x55U;
        bad(join(placed, {mov, clip(part), c(lane, from)}), "a number of the matrix is no finished part");
        bad(join(placed, {mov, r(0U, xyzw), c(lane), mov, clip(part), r(0U, from)}), "nor when it goes through a register");
        bad(join(placed, {mov, clip(part), v(0U, from)}), "nor is a part of the position itself");
    }
    bad(join(placed, {dp3, clip(z), v(1U), c(2U)}), "a direction taken through the right row");
    bad(join(placed, {mov, r(0U, xyzw), v(0U), mov, r(0U, w), c(12U, 0x55U), dp4, clip(z), r(0U, same), c(2U)}), "the right row without its shift");
    bad(join(placed, {mov, clip(x) | clamped, v(4U)}), "a part that is clamped at the end");
    // These stay on their object, but not where the engine would put them.
    const auto blown = join({mad, r(0U, xyz), v(1U), c(10U, only_x), v(0U), mov, r(0U, w), c(12U, only_x)}, rows);
    bad(blown, "a shell pushed out along its normals");
    bad(join({mov, r(0U, xyzw), v(0U), frc, r(1U, y), c(11U, only_x), add, r(0U, z), v(0U), r(1U, 0x55U)}, rows), "a waving vertex");
    const Words nearer{dp4, clip(x), v(0U), c(0U), dp4, clip(y), v(0U), c(1U), dp4, r(0U, z), v(0U), c(2U), mul, clip(z), r(0U, same), c(12U, only_z),
        dp4, clip(w), v(0U), c(3U)};
    bad(nearer, "a depth of its own");
    check(!engine({sincos, r(0U, x), c(11U, only_x)}), "an unknown instruction");
    // Model 3 names its outputs: the position is the one that is declared so, whatever its number.
    const Words three_outputs{dcl | (2U << 24U), parameter, uv(2U, xyzw), dcl | (2U << 24U), parameter | 5U, uv(0U, xyzw)};
    const auto to = [&](const std::uint32_t output) {
        Words body = three_outputs;
        for (std::uint32_t row = 0U; row < 4U; ++row) body.insert(body.end(), {dp4 | (3U << 24U), uv(output, 1U << row), v(0U), c(row)});
        return body;
    };
    check(engine(to(2U), 0xfffe0300U), "the declared position of model 3");
    check(!engine(to(0U), 0xfffe0300U), "the same numbers in a texture coordinate");
}
// SAC-39 in two steps: into the world with the bone or the object's transform, then to the screen.
Words world_by(const std::uint32_t first, const std::uint32_t parts = 3U) {
    Words body;
    for (std::uint32_t row = 0U; row < parts; ++row) body.insert(body.end(), {dp4, r(0U, 1U << row), v(0U), c(first + row)});
    if (parts == 3U) body.insert(body.end(), {mov, r(0U, w), c(12U, only_x)});
    return body;
}
void two_steps() {
    const Words screen{dp4, clip(x), r(0U, same), c(20U), dp4, clip(y), r(0U, same), c(21U), dp4, clip(z), r(0U, same), c(22U),
        dp4, clip(w), r(0U, same), c(23U)};
    check(engine(join(world_by(24U), screen)), "a posed vertex goes through the first bone and to the screen");
    check(engine(join(world_by(27U), screen)), "every place of the table holds the same transform");
    check(engine(join(world_by(4U), screen)), "the object's transform instead of a bone");
    check(engine(join(world_by(4U, 4U), screen)), "and its fourth row for the fourth part");
    Words folded;
    for (std::uint32_t row = 0U; row < 3U; ++row)
        folded.insert(folded.end(), {mov, r(1U, xyzw), c(24U + row), dp4, r(0U, 1U << row), v(0U), r(1U, same)});
    check(engine(join(join(folded, {mov, r(0U, w), c(12U, only_x)}), screen)), "four blended bones, folded to one row each");
    check(engine(join(world_by(24U), {dp4, r(2U, x), r(0U, same), c(20U), dp4, r(2U, y), r(0U, same), c(21U), dp4, r(2U, z), r(0U, same), c(22U),
        dp4, r(2U, w), r(0U, same), c(23U), mov, uv(1U, x), r(2U, 0xffU), mov, clip(xyzw), r(2U, same)})), "a detour through a register, for the fog");
    const auto bad = [&](const Words& body, std::string_view why) { check(!engine(body), why); };
    bad(join({mov, r(0U, xyzw), v(0U)}, screen), "a position that never went into the world");
    bad(world_by(24U), "a position that stays in the world");
    bad(join(world_by(24U), {dp4, clip(x), r(0U, same), c(0U), dp4, clip(y), r(0U, same), c(1U), dp4, clip(z), r(0U, same), c(2U),
        dp4, clip(w), r(0U, same), c(3U)}), "the object's transform twice");
    bad(join({dp4, r(0U, x), v(0U), c(25U), dp4, r(0U, y), v(0U), c(24U), dp4, r(0U, z), v(0U), c(26U), mov, r(0U, w), c(12U, only_x)}, screen),
        "two rows of the bone exchanged");
    bad(join({dp4, r(0U, x), v(0U), c(24U), dp4, r(0U, y), v(0U), c(25U), dp4, r(0U, z), v(0U), c(26U), mov, r(0U, w), c(12U, 0x55U)}, screen),
        "without the shift of the camera");
    bad(join(join(world_by(24U), {add, r(0U, y), r(0U, same), c(11U, only_x)}), screen), "a vertex that moves in the world");
    bad(join(join(world_by(24U), {mad, r(0U, xyz), v(1U), c(10U, only_x), r(0U, same)}), screen), "a shell pushed out in the world");
    bad(join(world_by(14U), screen), "a transform packed the other way");
    Inputs mixed;
    mixed.plan.uniforms.back().operand.parameters.push_back({9U, Input::world_view});
    check(!engine_in(mixed.plan, join(world_by(24U), screen)), "a table of bones with a second source");
}
void other_registers() {
    // A program that runs before the draw may write any register, also one of the transform.
    Inputs inputs;
    eval::Preshader before;
    before.inputs = {inputs.plan.uniforms[4U]};
    before.targets = {{0U, inputs.plan.uniforms[4U].offset + 1U}};
    inputs.plan.preshaders = {before};
    check(engine_in(inputs.plan, placed), "a calculated colour does not touch the position");
    inputs.plan.preshaders.front().targets = {{0U, inputs.plan.uniforms[0U].offset + 9U}};
    check(!engine_in(inputs.plan, placed), "a calculated number in a row of the transform does");
    Inputs mixed;
    mixed.plan.uniforms[0U].operand.parameters.push_back({9U, Input::world});
    check(!engine_in(mixed.plan, placed), "two sources for one register");
    Inputs turned;
    turned.plan.uniforms[0U].binding.shape.value_class = Class::row_matrix;
    check(!engine_in(turned.plan, placed), "a transform packed the other way");
    check(!engine(join({def, c(2U, xyzw), 0U, 0U, 0x3f800000U, 0U}, placed)), "a row that the program itself replaces");
}
} // namespace
int main() {
    engine_places();
    two_steps();
    other_registers();
    return checks.finish();
}
