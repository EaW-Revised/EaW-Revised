// R-FOG-07: the fog curve is read from the effect file's own vertex program. The programs below are invented: they compute
// only an eye distance and a fog output, in the shapes a Direct3D 9 effect compile gives them. No game or mod data.
#include "eawr/presentation/lighting/effect_fog.hpp"

#include "../shader_runtime/preshader_builder.hpp"
#include "distance_fog_source.hpp"

#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace eawr;
using namespace eawr::presentation::lighting;
namespace source = eawr::presentation::godot_backend::distance_fog_source;
namespace tb = eawr::tests::preshader;

int failures = 0;
void expect(const bool condition, const std::string& message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

// Token helpers of the public Direct3D 9 shader format.
constexpr std::uint32_t temp(const std::uint32_t index) { return 0x80000000U | index; }
constexpr std::uint32_t constant(const std::uint32_t index) { return 0xa0000000U | index; }
constexpr std::uint32_t fog_output = 0xc0000001U;
constexpr std::uint32_t mask_x = 1U << 16U, mask_w = 8U << 16U, mask_all = 15U << 16U;
constexpr std::uint32_t lane_x = 0U, lane_y = 0x55U << 16U, lane_z = 0xaaU << 16U, lane_w = 0xffU << 16U, lane_all = 0xe4U << 16U;
constexpr std::uint32_t negate = 1U << 24U;
constexpr std::uint32_t mov = 1U, add = 2U, mad = 4U, mul = 5U, rcp = 6U, rsq = 7U, dp3 = 8U, minimum = 10U, maximum = 11U,
                        exponent = 14U, sine = 37U;

struct Effect final { // owns the storage an EffectView borrows
    std::deque<std::vector<std::byte>> bytes;
    std::deque<tb::Builder> builders;
    assets::EffectView view;

    Effect() {
        assets::EffectType type;
        type.semantic = "FOG_VALS";
        view.types.push_back(type);
        view.values.emplace_back();
        view.parameters.emplace_back();
    }
    static assets::EffectConstant fog_constant(const std::uint16_t reg) {
        assets::EffectConstant result;
        result.register_set = assets::EffectRegisterSet::floating4;
        result.register_index = reg;
        result.register_count = 1U;
        result.parameter = 0U;
        return result;
    }
    // Appends a vs_1_1 program: the literals of `definitions`, r0.w = eye distance, then `body`.
    assets::EffectProgram& program(const std::vector<std::pair<std::uint32_t, std::array<float, 4>>>& definitions,
        const std::vector<std::vector<std::uint32_t>>& body) {
        std::vector<std::uint32_t> words{0xfffe0101U};
        for (const auto& [reg, values] : definitions) {
            words.push_back(81U);
            words.push_back(constant(reg) | mask_all);
            for (const float value : values) words.push_back(std::bit_cast<std::uint32_t>(value));
        }
        for (const auto& instruction : std::vector<std::vector<std::uint32_t>>{
                 {dp3, temp(0) | mask_x, temp(1) | lane_all, temp(1) | lane_all},
                 {rsq, temp(0) | mask_w, temp(0) | lane_x}, {rcp, temp(0) | mask_w, temp(0) | lane_w}})
            words.insert(words.end(), instruction.begin(), instruction.end());
        for (const auto& instruction : body) words.insert(words.end(), instruction.begin(), instruction.end());
        words.push_back(0x0000ffffU);
        auto& storage = bytes.emplace_back(words.size() * 4U);
        std::memcpy(storage.data(), words.data(), storage.size());
        assets::EffectProgram result;
        result.stage = assets::EffectProgramStage::vertex;
        result.major = 1U;
        result.minor = 1U;
        result.bytes = storage;
        view.programs.push_back(result);
        return view.programs.back();
    }
    // saturate(vals.x * distance + vals.y), the original's form: constants in c5, literals 0 and 1 in c9.
    Effect& straight_line() {
        program({{9U, {0.5F, 1.0F, 0.0F, 0.0F}}},
            {{mad, temp(0) | mask_w, constant(5) | lane_x, temp(0) | lane_w, constant(5) | lane_y},
                {maximum, temp(0) | mask_w, temp(0) | lane_w, constant(9) | lane_z},
                {minimum, fog_output | mask_all, temp(0) | lane_w, constant(9) | lane_y}})
            .constants.push_back(fog_constant(5U));
        return *this;
    }
    // min(1 / 2^((distance - near) * 1/(far - near - 1) * strength), 1); near and the reciprocal come precomputed in c6.x and
    // c7.x, beside a value computed from another parameter when `foreign`.
    Effect& decay(const float strength, const bool foreign = false) {
        auto& result = program({{9U, {0.0F, 1.0F, strength, 0.0F}}},
            {{add, temp(0) | mask_w, temp(0) | lane_w, constant(6) | lane_x | negate},
                {mul, temp(0) | mask_w, temp(0) | lane_w, constant(7) | lane_x},
                {mul, temp(0) | mask_w, temp(0) | lane_w, constant(9) | lane_z},
                {exponent, temp(0) | mask_w, temp(0) | lane_w}, {rcp, temp(0) | mask_w, temp(0) | lane_w},
                {minimum, fog_output | mask_all, temp(0) | lane_w, constant(9) | lane_y}});
        constexpr std::uint32_t literal = 1U, input = 2U, output = 4U, scratch = 7U;
        auto& builder = builders.emplace_back();
        builder.literals = {1.0};
        // near = (1 - y) / x; reciprocal = -x / (x + 1)
        builder.code = {{0x10100001U, {{input, 1U}, {scratch, 0U}}}, {0x20400001U, {{scratch, 0U}, {literal, 0U}, {scratch, 1U}}},
            {0x10300001U, {{input, 0U}, {scratch, 2U}}}, {0x20500001U, {{scratch, 1U}, {scratch, 2U}, {output, 24U}}},
            {0x20400001U, {{input, 0U}, {literal, 0U}, {scratch, 3U}}}, {0x10300001U, {{scratch, 3U}, {scratch, 4U}}},
            {0x10100001U, {{input, 0U}, {scratch, 5U}}}, {0x20500001U, {{scratch, 4U}, {scratch, 5U}, {output, 28U}}}};
        if (foreign) builder.code.push_back({0x20500001U, {{input, 4U}, {input, 5U}, {output, 32U}}});
        auto expression = builder.build();
        expression.inputs.push_back(fog_constant(0U));
        result.preshaders.push_back(std::move(expression));
        return *this;
    }
};

void recognises_the_files_own_curve() {
    Effect original;
    original.straight_line();
    const auto line = effect_fog_curve(original.view);
    expect(line && *line == FogCurve{}, "the original's arithmetic is the straight line");

    for (const float factor : {2.0F, 3.0F, 0.75F}) {
        Effect decaying;
        decaying.decay(factor / std::log(2.0F));
        const auto curve = effect_fog_curve(decaying.view);
        expect(curve && std::fabs(curve->decay - factor) < 1e-4F && curve->range_offset == 1.0F,
               "the decay factor " + std::to_string(factor) + " and the range offset are read from the program, not from a list");
    }
    Effect beside;
    beside.decay(3.0F / std::log(2.0F), true);
    expect(effect_fog_curve(beside.view).has_value(), "values precomputed from other parameters do not hide the fog ones");

    Effect both;
    both.straight_line().straight_line();
    expect(effect_fog_curve(both.view) == FogCurve{}, "programs that agree give one curve");
}

void refuses_what_it_cannot_follow() {
    Effect disagreeing;
    disagreeing.straight_line().decay(3.0F);
    expect(!effect_fog_curve(disagreeing.view), "programs that disagree are not recognised");

    Effect constant_fog;
    constant_fog.program({{9U, {0.0F, 1.0F, 0.0F, 0.0F}}}, {{mov, fog_output | mask_all, constant(9) | lane_y}});
    expect(!effect_fog_curve(constant_fog.view), "a program that does not read the fog constants gives no curve");

    Effect squared;
    squared.program({{9U, {0.0F, 1.0F, 0.0F, 0.0F}}},
        {{mad, temp(0) | mask_w, constant(5) | lane_x, temp(0) | lane_w, constant(5) | lane_y},
            {mul, temp(0) | mask_w, temp(0) | lane_w, temp(0) | lane_w},
            {minimum, fog_output | mask_all, temp(0) | lane_w, constant(9) | lane_y}}).constants.push_back(Effect::fog_constant(5U));
    expect(!effect_fog_curve(squared.view), "another curve is not forced into one of the two shapes");

    Effect unknown;
    unknown.program({}, {{sine, temp(0) | mask_w, constant(5) | lane_x}, {mov, fog_output | mask_all, temp(0) | lane_w}})
        .constants.push_back(Effect::fog_constant(5U));
    expect(!effect_fog_curve(unknown.view), "an instruction outside the small set refuses");

    Effect truncated;
    truncated.straight_line();
    truncated.view.programs.back().bytes = truncated.view.programs.back().bytes.first(24U);
    expect(!effect_fog_curve(truncated.view), "a program without its end refuses");

    Effect odd;
    odd.straight_line();
    odd.view.programs.back().bytes = odd.view.programs.back().bytes.first(27U);
    expect(!effect_fog_curve(odd.view), "a program that is no whole number of words refuses");
}

// The same valid program, made longer by comments: only its size decides.
void follows_no_program_above_the_limit() {
    const auto padded = [](Effect& effect, const std::size_t size) {
        auto& program = effect.view.programs.back();
        std::vector<std::uint32_t> words(program.bytes.size() / 4U);
        std::memcpy(words.data(), program.bytes.data(), program.bytes.size());
        std::vector<std::uint32_t> longer{words.front()};
        for (std::size_t left = size / 4U - words.size(); left > 0U;) {
            const auto payload = static_cast<std::uint32_t>(std::min<std::size_t>(left - 1U, 0x7fffU));
            longer.push_back((payload << 16U) | 0xfffeU);
            longer.insert(longer.end(), payload, 0U);
            left -= payload + 1U;
        }
        longer.insert(longer.end(), words.begin() + 1, words.end());
        auto& storage = effect.bytes.emplace_back(longer.size() * 4U);
        std::memcpy(storage.data(), longer.data(), storage.size());
        program.bytes = storage;
        return storage.size();
    };
    Effect largest;
    largest.straight_line();
    expect(padded(largest, fog_program_limit) == fog_program_limit && effect_fog_curve(largest.view) == FogCurve{},
           "a program at the limit is followed");
    Effect above;
    above.straight_line();
    expect(padded(above, fog_program_limit + 4U) == fog_program_limit + 4U && !effect_fog_curve(above.view), "a program above it refuses");
    Effect other;
    other.straight_line();
    other.program({}, {{mov, fog_output | mask_all, temp(0) | lane_w}});
    expect(padded(other, fog_program_limit + 4U) > fog_program_limit && effect_fog_curve(other.view) == FogCurve{},
           "a large program without the fog values does not matter");
}

void retail_shader_text_is_unchanged() {
    constexpr std::string_view adapter = R"(shader_type spatial;
void vertex() { }
void fragment() { ALBEDO = vec3(0.5); }
)";
    // The exact text this step produced before curves existed.
    const std::string expected = "shader_type spatial;\n"
        "global uniform vec2 eawr_distance_fog_vals;\nglobal uniform vec3 eawr_distance_fog_color;\nvarying vec3 eawr_distance_fog_view;\n"
        "\nvoid vertex() {     vec3 eawr_distance_fog_eye = (MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz;\n"
        "    vec4 eawr_distance_fog_clip = PROJECTION_MATRIX * vec4(eawr_distance_fog_eye, 1.0);\n"
        "    eawr_distance_fog_view = vec3(abs(PROJECTION_MATRIX[0][0]) * eawr_distance_fog_eye.x,"
        " abs(PROJECTION_MATRIX[1][1]) * eawr_distance_fog_eye.y,"
        " (eawr_distance_fog_clip.w - eawr_distance_fog_clip.z) * (CLIP_SPACE_FAR < 0.0 ? 0.5 : 1.0));\n}\n"
        "void fragment() { ALBEDO = vec3(0.5);     float eawr_distance_fog_factor = clamp(eawr_distance_fog_vals.x"
        " * length(eawr_distance_fog_view) + eawr_distance_fog_vals.y, 0.0, 1.0);\n"
        "    ALBEDO = mix(eawr_distance_fog_color, ALBEDO, eawr_distance_fog_factor);\n}\n";
    Effect original;
    original.straight_line();
    const auto curve = effect_fog_curve(original.view);
    const auto text = curve ? source::fogged(adapter, *curve) : std::nullopt;
    expect(text && *text == expected, "a file with the original's curve gives exactly the shader text of before");

    const auto decayed = source::fogged(adapter, FogCurve{3.0F, 1.0F});
    expect(decayed && decayed->find("min(exp(-3.000000 * (1.0 - (eawr_distance_fog_vals.x * length(eawr_distance_fog_view)"
               " + eawr_distance_fog_vals.y)) / max(1.0 + (1.000000) * eawr_distance_fog_vals.x, 0.000001)), 1.0)") != std::string::npos,
           "a decay changes only the factor expression");
}

void factor_values() {
    DistanceFog fog;
    fog.enabled = true;
    fog.start_distance = 1000.0F;
    fog.end_distance = 5001.0F;
    const FogVals vals = fog_vals(fog);
    const FogCurve curve{3.0F, 1.0F};
    expect(std::fabs(fog_factor(vals, 3000.0F, curve) - std::exp(-1.5F)) < 1e-4F, "half of the reduced range is exp(-1.5)");
    expect(fog_factor(vals, 500.0F, curve) == 1.0F, "nothing is fogged before the near distance");
    expect(fog_factor(vals, 9001.0F, curve) > 0.0F, "a decay never reaches full fog");
    expect(fog_factor(FogVals{}, 123456.0F, curve) == 1.0F, "with the fog off the factor is exactly 1 on every curve");
    expect(fog_factor(vals, 3000.0F, FogCurve{}) == fog_factor(vals, 3000.0F), "the default curve is the straight line");
}

// The ground's and the water's files lie in the terrain folder; a mod may ship them loose.
void finds_the_files_of_both_folders() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path()
        / ("eawr-effect-fog-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto file = [&](const std::string& path) {
        fs::create_directories((root / path).parent_path());
        std::ofstream(root / path, std::ios::binary) << "not a compiled effect";
    };
    file("Art/Shaders/Tree.fxo");
    file("Art/Shaders/Grass.fxo");
    file("Art/Shaders/Terrain/Grass.fxo");
    file("Art/Shaders/Terrain/TerrainRenderBump.fxo");
    file("Art/Shaders/Terrain/TerrainWater.fxo");
    file("Art/Shaders/Terrain/TerrainLava.fxo");
    file("Art/Shaders/Planet.fxo");
    fs::resize_file(root / "Art/Shaders/Terrain/TerrainLava.fxo", effect_file_limit + 1U);
    fs::resize_file(root / "Art/Shaders/Planet.fxo", effect_file_limit);
    {
        const std::array layers{vfs::MountSpec{.layer_id = "mod", .data_root = root, .loose_logical_prefix = "data", .active_archives = {}}};
        const auto mounted = vfs::Vfs::mount(layers);
        expect(mounted.has_value(), "the fixture folder mounts");
        if (mounted) {
            const auto& files = mounted.value();
            expect(mounted_effect_path(files, "Tree.fx") == "data/art/shaders/tree.fxo", "an object's effect lies in the shader folder");
            expect(mounted_effect_path(files, "TerrainRenderBump.fx") == "data/art/shaders/terrain/terrainrenderbump.fxo",
                   "a ground effect is found in the terrain folder");
            expect(mounted_effect_path(files, "Grass.fx") == "data/art/shaders/grass.fxo", "the shader folder comes first");
            expect(mounted_effect_path(files, "TerrainIce.fx").empty(), "an effect the chain does not have gives no path");

            // The size known from the mount decides, so the file above the limit is not needed any more.
            fs::remove(root / "Art/Shaders/Terrain/TerrainLava.fxo");
            constexpr std::array<std::string_view, 4> ground{"TerrainRenderBump.fx", "TerrainWater.fx", "TerrainIce.fx", "TerrainLava.fx"};
            const auto curves = EffectFogCurves::read(files, ground);
            const auto holds = [](const std::vector<std::string>& names, const std::string_view name) {
                return std::find(names.begin(), names.end(), name) != names.end();
            };
            expect(holds(curves.unrecognised(), "terrainrenderbump.fxo") && holds(curves.unrecognised(), "terrainwater.fxo"),
                   "the ground's and the water's files are read, not passed over");
            expect(holds(curves.missing(), "terrainice.fxo") && !holds(curves.missing(), "terrainrenderbump.fxo"),
                   "an effect without a file is named");
            expect(holds(curves.unrecognised(), "terrainlava.fxo (too large, not read)") && holds(curves.unrecognised(), "planet.fxo")
                       && curves.curve("TerrainLava.fx") == FogCurve{},
                   "a file above the limit is refused by its size and keeps the straight line; a damaged one at the limit is read and refused");
            expect(!holds(curves.missing(), "terrainfogofwar.fxo") && !holds(curves.unrecognised(), "terrainfogofwar.fxo"),
                   "a ground effect the map does not draw is not looked for");
            const auto space = EffectFogCurves::read(files);
            expect(std::none_of(space.unrecognised().begin(), space.unrecognised().end(), [](const std::string& name) {
                       return name.starts_with("terrainrender") || name.starts_with("terrainwater") || name.starts_with("terrainlava"); })
                       && holds(space.unrecognised(), "tree.fxo"),
                   "a map without ground reads none of its effects");
        }
    }
    std::error_code ignored;
    fs::remove_all(root, ignored);
}
} // namespace

int main() {
    recognises_the_files_own_curve();
    refuses_what_it_cannot_follow();
    follows_no_program_above_the_limit();
    retail_shader_text_is_unchanged();
    factor_values();
    finds_the_files_of_both_folders();
    if (failures != 0) { std::cerr << failures << " effect fog check(s) failed\n"; return 1; }
    std::cout << "effect fog contracts passed\n";
    return 0;
}
