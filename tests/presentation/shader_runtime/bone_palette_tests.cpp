#include "eawr/presentation/shader_bone_palette.hpp"
#include "eawr/presentation/shader_material_route.hpp"
#include "eawr/presentation/shader_translation_report.hpp"
#include "../../support/check.hpp"

#include <algorithm>
#include <bit>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// SAC-27: skinned vertex programs rewritten for vertices that are already posed. The programs are invented; the tokens are
// the public Direct3D 9 shader format.
namespace {
using namespace eawr;
namespace bones = presentation::shader_bone_palette;
testing::Checker checks;
void check(bool value, std::string_view message) { checks.check(value, message, std::cerr); }
using Words = std::vector<std::uint32_t>;

constexpr std::uint32_t parameter = 0x80000000U, relative = 0x2000U;
constexpr std::uint32_t xyzw = 15U, x = 1U, y = 2U, z = 4U, w = 8U;
constexpr std::uint32_t same = 0xe4U, only_x = 0x00U, only_w = 0xffU;
constexpr std::uint32_t token(std::uint32_t type, std::uint32_t index, std::uint32_t part) {
    return parameter | ((type & 7U) << 28U) | ((type & 0x18U) << 8U) | (part << 16U) | index;
}
constexpr std::uint32_t temp(std::uint32_t index, std::uint32_t part) { return token(0U, index, part); }
constexpr std::uint32_t in(std::uint32_t index, std::uint32_t swizzle) { return token(1U, index, swizzle); }
constexpr std::uint32_t c(std::uint32_t index, std::uint32_t swizzle = same) { return token(2U, index, swizzle); }
constexpr std::uint32_t bone(std::uint32_t index) { return c(index) | relative; }
constexpr std::uint32_t a0 = token(3U, 0U, x), a0_read = token(3U, 0U, only_x), position = token(4U, 0U, xyzw), colour = token(5U, 0U, xyzw);
constexpr std::uint32_t mov = 1U, add = 2U, mad = 4U, mul = 5U, dp3 = 8U, dp4 = 9U, min = 10U, slt = 12U, frc = 19U, dcl = 31U, mova = 46U, expp = 78U, def = 81U;
constexpr std::uint32_t end = 0xffffU, minus = 0x01000000U;
constexpr std::uint32_t three = 0x40400000U, one = 0x3f800000U, normal = 0x80000003U; // 3.0, 1.0, and the input that holds the bone number

struct Fixture final {
    assets::EffectView effect;
    assets::EffectProgram program;
    std::vector<std::byte> bytes;
    explicit Fixture(const Words& words, std::uint16_t first = 0U, std::string_view semantic = "SKINMATRIXARRAY") {
        assets::EffectType type;
        type.name = "Bones"; type.semantic = semantic; type.kind = assets::EffectValueKind::floating;
        type.value_class = assets::EffectValueCategory::row_matrix; type.array_count = 24U; type.rows = 4U; type.columns = 3U;
        effect.types.push_back(type);
        effect.values.push_back({});
        effect.parameters.push_back({});
        assets::EffectConstant constant;
        constant.name = "Bones"; constant.register_set = assets::EffectRegisterSet::floating4;
        constant.register_index = first; constant.register_count = 72U; constant.parameter = 0U;
        program.constants.push_back(constant);
        program.stage = assets::EffectProgramStage::vertex;
        program.major = (words.front() >> 8U) & 255U; program.minor = words.front() & 255U;
        for (const auto word : words) for (unsigned part = 0U; part < 4U; ++part)
            bytes.push_back(static_cast<std::byte>((word >> (part * 8U)) & 255U));
        program.bytes = bytes;
    }
    auto pose() const { return bones::pose_program(effect, program); }
    Words posed() const {
        const auto result = pose();
        if (!result || !result.value()) return {};
        const auto& out = result.value()->bytes;
        Words words(out.size() / 4U);
        for (std::size_t index = 0U; index < out.size(); ++index)
            words[index / 4U] |= std::to_integer<std::uint32_t>(out[index]) << (index % 4U * 8U);
        return words;
    }
    bool refused() const { return !pose(); }
    // What the renderer answers for a mesh with moving bones whose effect has this vertex program.
    presentation::shader_material::routing::ProviderRefusal moving_mesh() const {
        auto one_program = effect; one_program.programs = {program};
        presentation::shader_material::Program drawn;
        bones::mark(drawn, bones::pose_effect(one_program), 0U);
        return presentation::shader_material::routing::provider_refusal(drawn, false, true);
    }
    // The line the player's log gets.
    std::string line() const {
        const auto result = pose();
        return result ? std::string() : presentation::shader_report::refusal_line("invented", result.error().message);
    }
};
constexpr std::uint32_t vs11 = 0xfffe0101U, vs20 = 0xfffe0200U;
constexpr std::uint32_t sized(std::uint32_t opcode, std::uint32_t length) { return opcode | (length << 24U); }

void shader_model_one() {
    // The bone selector is the normal's fourth part; the three rows of the picked bone give a point and a direction.
    const Words head{vs11, 0x0002fffeU, 0x47424454U, 0U,
        dcl, 0x80000000U, in(0U, xyzw), dcl, 0x80000003U, in(1U, xyzw), def, c(90U, xyzw), three, 0U, 0U, 0xbf800000U};
    const Words body{mul, temp(0U, xyzw), in(1U, only_w), c(90U, only_x), mov, a0, temp(0U, only_w),
        dp4, temp(1U, x), in(0U, same), bone(0U), dp4, temp(1U, y), in(0U, same), bone(1U), dp4, temp(1U, z), in(0U, same), bone(2U),
        dp3, temp(2U, x), in(1U, same), bone(0U), mov, temp(1U, w), c(90U, only_w),
        mov, position, temp(1U, same), mov, colour, temp(2U, only_x), end};
    Words program = head; program.insert(program.end(), body.begin(), body.end());
    Words expected = head;
    const Words rest{dp4, temp(1U, x), in(0U, same), c(0U), dp4, temp(1U, y), in(0U, same), c(1U), dp4, temp(1U, z), in(0U, same), c(2U),
        dp3, temp(2U, x), in(1U, same), c(0U), mov, temp(1U, w), c(90U, only_w),
        mov, position, temp(1U, same), mov, colour, temp(2U, only_x), end};
    expected.insert(expected.end(), rest.begin(), rest.end());
    check(Fixture(program).posed() == expected, "the bone rows are read from the first bone, and the index with its arithmetic is gone");
}
void shader_model_two() {
    // A palette that does not start at register zero, and an index register with a token of its own.
    const Words program{vs20, sized(dcl, 2U), 0x80000000U, in(0U, xyzw), sized(dcl, 2U), normal, in(1U, xyzw),
        sized(def, 5U), c(90U, xyzw), one, 0U, 0U, three,
        sized(mul, 3U), temp(0U, x | w), in(1U, same), c(90U), sized(mova, 2U), a0, temp(0U, only_w),
        sized(dp4, 4U), temp(1U, x), in(0U, same), bone(10U), a0_read, sized(dp4, 4U), temp(1U, y), in(0U, same), bone(11U), a0_read,
        sized(mov, 2U), position, temp(1U, 0x54U), sized(mov, 2U), colour, temp(0U, only_x), end};
    const Words expected{vs20, sized(dcl, 2U), 0x80000000U, in(0U, xyzw), sized(dcl, 2U), normal, in(1U, xyzw),
        sized(def, 5U), c(90U, xyzw), one, 0U, 0U, three,
        sized(mul, 3U), temp(0U, x), in(1U, same), c(90U),
        sized(dp4, 3U), temp(1U, x), in(0U, same), c(10U), sized(dp4, 3U), temp(1U, y), in(0U, same), c(11U),
        sized(mov, 2U), position, temp(1U, 0x54U), sized(mov, 2U), colour, temp(0U, only_x), end};
    check(Fixture(program, 10U).posed() == expected,
        "a palette at another register works, and a register that is still read keeps only the parts that are");
}
// The bone number of the vertex times three, as the effects of the game make it, in the index register.
Words picking(const Words& body) {
    Words program{vs11, dcl, normal, in(1U, xyzw), def, c(90U, xyzw), three, one, 0U, 0U,
        mul, temp(7U, w), in(1U, only_w), c(90U, only_x), mov, a0, temp(7U, only_w)};
    program.insert(program.end(), body.begin(), body.end()); program.push_back(end);
    return program;
}
void weighted_rows() {
    // An invented B4I4 program with a nonzero palette base and the four summands in a different order.
    Words program{vs20, sized(dcl, 2U), parameter, in(0U, xyzw),
        sized(def, 5U), c(93U, xyzw), std::bit_cast<std::uint32_t>(765.006F), 0U, 0U, 0U};
    Words expected = program;
    const Words selector{sized(dcl, 2U), parameter | 1U, in(1U, xyzw), sized(dcl, 2U), parameter | 2U, in(2U, xyzw),
        sized(mul, 3U), temp(4U, xyzw), in(2U, 0xc6U), c(93U, only_x), sized(mova, 2U), token(3U, 0U, xyzw), temp(4U, same)};
    program.insert(program.end(), selector.begin(), selector.end());
    const auto start = program.size();
    for (std::uint32_t row = 0U; row < 3U; ++row) {
        const auto dest = temp(row, xyzw);
        for (const auto lane : {3U, 0U, 2U, 1U}) {
            const auto part = lane * 0x55U;
            program.insert(program.end(), {lane == 3U ? sized(mul, 4U) : sized(mad, 5U), dest, in(1U, part),
                bone(10U + row), token(3U, 0U, part)});
            if (lane != 3U) program.push_back(temp(row, same));
        }
        expected.insert(expected.end(), {sized(mov, 2U), dest, c(10U + row)});
        for (auto* words : {&program, &expected})
            words->insert(words->end(), {sized(dp4, 3U), token(4U, 0U, 1U << row), in(0U, same), temp(row, same)});
    }
    program.push_back(end);
    expected.push_back(end);
    const auto declare = [](Fixture& f, const std::span<const char> name) {
        auto& e = f.effect;
        e.types.resize(2U);
        e.types.back().name = "_ALAMO_VERTEX_TYPE";
        e.types.back().kind = assets::EffectValueKind::text;
        e.types.back().value_class = assets::EffectValueCategory::object;
        e.values.resize(2U);
        e.values.back().type = 1U;
        e.values.back().object_slots = {1U};
        e.parameters.resize(2U);
        e.parameters.back().value = 1U;
        e.objects.resize(2U);
        e.objects.back().kind = assets::EffectValueKind::text;
        e.objects.back().has_payload = true;
        e.objects.back().bytes = std::as_bytes(name);
    };
    check(Fixture(program, 10U).refused(), "four weights without a known layout refuse");
    for (const std::span<const char> layout : {std::span<const char>{"alD3dVertB4I4NU2C"}, std::span<const char>{"alD3dVertB4I4NU2U3U3"}}) {
        Fixture f(program, 10U);
        declare(f, layout);
        check(f.posed() == expected, "a top-level four-weight declaration selects the position proof");
        auto& e = f.effect;
        e.types.emplace_back();
        e.types.back().name = "_ALAMO_STRING_GROUP";
        e.types.back().kind = assets::EffectValueKind::boolean;
        e.values.emplace_back();
        e.values.back().type = 2U;
        e.parameters.back().value = 2U;
        e.parameters.back().annotations = {1U};
        check(bones::declared_format(e) == bones::VertexFormat::weighted_skin, "the string group declares the hardware layout");
        check(f.posed() == expected, "the three blended rows become the object's three rows without blend inputs");
        check(f.moving_mesh() == presentation::shader_material::routing::ProviderRefusal::none, "the renderer accepts the posed mesh");
        namespace route = presentation::shader_material::routing;
        auto effect = f.effect;
        effect.programs = {f.program};
        presentation::shader_material::Program material;
        bones::mark(material, bones::pose_effect(effect), 0U);
        namespace changes = presentation::shader_material::changes;
        check(material.posed_bones && material.weighted_bones && material.bone_inputs
                && changes::dependency(presentation::shader_bindings::EngineInput::skin_palette) == changes::motion,
            "weighted programs keep the palette input and refresh it on motion");
        assets::Submesh surface;
        surface.skin_bones = {0U, 1U, 2U, 3U};
        check(route::surface_refusal(material, false, surface) == route::ProviderRefusal::bone_weights,
            "a stripped surface cannot prove its weight sums");
        surface.vertices.resize(2U);
        surface.vertices.front().bone_weights = {1.0F, 0.0F, 0.0F, 0.0F};
        const auto weights = [&](float last) {
            surface.vertices.back().bone_weights = {0.25F, 0.25F, 0.0F, last};
            return route::surface_refusal(material, false, surface);
        };
        check(weights(0.5000001F) == route::ProviderRefusal::none, "ordinary rounding is allowed on a later vertex");
        for (const float last : {0.0F, 0.51F, -0.5F, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()})
            check(weights(last) == route::ProviderRefusal::bone_weights, "bad weights refuse at surface binding");
        surface.vertices.back().bone_weights = {0.75F, 0.5F, 0.0F, -0.25F};
        check(route::surface_refusal(material, false, surface) == route::ProviderRefusal::bone_weights, "negative weights can sum to one");
        surface.vertices.back().bone_weights = {};
        check(route::surface_refusal(material, false, surface) == route::ProviderRefusal::bone_weights, "all zero weights refuse");
        e.parameters.back().annotations = {e.values.size()};
        check(bones::declared_format(e) == bones::VertexFormat::unknown, "a broken group reference refuses");
        e.parameters.back().annotations = {1U};
        e.objects.back().bytes = std::as_bytes(std::span{"invented"});
        check(bones::declared_format(e) == bones::VertexFormat::unknown, "an unknown grouped format refuses");
        const std::string long_name(65536U, 'x');
        e.objects.back().bytes = std::as_bytes(std::span{long_name.c_str(), long_name.size() + 1U});
        e.parameters.back().annotations.assign(128U, 1U);
        check(bones::declared_format(e) == bones::VertexFormat::unknown, "a repeated oversized layout refuses");
        e.objects.back().bytes = std::as_bytes(layout);
        check(bones::declared_format(e) == bones::VertexFormat::weighted_skin, "repeated known names still compare exactly");
        e.parameters.back().annotations = {1U};
        e.parameters.emplace_back();
        e.parameters.back().value = 1U;
        check(bones::declared_format(e) == bones::VertexFormat::weighted_skin, "matching declarations agree");
        e.objects.push_back(e.objects.at(1U));
        e.objects.back().bytes = std::as_bytes(std::span{"alD3dVertNU2C"});
        e.values.emplace_back();
        e.values.back().type = 1U;
        e.values.back().object_slots = {2U};
        e.parameters.back().value = 3U;
        check(bones::declared_format(e) == bones::VertexFormat::unknown, "different grouped and top-level formats refuse");
        std::swap(e.parameters[1U], e.parameters[2U]);
        check(bones::declared_format(e) == bones::VertexFormat::unknown, "format precedence does not depend on order");
        e.parameters.pop_back();
        check(bones::declared_format(e) == bones::VertexFormat::ordinary, "ordinary coloured vertices keep their layout");
    }
    const auto refuses = [&](const Words& words) {
        Fixture f(words, 10U);
        declare(f, "alD3dVertB4I4NU2C");
        return f.refused();
    };
    auto changed = program;
    // The dot can overwrite one component of its own row. Only that component may escape.
    changed[start + 24U] = temp(0U, x);
    changed.insert(changed.end() - 1, {sized(mov, 2U), token(4U, 0U, x), temp(0U, only_x)});
    check(!refuses(changed), "a computed position may be read from a reused register");
    changed.insert(changed.end() - 1, {sized(mov, 2U), colour, temp(0U, only_w)});
    check(refuses(changed), "the unused row components in the register remain private");
    changed = program;
    changed[start + 4U] = a0_read;
    check(refuses(changed), "weight and index lanes must agree");
    changed = program;
    changed[start + 7U] = in(1U, only_w);
    changed[start + 9U] = token(3U, 0U, only_w);
    check(refuses(changed), "a repeated influence refuses");
    changed = program;
    changed[start + 8U] = bone(11U);
    check(refuses(changed), "mixing rows refuses");
    changed = program;
    changed[6U] = three;
    check(refuses(changed), "a scale that picks the wrong bone refuses");
    changed = program;
    changed[start - 5U] = in(2U, same);
    check(refuses(changed), "indices must be unpacked in colour order");
    for (const auto other : {in(1U, same), in(2U, same), temp(4U, same)}) {
        changed = program;
        changed.insert(changed.end() - 1, {sized(mov, 2U), colour, other});
        check(refuses(changed), "an extra use of weights, indices or their arithmetic refuses");
    }
    for (const auto other : {temp(0U, same), in(0U, same)}) {
        changed = program;
        changed.insert(changed.end() - 1, {sized(mov, 2U), colour, other});
        check(refuses(changed), "neither the blended row nor an untransformed position may escape as colour");
    }
    for (const auto usage : {3U, 6U, 7U}) {
        changed = program;
        changed[start + 23U] = sized(dp3, 3U);
        changed[start + 25U] = in(5U, same);
        changed.insert(changed.begin() + 1, {sized(dcl, 2U), parameter | usage, in(5U, xyzw)});
        check(refuses(changed), "a direction dot can depend on the length before the renderer normalized it");
    }
    check(refuses({vs20, sized(dcl, 2U), normal, in(1U, xyzw), sized(def, 5U), c(93U, xyzw), three, 0U, 0U, 0U,
        sized(mul, 3U), temp(4U, x), in(1U, only_w), c(93U, only_x), sized(mova, 2U), a0, temp(4U, only_x),
        sized(dp4, 4U), position, in(0U, same), bone(10U), a0_read, end}),
        "a four-index declaration cannot pass by the single normal.w proof");
}
void untouched() {
    const Words plain{vs11, mov, position, in(0U, same), end};
    const auto none = Fixture(plain, 0U, "WORLD").pose();
    check(none && !none.value(), "a program without a bone palette is left alone");
    Fixture pixel(plain); pixel.program.stage = assets::EffectProgramStage::pixel;
    const auto stage = pixel.pose();
    check(stage && !stage.value(), "a pixel program is left alone");
    check(Fixture(plain).posed() == plain, "a program that names the palette and never reads it stays the same");
    using presentation::shader_material::routing::ProviderRefusal;
    check(Fixture(plain).moving_mesh() == ProviderRefusal::skinning,
        "a program that names the palette and never reads it does not draw a mesh with moving bones");
    check(Fixture(picking({mov, temp(0U, xyzw), bone(0U), mov, position, in(0U, same)})).moving_mesh()
            == ProviderRefusal::skinning,
        "a lookup whose result goes nowhere does not either");
    check(Fixture(picking({dp4, temp(0U, xyzw), in(0U, same), bone(0U), mov, position, temp(0U, same)})).moving_mesh()
            == ProviderRefusal::none,
        "a program that uses the picked bone draws a mesh with moving bones");
}
void refusals() {
    const auto line = [](Words body) { body.insert(body.begin(), vs11); body.push_back(end); return Fixture(body).line(); };
    const auto with = [&](const Words& body) { return !line(body).empty(); };
    const std::string two = "invented is not translated: the effect blends two or more bones";
    check(line({mov, a0, in(1U, only_w), dp4, temp(0U, x), in(0U, same), bone(0U), dp4, temp(0U, x), in(0U, same), bone(3U),
        mov, position, temp(0U, only_x)}) == two, "a row of a second bone refuses, and the log says why");
    check(line({mov, a0, in(1U, only_w), mov, temp(0U, xyzw), bone(0U), mov, a0, in(1U, only_x), mov, position, bone(0U)}) == two,
        "a second lookup refuses, and the log says why");
    check(Fixture({vs20, sized(mova, 2U), token(3U, 0U, x | y), in(1U, same), sized(mov, 3U), position, bone(0U), a0_read, end}).line() == two,
        "two bone numbers at once refuse, and the log says why");
    const std::string fixed = "invented is not translated: the effect reads a bone at a fixed place, not the one its vertex picks";
    check(line({dp4, temp(0U, x), in(0U, same), c(0U), dp4, temp(0U, y), in(0U, same), c(1U), dp4, temp(0U, z), in(0U, same), c(2U),
        dp4, temp(1U, x), in(0U, same), c(3U), dp4, temp(1U, y), in(0U, same), c(4U), dp4, temp(1U, z), in(0U, same), c(5U),
        add, temp(0U, xyzw), temp(0U, same), temp(1U, same), mov, position, temp(0U, same)}) == fixed,
        "two bones read at fixed places and blended refuse, and the log says why");
    check(line({mov, a0, in(1U, only_w), dp4, temp(0U, xyzw), in(0U, same), bone(0U), dp4, temp(1U, xyzw), in(0U, same), c(3U),
        add, temp(0U, xyzw), temp(0U, same), temp(1U, same), mov, position, temp(0U, same)}) == fixed,
        "a picked bone blended with one at a fixed place refuses");
    check(line({mov, a0, in(1U, only_w), dp4, temp(0U, xyzw), in(0U, same), bone(0U), add, position, temp(0U, same), c(0U)}) == fixed,
        "the first bone at a fixed place is not the picked one and refuses");
    check(!Fixture(picking({dp4, temp(0U, xyzw), in(0U, same), bone(0U), mov, temp(1U, xyzw), c(3U), mov, position, temp(0U, same)})).refused(),
        "a fixed read whose result goes nowhere is dropped and does not refuse");
    const std::string other = "invented is not translated: the effect uses the bone number for something else than the lookup";
    check(line({mul, temp(0U, w), in(1U, only_w), c(90U), mov, a0, temp(0U, only_w), mov, position, bone(0U), mov, colour, temp(0U, only_w)}) == other,
        "a bone number that also makes a colour refuses, and the log says why");
    check(line({mov, a0, in(1U, only_w), mov, position, bone(0U), mov, colour, in(1U, same)}) == other,
        "the vertex part that holds the bone number, read directly, refuses as well");
    check(with({mov, a0, in(1U, only_w), mov, position, bone(72U)}), "an index into another constant refuses");
    check(with({mov, a0, in(1U, only_w), mov, position, in(2U, same) | relative}), "an indexed vertex input refuses");
    check(with({mov, a0, in(1U, only_w), mov, temp(0U, xyzw), a0_read, mov, position, temp(0U, same)}), "a bone index used as a value refuses");
    check(with({20U, position, in(0U, same), bone(0U)}), "an unknown instruction refuses");
    check(Fixture({vs11, mov, position}).refused(), "a program that is cut off refuses");
    check(Fixture({vs20, sized(mov, 3U), position, bone(0U), token(15U, 0U, same), end}).refused(), "a loop counter as index refuses");
    check(Fixture({vs20, sized(mov, 5U), position, in(0U, same), end}).refused(), "a wrong instruction length refuses");
    check(Fixture({0xfffe0300U, sized(mov, 3U), position, bone(0U), a0_read, end}).refused(), "shader model three refuses");
}
void own_bone() {
    const std::string unproven = "invented is not translated: the effect does not show that it takes the bone its vertex names";
    // The index register gets the fourth part of r7, which `arithmetic` makes; then the picked bone gives the position.
    const auto line = [](const Words& arithmetic, std::uint32_t usage = normal) {
        Words program{vs11, dcl, 0x80000000U, in(0U, xyzw), dcl, usage, in(1U, xyzw), def, c(90U, xyzw), three, one, 0U, 0U};
        program.insert(program.end(), arithmetic.begin(), arithmetic.end());
        for (const auto word : {mov, a0, temp(7U, only_w), dp4, temp(0U, xyzw), in(0U, same), bone(0U), mov, position, temp(0U, same), end})
            program.push_back(word);
        return Fixture(program).line();
    };
    constexpr std::uint32_t number = in(1U, only_w), times = c(90U, only_x), unit = c(90U, 0x55U);
    check(line({mul, temp(7U, w), number, times}).empty(), "the bone number times three is the vertex's own bone");
    // What a compiler makes of a cast to a whole number: the fraction is taken off, with a correction below zero.
    check(line({slt, temp(0U, w), number, number | minus, expp, temp(3U, y), number, mov, temp(1U, w), temp(3U, 0x55U),
        add, temp(2U, w), temp(1U, only_w) | minus, number, slt, temp(1U, w), temp(1U, only_w) | minus, temp(1U, only_w),
        mad, temp(0U, w), temp(0U, only_w), temp(1U, only_w), temp(2U, only_w), mul, temp(7U, w), temp(0U, only_w), times}).empty(),
        "the same with a cast to a whole number before it");
    check(line({mov, temp(7U, w), times}) == unproven, "a constant in the index register always takes one bone and refuses, and the log says why");
    check(line({mov, temp(7U, w), number}) == unproven, "a bone number that is not scaled refuses");
    check(line({mad, temp(7U, w), number, times, times}) == unproven, "the next bone refuses");
    check(line({mul, temp(6U, w), number, times, min, temp(7U, w), temp(6U, only_w), times}) == unproven, "a number that is right for some bones only refuses");
    check(line({mul, temp(7U, w), in(1U, only_x), times}) == unproven, "another part of the normal refuses");
    check(line({mul, temp(7U, w), number, times}, 0x80000005U) == unproven, "a number from an input that is not the normal refuses");
    check(line({mul, temp(7U, w), number, c(91U, only_x)}) == unproven, "a scale that the program does not hold itself refuses");
    check(line({mul, temp(6U, w), number, times, 20U, temp(7U, w), temp(6U, only_w), unit}) != "", "an instruction the step does not know refuses");
    check(line({dp3, temp(7U, w), in(1U, same), c(90U)}) == unproven, "arithmetic the step does not follow refuses");
    const Words early{vs11, dcl, normal, in(1U, xyzw), def, c(90U, xyzw), three, one, 0U, 0U, dp4, position, in(0U, same), bone(0U),
        mul, temp(7U, w), number, times, mov, a0, temp(7U, only_w), end};
    check(Fixture(early).line() == unproven, "a bone read before the index is set refuses");
    // The operand for the index register must be the part that was written: here the second row is read through a0.`part`.
    const auto through = [](std::uint32_t second) {
        return Fixture({vs20, sized(dcl, 2U), 0x80000000U, in(0U, xyzw), sized(dcl, 2U), normal, in(1U, xyzw),
            sized(def, 5U), c(90U, xyzw), three, one, 0U, 0U, sized(mul, 3U), temp(7U, w), number, times, sized(mova, 2U), a0, temp(7U, only_w),
            sized(dp4, 4U), temp(1U, x), in(0U, same), bone(0U), a0_read, sized(dp4, 4U), temp(1U, y), in(0U, same), bone(1U), second,
            sized(mov, 2U), position, temp(1U, 0x54U), end}).line();
    };
    check(through(a0_read).empty(), "two rows read through the part that was written are accepted");
    check(through(token(3U, 0U, 0x55U)) == unproven, "a row read through another part of the index register refuses");
    check(through(token(3U, 0U, 0xe4U)) == unproven, "a row read through several parts refuses");
    check(through(a0_read | minus) == unproven, "a row read through the negative index refuses");
    const Words second_part{vs11, dcl, normal, in(1U, xyzw), def, c(90U, xyzw), three, one, 0U, 0U, mul, temp(7U, w), number, times,
        mov, token(3U, 0U, y), temp(7U, only_w), dp4, position, in(0U, same), bone(0U), end};
    check(Fixture(second_part).line() == unproven, "shader model one reads the first part of the index, whatever part was written");
}
// A strange file must not hold the load: each limit refuses before the work it limits.
void limits() {
    const Words body{dp4, temp(0U, xyzw), in(0U, same), bone(0U), mov, position, temp(0U, same)};
    Fixture many(picking(body));
    many.program.constants[0U].register_count = 65535U;
    check(many.line() == "invented is not translated: the bone palette holds more than 24 bones", "a table of 21,845 bones refuses");
    Words slow{vs11, dcl, normal, in(1U, xyzw), def, c(90U, xyzw), three, one, 0U, 0U};
    for (unsigned index = 0U; index < 4000U; ++index) for (const auto word : {mov, temp(6U, x), c(91U, only_x)}) slow.push_back(word);
    for (const auto word : {mul, temp(7U, w), in(1U, only_w), c(90U, only_x), mov, a0, temp(7U, only_w)}) slow.push_back(word);
    slow.insert(slow.end(), body.begin(), body.end()); slow.push_back(end);
    check(Fixture(slow).line() == "invented is not translated: the effect takes too many steps to make its bone number",
        "four thousand instructions before the lookup refuse");
    // Comments count as well: they are copied with the program.
    const auto padded = [&](unsigned comments) {
        auto program = picking(body);
        Words comment(0x7000U + 1U); comment[0U] = 0xfffeU | (0x7000U << 16U);
        for (unsigned index = 0U; index < comments; ++index) program.insert(program.end() - 1, comment.begin(), comment.end());
        return program;
    };
    const std::string large = "invented is not translated: the vertex programs with bones are too large";
    check(Fixture(padded(2U)).line().empty() && Fixture(padded(3U)).line() == large, "a program over its size limit refuses");
    const Fixture big(padded(2U));
    auto effect = big.effect; effect.programs.assign(5U, big.program);
    const auto found = bones::pose_effect(effect);
    check(found.programs[0U] && found.programs[3U] && !found.programs[4U] && found.refused[4U]
        && found.refused[4U]->message == "the vertex programs with bones are too large", "the programs of one effect share a size limit");
}
// What the activation asks: three vertex programs of one effect that declares the bones. A compiler would drop the table of
// the second one; made by hand it stays.
void activation() {
    const Fixture live(picking({dp4, temp(0U, xyzw), in(0U, same), bone(0U), mov, position, temp(0U, same)}));
    const Fixture declared({vs11, mov, position, in(0U, same), end});
    const Fixture fixed({vs11, dp4, position, in(0U, same), c(3U), end});
    auto effect = live.effect;
    effect.programs = {live.program, declared.program, fixed.program, declared.program};
    effect.programs[3U].constants.clear();
    const auto found = bones::pose_effect(effect);
    const auto flags = [&](const std::size_t index) {
        presentation::shader_material::Program program;
        program.bone_inputs = program.posed_bones = index == 3U; // marked before: the answer must not depend on it
        bones::mark(program, found, index);
        return std::pair{program.bone_inputs, program.posed_bones};
    };
    check(flags(0U) == std::pair{true, true} && !found.refused[0U], "a program that draws from its bone gets the bones and poses");
    check(flags(1U) == std::pair{true, false} && !found.refused[1U], "a program that only declares the bones gets them and does not pose");
    check(flags(3U) == std::pair{false, false} && !found.refused[3U], "a program without bones gets none");
    check(found.refused[2U].has_value() && !found.programs[2U], "a refused program is refused alone");
    assets::EffectView formats;
    using Format = bones::VertexFormat;
    check(bones::declared_format(formats) == Format::ordinary, "no vertex declaration preserves ordinary coordinates");
    formats.types.resize(1U);
    formats.types.front().name = "_ALAMO_VERTEX_TYPE";
    formats.types.front().kind = assets::EffectValueKind::text;
    formats.types.front().value_class = assets::EffectValueCategory::object;
    formats.values.resize(1U);
    formats.values.front().object_slots = {1U};
    formats.parameters.resize(1U);
    formats.objects.resize(2U);
    auto& object = formats.objects.back();
    object.kind = assets::EffectValueKind::text;
    object.has_payload = true;
    object.bytes = std::as_bytes(std::span{"alD3dVertRSkinNU2"});
    const auto packed = bones::declared_format(formats);
    check(packed == Format::packed_skin && bones::packed_uv(packed, found, 0U)
        && !bones::packed_uv(packed, found, 1U) && !bones::packed_uv(packed, found, 3U),
        "only the selected hardware program gets packed coordinates in a mixed effect");
    object.bytes = std::as_bytes(std::span{"alD3dVertRSkinNU2U3U3"});
    check(!bones::packed_uv(bones::declared_format(formats), found, 0U)
        && bones::declared_format(formats) == Format::ordinary, "the skinned tangent frame uses ordinary UV");
    object.bytes = std::as_bytes(std::span{"invented"});
    check(bones::declared_format(formats) == Format::unknown, "an unknown declaration refuses");
    formats.values.front().object_slots = {2U};
    check(bones::declared_format(formats) == Format::unknown, "a missing format payload refuses");
    const auto view = bones::posed_view(effect, found);
    check(view && std::ranges::equal(view->programs[0U].bytes, found.programs[0U]->bytes)
        && !std::ranges::equal(view->programs[0U].bytes, live.bytes) && std::ranges::equal(view->programs[2U].bytes, fixed.bytes)
        && std::ranges::equal(view->programs[3U].bytes, declared.bytes), "the effect that is translated holds the rewritten program and leaves the others");
    effect.programs = {effect.programs[3U]};
    check(!bones::posed_view(effect, bones::pose_effect(effect)), "an effect without bones stays as it is");
}
// SAC-34: only the fraction of model 1, from one component, has another spelling.
void fractions() {
    const auto program = [](const std::uint32_t version, const std::uint32_t opcode, const std::uint32_t part, const std::uint32_t source) {
        return Words{version, 0x0002fffeU, expp, temp(1U, y), def, c(90U, xyzw), expp, temp(1U, y), in(0U, only_w), one,
            opcode, temp(1U, part), source, mov, position, temp(1U, same), end};
    };
    const auto drawn = [](const Words& words, const std::string_view semantic, const bool has_bones) {
        const Fixture fixture(words, 0U, semantic);
        auto effect = fixture.effect; effect.programs = {fixture.program};
        const auto found = bones::pose_effect(effect);
        presentation::shader_material::Program marked;
        bones::mark(marked, found, 0U);
        check(marked.bone_inputs == has_bones && !marked.posed_bones, "another spelling gives a program no bones");
        const auto view = bones::posed_view(effect, found);
        Words result((view ? view->programs[0U].bytes.size() : 0U) / 4U);
        for (std::size_t index = 0U; index < result.size() * 4U; ++index)
            result[index / 4U] |= std::to_integer<std::uint32_t>(view->programs[0U].bytes[index]) << (index % 4U * 8U);
        return result;
    };
    const auto spelled = program(vs11, frc, y, in(0U, only_w)), written = program(vs11, expp, y, in(0U, only_w));
    check(drawn(written, "WORLD", false) == spelled, "the fraction is spelled the way the library knows; comments and numbers stay");
    check(drawn(written, "SKINMATRIXARRAY", true) == spelled, "a program that declares the bones too");
    for (const auto& other : {program(vs11, expp, x, in(0U, only_w)), program(vs11, expp, x | y, in(0U, only_w)),
             program(vs11, expp, y, in(0U, same)), program(vs20, sized(expp, 2U), y, in(0U, only_w)), spelled})
        check(drawn(other, "WORLD", false).empty(), "every other form stays as it is");
}
} // namespace
int main() { shader_model_one(); shader_model_two(); weighted_rows(); untouched(); refusals(); own_bone(); limits(); activation(); fractions(); return checks.finish(); }
