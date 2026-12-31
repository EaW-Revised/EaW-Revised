#include "shader_material_fixture.hpp"
#include "eawr/presentation/translated_camera.hpp"
#include "eawr/presentation/shader_material_activation.hpp"
#include "eawr/presentation/shader_material_route.hpp"
#include "../../support/check.hpp"
#include "../../../src/presentation/godot/translated_shader_cache.hpp"
#include "../../../src/presentation/godot/texture_stream.hpp"
#include "../shader_runtime/preshader_builder.hpp"

#include <algorithm>
#include <deque>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include <iostream>
#include <bit>
#include <array>
#include <tuple>

namespace {
using namespace eawr;
namespace material = presentation::shader_material;
namespace runtime = presentation::shader_runtime;
testing::Checker checks;
void check(bool condition, std::string_view message) { checks.check(condition, message, std::cerr); }

void check_camera_columns() {
    using namespace material;
    CameraColumns other;
    std::array<std::uint32_t, 16> view{}, projection{};
    std::array<std::uint32_t, 4> eye{}, sun{};
    std::vector<std::string_view> names;
    std::array<std::uint32_t, 4> last{};
    const auto send = [&](std::string_view name, const auto& column) {
        names.push_back(name);
        last = column;
    };
    using Engine = presentation::shader_bindings::EngineInput;
    using Input = presentation::shader_evaluation::EngineInput;
    constexpr auto kind = assets::EffectValueKind::floating;
    const std::array world{Input{Engine::view, {kind, view}}, Input{Engine::projection, {kind, projection}},
        Input{Engine::eye_position, {kind, eye}}, Input{Engine::sun_direction, {kind, sun}}};
    std::uint64_t revision = 1U;
    const auto submit = [&](CameraColumns& camera) {
        const auto before = names.size();
        const auto sent = camera.publish(false, ++revision, world, send);
        check(sent == names.size() - before, "a publication counts what it writes");
    };
    {
        CameraColumns scene;
        check(scene.shared() && !other.shared(), "two simultaneous viewports never write each other's camera");
        std::size_t written{};
        for (int i = 0; i < 1000; ++i) written += scene.publish(false, revision, world, send);
        check(written == 10U, "the first publication counts all ten columns, a repeated one none");
        check(names.size() == 10U && std::equal(names.begin(), names.end(), camera_columns.begin()),
            "one set of ten columns for a thousand materials, including all-zero inputs");
        names.clear();
        view[14] = 123U;
        submit(scene);
        check(names.size() == 1U && names.back() == "eawr_shared_view_3" && last[2] == 123U, "view keeps column order");
        projection[3] = 456U;
        submit(scene);
        check(names.size() == 2U && names.back() == "eawr_shared_projection_0" && last[3] == 456U,
            "projection keeps the fourth row");
        eye[0] = 789U;
        submit(scene);
        check(names.size() == 3U && names.back() == "eawr_shared_eye" && last == eye, "eye alone changes");
        sun[1] = 321U;
        submit(scene);
        submit(other);
        check(names.size() == 4U && names.back() == "eawr_shared_sun" && last == sun,
            "sun alone changes and the private viewport cannot overwrite it");
        // Both sets stay alive. World A is unchanged when it returns after backdrop B.
        std::array<std::uint32_t, 16> other_matrix{};
        std::array<std::uint32_t, 4> other_vector{};
        other_matrix.fill(42U);
        other_vector.fill(52U);
        const std::array backdrop{Input{Engine::view, {kind, other_matrix}}, Input{Engine::projection, {kind, other_matrix}},
            Input{Engine::eye_position, {kind, other_vector}}, Input{Engine::sun_direction, {kind, other_vector}}};
        names.clear();
        check(scene.publish(true, revision, backdrop, send) == 10U && names.size() == 10U && last == other_vector,
            "backdrop B replaces the world A camera and sun");
        names.clear();
        submit(scene);
        check(names.size() == 10U && last == sun, "unchanged world A restores all ten columns after backdrop B");
        names.clear();
        submit(scene);
        check(names.empty(), "the next identical world submit writes nothing");
    }
    CameraColumns next;
    check(!other.shared() && next.shared(), "a live private viewport keeps its path when the main scene changes");
    names.clear();
    submit(next);
    check(names.size() == 10U, "the next renderer rewrites every global on first use");
}

// Keep the evaluated material, the upload and its opposite pass alive together,
// as the renderer does for a hull that can fade. Count distinct retained texts.
void check_shared_sources(const material::Program& program) {
    using presentation::MaterialDescription;
    std::vector<material::Instance> surfaces;
    std::vector<MaterialDescription> uploads;
    std::set<const std::string*> sources;
    std::size_t bytes{};
    const auto count = [&](const MaterialDescription& description) {
        const auto& text = description.program_text();
        if (sources.insert(&text).second) bytes += text.size();
        check(description.program.empty(), "no private text is left next to the shared source");
    };
    surfaces.reserve(1000U);
    uploads.reserve(2000U);
    for (std::size_t i = 0; i < 1000U; ++i) {
        auto& surface = surfaces.emplace_back(material::make_instance(program));
        count(surface.material);
        for (const bool blend : {false, true}) {
            surface.blend_on = blend;
            const auto& upload = uploads.emplace_back(material::drawn_material(program, surface));
            count(upload);
            check(upload.shared_program == (blend ? program.blend_on_program : program.material.shared_program),
                "the selected source is the one admitted for this pass");
        }
    }
    const auto per_pair = program.material.program_text().size() + program.blend_on_program->size();
    check(sources.size() == 2U && bytes == per_pair, "1000 surfaces retain one copy per pass");
    std::cout << "1000 surfaces retain " << bytes << " source bytes across both passes\n";
    auto copy = program.material;
    copy.shared_program = std::make_shared<const std::string>(program.material.program_text());
    check(copy.same_program(program.material), "separate owners of identical text compare equal");
    copy.program = *copy.shared_program;
    copy.shared_program.reset();
    check(copy.same_program(program.material), "plain and shared sources compare equal");
    copy.program.push_back(' ');
    check(!copy.same_program(program.material), "even one changed byte changes program identity");
    auto surviving = uploads.front();
    std::weak_ptr<const std::string> lifetime;
    {
        auto standalone = program;
        standalone.material.shared_program = std::make_shared<const std::string>(program.material.program_text());
        lifetime = standalone.material.shared_program;
        surviving = material::make_instance(standalone).material;
    }
    check(!lifetime.expired() && surviving.same_program(program.material), "the description keeps its program alive");
    surviving = {};
    check(lifetime.expired(), "the last material releases the shared text");
}
// Vary one provider at a time in every assembled numeric fixture. A register
// skipped by the retained plan must still agree with a fresh full evaluation.
void check_update_groups(const material::Program& program) {
    namespace eval = presentation::shader_evaluation;
    namespace change = material::changes;
    using E = presentation::shader_bindings::EngineInput;
    if (program.vertex.uniforms.empty() && program.fragment.uniforms.empty()) return;
    constexpr auto floating = assets::EffectValueKind::floating;
    constexpr auto count = static_cast<unsigned>(E::wind_grass) + 1U;
    std::array<std::vector<std::uint32_t>, count> words;
    std::vector<eval::EngineInput> providers;
    const auto bits = [](float value) { return std::bit_cast<std::uint32_t>(value); };
    for (unsigned index = 0U; index < count; ++index) {
        const auto input = static_cast<E>(index);
        if (input == E::sky_texture || input == E::fog_texture || input == E::cloud_texture) continue;
        check(change::dependency(input) != 0U, "every numeric engine provider needs an update group");
        const auto size = input <= E::world_view_inverse ? 16U : input == E::time ? 1U : input == E::skin_palette ? 288U
            : input == E::sh_all || input == E::sh_fill ? 48U : 4U;
        words[index].assign(size, bits(1.0F));
        providers.push_back({input, {floating, words[index]}});
    }
    auto original = material::make_instance(program);
    const auto valid = material::update(program, {{}, providers}, original);
    check(bool(valid), "full evaluation of the numeric fixture must succeed");
    if (!valid) return;
    const auto compare = [&](unsigned changed, std::span<const eval::ParameterInput> parameters) {
        auto after = material::make_instance(program);
        const auto updated = material::update(program, {parameters, providers}, after);
        check(bool(updated), "changing one provider must allow a full evaluation");
        if (!updated) return;
        const auto stage = [&](const material::Stage& plan, const eval::Output& before, const eval::Output& full) {
            for (const auto& reg : plan.uniforms) {
                check((reg.reads & change::first_upload) != 0U, "every register has an initial upload");
                const auto& retained = (reg.reads & changed) ? full.words : before.words;
                for (std::size_t lane = 0U; lane < reg.type.width; ++lane) {
                    const auto word = reg.word + lane;
                    check(retained[word] == full.words[word], "an unrefreshed register differs from full evaluation");
                    if (before.words[word] != full.words[word] && (changed & (change::object | change::motion)))
                        check(reg.instance, "an object-dependent register cannot use shared storage");
                }
            }
        };
        stage(program.vertex, original.vertex, after.vertex);
        stage(program.fragment, original.fragment, after.fragment);
    };
    for (const auto& provider : providers) {
        auto& data = words[static_cast<unsigned>(provider.input)];
        std::fill(data.begin(), data.end(), bits(0.25F));
        compare(change::dependency(provider.input), {});
        std::fill(data.begin(), data.end(), bits(1.0F));
    }
    if (program.colorization) {
        const std::array colour{bits(0.25F), bits(0.5F), bits(0.75F), bits(1.0F)};
        const std::array override_value{eval::ParameterInput{*program.colorization, {floating, colour}}};
        compare(change::object, override_value);
    }
}
// The builder and the parameter's backing words outlive assembly.
void copy_scalar(assets::EffectView& effect, tests::preshader::Builder& builder, std::string_view semantic, std::uint32_t word) {
    builder.code = {{0x10000001U, {{2U, 0U}, {4U, word}}}};
    auto expression = builder.build();
    auto type = effect.types.back();
    type.name = "Source";
    type.semantic = semantic;
    type.value_class = assets::EffectValueCategory::scalar;
    type.rows = type.columns = 1U;
    auto value = effect.values.back();
    value.type = effect.types.size();
    value.bytes = value.bytes.first(4U);
    effect.types.push_back(type);
    effect.parameters.push_back({effect.values.size(), 0U, {}});
    effect.values.push_back(value);
    assets::EffectConstantType reflected;
    reflected.kind = static_cast<std::uint16_t>(type.kind);
    reflected.value_class = static_cast<std::uint16_t>(type.value_class);
    reflected.rows = reflected.columns = reflected.elements = 1U;
    expression.constant_types = {reflected};
    assets::EffectConstant constant;
    constant.name = type.name;
    constant.parameter = effect.parameters.size() - 1U;
    constant.register_set = assets::EffectRegisterSet::floating4;
    constant.register_count = 1U;
    expression.inputs = {constant};
    effect.programs.front().preshaders.push_back(std::move(expression));
}
// A single preshader writes an object-dependent value and a clock value.
// The second frame changes only the clock. Count writes after the same
// register comparison used for a stationary instance in the renderer.
void check_prop_clock() {
    shader_fixture::Fixture props;
    props.hull();
    tests::preshader::Builder builder;
    copy_scalar(props.effect, builder, "TIME", 24U);
    auto& stage = props.effect.programs.front();
    auto& run = stage.preshaders.front();
    builder.code.push_back({0x10000001U, {{2U, 4U}, {4U, 28U}}});
    auto expression = builder.build();
    expression.constant_types = run.constant_types;
    expression.inputs = run.inputs;
    auto light = stage.constants.back();
    light.type = 1U;
    light.register_index = 1U;
    expression.constant_types.push_back(stage.constant_types.back());
    expression.inputs.push_back(light);
    run = std::move(expression);
    props.vertex.reflection.types.back().array_dimensions.front().literal_count = 8U;
    props.vertex.glsl.replace(props.vertex.glsl.find("rows[6]"), 7U, "rows[8]");
    props.vertex.glsl.replace(props.vertex.glsl.find("rows[4]"), 7U, "rows[6]");
    props.vertex.glsl.replace(props.vertex.glsl.find("rows[5]"), 7U, "rows[7]");
    const auto assembled = props.assemble();
    check(bool(assembled), "assemble the stationary props");
    if (!assembled) return;
    const auto& program = assembled.value();
    check_update_groups(program);
    namespace eval = presentation::shader_evaluation;
    using E = presentation::shader_bindings::EngineInput;
    constexpr auto fp = assets::EffectValueKind::floating;
    std::array<std::uint32_t, 16> transform{};
    std::array<std::uint32_t, 4> eye{}, sun{};
    std::array<std::uint32_t, 1> clock{};
    const std::array inputs{eval::EngineInput{E::world_view_projection, {fp, transform}},
        eval::EngineInput{E::eye_object_position, {fp, eye}}, eval::EngineInput{E::sun_object_direction, {fp, sun}},
        eval::EngineInput{E::time, {fp, clock}}};
    std::size_t calls{}, shared{}, private_suns{};
    constexpr std::size_t count = 64U;
    for (std::size_t i = 0; i < count; ++i) {
        sun[0] = std::bit_cast<std::uint32_t>(static_cast<float>(i + 1U));
        auto instance = material::make_instance(program);
        clock[0] = std::bit_cast<std::uint32_t>(1.0F);
        check(bool(material::update(program, {{}, inputs}, instance)), "initial prop values");
        const auto before = instance.vertex.words;
        clock[0] = std::bit_cast<std::uint32_t>(2.0F);
        check(bool(material::update(program, {{}, inputs}, instance)), "advance only the prop clock");
        for (const auto& reg : program.vertex.uniforms) {
            const auto word = reg.word;
            if (reg.computed && reg.instance && instance.vertex.words[word] == sun[0] && before[word] == sun[0]) ++private_suns;
            if (std::equal(before.begin() + word, before.begin() + word + reg.type.width, instance.vertex.words.begin() + word)) continue;
            if (reg.instance) ++calls;
            else if (!i && instance.vertex.words[word] == clock[0]) ++shared;
        }
    }
    check(calls == 0U && shared == 1U && private_suns == count, "stationary props publish one clock and no per-instance changes");
}
struct Fixture final : shader_fixture::Fixture {
    auto assemble(material::Limits limits = {}) const {
        auto result = shader_fixture::Fixture::assemble(limits);
        if (result) check_update_groups(result.value());
        return result;
    }
    void sampler() {
        assets::EffectType type; type.name = "Sampler"; type.kind = assets::EffectValueKind::sampler_2d;
        type.value_class = assets::EffectValueCategory::object; effect.types.push_back(type);
        type.name = "Image"; type.kind = assets::EffectValueKind::texture; effect.types.push_back(type);
        assets::EffectValue sampled; sampled.type = 0U; sampled.sampler_elements.resize(1U);
        sampled.sampler_elements[0U].states.push_back(0U); effect.values.push_back(sampled);
        assets::EffectValue image; image.type = 1U; image.object_slots.push_back(1U); effect.values.push_back(image);
        assets::EffectValue assignment; assignment.type = 1U; assignment.initializer = 0U; effect.values.push_back(assignment);
        effect.parameters = {{0U, 0U, {}}, {1U, 0U, {}}};
        assets::EffectInitializer initializer; initializer.kind = assets::EffectInitializerKind::parameter_reference;
        initializer.parameter = 1U; effect.initializers.push_back(initializer);
        for (const char c : std::string_view("invented\0", 9U)) defaults.push_back(static_cast<std::byte>(c));
        assets::EffectObject object; object.kind = assets::EffectValueKind::texture; object.has_payload = true; object.bytes = defaults;
        effect.objects.emplace_back(); effect.objects.push_back(object); effect.states.push_back({164U, 256U, 2U, {}, 0U});
        assets::EffectConstantType reflected; reflected.kind = 12U; reflected.value_class = 4U; reflected.elements = 1U;
        effect.programs[1U].constant_types.push_back(reflected);
        assets::EffectConstant constant; constant.name = "Sampler"; constant.register_set = assets::EffectRegisterSet::sampler;
        constant.register_index = 3U; constant.register_count = 1U; constant.parameter = 0U;
        effect.programs[1U].constants.push_back(constant);
        fragment.glsl = "uniform sampler2D sampled; layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
            "void main(){result=vec4(texture(sampled,uv).rgb,1.0);}";
        runtime::ReflectedType combined; combined.kind = runtime::TypeKind::sampled_image;
        runtime::ImageType image_type; image_type.dimension = runtime::ImageDimension::d2; combined.image = image_type;
        fragment.reflection.types.push_back(combined);
        runtime::ReflectedResource resource; resource.kind = runtime::ResourceKind::combined_sampler;
        resource.type = 2U; resource.emitted_name = "sampled"; fragment.reflection.resources.push_back(resource);
        resource.kind = runtime::ResourceKind::separate_sampler;
        resource.emitted_name = "source_sampler";
        resource.source_register = runtime::SourceRegister{runtime::RegisterKind::sampler, 0U, 3U};
        fragment.reflection.resources.push_back(resource); fragment.reflection.combined_samplers.push_back({0U, 0U, 1U});
    }
};
void contracts() {
    check_prop_clock();
    Fixture coordinates;
    coordinates.vertex.glsl = "layout(location=0) in vec4 p; layout(location=1) in vec2 coords;"
        "layout(location=0) out vec2 uv; void main(){gl_Position=p;uv=coords;}";
    auto texcoord = coordinates.vertex.reflection.interfaces.front();
    texcoord.emitted_name = "coords"; texcoord.location = 1U; texcoord.type = 1U;
    texcoord.source.semantic = runtime::D3dSemanticIdentity{5U, 0U, "TEXCOORD"};
    coordinates.vertex.reflection.interfaces.push_back(texcoord);
    const auto packed = [&] { return material::assemble(coordinates.effect, coordinates.vertex,
        coordinates.fragment, coordinates.pass, {}, true); };
    const auto ordinary_uv = coordinates.assemble(), packed_uv = packed();
    check(ordinary_uv && ordinary_uv.value().material.program_text().find("UV * 4096.0") == std::string::npos
        && packed_uv && packed_uv.value().material.program_text().find("UV * 4096.0") != std::string::npos,
        "only packed UV restore the vertex program's input scale");
    coordinates.vertex.reflection.interfaces.back().source.semantic->index = 1U;
    check(!packed() && coordinates.assemble(), "packed layout has no second UV");
    Fixture builtin;
    builtin.vertex.glsl = "layout(location=0) in vec4 p; layout(location=0) out vec2 uv; void main(){gl_Position=p;gl_PointSize=1.0;uv=p.xy;}";
    const auto builtin_program = builtin.assemble();
    check(builtin_program && builtin_program.value().material.program_text().find("POINT_SIZE") == std::string::npos,
        "producer-default point size stays local so triangle stages retain triangle rasterization");
    // The baseline (counter-clockwise) source culling is Godot back culling, the mode every hand adapter draws the same
    // uploaded meshes with; the opposite mapping drew hulls inside-out and a planet not at all on the rig (legacy #3824).
    check(builtin_program && builtin_program.value().material.program_text().find("cull_back") != std::string::npos
        && builtin_program.value().material.program_text().find("cull_front") == std::string::npos,
        "baseline source culling is Godot back culling, as for the hand adapters on the same uploaded meshes");
    builtin.vertex.glsl.replace(builtin.vertex.glsl.find("gl_PointSize=1.0"), 16U, "gl_PointSize=2.0");
    const auto builtin_refusal = builtin.assemble();
    check(!builtin_refusal && builtin_refusal.error().message.find("builtin=gl_PointSize stage=vertex direction=output type=float") != std::string::npos
        && builtin_refusal.error().message.find("written=1") != std::string::npos,
        "builtin refusal identifies the exact stage, port, type and component usage");
    Fixture builtin_read;
    builtin_read.vertex.glsl = "layout(location=0) in vec4 p; layout(location=0) out vec2 uv; void main(){gl_Position=p;gl_PointSize=1.0;gl_Position.x=gl_PointSize;uv=p.xy;}";
    check(!builtin_read.assemble(), "point-size reads remain outside the bounded builtin policy");
    Fixture depth;
    depth.fragment.glsl = "layout(location=0) out vec4 result;void main(){result=vec4(1.0);gl_FragDepth=0.5;}";
    check(!depth.assemble(), "unqualified fragment depth output still refuses");
    Fixture fixture;
    auto program = fixture.assemble();
    check(bool(program), "qualified reflected stages assemble into an owned complete spatial program");
    if (!program) { std::cerr << program.error().message << '\n'; return; }
    check(!(program.value().vertex_semantics & ~material::vertex_semantic_bit(material::usage_position, 0U)),
        "position-only stages read no other vertex channel");
    for (const auto usage : {3U, 6U, 7U}) {
        Fixture vectors;
        vectors.vertex.glsl = "layout(location=0) in vec3 p;layout(location=0) out vec2 uv;void main(){gl_Position=vec4(p,1.0);uv=p.xy;}";
        auto vector3 = vectors.vertex.reflection.types[0U]; vector3.vector_width = 3U;
        vectors.vertex.reflection.types.push_back(vector3);
        vectors.vertex.reflection.interfaces[0U].type = 2U;
        vectors.vertex.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{usage, 0U, {}};
        const auto extended = vectors.assemble();
        check(extended && extended.value().vertex_semantics == material::vertex_semantic_bit(usage, 0U)
            && !(extended.value().vertex_semantics & ~material::carried_vertex_semantics),
            "typed authored-vector usage is recorded and carried by the shared upload");
        check(extended && extended.value().material.authored_binormals == (usage == 7U),
            "only a binormal read asks the upload for the CUSTOM0 binormal channel");
    }
    for (const std::string_view kind : std::array{std::string_view("alD3dVertGrass\0", 15U), std::string_view("alD3dVertNU2\0", 13U)}) { // G-03
        Fixture cards;
        cards.vertex.glsl = "layout(location=0) in vec2 p;layout(location=0) out vec2 uv;void main(){gl_Position=vec4(p,0.0,1.0);uv=p;}";
        cards.vertex.reflection.interfaces[0U].type = 1U;
        cards.vertex.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{5U, 1U, "TEXCOORD"};
        assets::EffectType type; type.name = "_ALAMO_VERTEX_TYPE"; type.kind = assets::EffectValueKind::text; type.value_class = assets::EffectValueCategory::object;
        assets::EffectObject text; text.kind = assets::EffectValueKind::text; text.has_payload = true; text.bytes = std::as_bytes(std::span(kind));
        if (cards.effect.objects.empty()) cards.effect.objects.emplace_back();
        assets::EffectValue value; value.type = cards.effect.types.size(); value.object_slots.push_back(static_cast<std::uint32_t>(cards.effect.objects.size()));
        cards.effect.types.push_back(type); cards.effect.objects.push_back(text); cards.effect.values.push_back(value);
        cards.effect.parameters.push_back({cards.effect.values.size() - 1U, 0U, {}});
        const auto turned = cards.assemble();
        const bool grass = kind.starts_with("alD3dVertGrass");
        check(turned && turned.value().clump_centres == grass && turned.value().material.clump_centres == grass
                && (material::routing::provider_refusal(turned.value(), false, false) == material::routing::ProviderRefusal::none) == grass,
            "a second texture coordinate is carried only for the grass kind of vertex, where it is the middle of a clump");
        check(turned && turned.value().material.clump_bend == 1.0F, "an effect that declares no BendScale bends its cards by 1");
        const std::array declared{4.0F};
        assets::EffectType number; number.name = "BendScale"; number.kind = assets::EffectValueKind::floating; number.value_class = assets::EffectValueCategory::scalar;
        assets::EffectValue bend; bend.type = cards.effect.types.size(); bend.bytes = std::as_bytes(std::span(declared));
        cards.effect.types.push_back(number); cards.effect.values.push_back(bend);
        cards.effect.parameters.push_back({cards.effect.values.size() - 1U, 0U, {}});
        const auto strong = cards.assemble();
        check(strong && strong.value().material.clump_bend == (grass ? 4.0F : 1.0F), "the room for the wind follows the BendScale of the effect (G-10)");
        cards.vertex.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{5U, 0U, "TEXCOORD"};
        const auto plain = cards.assemble();
        check(plain && (plain.value().material.program_text().find("(UV * 4096.0)") != std::string::npos) == grass,
            "the first texture coordinate of the grass kind of vertex is stored times 4096");
    }
    Fixture colors;
    colors.vertex.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{10U, 0U, "COLOR"};
    const auto color_program = colors.assemble();
    check(color_program && color_program.value().vertex_semantics == material::vertex_semantic_bit(10U, 0U)
        && !(color_program.value().vertex_semantics & ~material::carried_vertex_semantics),
        "colour 0 is carried by the upload's packed colour channel (the original packs it the same way, S-34)");
    check(color_program && !color_program.value().material.authored_binormals,
        "a colour read asks for no extra upload channel");
    Fixture second_colour;
    second_colour.vertex.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{10U, 1U, "COLOR"};
    check(!second_colour.assemble(), "a second colour set is not carried and refuses");
    Fixture secondary_uv;
    secondary_uv.vertex.glsl = "layout(location=0) in vec2 p;layout(location=0) out vec2 uv;void main(){gl_Position=vec4(p,0.0,1.0);uv=p;}";
    secondary_uv.vertex.reflection.interfaces[0U].type = 1U;
    secondary_uv.vertex.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{5U, 1U, "TEXCOORD"};
    const auto secondary_program = secondary_uv.assemble();
    check(secondary_program && (secondary_program.value().vertex_semantics & ~material::carried_vertex_semantics),
        "secondary UV usage retains its missing renderer channel requirement");
    check(program.value().material.route == presentation::MaterialRoute::modern_spatial,
        "wrapper uses the production modern material route");
    const auto source = program.value().material.program_text();
    check(source.find("POSITION = eawr_va2") != std::string::npos
        && source.find("eawr_lower_fragment(") != std::string::npos, "both lowered fragments execute through stage entry points");
    check(source.find("ALPHA =") == std::string::npos, "opaque baseline does not opt into Godot transparency");
    check(source.find("POSITION.y *= sign(PROJECTION_MATRIX[1][1])") != std::string::npos
        && source.find("1.0 * POSITION.w + -2.0 * POSITION.z") != std::string::npos
        && source.find("1.0 * POSITION.w + -1.0 * POSITION.z") != std::string::npos,
        "direct clip outputs follow the active projection Y orientation and both reversed depth intervals");
    // A shadow pass runs the same vertex stage with the light's (orthographic) matrices: the camera-derived clip position would
    // leave the surface out of its own shadow map, so that pass takes the engine's transform of the vertex (legacy #3824).
    // The camera of the water's mirror picture (its layer alone) takes the same way (LWD-15).
    check(source.find("if (abs(PROJECTION_MATRIX[2][3]) < 0.5 || CAMERA_VISIBLE_LAYERS == 262144u) {") != std::string::npos
        && source.find("POSITION = PROJECTION_MATRIX * MODELVIEW_MATRIX * vec4(VERTEX, 1.0);") != std::string::npos
        && source.find("vec4(VERTEX, 1.0);\n    } else {\n        POSITION = eawr_va2") != std::string::npos
        && source.find("if (abs(PROJECTION_MATRIX[2][3]) < 0.5 || CAMERA_VISIBLE_LAYERS == 262144u) {") < source.find("POSITION = eawr_va2"),
        "a shadow pass (orthographic projection) writes the engine's own position, the scene camera's clip position stays for the camera passes");
    constexpr std::array<float, 3U> input_depth{0.0F, 0.5F, 1.0F};
    for (const bool compatibility : {false, true}) {
        const auto policy = material::clip_depth_transform(compatibility);
        const std::array<float, 3U> expected{1.0F, compatibility ? 0.0F : 0.5F, compatibility ? -1.0F : 0.0F};
        for (std::size_t i = 0U; i < input_depth.size(); ++i) for (const float w : {0.5F, 2.0F}) {
            const auto mapped = (static_cast<float>(policy.z_scale) * input_depth[i] * w
                + static_cast<float>(policy.w_scale) * w) / w;
            check(mapped == expected[i], "D3D near/mid/far depth maps to the target reversed interval for varying w");
        }
    }
    check(source.find("eawr_link_0") != std::string::npos, "varyings link by reflected location independently of source names");
    const auto world_position = source.find("eawr_fog_world_position = "), darkening = source.find("ALBEDO *= eawr_translated_fog();");
    check(program.value().fog_of_war == material::Program::FogOfWar::stage
        && world_position != std::string::npos && world_position < source.find("POSITION = eawr_va2")
        && darkening != std::string::npos && source.find("    ALBEDO = ") < darkening
        && source.find("if (eawr_fog_of_war != 0) ALBEDO *=") != std::string::npos
        && source.find("uniform int eawr_fog_of_war = 0;") != std::string::npos,
        "a program that does not read the fog of war holds our stage on its finished colour, off until the renderer switches it (SAC-28)");
    {
        Fixture reader; reader.sampler(); reader.effect.types[1U].semantic = "FOW_TEXTURE";
        const auto read = reader.assemble();
        check(read && read.value().fog_of_war == material::Program::FogOfWar::sampled
            && read.value().material.bindings.empty()
            && read.value().material.program_text().find("eawr_sample_fog(", read.value().material.program_text().find("void eawr_lower_fragment(")) != std::string::npos
            && read.value().material.program_text().find("ALBEDO *= eawr_translated_fog()") == std::string::npos,
            "a fog reader samples at its own coordinates and gets no second stage (SAC-29)");
        reader.effect.types[1U].semantic = "CLOUD_TEXTURE";
        const auto clouds = reader.assemble();
        check(clouds && clouds.value().textures.front().engine == presentation::shader_bindings::EngineInput::cloud_texture
            && clouds.value().material.program_text().find("filter_linear_mipmap, repeat_enable") != std::string::npos
            && clouds.value().fog_of_war == material::Program::FogOfWar::stage,
            "a cloud sampler is independent of the fog reader");
    }
    {
        // Five distinct combined uniforms occupy five texture units even if
        // their sampler state is the same. The graphics case binds five images.
        Fixture full; full.sampler();
        auto& reflection = full.fragment.reflection;
        std::string declarations = "uniform sampler2D sampled;";
        std::string sum = "texture(sampled,uv)";
        for (unsigned index = 1U; index < 5U; ++index) {
            auto image = reflection.resources.front();
            image.emitted_name += std::to_string(index);
            declarations += "uniform sampler2D " + image.emitted_name + ";";
            sum += "+texture(" + image.emitted_name + ",uv)";
            const auto next = static_cast<runtime::ResourceIndex>(reflection.resources.size());
            reflection.resources.push_back(image);
            reflection.combined_samplers.push_back({next, next, 1U});
        }
        full.fragment.glsl = declarations + "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
            "void main(){result=(" + sum + ")*0.2;}";
        const auto five = full.assemble();
        check(five && five.value().textures.size() == 5U && five.value().fog_of_war == material::Program::FogOfWar::unavailable
            && five.value().material.program_text().find("eawr_fog_texture") == std::string::npos,
            "a full five-sampler pass stays available without fog and declares no sixth sampler");
    }
    const auto again = fixture.assemble();
    check(again && again.value().material.program_text() == source, "assembly is deterministic");
    auto instance = material::make_instance(program.value());
    check(bool(material::update(program.value(), {}, instance)) && instance.valid, "prepared empty updates execute without compiler work");
    fixture.vertex.glsl.clear();
    check(program.value().material.program_text() == source, "complete program owns its generated bytes");

    Fixture no_association;
    no_association.vertex.reflection.interfaces[0U].source = {};
    const auto missing = no_association.assemble();
    check(!missing && missing.error().message.find("qualified source semantic") != std::string::npos,
        "current backend's unavailable source association refuses rather than guessing from location/name");
    Fixture mismatch;
    mismatch.fragment.reflection.interfaces[0U].location = 2U;
    check(!mismatch.assemble(), "lowered and reflected interfaces must agree");
    Fixture semantic;
    semantic.vertex.reflection.interfaces[0U].source.semantic->usage = 99U;
    check(!semantic.assemble(), "unknown source semantics refuse");
    Fixture states;
    states.pass.render_state[0U].initial = presentation::shader_states::DepthMode::disabled;
    check(!states.assemble(), "nonbaseline state does not silently become an opaque material");
    states.pass.render_state.clear();
    check(!states.assemble(), "missing state prerequisites refuse");
    Fixture alpha;
    alpha.fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
        "void main(){result=vec4(uv,0.0,uv.x);}";
    const auto dynamic_alpha = alpha.assemble();
    check(dynamic_alpha && dynamic_alpha.value().material.pass == presentation::RenderPass::opaque
        && dynamic_alpha.value().material.program_text().find("ALPHA") == std::string::npos,
        "an opaque pass does not carry its output alpha: nothing realized reads the alpha channel");
    Fixture cleanup; cleanup.pass.cleanup = true;
    check(!cleanup.assemble(), "cleanup is never uploaded as geometry");
    // #3824: render-state variants of the translated material.
    using presentation::shader_states::Field;
    using presentation::shader_states::BlendFactor;
    const auto set_state = [](Fixture& fixture, Field field, presentation::shader_states::Literal literal) {
        for (auto& state : fixture.pass.render_state) if (state.field == field) state.initial = literal;
    };
    const auto blended = [&](BlendFactor source, BlendFactor destination) {
        Fixture fixture;
        fixture.fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
            "void main(){result=vec4(uv,0.0,uv.x);}";
        set_state(fixture, Field::blend_enabled, true);
        set_state(fixture, Field::blend_source, source);
        set_state(fixture, Field::blend_destination, destination);
        return fixture;
    };
    const auto has = [](const auto& program, std::string_view text) { return program.value().material.program_text().find(text) != std::string::npos; };
    {
        Fixture hull;
        hull.hull();
        const auto assembled = hull.assemble();
        check(assembled && assembled.value().batch == material::BatchSupport::transform
            && assembled.value().instance_defaults.size() == 6U && has(assembled, "if (eawr_from_model)")
            && has(assembled, "eawr_inv * eawr_scene_eye") && has(assembled, "eawr_inv * eawr_scene_sun")
            && has(assembled, "eawr_local_sun / eawr_length"),
            "the GPU probe consumes the projected transform, object-space eye and normalized object-space sun");
        if (assembled) {
            for (const char* name : material::camera_columns)
                check(has(assembled, "global uniform vec4 " + std::string(name) + ";"), "camera column declared before prewarm");
            check(has(assembled, "eawr_private_camera ? eawr_private_view") && has(assembled, "eawr_private_camera ? eawr_private_sun"),
                "the same program serves a concurrent viewport");
        }
        hull.effect.types.back().semantic = "DISTANCE_FADE_VALS";
        const auto fading = hull.assemble();
        const auto full = material::object_values({1.0F, 1.0F, 1.0F});
        const auto dim = material::object_values({0.3F, 0.4F, 0.5F}, 0.2F, {1.0F, 2.0F, 3.0F, 4.0F});
        check(full[1].input == presentation::shader_bindings::EngineInput::distance_fade
            && full[1].value == std::array{0.0F, 1.0F, 0.0F, 0.0F} && dim[1].value == full[1].value,
            "light, opacity and bend leave the distance fade pair at full strength");
        check(fading && fading.value().batch == material::BatchSupport::transform && has(fading, "eawr_from_model")
            && fading.value().instance_defaults.size() == 5U
            && std::ranges::count_if(fading.value().vertex.uniforms, [](const auto& reg) {
                return !reg.instance && reg.reads == material::changes::first_upload;
            }) == 1, "the fixed distance fade uses one material register and permits grouping");
        hull.effect.types.back().semantic = "WIND_GRASS_PARAMS";
        const auto waving = hull.assemble();
        check(waving && waving.value().batch == material::BatchSupport::wind, "a part that reads the wind of the grass never joins a group (G-10)");
        Fixture cards;
        cards.hull();
        const std::string_view kind("alD3dVertGrass\0", 15U);
        assets::EffectType type; type.name = "_ALAMO_VERTEX_TYPE"; type.kind = assets::EffectValueKind::text; type.value_class = assets::EffectValueCategory::object;
        assets::EffectObject text; text.kind = assets::EffectValueKind::text; text.has_payload = true; text.bytes = std::as_bytes(std::span(kind));
        if (cards.effect.objects.empty()) cards.effect.objects.emplace_back();
        assets::EffectValue value; value.type = cards.effect.types.size(); value.object_slots.push_back(static_cast<std::uint32_t>(cards.effect.objects.size()));
        cards.effect.types.push_back(type); cards.effect.objects.push_back(text); cards.effect.values.push_back(value);
        cards.effect.parameters.push_back({cards.effect.values.size() - 1U, 0U, {}});
        const auto turning = cards.assemble();
        check(turning && turning.value().batch == material::BatchSupport::wind, "nor does a part whose cards turn");
    }
    {
        // SAC-39. The same stage with the instructions it was made from: the position is the whole transform and nothing else.
        const auto tokens = [](const std::uint32_t last_row) {
            std::vector<std::uint32_t> words{0xfffe0300U, 0x0200001fU, 0x80000000U, 0x900f0000U, 0x0200001fU, 0x80000000U, 0xe00f0000U,
                0x0200001fU, 0x80000005U, 0xe00f0001U, 0x02000001U, 0xe00f0001U, 0x90e40000U};
            for (std::uint32_t row = 0U; row < 4U; ++row)
                words.insert(words.end(), {0x03000009U, 0xe0000000U | (0x10000U << row), 0x90e40000U, 0xa0e40000U | (row == 3U ? last_row : row)});
            words.push_back(0xffffU);
            std::vector<std::byte> bytes;
            for (const auto word : words) for (unsigned shift = 0U; shift < 32U; shift += 8U) bytes.push_back(static_cast<std::byte>(word >> shift));
            return bytes;
        };
        const auto assemble = [&](const std::vector<std::byte>& bytes, const bool see_through) {
            Fixture hull;
            hull.hull();
            hull.effect.programs.front().bytes = bytes;
            hull.vertex.compiled_stage.assign(bytes.begin(), bytes.end());
            if (see_through) {
                set_state(hull, Field::blend_enabled, true);
                set_state(hull, Field::blend_source, BlendFactor::one);
                set_state(hull, Field::blend_destination, BlendFactor::one);
                set_state(hull, Field::depth_write, false);
            }
            return hull.assemble();
        };
        const auto rows = tokens(3U), moved = tokens(2U);
        const auto solid = assemble(rows, false);
        check(solid && solid.value().engine_position && !has(solid, "POSITION") && !has(solid, "skip_vertex_transform")
            && !has(solid, "VERTEX ="), "a solid program that places like the engine leaves its vertex to the engine");
        if (solid) {
            const auto& ordinary = solid.value().material;
            const auto sky = material::background_program(ordinary.shared_program);
            check(sky && sky->find("POSITION.z = CLIP_SPACE_FAR * POSITION.w;") != std::string::npos
                && sky->find("POSITION.z") < sky->find("void fragment()"), "as a sky it still lies at the far end");
            check(sky && sky->find("    POSITION.z *= eawr_depth_scale;\n") != std::string::npos
                && !has(solid, "POSITION.z *="), "and as a planet in its depth band; in the world the engine keeps the vertex");
            check(material::background_program(sky) == sky, "a text that writes its position stays what it is");
            // The sky and an object with the same effect: neither may get the shader of the other from the shared text.
            presentation::godot_backend::detail::TranslatedShaderCache<int> shaders;
            const auto object_shader = std::make_shared<const int>(1), sky_shader = std::make_shared<const int>(2);
            auto far_end = ordinary;
            far_end.shared_program = sky;
            std::string_view text;
            shaders.remember(ordinary, false, object_shader);
            check(!far_end.same_program(ordinary) && !shaders.find(far_end, false, text) && text.empty(),
                "the sky does not find the shader of the object");
            shaders.remember(far_end, false, sky_shader);
            check(shaders.find(far_end, false, text) == sky_shader && text == *sky
                && shaders.find(ordinary, false, text) == object_shader && text == ordinary.program_text(),
                "each finds its own, with its own text");
        }
        const auto layer = assemble(rows, true);
        check(layer && has(layer, "    POSITION = PROJECTION_MATRIX * vec4((MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz, 1.0);")
            && has(layer, "skip_vertex_transform") && !has(layer, "abs(PROJECTION_MATRIX[2][3])"),
            "a layer over it takes the engine's own formula, so that both lie on each other");
        const auto own = assemble(moved, false);
        check(own && !own.value().engine_position && has(own, "abs(PROJECTION_MATRIX[2][3]) < 0.5") && has(own, "skip_vertex_transform")
            && material::background_program(own.value().material.shared_program) == own.value().material.shared_program,
            "any other position stays the program's own in every pass");
    }
    {
        Fixture hull;
        hull.hull(true);
        const auto packed = hull.assemble();
        check(packed && packed.value().batch == material::BatchSupport::one_row_column_matrix && !has(packed, "eawr_from_model"),
            "a one-row column matrix for the eye needs separate registers and keeps individual draws");
        if (packed) {
            using Input = presentation::shader_evaluation::EngineInput;
            using Engine = presentation::shader_bindings::EngineInput;
            constexpr auto floating = assets::EffectValueKind::floating;
            const std::array<std::uint32_t, 16> projection{};
            const auto eye = std::bit_cast<std::array<std::uint32_t, 4>>(std::array{2.0F, 3.0F, 4.0F, 1.0F});
            const std::array<std::uint32_t, 4> sun{};
            const std::array inputs{Input{Engine::world_view_projection, {floating, projection}},
                Input{Engine::eye_object_position, {floating, eye}}, Input{Engine::sun_object_direction, {floating, sun}}};
            auto instance = material::make_instance(packed.value());
            const auto updated = material::update(packed.value(), {{}, inputs}, instance);
            const auto& words = instance.vertex.words;
            check(updated && words.size() >= 24U && words[20] == eye[1] && !words[21] && !words[22] && !words[23],
                "register five contains the second eye component in x and zero padding");
        }
        hull.effect.types[1].semantic = "DIR_LIGHT_OBJ_VEC_0";
        hull.effect.types[2].semantic = "EYE_OBJ_POSITION";
        const auto sun = hull.assemble();
        check(sun && sun.value().batch == material::BatchSupport::one_row_column_matrix && !has(sun, "eawr_from_model"),
            "one-row column matrices for the object-space sun also keep individual draws");
    }
    {
        Fixture hull;
        hull.hull();
        hull.effect.types.back().semantic = "LIGHT_SCALE";
        tests::preshader::Builder builder;
        copy_scalar(hull.effect, builder, "TIME", 20U);
        const auto clock = hull.assemble();
        check(clock && clock.value().batch == material::BatchSupport::preshader && clock.value().derive_transform,
            "a time write to LIGHT_SCALE.x prevents grouping but keeps per-instance transform derivation");
        auto& colour = hull.effect.types[2];
        colour.name = hull.effect.programs.front().constants[2].name = "Colorization";
        colour.semantic = "";
        const auto tinted = hull.assemble();
        check(tinted && tinted.value().batch == material::BatchSupport::preshader && tinted.value().colorization == 2U,
            "a time write to the owner colour also needs independent register updates");
    }
    {
        Fixture hull;
        hull.hull();
        // Copy the first component of a light into a hidden register that the stage reads.
        // Only the input domain differs between the two runs.
        tests::preshader::Builder builder;
        builder.code = {{0x10000001U, {{2U, 0U}, {4U, 24U}}}};
        auto expression = builder.build();
        auto& stage = hull.effect.programs.front();
        expression.constant_types = {stage.constant_types.back()};
        auto light = stage.constants.back();
        light.type = 0U;
        light.register_index = 0U;
        expression.inputs = {light};
        stage.preshaders.push_back(expression);
        hull.vertex.reflection.types.back().array_dimensions.front().literal_count = 7U;
        hull.vertex.glsl.replace(hull.vertex.glsl.find("rows[6]"), 7U, "rows[7]");
        hull.vertex.glsl.replace(hull.vertex.glsl.find("rows[5]"), 7U, "rows[6]");
        const auto local = hull.assemble();
        check(local && local.value().batch == material::BatchSupport::preshader && !has(local, "eawr_from_model"),
            "object-space preshader outputs keep individual draws");
        hull.effect.types.back().semantic = "DIR_LIGHT_VEC_0";
        const auto shared = hull.assemble();
        check(shared && shared.value().batch == material::BatchSupport::transform && has(shared, "eawr_from_model"),
            "scene-only preshader outputs remain shared and do not prevent batching");
    }
    for (const auto layout : {assets::EffectValueCategory::row_matrix, assets::EffectValueCategory::column_matrix}) {
        Fixture hull;
        hull.transform_bank(layout);
        const auto opaque = hull.assemble();
        check(opaque && opaque.value().batch == material::BatchSupport::transform
            && opaque.value().instance_defaults.size() == 1U
            && opaque.value().instance_defaults.front().name.starts_with("eawr_single_")
            && has(opaque, "instance uniform bool eawr_from_model : instance_index(1)")
            && has(opaque, "mat4 eawr_world = eawr_effect_world(MODEL_MATRIX);")
            && has(opaque, "return transpose(axes) * model * axes * eawr_mesh_place;")
            && has(opaque, "eawr_merged ? mat4(1.0) : eawr_placed(model)") && has(opaque, "eawr_merged ? eawr_placed(model) * point : point")
            && has(opaque, "<= 1.0e-6 * abs(POSITION.w)) POSITION.z = eawr_depth;")
            && has(opaque, layout == assets::EffectValueCategory::column_matrix
                ? " = transpose(eawr_wvp)[0]" : " = eawr_wvp[0]")
            && has(opaque, "PROJECTION_MATRIX * MODELVIEW_MATRIX * vec4(VERTEX, 1.0)")
            && has(opaque, "POSITION.z = CLIP_SPACE_FAR"),
            "slot transforms reproduce CTAB layout while singles, depth and the sun keep their existing paths");
        set_state(hull, Field::blend_enabled, true);
        set_state(hull, Field::blend_source, BlendFactor::source_alpha);
        set_state(hull, Field::blend_destination, BlendFactor::inverse_source_alpha);
        const auto transparent = hull.assemble();
        check(transparent && transparent.value().batch == material::BatchSupport::pass
            && has(transparent, "eawr_from_model") && has(transparent, "eawr_single_"),
            "transparent transform users still draw individually in order");
    }
    {
        auto fixture = blended(BlendFactor::source_alpha, BlendFactor::inverse_source_alpha);
        const auto program = fixture.assemble();
        check(program && has(program, "blend_mix") && has(program, "depth_draw_always, depth_prepass_alpha") && has(program, "ALPHA = eawr_fa")
                && program.value().material.pass == presentation::RenderPass::transparent
                && program.value().shadow_pass(program.value().material.pass),
            "source alpha over inverse source alpha becomes a blend_mix transparent material that keeps depth writes");
        for (const bool wind : {false, true}) { // SAC-40
            Fixture plant; plant.numeric(true, true);
            if (wind) plant.effect.types[0U].semantic = "WIND_BEND_VECTOR";
            const auto bent = plant.assemble();
            check(bent && bent.value().bends == wind && bent.value().reads_bend == wind && bent.value().instance_defaults.size() == 1U,
                "a program that reads the wind is known, and each object has its own bend value");
        }
        for (const bool pixel : {false, true}) for (const bool preshaded : {false, true}) { // each stage, directly and in its preshader
            Fixture reader; reader.numeric(true, true);
            reader.effect.types[0U].semantic = "WIND_BEND_VECTOR";
            if (pixel) {
                std::swap(reader.effect.programs[0U].constants, reader.effect.programs[1U].constants);
                std::swap(reader.effect.programs[0U].constant_types, reader.effect.programs[1U].constant_types);
                std::swap(reader.vertex.reflection.resources, reader.fragment.reflection.resources);
                reader.fragment.reflection.types = reader.vertex.reflection.types;
                reader.vertex.glsl = Fixture{}.vertex.glsl;
                reader.fragment.glsl = "layout(binding=0,set=0,std140) uniform Constants {vec4 rows[1];} bank;"
                    "layout(location=0) in vec2 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv,0.0,1.0)*bank.rows[0];}";
            }
            tests::preshader::Builder builder;
            if (preshaded) {
                builder.code = {{0x10000001U, {{2U, 0U}, {4U, 0U}}}};
                auto expression = builder.build();
                auto& stage = reader.effect.programs[pixel ? 1U : 0U];
                expression.constant_types = stage.constant_types;
                expression.inputs = {stage.constants.back()};
                stage.constants.pop_back();
                stage.preshaders.push_back(std::move(expression));
            }
            const auto program = reader.assemble();
            check(program && program.value().reads_bend && program.value().bends == !pixel,
                "every reader of the bend value is known, and only the vertex stage keeps a plant in its own space");
            if (!program) continue;
            auto object = material::make_instance(program.value());
            const std::array<std::uint32_t, 4U> still{};
            const std::array wind{presentation::shader_evaluation::EngineInput{
                presentation::shader_bindings::EngineInput::wind_bend, {assets::EffectValueKind::floating, still}}};
            check(!material::update(program.value(), {}, object) && material::update(program.value(), {{}, wind}, object) && object.valid,
                "a reader needs the bend value at every update, also without a wind");
        }
        { // A group takes the same values as a single object, also for what its effect only declares (SAC-40).
            Fixture hull;
            hull.transform_bank(assets::EffectValueCategory::column_matrix);
            auto type = hull.effect.types.front();
            type.name = "Bend"; type.semantic = "WIND_BEND_VECTOR"; type.value_class = assets::EffectValueCategory::vector; type.rows = 1U;
            hull.effect.types.push_back(type);
            auto value = hull.effect.values.front();
            value.type = 1U; value.bytes = value.bytes.first(16U);
            hull.effect.values.push_back(value); hull.effect.parameters.push_back({1U, 0U, {}});
            auto& stage = hull.effect.programs.front();
            auto reflected = stage.constant_types.front();
            reflected.value_class = static_cast<std::uint16_t>(type.value_class); reflected.rows = 1U;
            stage.constant_types.push_back(reflected);
            auto constant = stage.constants.front();
            constant.name = "Bend"; constant.type = 1U; constant.parameter = 1U; constant.register_index = 4U; constant.register_count = 1U;
            stage.constants.push_back(constant);
            hull.vertex.reflection.types.back().array_dimensions.front().literal_count = 5U;
            hull.vertex.glsl.replace(hull.vertex.glsl.find("rows[1]"), 7U, "rows[5]");
            const auto declared = hull.assemble();
            check(declared && declared.value().batch == material::BatchSupport::transform && declared.value().reads_bend,
                "a bend value that is declared and not used does not keep an object out of a group");
            if (declared) {
                using Input = presentation::shader_evaluation::EngineInput;
                std::array<std::uint32_t, 16U> place{};
                std::vector<Input> inputs{{presentation::shader_bindings::EngineInput::world_view_projection, {assets::EffectValueKind::floating, place}}};
                auto group = material::make_instance(declared.value());
                check(!material::update(declared.value(), {{}, inputs}, group), "the evaluation asks for the declared value");
                const auto given = material::object_values({1.0F, 1.0F, 1.0F});
                std::array<std::array<std::uint32_t, 4U>, given.size()> words{};
                for (std::size_t i = 0U; i < given.size(); ++i) {
                    for (std::size_t lane = 0U; lane < 4U; ++lane) words[i][lane] = std::bit_cast<std::uint32_t>(given[i].value[lane]);
                    inputs.push_back({given[i].input, {assets::EffectValueKind::floating, words[i]}});
                }
                check(material::update(declared.value(), {{}, inputs}, group) && group.valid, "a group is made with what a group is given");
            }
            for (unsigned index = 0U; index <= static_cast<unsigned>(presentation::shader_bindings::EngineInput::wind_grass); ++index) {
                const auto input = static_cast<presentation::shader_bindings::EngineInput>(index);
                const auto given = material::object_values({});
                const bool supplied = std::ranges::any_of(given, [&](const auto& item) { return item.input == input; });
                const auto dependency = material::changes::dependency(input);
                if (input == presentation::shader_bindings::EngineInput::distance_fade)
                    check(supplied && dependency == material::changes::first_upload, "every object supplies the same fixed distance fade");
                else
                    check(supplied == (dependency == material::changes::object), "the list holds every other object input and no extras");
            }
        }
        check(program && has(program, "uniform mat4 eawr_mesh_frame = mat4(1.0);")
                && has(program, "vec4 point = eawr_mesh_frame * vec4(eawr_asset_vector(value), 1.0);")
                && has(program, " = eawr_mesh_point(VERTEX, MODEL_MATRIX)"),
            "every program takes its vertices back to their own mesh; without a bone that changes nothing (SAC-36)");
        check(program && program.value().opaque_phase, "an effect that names no phase is drawn with the solid objects (S-42)");
        check(program && program.value().before_unit_shadows, "and it takes the shadows of the units (FOW-04)");
        // The word, whether that is the phase of the solid objects, and whether it comes before the shadows of the units.
        for (const auto& [phase, solid, shadowed] : std::array{std::tuple{std::string_view("Opaque\0", 7U), true, true},
                 std::tuple{std::string_view("oPAQUE\0", 7U), true, true}, std::tuple{std::string_view("InventedPhase\0", 14U), true, true},
                 std::tuple{std::string_view("Transparent\0", 12U), false, false}, std::tuple{std::string_view("transparent\0", 12U), false, false},
                 std::tuple{std::string_view("TerrainMesh\0", 12U), false, true}, std::tuple{std::string_view("Occluded\0", 9U), false, true},
                 std::tuple{std::string_view("Fissure\0", 8U), false, true}, std::tuple{std::string_view("Shadow\0", 7U), false, false},
                 std::tuple{std::string_view("Water\0", 6U), false, false}, std::tuple{std::string_view("Heat\0", 5U), false, false}}) {
            auto named = blended(BlendFactor::source_alpha, BlendFactor::inverse_source_alpha);
            assets::EffectType type; type.name = "_ALAMO_RENDER_PHASE"; type.kind = assets::EffectValueKind::text;
            type.value_class = assets::EffectValueCategory::object;
            assets::EffectObject text; text.kind = assets::EffectValueKind::text; text.has_payload = true; text.bytes = std::as_bytes(std::span(phase));
            if (named.effect.objects.empty()) named.effect.objects.emplace_back();
            assets::EffectValue value; value.type = named.effect.types.size(); value.object_slots.push_back(static_cast<std::uint32_t>(named.effect.objects.size()));
            named.effect.types.push_back(type); named.effect.objects.push_back(text); named.effect.values.push_back(value);
            named.effect.parameters.push_back({named.effect.values.size() - 1U, 0U, {}});
            const auto placed = named.assemble();
            check(placed && placed.value().opaque_phase == solid, "the effect's phase word, in any case; an unknown one means the solid objects");
            check(placed && placed.value().before_unit_shadows == shadowed,
                "what is drawn before the shadows of the units takes them, what is drawn later does not (FOW-04)");
        }
        auto blades = blended(BlendFactor::source_alpha, BlendFactor::inverse_source_alpha);
        set_state(blades, Field::alpha_test, true);
        set_state(blades, Field::alpha_compare, presentation::shader_states::Compare::greater);
        set_state(blades, Field::alpha_reference, std::uint32_t{8U});
        const auto soft = blades.assemble();
        check(soft && has(soft, "blend_mix") && has(soft, "depth_draw_always") && !has(soft, "depth_prepass_alpha")
                && !soft.value().shadow_pass(soft.value().material.pass) && soft.value().before_unit_shadows,
            "a pass with an alpha limit has soft edges: an early depth would take away the ground they mix with");
        check(program && soft && material::solid_phase_priority(program.value()) == presentation::blended_solid_priority
                && material::solid_phase_priority(soft.value()) == presentation::soft_solid_priority,
            "a solid object with soft edges is blended after the full ones (S-42)");
        static_assert(presentation::ground_track_priority < presentation::blended_solid_priority
            && presentation::blended_solid_priority < presentation::soft_solid_priority
            && presentation::soft_solid_priority < presentation::silhouette_mark_priority, "after the ground, before silhouettes, water and all that is see-through");
        auto fx1 = blended(BlendFactor::source_alpha, BlendFactor::one);
        set_state(fx1, Field::depth_write, false);
        const auto additive = fx1.assemble();
        check(additive && has(additive, "blend_add") && has(additive, "depth_draw_never") && !has(additive, "depth_prepass_alpha")
                && has(additive, "ALPHA = eawr_fa"),
            "source alpha plus one becomes blend_add and a depth-write-off state becomes depth_draw_never");
        auto fx2 = blended(BlendFactor::one, BlendFactor::one);
        const auto one_one = fx2.assemble();
        check(additive && one_one && material::solid_phase_priority(additive.value()) == presentation::blended_solid_priority
                && material::solid_phase_priority(one_one.value()) == presentation::blended_solid_priority, "nor do sums need an early depth for their place");
        check(one_one && has(one_one, "blend_add") && has(one_one, "ALPHA = 1.0")
                && !one_one.value().shadow_pass(one_one.value().material.pass),
            "one plus one ignores the stage alpha under blend_add");
        auto fx3 = blended(BlendFactor::inverse_destination_color, BlendFactor::one);
        const auto multiply = fx3.assemble();
        check(!multiply && multiply.error().code == material::diagnostic_codes::state
                && multiply.error().message.find("blend state has no translated variant") != std::string::npos,
            "an unsupported factor pair still refuses, naming the pair");
        for (const auto& [source, destination] : {std::tuple{BlendFactor::zero, BlendFactor::source_color},
                 std::tuple{BlendFactor::destination_color, BlendFactor::zero}}) {
            auto product = blended(source, destination);
            const auto program = product.assemble();
            check(program && has(program, "blend_mul") && has(program, "ALPHA = 1.0") && has(program, "clamp(")
                    && !has(program, "* 2.0") && !has(program, "ALBEDO *= eawr_translated_fog()") && program.value().material.pass == presentation::RenderPass::transparent
                    && material::solid_phase_priority(program.value()) == presentation::blended_solid_priority,
                "a destination-times-source colour pair becomes blend_mul with saturated source colour and alpha 1");
        }
        auto doubled = blended(BlendFactor::destination_color, BlendFactor::source_color);
        const auto twice = doubled.assemble();
        check(!twice && twice.error().code == material::diagnostic_codes::state
                && twice.error().message.find("blend state has no translated variant") != std::string::npos,
            "destination plus source colour (twice the product, clamped at one by the original target) refuses: the float scene buffer would keep the excess");
        auto fx4 = blended(BlendFactor::source_alpha, BlendFactor::inverse_source_alpha);
        set_state(fx4, Field::blend_enabled, false);
        const auto disabled = fx4.assemble();
        check(disabled && disabled.value().material.pass == presentation::RenderPass::opaque
                && disabled.value().material.program_text().find("blend_") == std::string::npos,
            "factors set while blending is off stay opaque and do not turn the stage alpha into a blend");
        Fixture opaque_factors;
        set_state(opaque_factors, Field::blend_source, BlendFactor::source_alpha);
        set_state(opaque_factors, Field::blend_destination, BlendFactor::inverse_source_alpha);
        const auto opaque = opaque_factors.assemble();
        check(opaque && !has(opaque, "blend_") && opaque.value().material.pass == presentation::RenderPass::opaque,
            "factors set while blending is off admit an opaque material");
        // A blend switch set by a parameter becomes two materials; the evaluated parameter picks one per instance.
        const auto switched = [&](std::uint32_t initial, BlendFactor source, BlendFactor destination) {
            Fixture fixture;
            fixture.fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
                "void main(){result=vec4(uv,0.0,1.0);}";
            assets::EffectType flag; flag.kind = assets::EffectValueKind::boolean; flag.rows = 1U; flag.columns = 1U;
            flag.value_class = assets::EffectValueCategory::scalar; flag.name = "Blend";
            fixture.effect.types.push_back(flag);
            for (unsigned shift = 0U; shift < 32U; shift += 8U) fixture.defaults.push_back(static_cast<std::byte>((initial >> shift) & 0xFFU));
            assets::EffectValue value; value.type = 0U; value.bytes = fixture.defaults;
            fixture.effect.values.push_back(value); fixture.effect.parameters.push_back({0U, 0U, {}});
            // The state's own value is an alias of the parameter, as the effect compiler stores a parameter-set state.
            assets::EffectValue alias; alias.type = 0U; alias.initializer = 0U; fixture.effect.values.push_back(alias);
            assets::EffectInitializer link; link.kind = assets::EffectInitializerKind::parameter_reference;
            link.value = 1U; link.parameter = 0U; fixture.effect.initializers.push_back(link);
            fixture.effect.states.push_back({0U, 0U, 1U, {}, 0U});
            presentation::shader_states::Assignment assignment;
            assignment.field = Field::blend_enabled; assignment.domain = presentation::shader_states::Domain::boolean;
            assignment.state = 0U; assignment.value = 1U; assignment.source_kind = assets::EffectValueKind::boolean; assignment.parameter = 0U;
            fixture.pass.assignments.assignments.push_back(assignment);
            fixture.pass.assignments.state_order.push_back(0U);
            fixture.pass.assignments.requires_evaluation = true;
            for (auto& state : fixture.pass.render_state) if (state.field == Field::blend_enabled) { state.initial.reset(); state.assigned = assignment; }
            set_state(fixture, Field::blend_source, source);
            set_state(fixture, Field::blend_destination, destination);
            return fixture;
        };
        const auto activated = [](const material::Program& program) {
            auto resident = std::make_shared<material::Resident>(); resident->program = program;
            presentation::shader_activation::EffectResult effect; effect.input.effect = "data/art/shaders/invented";
            effect.variants.push_back({{}, presentation::shader_report::Route::translated, std::move(resident), {}});
            auto generation = std::make_shared<presentation::shader_activation::Generation>(); generation->id = 1U;
            generation->effects.push_back(std::move(effect));
            return generation;
        };
        const auto no_textures = [](std::string_view) { return std::optional<std::string>{}; };
        auto choice_on = switched(1U, BlendFactor::source_alpha, BlendFactor::inverse_source_alpha);
        const auto choice = choice_on.assemble();
        check(choice && choice.value().blend_state && choice.value().blend_on_program
                && choice.value().shadow_pass(choice.value().material.pass)
                && !choice.value().shadow_pass(choice.value().blend_on_pass) && !has(choice, "blend_") && choice.value().material.pass == presentation::RenderPass::opaque
                && choice.value().blend_on_program->find("blend_mix") != std::string::npos
                && choice.value().blend_on_program->find("depth_prepass_alpha") == std::string::npos // an object that fades casts nothing
                && choice.value().blend_on_pass == presentation::RenderPass::transparent,
            "a parameter-set blend switch assembles an opaque material and a blend_mix material");
        if (choice && choice.value().blend_on_program) {
            check_shared_sources(choice.value());
            auto instance = material::make_instance(choice.value());
            check(material::update(choice.value(), {}, instance) && instance.blend_on && material::drawn_material(choice.value(), instance).program_text() == *choice.value().blend_on_program
                    && instance.material.pass == presentation::RenderPass::transparent,
                "a blend parameter defaulting on selects the blend material per instance");
            check(material::blends_with_depth(choice.value(), instance), "that pass is blended and writes depth, though the program starts solid");
            check(!choice.value().alpha_depth_prepass && material::solid_phase_priority(choice.value()) == presentation::blended_solid_priority,
                "without an alpha limit it stands before the soft edges, also without an early depth (S-42)");
            auto cut_on = switched(1U, BlendFactor::source_alpha, BlendFactor::inverse_source_alpha);
            set_state(cut_on, Field::alpha_test, true);
            set_state(cut_on, Field::alpha_compare, presentation::shader_states::Compare::greater);
            set_state(cut_on, Field::alpha_reference, std::uint32_t{8U});
            const auto cut = cut_on.assemble();
            check(cut && cut.value().blend_state && material::solid_phase_priority(cut.value()) == presentation::soft_solid_priority,
                "with an alpha limit it is one of the soft ones, also when a switch turns the blending on");
            // An override turns it off again; the same buffers are reused.
            const std::array<std::uint32_t, 1U> off{0U};
            const std::array<presentation::shader_evaluation::ParameterInput, 1U> inputs{{{0U, {assets::EffectValueKind::boolean, off}}}};
            check(material::update(choice.value(), {inputs, {}}, instance) && !instance.blend_on
                    && material::drawn_material(choice.value(), instance).program_text() == choice.value().material.program_text()
                    && instance.material.pass == presentation::RenderPass::opaque,
                "a blend parameter set off selects the opaque material");
            check(!material::blends_with_depth(choice.value(), instance) && !choice.value().changing_state, "a switch that the material keeps off is a solid pass");
            for (const std::string_view semantic : {"TIME", "LIGHT_SCALE"}) {
                auto followed = switched(0U, BlendFactor::source_alpha, BlendFactor::inverse_source_alpha);
                followed.effect.types[0U].semantic = semantic;
                const auto program = followed.assemble();
                check(!program || program.value().changing_state, "an engine value set on the switch itself is refused");
            }
            // S-35: only the state reads this parameter, neither stage does. The material's value decides all the same.
            const auto generation = activated(choice.value());
            const auto drawn = [&](const std::vector<assets::MaterialParameter>& values) {
                return material::routing::bind(generation, "Invented.fx", values, {}, no_textures);
            };
            const auto unset = drawn({}), set_off = drawn({{"Blend", assets::ParameterKind::integer, std::int32_t{0}}});
            check(unset && unset.value() && unset.value()->instance.material.pass == presentation::RenderPass::transparent,
                "a material that does not name the switch gets the effect's own value");
            check(set_off && set_off.value() && set_off.value()->instance.material.pass == presentation::RenderPass::opaque
                    && set_off.value()->instance.material.program_text() == choice.value().material.program_text(),
                "a material that sets the switch off is drawn solid");
            const auto unusable = drawn({{"Blend", assets::ParameterKind::texture, std::string("invented.tga")}});
            check(!unusable && unusable.error().message.find("Blend") != std::string::npos, "a value of the wrong kind is refused by name");
            auto no_depth = choice.value(); no_depth.writes_depth = false;
            check(material::update(choice.value(), {}, instance) && !material::blends_with_depth(no_depth, instance),
                "a blended pass that writes no depth hides nothing");
        }
        // A switch calculated by an effect expression. The compiled words are those of `AlphaBlendEnable = Switch.<lane>`. The value
        // is given by the parameter itself, or by a parameter whose default refers to it.
        std::deque<tests::preshader::Builder> builders; // the effects borrow the words of their expressions
        const auto expression_effect = [&](std::string_view name, std::string_view semantic, std::uint32_t lane, bool by_reference) {
            auto fixture = switched(1U, BlendFactor::source_alpha, BlendFactor::inverse_source_alpha);
            const bool scalar = semantic == "TIME";
            assets::EffectType type; type.kind = assets::EffectValueKind::floating; type.rows = 1U; type.columns = scalar ? 1U : 4U;
            type.value_class = scalar ? assets::EffectValueCategory::scalar : assets::EffectValueCategory::vector;
            type.name = name; type.semantic = semantic;
            const auto add_parameter = [&](const assets::EffectType& shape) {
                assets::EffectValue value; value.type = fixture.effect.types.size(); value.bytes = fixture.vectors;
                fixture.effect.types.push_back(shape); fixture.effect.values.push_back(value);
                fixture.effect.parameters.push_back({fixture.effect.values.size() - 1U, 0U, {}});
                return fixture.effect.parameters.size() - 1U;
            };
            fixture.vectors.assign(type.columns * 4U, std::byte{});
            auto read = add_parameter(type);
            if (by_reference) {
                type.name = "Outer"; type.semantic = "";
                const auto outer = add_parameter(type);
                const auto value = fixture.effect.parameters[outer].value;
                assets::EffectInitializer link; link.kind = assets::EffectInitializerKind::parameter_reference;
                link.value = value; link.parameter = read;
                fixture.effect.values[value].initializer = fixture.effect.initializers.size();
                fixture.effect.initializers.push_back(link);
                read = outer;
            }
            auto& builder = builders.emplace_back(); builder.prsi = false; builder.code = {{0x10000001U, {{2U, 4U + lane}, {4U, 20U}}}};
            auto expression = builder.build();
            assets::EffectConstantType shape; shape.kind = static_cast<std::uint16_t>(assets::EffectValueKind::floating);
            shape.value_class = static_cast<std::uint16_t>(type.value_class); shape.rows = 1U;
            shape.columns = static_cast<std::uint16_t>(type.columns); shape.elements = 1U;
            expression.constant_types = {shape};
            assets::EffectConstant input; input.name = type.name; input.parameter = read; input.type = 0U;
            input.register_set = assets::EffectRegisterSet::floating4; input.register_index = 1U; input.register_count = 1U;
            expression.inputs = {input};
            fixture.effect.expressions.push_back(expression);
            // The state's own value takes the expression in place of the reference to the flag.
            auto& state = fixture.effect.initializers[0U];
            state.kind = assets::EffectInitializerKind::expression; state.expression = 0U; state.byte_offset = 120U; state.parameter.reset();
            auto& assigned = fixture.pass.assignments.assignments.back(); assigned.parameter.reset(); assigned.expression = 0U;
            for (auto& item : fixture.pass.render_state) if (item.field == Field::blend_enabled) item.assigned = assigned;
            return fixture;
        };
        const auto calculated = [&](std::string_view semantic, std::uint32_t lane, bool by_reference) {
            const auto fixture = expression_effect("Switch", semantic, lane, by_reference);
            const auto program = fixture.assemble();
            check(program && program.value().blend_state && program.value().fragment.updates.states[*program.value().blend_state].operand.expression,
                "a calculated blend switch assembles");
            if (!program) { std::cerr << program.error().message << std::endl; return true; }
            const auto settable = [&](std::string_view name) {
                return std::ranges::any_of(program.value().parameters, [&](const auto& item) { return item.name == name; }); };
            check(settable("Switch") == semantic.empty() && settable("Outer") == by_reference,
                "a material can set what the expression reads, and never an engine value");
            check(program.value().blend_follows_alpha == (semantic == "LIGHT_SCALE"), "only the light scale lets the renderer follow the switch");
            if (semantic == "LIGHT_SCALE" && lane == 3U) {
                // SAC-33: two objects of one asset share the instance, one at full strength and one fading.
                auto object = material::make_instance(program.value());
                const auto* source = object.material.program_text().data();
                for (const float alpha : {0.0F, 1.0F, 0.0F, 1.25F, 0.0F}) { // this switch is the alpha itself, and a state takes a whole number
                    const std::array<std::uint32_t, 4U> scale{0U, 0U, 0U, std::bit_cast<std::uint32_t>(alpha)};
                    const std::array engine{presentation::shader_evaluation::EngineInput{presentation::shader_bindings::EngineInput::light_scale,
                        {assets::EffectValueKind::floating, scale}}};
                    check(material::update(program.value(), {{}, engine}, object) && object.blend_on == (alpha > 0.0F)
                            && material::drawn_material(program.value(), object).program_text() == (alpha > 0.0F ? *program.value().blend_on_program : program.value().material.program_text()),
                        "the switch follows the alpha of the object both ways");
                    check(object.material.program_text().data() == source && object.material.program_text() == program.value().material.program_text(),
                        "no update writes the source text");
                }
            }
            const bool refused = material::routing::provider_refusal(program.value(), false) == material::routing::ProviderRefusal::changing_state;
            check(refused == !material::routing::drawable(program), "the activation refuses what can change");
            return refused;
        };
        for (const bool by_reference : {false, true}) {
            check(calculated("TIME", 0U, by_reference), "a switch calculated from the time is refused for every object");
            check(calculated("LIGHT_SCALE", 0U, by_reference), "a switch calculated from the light scale's colour is refused");
            check(!calculated("LIGHT_SCALE", 3U, by_reference), "the light scale's alpha may decide");
            check(!calculated("", 0U, by_reference), "a switch calculated from a value of the material is fixed");
            // The owner's colour comes after the upload, so it may not decide between solid and blended (red is off by default).
            const auto owned = expression_effect("Colorization", "", 0U, by_reference);
            const auto program = owned.assemble();
            check(program && program.value().changing_state && !program.value().colorization,
                "a state alone does not make the owner's colour a value per object");
            if (!program) continue;
            const auto admitted = material::routing::drawable(program);
            check(!admitted && admitted.error().code == material::diagnostic_codes::state,
                "the activation refuses the effect, so it never counts as translated");
            const auto generation = activated(program.value());
            const std::vector<assets::MaterialParameter> blue{{"Colorization", assets::ParameterKind::vector4, assets::Vec4f{0, 0, 1, 1}}};
            const auto refused = material::routing::bind(generation, "Invented.fx", blue, {}, no_textures, {}, {},
                [](const material::Program& candidate) -> std::optional<core::Diagnostic> {
                    if (material::routing::provider_refusal(candidate, false) != material::routing::ProviderRefusal::changing_state) return {};
                    return core::Diagnostic{.code = "TEST-OWNER", .message = "refused", .logical_path = {}, .line = {}, .column = {}, .source_id = {}};
                });
            check(!refused && refused.error().code == "TEST-OWNER", "the renderer's question refuses the effect before the upload");
            const auto bound = material::routing::bind(generation, "Invented.fx", blue, {}, no_textures);
            check(bound && bound.value(), "without that question it binds");
            if (!bound || !bound.value()) continue;
            const auto uploaded = bound.value()->instance.material.pass;
            check(bool(bound.value()->update({}, std::array{1.0F, 0.0F, 0.0F})) && bound.value()->instance.material.pass == uploaded
                    && bound.value()->instance.material.program_text() == program.value().material.program_text(),
                "and another owner's colour does not change the pass");
        }
        auto choice_off = switched(0U, BlendFactor::source_alpha, BlendFactor::one);
        const auto choice_additive = choice_off.assemble();
        check(choice_additive && choice_additive.value().blend_on_program && choice_additive.value().blend_on_program->find("blend_add") != std::string::npos,
            "a parameter-set blend switch carries the authored factors into its blend-on material");
        auto choice_bad = switched(1U, BlendFactor::inverse_destination_color, BlendFactor::one);
        const auto choice_refused = choice_bad.assemble();
        check(!choice_refused && choice_refused.error().message.find("blend state has no translated variant") != std::string::npos,
            "a parameter-set blend switch whose factors have no variant still refuses naming the pair");
        Fixture tested;
        tested.fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
            "void main(){result=vec4(uv,0.0,uv.x);}";
        set_state(tested, Field::alpha_test, true);
        set_state(tested, Field::alpha_compare, presentation::shader_states::Compare::greater);
        set_state(tested, Field::alpha_reference, std::uint32_t{128U});
        const auto alpha_tested = tested.assemble();
        check(alpha_tested && has(alpha_tested, "discard") && has(alpha_tested, "128.0 / 255.0")
                && alpha_tested.value().material.pass == presentation::RenderPass::alpha_tested,
            "an alpha test becomes a discard in an alpha-tested material");
        check(alpha_tested && has(alpha_tested, "ALPHA_SCISSOR_THRESHOLD") && !has(alpha_tested, "blend_"),
            "an alpha-tested material without blending writes a scissor threshold, so Godot keeps it in the opaque pass with depth");
        // The test reads the stage's own alpha (the register local), never the ALPHA output that a blend may force to one.
        check(alpha_tested && has(alpha_tested, ".a > 128.0 / 255.0") && !has(alpha_tested, "ALPHA > "),
            "the alpha test compares the stage alpha");
        if (alpha_tested) {
            presentation::godot_backend::detail::TranslatedShaderCache<int> shortcuts;
            const auto shader = std::make_shared<const int>(1);
            const auto& original = alpha_tested.value().material;
            shortcuts.remember(original, true, shader);
            auto copy = material::make_instance(alpha_tested.value()).material;
            std::string_view selected;
            check(shortcuts.find(copy, true, selected) == shader && selected.data() == original.program_text().data()
                    && presentation::godot_backend::detail::cuts_holes(selected),
                "a cutout shortcut hit still supplies the shader that cuts the shadow");
            check(!shortcuts.find(copy, false, selected), "a different backend needs a full lookup");
            copy.shared_program = std::make_shared<const std::string>(original.program_text());
            check(!shortcuts.find(copy, true, selected), "a different owner needs the full text lookup");
            copy.shared_program = std::shared_ptr<const std::string>(original.shared_program, &original.technique);
            check(!shortcuts.find(copy, true, selected), "an alias to another address cannot hit");
        }
        // #12672: only such an effect makes a frame wait for the texture of a piece whose shadow alone can be seen.
        const auto untested = Fixture{}.assemble();
        check(alpha_tested && presentation::godot_backend::detail::cuts_holes(alpha_tested.value().material.program_text())
                && untested && !presentation::godot_backend::detail::cuts_holes(untested.value().material.program_text()),
            "a translated effect cuts holes in its shadow only when it tests the alpha");
        auto tested_one_one = blended(BlendFactor::one, BlendFactor::one);
        tested_one_one.fragment.glsl = "layout(location=0) in vec2 uv; layout(location=0) out vec4 result;"
            "void main(){result=vec4(uv,0.0,uv.x);}";
        set_state(tested_one_one, Field::alpha_test, true);
        set_state(tested_one_one, Field::alpha_compare, presentation::shader_states::Compare::greater);
        set_state(tested_one_one, Field::alpha_reference, std::uint32_t{128U});
        const auto one_one_tested = tested_one_one.assemble();
        check(one_one_tested && has(one_one_tested, "blend_add") && has(one_one_tested, "ALPHA = 1.0")
                && has(one_one_tested, ".a > 128.0 / 255.0") && !has(one_one_tested, "ALPHA > ")
                && !has(one_one_tested, "ALPHA_SCISSOR_THRESHOLD"),
            "one plus one with an alpha test tests the stage alpha, not the forced blend alpha, and stays a blended pass");
        Fixture culled;
        set_state(culled, Field::cull, presentation::shader_states::Cull::none);
        const auto no_cull = culled.assemble();
        check(no_cull && has(no_cull, "cull_disabled"), "no culling maps to cull_disabled");
        Fixture clockwise_culled;
        set_state(clockwise_culled, Field::cull, presentation::shader_states::Cull::clockwise);
        const auto clockwise = clockwise_culled.assemble();
        check(clockwise && has(clockwise, "cull_front") && !has(clockwise, "cull_back"), "source clockwise culling maps to front culling");
        Fixture depth_off;
        set_state(depth_off, Field::depth_write, false);
        const auto no_depth = depth_off.assemble();
        check(no_depth && !no_depth.value().writes_depth && Fixture{}.assemble().value().writes_depth,
            "a program says whether its pass writes depth");
        check(no_depth && has(no_depth, "depth_draw_never") && no_depth.value().material.pass == presentation::RenderPass::opaque,
            "an opaque material may switch depth writes off");
        // #3824: varyings without layout qualifiers link by the reflected location, and widths may differ.
        Fixture unlocated;
        unlocated.vertex.glsl = "layout(location=0) in vec4 p; out vec2 uv; void main(){gl_Position=p; uv=p.xy;}";
        unlocated.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv,0.0,1.0);}";
        const auto without_layout = unlocated.assemble();
        check(without_layout && has(without_layout, "eawr_link_0"), "varyings without layout qualifiers link by their reflected location");
        // A pixel input and a vertex output with the same semantic link although their register numbers differ (shader model 3).
        Fixture by_semantic;
        by_semantic.vertex.glsl = "layout(location=0) in vec4 p; out vec2 uv; void main(){gl_Position=p; uv=p.xy;}";
        by_semantic.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv,0.0,1.0);}";
        by_semantic.vertex.reflection.interfaces[1U].location = 3U;
        by_semantic.vertex.reflection.interfaces[1U].source.availability = runtime::AssociationAvailability::public_backend_metadata;
        by_semantic.vertex.reflection.interfaces[1U].source.semantic = runtime::D3dSemanticIdentity{5U, 2U, "TEXCOORD"};
        by_semantic.fragment.reflection.interfaces[0U].location = 0U;
        by_semantic.fragment.reflection.interfaces[0U].source.availability = runtime::AssociationAvailability::public_backend_metadata;
        by_semantic.fragment.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{5U, 2U, "TEXCOORD"};
        check(bool(by_semantic.assemble()), "interpolators with the same semantic link across different register numbers");
        // Same register number on both sides, so only the semantic can keep this pair apart.
        by_semantic.vertex.reflection.interfaces[1U].location = 0U;
        by_semantic.fragment.reflection.interfaces[0U].source.semantic = runtime::D3dSemanticIdentity{5U, 3U, "TEXCOORD"};
        const auto other_semantic = by_semantic.assemble();
        check(!other_semantic && other_semantic.error().message.find("do not link") != std::string::npos,
            "interpolators with different semantics do not link even at the same register number");
        Fixture wide;
        wide.vertex.glsl = "layout(location=0) in vec4 p; out vec4 uv; void main(){gl_Position=p; uv=p;}";
        wide.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv,0.0,1.0);}";
        wide.vertex.reflection.interfaces[1U].type = 0U;
        const auto padded = wide.assemble();
        check(padded && has(padded, "varying vec4 eawr_link_0") && has(padded, "eawr_link_0.xy"),
            "a fragment that reads fewer components than the vertex stage wrote links through the wider varying");
        Fixture narrow;
        narrow.vertex.glsl = "layout(location=0) in vec4 p; out vec2 uv; void main(){gl_Position=p; uv=p.xy;}";
        narrow.fragment.glsl = "in vec4 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv.zw,0.0,1.0);}";
        narrow.fragment.reflection.interfaces[0U].type = 0U;
        const auto unwritten = narrow.assemble();
        // The vertex stage wrote .xy only; the fragment reads .zw, which nothing wrote: a genuinely undefined read.
        check(!unwritten, "reading a component the vertex stage never wrote still refuses to link");
        Fixture narrow_ok;
        narrow_ok.vertex.glsl = narrow.vertex.glsl;
        narrow_ok.fragment.glsl = "in vec4 uv; layout(location=0) out vec4 result; void main(){result=vec4(uv.xy,0.0,1.0);}";
        narrow_ok.fragment.reflection.interfaces[0U].type = 0U;
        check(bool(narrow_ok.assemble()), "a fragment that reads only the components the vertex stage wrote links");
        // The whole-register move of a three-component vertex output is not a use of its fourth component (mask 7 vs 15).
        Fixture moved;
        moved.vertex.glsl = "layout(location=0) in vec4 p; out vec3 uv; void main(){gl_Position=p; uv=p.xyz;}";
        moved.fragment.glsl = "in vec4 uv; layout(location=0) out vec4 result; void main(){vec4 t=uv; result=vec4(t.xyz,1.0);}";
        moved.fragment.reflection.interfaces[0U].type = 0U;
        auto vector3_out = moved.vertex.reflection.types[0U]; vector3_out.vector_width = 3U;
        moved.vertex.reflection.types.push_back(vector3_out);
        moved.vertex.reflection.interfaces[1U].type = static_cast<std::uint32_t>(moved.vertex.reflection.types.size() - 1U);
        check(bool(moved.assemble()), "a whole-register move whose unwritten component is never used links");
        Fixture used;
        used.vertex = moved.vertex;
        used.fragment.glsl = "in vec4 uv; layout(location=0) out vec4 result; void main(){vec4 t=uv; result=t;}";
        used.fragment.reflection.interfaces[0U].type = 0U;
        const auto used_result = used.assemble();
        check(!used_result && used_result.error().message.find("never wrote") != std::string::npos,
            "an unwritten component that reaches the output refuses with the reason");
        // A partial-write merge keeps the other component undefined; using that component for real still refuses.
        Fixture merge;
        merge.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; vec4 r0;"
            "void main(){r0.xyz = vec3(uv,0.0); r0 = vec4(r0.xyz, r0.w); result = vec4(r0.xyz, 1.0);}";
        merge.fragment.reflection.interfaces[0U].location = 0U;
        const auto merged = merge.assemble();
        check(bool(merged), "a partial-write merge that carries an unassigned component is a data movement, not a read");
        Fixture alpha_unwritten;
        alpha_unwritten.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; vec4 r0;"
            "void main(){r0.xyz = vec3(uv,0.0); r0 = vec4(r0.xyz, r0.w); result = r0;}";
        check(!alpha_unwritten.assemble(), "a colour output whose alpha nothing wrote is refused, not defaulted");
        // An ordinary assignment replaces the components it writes, so an undefined source component leaves the
        // destination component undefined whatever it held before.
        Fixture overwritten;
        overwritten.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; vec4 r0; vec4 r1;"
            "void main(){r0 = vec4(1.0); r1.xyz = vec3(uv,0.0); r0 = r1; result = r0;}";
        overwritten.fragment.reflection.interfaces[0U].location = 0U;
        check(!overwritten.assemble(), "a full overwrite by a partly undefined source leaves the destination undefined");
        Fixture overwritten_swizzle;
        overwritten_swizzle.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; vec4 r0; vec4 r1;"
            "void main(){r0 = vec4(1.0); r1.xyz = vec3(uv,0.0); r0.xyz = r1.xyw; result = vec4(r0.xyz, 1.0);}";
        overwritten_swizzle.fragment.reflection.interfaces[0U].location = 0U;
        check(!overwritten_swizzle.assemble(), "a swizzled overwrite by an undefined component leaves that component undefined");
        Fixture redefined;
        redefined.fragment.glsl = "in vec2 uv; layout(location=0) out vec4 result; vec4 r0;"
            "void main(){r0.xyz = vec3(uv,0.0); r0 = vec4(uv,0.0,1.0); result = r0;}";
        redefined.fragment.reflection.interfaces[0U].location = 0U;
        check(bool(redefined.assemble()), "a full overwrite by a defined source defines every component again");
    }
    Fixture wrong_program; wrong_program.vertex.compiled_stage.push_back(std::byte{1U});
    check(!wrong_program.assemble(), "pass and translated program bytes must match");
    Fixture remapped_depth; remapped_depth.vertex.identity.selected_variants[1U] = runtime::VariantToken::fixup_clip_depth;
    check(!remapped_depth.assemble(), "already-remapped GL depth cannot enter a wrapper expecting preserved D3D depth");
    Fixture budget;
    check(!budget.assemble({.source_bytes = 8U}), "source generation obeys its budget");
    check(!budget.assemble({.ports = 1U}), "interface metadata obeys its budget");
    {
        Fixture partial;
        partial.numeric(false);
        tests::preshader::Builder builder;
        copy_scalar(partial.effect, builder, "LIGHT_SCALE", 0U);
        const auto assembled = partial.assemble();
        check(assembled && assembled.value().instance_defaults.size() == 1U && assembled.value().material.bindings.empty(),
            "a LIGHT_SCALE write into Tint.x makes all of Tint private");
        if (assembled && !assembled.value().instance_defaults.empty()) {
            using Input = presentation::shader_evaluation::EngineInput;
            using Engine = presentation::shader_bindings::EngineInput;
            const auto& program = assembled.value();
            auto left = material::make_instance(program), right = material::make_instance(program);
            const auto submit = [&](material::Instance& owner, float scale) {
                const auto rgb = std::bit_cast<std::array<std::uint32_t, 4>>(std::array{scale, 1.0F, 1.0F, 1.0F});
                const std::array light{Input{Engine::light_scale, {assets::EffectValueKind::floating, rgb}}};
                check(bool(material::update(program, {{}, light}, owner)), "update a named preshader output");
            };
            submit(left, 1.0F);
            submit(right, 0.75F);
            submit(left, 0.25F);
            const auto* a = std::get_if<assets::Vec4f>(&left.parameters[0].value);
            const auto* b = std::get_if<assets::Vec4f>(&right.parameters[0].value);
            check(a && b && a->x == 0.25F && b->x == 0.75F && a->y == 2.0F && b->w == 4.0F,
                "two owners retain distinct computed values and all untouched components");
        }
    }
    Fixture numeric; numeric.numeric(false);
    const auto numeric_program = numeric.assemble();
    check(bool(numeric_program), "typed material defaults reconcile with reflected constant-bank offsets");
    if (numeric_program) {
        check(numeric_program.value().parameters.size() == 1U
            && numeric_program.value().parameters[0U].name == "Tint",
            "used authored numeric recipes retain their actual parameter names");
        auto values = material::make_instance(numeric_program.value());
        check(bool(material::update(numeric_program.value(), {}, values)), "P5 material default update");
        const auto* tint = std::get_if<assets::Vec4f>(&values.material.bindings[0U].value);
        check(tint && tint->x == 1.0F && tint->w == 4.0F, "P5 register words bind to the generated uniform");
        const auto* storage = values.vertex.words.data();
        check(bool(material::update(numeric_program.value(), {}, values)) && storage == values.vertex.words.data(),
            "repeated numeric updates retain their output storage");
    }
    // The engine-fed team colour (the parameter named Colorization) is read per instance, so one asset serves every team.
    Fixture colorized; colorized.numeric(false, false, "Colorization");
    const auto colorized_program = colorized.assemble();
    check(bool(colorized_program), "a program that reads Colorization assembles");
    if (colorized_program) {
        const auto& program = colorized_program.value();
        check(program.colorization && *program.colorization == 0U && program.instance_defaults.size() == 1U
            && program.material.bindings.empty() && program.material.program_text().find("instance uniform") != std::string::npos,
            "the Colorization register is a per-instance uniform, not a shared material uniform");
        auto values = material::make_instance(program);
        check(bool(material::update(program, {}, values)), "no team colour: the effect's declared default stays");
        const auto* standing = std::get_if<assets::Vec4f>(&values.parameters[0U].value);
        check(standing && standing->x == 1.0F && standing->w == 4.0F, "the default is the effect's own, not an invented colour");
        const std::array colour_words{std::bit_cast<std::uint32_t>(0.25F), std::bit_cast<std::uint32_t>(0.5F),
            std::bit_cast<std::uint32_t>(0.75F), std::bit_cast<std::uint32_t>(1.0F)};
        const std::array colour{presentation::shader_evaluation::ParameterInput{*program.colorization,
            {assets::EffectValueKind::floating, colour_words}}};
        check(bool(material::update(program, {colour, {}}, values)), "a team colour parameter override updates");
        const auto* tinted = std::get_if<assets::Vec4f>(&values.parameters[0U].value);
        check(tinted && tinted->x == 0.25F && tinted->y == 0.5F && tinted->z == 0.75F && tinted->w == 1.0F,
            "the override reaches the per-instance Colorization register");
    }
    check(numeric_program && !numeric_program.value().colorization, "a program without Colorization has no team colour input");
    Fixture engine; engine.numeric(true);
    Fixture absent_layout; absent_layout.numeric(false);
    const auto explicit_layout = absent_layout.vertex.glsl;
    absent_layout.vertex.glsl.erase(absent_layout.vertex.glsl.find("binding=0,set=0,"), 16U);
    check(bool(absent_layout.assemble()), "typed reflected bank identity remains authoritative without optional GLSL qualifiers");
    absent_layout.vertex.glsl = explicit_layout;
    absent_layout.vertex.glsl.replace(absent_layout.vertex.glsl.find("binding=0"), 9U, "binding=1");
    check(!absent_layout.assemble(), "an explicitly conflicting GLSL binding still refuses");
    const auto engine_program = engine.assemble();
    check(bool(engine_program), "scene input gets a qualified numeric update plan");
    check(engine_program && engine_program.value().parameters.empty(),
        "engine-owned inputs cannot acquire authored numeric overrides");
    if (engine_program) {
        auto values = material::make_instance(engine_program.value());
        check(!material::update(engine_program.value(), {}, values) && !values.valid,
            "missing current engine input cannot freeze the effect's default");
        const std::array words{std::bit_cast<std::uint32_t>(5.0F)};
        const std::array inputs{presentation::shader_evaluation::EngineInput{
            presentation::shader_bindings::EngineInput::time, {assets::EffectValueKind::floating, words}}};
        check(bool(material::update(engine_program.value(), {{}, inputs}, values)) && values.valid,
            "current scene input updates the preallocated instance-register values");
        check(engine_program.value().material.program_text().find("instance uniform") == std::string::npos
            && values.parameters.empty() && values.material.bindings.size() == 1U,
            "scene registers remain shared material uniforms with required current providers");
    }
    Fixture object; object.numeric(true, true);
    const auto object_program = object.assemble();
    check(object_program && object_program.value().instance_defaults.size() == 1U
        && object_program.value().material.bindings.empty()
        && object_program.value().material.program_text().find("instance uniform") != std::string::npos,
        "object registers have independent per-instance uniforms");
    check(object_program && !object_program.value().shadow_receiver && !has(object_program, "void light()"),
        "light scale alone does not turn an unlit pass into a shadow receiver");
    Fixture lit; lit.numeric(true, true);
    lit.effect.types.front().semantic = "DIR_LIGHT_DIFFUSE_0";
    const auto receiver = lit.assemble();
    check(receiver && receiver.value().shadow_receiver && has(receiver, "render_mode ambient_light_disabled,")
        && has(receiver, "uniform bool eawr_receive_shadows = false;")
        && has(receiver, "if (LIGHT_IS_DIRECTIONAL && eawr_receive_shadows)")
        && has(receiver, "mix(eawr_shadow_floor, vec3(1.0), ATTENUATION)")
        && has(receiver, "EMISSION = ALBEDO;")
        && has(receiver, "VERTEX = (MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz;"),
        "one prewarmed pass preserves stored RGB without a sun and receives the directional shadow when selected (SAC-30)");
    Fixture sampled; sampled.sampler();
    const auto sampled_program = sampled.assemble();
    check(bool(sampled_program), "typed sampler/texture relationships and default sampling policy assemble");
    if (!sampled_program) std::cerr << sampled_program.error().message << '\n';
    if (sampled_program) check(sampled_program.value().textures.size() == 1U
        && sampled_program.value().textures[0U].parameter == "Image" && sampled_program.value().textures[0U].default_name == "invented"
        && sampled_program.value().material.program_text().find("filter_linear_mipmap, repeat_enable") != std::string::npos,
        "sampler binding follows its actual texture parameter; a filter the file does not name is the engine's (S-31)");
    { // ANISOTROPIC min/mag/mip (as retail effects declare with MaxAnisotropy 16) is the viewer's anisotropic sampling.
        Fixture aniso; aniso.sampler();
        std::deque<std::vector<std::byte>> words;
        const auto add = [&](std::uint32_t id, std::uint32_t word) {
            assets::EffectType type; type.kind = assets::EffectValueKind::integer; type.value_class = assets::EffectValueCategory::row_matrix;
            type.rows = type.columns = 1U;
            auto& data = words.emplace_back();
            for (unsigned i = 0U; i < 4U; ++i) data.push_back(static_cast<std::byte>((word >> (8U * i)) & 255U));
            assets::EffectValue item; item.type = aniso.effect.types.size(); item.bytes = data;
            aniso.effect.types.push_back(type); aniso.effect.values.push_back(item);
            aniso.effect.states.push_back({id, 256U, aniso.effect.values.size() - 1U, {}, 0U});
            aniso.effect.values[0U].sampler_elements[0U].states.push_back(aniso.effect.states.size() - 1U);
        };
        add(170U, 3U); add(169U, 3U); add(171U, 3U); add(174U, 16U);
        const auto program = aniso.assemble();
        check(program && program.value().material.program_text().find("filter_linear_mipmap_anisotropic, repeat_enable") != std::string::npos,
            "an anisotropic sampler maps to the viewer's anisotropic sampling");
        if (!program) std::cerr << program.error().message << '\n';
    }
    // The shape the stock bump-colorize, additive-2x and sky-dome effects declare (minification and mip anisotropic,
    // magnification linear) is the same anisotropic sampling. A mix the viewer has no filter for takes the one for minification and
    // says so (S-31); 0 here is a filter the file does not name.
    struct Mix { std::uint32_t min, mag, mip; std::string_view hint; bool noted; };
    for (const auto& mix : {Mix{3U, 2U, 3U, "filter_linear_mipmap_anisotropic, repeat_enable", false}, Mix{3U, 1U, 3U, "filter_linear_mipmap_anisotropic, repeat_enable", true},
             Mix{1U, 1U, 2U, "filter_nearest_mipmap, repeat_enable", false}, Mix{1U, 0U, 0U, "filter_nearest_mipmap, repeat_enable", true},
             Mix{1U, 1U, 3U, "filter_nearest_mipmap, repeat_enable", true}, Mix{2U, 1U, 2U, "filter_linear_mipmap, repeat_enable", true}}) {
        Fixture variant; variant.sampler();
        std::deque<std::vector<std::byte>> words;
        const auto add = [&](std::uint32_t id, std::uint32_t word) {
            assets::EffectType type; type.kind = assets::EffectValueKind::integer; type.value_class = assets::EffectValueCategory::row_matrix;
            type.rows = type.columns = 1U;
            auto& data = words.emplace_back();
            for (unsigned i = 0U; i < 4U; ++i) data.push_back(static_cast<std::byte>((word >> (8U * i)) & 255U));
            assets::EffectValue item; item.type = variant.effect.types.size(); item.bytes = data;
            variant.effect.types.push_back(type); variant.effect.values.push_back(item);
            variant.effect.states.push_back({id, 256U, variant.effect.values.size() - 1U, {}, 0U});
            variant.effect.values[0U].sampler_elements[0U].states.push_back(variant.effect.states.size() - 1U);
        };
        add(170U, mix.min); if (mix.mag) add(169U, mix.mag);
        if (mix.mip) add(171U, mix.mip);
        add(174U, 16U);
        const auto program = variant.assemble();
        check(program && program.value().material.program_text().find(mix.hint) != std::string::npos && program.value().filter_note.empty() != mix.noted,
            "every mix of filters is drawn, and one that is not exact is noted");
    }
    sampled.fragment.reflection.combined_samplers.clear();
    check(!sampled.assemble(), "unassociated combined sampler refuses");
    Fixture unbound; unbound.sampler(); unbound.effect.values[1U].object_slots[0U] = 0U;
    unbound.effect.source.logical_path = "data/art/shaders/invented.fxo";
    const auto missing_texture = unbound.assemble();
    check(missing_texture && missing_texture.value().textures.size() == 1U && missing_texture.value().textures[0U].parameter == "Image"
        && missing_texture.value().textures[0U].default_name.empty()
        && missing_texture.value().textures[0U].unset == material::unset_texel(unbound.fragment.source_major),
        "a texture without an effect default is supplied by its material parameter at draw, not refused at admission");
    unbound.effect.types[1U].semantic = "FOW_TEXTURE";
    const auto engine_texture = unbound.assemble();
    check(engine_texture && engine_texture.value().textures[0U].engine == presentation::shader_bindings::EngineInput::fog_texture,
        "engine texture identity remains an explicit required provider independent of its empty default");
    // S-37: a vertex stage that writes a FOG output feeds the fixed-function blend toward the stored fog colour.
    const auto with_fog_output = [&set_state](std::uint32_t usage, const bool fog_state = true) {
        Fixture fixture;
        set_state(fixture, Field::fog_enabled, fog_state);
        fixture.vertex.glsl = "layout(location=0) in vec4 p; layout(location=0) out vec2 uv; layout(location=1) out float fogf;"
            " void main(){gl_Position=p; uv=p.xy; fogf=0.5;}";
        runtime::ReflectedType scalar; scalar.scalar = runtime::ScalarKind::floating; scalar.bit_width = 32U; scalar.vector_width = 1U;
        fixture.vertex.reflection.types.push_back(scalar);
        runtime::ReflectedInterface fog; fog.direction = runtime::InterfaceDirection::output;
        fog.emitted_name = "fogf"; fog.location = 1U; fog.type = static_cast<std::uint32_t>(fixture.vertex.reflection.types.size() - 1U);
        fog.source.availability = runtime::AssociationAvailability::public_backend_metadata;
        fog.source.semantic = runtime::D3dSemanticIdentity{usage, 0U, usage == 11U ? "FOG" : "TEXCOORD"};
        fixture.vertex.reflection.interfaces.push_back(fog);
        return fixture.assemble();
    };
    const auto fogged = with_fog_output(11U);
    if (fogged) {
        const auto& text = fogged.value().material.program_text();
        const auto stage = text.find("ALBEDO *= eawr_translated_fog();");
        check(text.find("ALBEDO = ") < stage && stage < text.find("ALBEDO = mix(")
            && text.rfind("ALBEDO *= ") == stage, "fog of war darkens stored RGB once before distance fog");
    }
    check(fogged && fogged.value().fogged
        && fogged.value().material.program_text().find("eawr_fog_factor = clamp(eawr_va") != std::string::npos
        && fogged.value().material.program_text().find(".x, 0.0, 1.0);") == std::string::npos
        && fogged.value().material.program_text().find("ALBEDO = mix(eawr_distance_fog_color, ALBEDO, mix(1.0, eawr_fog_factor, eawr_distance_fog_enabled * step(eawr_background, 0.5)));") != std::string::npos
        && fogged.value().material.program_text().find("global uniform vec3 eawr_distance_fog_color;") != std::string::npos
        && fogged.value().material.program_text().find("global uniform float eawr_distance_fog_enabled;") != std::string::npos,
        "a FOG output blends the final stored colour toward the stored fog colour by the vertex stage's factor, and only while the scene's fog is on (S-37, R-FOG-01)");
    const auto unfogged = with_fog_output(5U);
    check(unfogged && !unfogged.value().fogged && unfogged.value().material.program_text().find("eawr_fog_factor") == std::string::npos,
        "a stage without a FOG output draws no fog blend");
    const auto stays_out = with_fog_output(11U, false);
    check(stays_out && !stays_out.value().fogged && stays_out.value().material.program_text().find("ALBEDO = mix(eawr_distance_fog_color") == std::string::npos,
        "a pass that switches the fog off takes no distance fog, although its vertex stage writes the factor");
    Fixture plain;
    const auto plain_program = plain.assemble();
    check(plain_program && !plain_program.value().fogged && plain_program.value().material.program_text().find("eawr_distance_fog_color") == std::string::npos,
        "a stage without any fog output declares no fog uniform");
    const auto& text = plain_program.value().material.program_text();
    check(text.find("uniform float eawr_background = 0.0;\n") != std::string::npos
        && text.find("        if (eawr_background > 1.5) POSITION.z = CLIP_SPACE_FAR * POSITION.w;\n") != std::string::npos,
        "the one prepared program can also draw a sky, at the far end of the scene");
    const auto far_end = text.find("        if (eawr_background > 1.5)"), scaled = text.find("        POSITION.z *= eawr_depth_scale;\n    }\n");
    check(text.find("uniform float eawr_depth_scale = 1.0;\n") != std::string::npos && scaled != std::string::npos && far_end < scaled,
        "and a planet, whose depth is multiplied last (BP-75), but not in the shadow pass");
}
} // namespace
int main() { check_camera_columns(); contracts(); return checks.finish(); }
