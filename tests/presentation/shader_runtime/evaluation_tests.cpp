#include "eawr/presentation/shader_evaluation.hpp"
#include "../../support/check.hpp"
#include "preshader_builder.hpp"

#include <array>
#include <bit>
#include <iostream>

namespace {
using namespace eawr;
using namespace assets;
using namespace presentation;
namespace eval = shader_evaluation;
testing::Checker checks;
void check(bool value, std::string_view message) { checks.check(value, message, std::cerr); }
std::uint32_t bits(float value) { return std::bit_cast<std::uint32_t>(value); }
struct Fixture final {
    EffectView effect;
    EffectProgram program;
    EffectPass pass;
    std::vector<std::vector<std::byte>> storage;
    Fixture() { effect.source.logical_path = "invented/dynamic.fxo"; program.source = effect.source; }
    std::size_t parameter(std::string_view name, std::string_view semantic, std::uint16_t columns,
        std::uint32_t initial = 0U, EffectValueKind kind = EffectValueKind::floating) {
        EffectType shape; shape.kind = kind; shape.value_class = columns == 1U ? EffectValueCategory::scalar : EffectValueCategory::vector;
        shape.name = name; shape.semantic = semantic; shape.rows = 1U; shape.columns = columns;
        auto& bytes = storage.emplace_back();
        for (std::uint16_t c = 0U; c < columns; ++c)
            for (unsigned i = 0U; i < 4U; ++i) bytes.push_back(static_cast<std::byte>((initial >> (8U * i)) & 255U));
        EffectValue value; value.type = effect.types.size(); value.bytes = bytes;
        effect.types.push_back(shape); effect.values.push_back(value);
        effect.parameters.push_back({effect.values.size() - 1U, 0U, {}});
        return effect.parameters.size() - 1U;
    }
    void constant(std::size_t parameter_index, std::uint16_t first_register) {
        const auto& shape = effect.types[effect.values[effect.parameters[parameter_index].value].type];
        EffectConstantType reflected; reflected.kind = static_cast<std::uint16_t>(shape.kind);
        reflected.value_class = static_cast<std::uint16_t>(shape.value_class); reflected.rows = 1U;
        reflected.columns = static_cast<std::uint16_t>(shape.columns); reflected.elements = 1U;
        EffectConstant item; item.name = shape.name; item.parameter = parameter_index; item.type = program.constant_types.size();
        item.register_set = shape.kind == EffectValueKind::integer ? EffectRegisterSet::integer4 : EffectRegisterSet::floating4;
        item.register_index = first_register; item.register_count = 1U;
        program.constant_types.push_back(reflected); program.constants.push_back(item);
    }
    void alias_value(std::size_t value_index, std::size_t parameter_index) {
        EffectInitializer init; init.value = value_index; init.kind = EffectInitializerKind::parameter_reference;
        init.parameter = parameter_index; init.byte_offset = 120U;
        effect.values[value_index].initializer = effect.initializers.size(); effect.initializers.push_back(init);
    }
    void state(std::size_t parameter_index) {
        const auto index = parameter("StateRoot", "", 1U, 0U, EffectValueKind::integer);
        const auto value = effect.parameters[index].value; alias_value(value, parameter_index);
        EffectState item; item.identifier = 13U; item.value = value; item.byte_offset = 96U;
        pass.states.push_back(effect.states.size()); effect.states.push_back(item);
    }
};
void dynamic_draws() {
    Fixture f;
    const auto time = f.parameter("Clock", "TIME", 1U); f.constant(time, 0U);
    const auto team = f.parameter("Team", "MaterialDiffuse", 4U, bits(1.0F)); f.constant(team, 1U);
    const auto fade = f.parameter("Fade", "DISTANCE_FADE_VALS", 4U); f.constant(fade, 2U);
    const auto fog = f.parameter("Fog", "FOG_VALS", 4U); f.constant(fog, 3U);
    const auto blend = f.parameter("Blend", "", 1U, 0U, EffectValueKind::integer); f.state(blend);
    const auto normalized = shader_states::normalize_pass(f.effect, f.pass);
    check(bool(normalized), "P4 dynamic state normalizes"); if (!normalized) return;
    const auto prepared = eval::prepare(f.effect, f.program, normalized.value());
    check(bool(prepared), "P3/P4 plan prepares"); if (!prepared) return;
    auto output = eval::make_output(prepared.value());
    const auto* words_pointer = output.words.data(); const auto* states_pointer = output.states.data();
    std::array clock{bits(2.0F)};
    std::array color{bits(1.0F), bits(0.0F), bits(0.0F), bits(1.0F)};
    std::array fade_values{bits(0.5F), 0U, 0U, 0U};
    std::array fog_values{bits(0.25F), 0U, 0U, 0U};
    std::array blend_value{1U};
    const std::array parameters{eval::ParameterInput{team, {EffectValueKind::floating, color}},
        eval::ParameterInput{blend, {EffectValueKind::integer, blend_value}}};
    const std::array engine{eval::EngineInput{shader_bindings::EngineInput::time, {EffectValueKind::floating, clock}},
        eval::EngineInput{shader_bindings::EngineInput::distance_fade, {EffectValueKind::floating, fade_values}},
        eval::EngineInput{shader_bindings::EngineInput::fog, {EffectValueKind::floating, fog_values}}};
    check(bool(eval::update(prepared.value(), {parameters, engine}, output)) && output.valid, "first live draw updates");
    check(output.words[0] == bits(2.0F) && output.words[4] == bits(1.0F) && output.words[8] == bits(0.5F)
        && output.words[12] == bits(0.25F) && output.states[0] == shader_states::Literal{true}, "all dynamic inputs and state propagate");
    const auto work = output.work;
    clock[0] = bits(5.0F); color[0] = bits(0.0F); color[1] = bits(1.0F); fade_values[0] = bits(0.75F);
    fog_values[0] = bits(0.125F); blend_value[0] = 0U;
    check(bool(eval::update(prepared.value(), {parameters, engine}, output)), "second draw updates same plan");
    check(output.words[0] == bits(5.0F) && output.words[5] == bits(1.0F) && output.words[8] == bits(0.75F)
        && output.words[12] == bits(0.125F) && output.states[0] == shader_states::Literal{false}, "values and exact variant predicates are not frozen");
    check(output.work == work && output.words.data() == words_pointer && output.states.data() == states_pointer,
        "equal deterministic work and stable preallocated buffers");
    blend_value[0] = 2U;
    const auto invalid = eval::update(prepared.value(), {parameters, engine}, output);
    check(!invalid && !output.valid && invalid.error().column == 97U, "state-domain refusal retains original location and invalidates output");
    const auto missing = eval::update(prepared.value(), {}, output);
    check(!missing && missing.error().code == eval::diagnostic_codes::missing_input && !output.valid, "missing engine input explicitly refuses");
    check(!missing && missing.error().message == "required engine input is absent: TIME, DISTANCE_FADE_VALS, FOG_VALS; explicit fallback required",
        "the refusal names every absent engine input in first-use order");
    const auto partial = eval::update(prepared.value(), {parameters, std::span(engine).first(1U)}, output);
    check(!partial && partial.error().message == "required engine input is absent: DISTANCE_FADE_VALS, FOG_VALS; explicit fallback required",
        "an engine input the caller supplies is not named");
    const std::array duplicate{parameters[0], parameters[0]};
    check(!eval::update(prepared.value(), {duplicate, engine}, output), "duplicate inputs refuse");
}
void aliases_and_refusals() {
    Fixture f;
    const auto root = f.parameter("Root", "", 1U, bits(0.0F));
    const auto tail = f.parameter("Tail", "", 1U, bits(3.0F));
    f.alias_value(f.effect.parameters[root].value, tail); f.constant(root, 0U);
    // Unreferenced malformed expression must not reject this plan.
    f.effect.expressions.emplace_back();
    auto prepared = eval::prepare(f.effect, f.program);
    check(bool(prepared), "alias and unused expression prepare"); if (!prepared) return;
    auto output = eval::make_output(prepared.value());
    check(bool(eval::update(prepared.value(), {}, output)) && output.words[0] == bits(3.0F), "terminal alias default is used");
    const std::array override_words{bits(7.0F)};
    const std::array input{eval::ParameterInput{tail, {EffectValueKind::floating, override_words}}};
    check(bool(eval::update(prepared.value(), {input, {}}, output)) && output.words[0] == bits(7.0F), "terminal override is consulted");
    const std::array root_words{bits(9.0F)};
    const std::array both{input[0], eval::ParameterInput{root, {EffectValueKind::floating, root_words}}};
    check(bool(eval::update(prepared.value(), {both, {}}, output)) && output.words[0] == bits(9.0F), "root override precedes terminal regardless of input order");
    check(bool(eval::update(prepared.value(), {}, output)) && output.words[0] == bits(3.0F), "omitted overrides do not leak a previous draw");
    const std::array wrong{eval::ParameterInput{tail, {EffectValueKind::integer, override_words}}};
    check(!eval::update(prepared.value(), {wrong, {}}, output) && !output.valid, "wrong override kind refuses");
    auto limited = prepared.value(); limited.limits.work = 0U;
    check(!eval::update(limited, {}, output), "draw work is bounded");
    auto no_storage = eval::Output{};
    check(!eval::update(prepared.value(), {}, no_storage), "unallocated output refuses");
    f.alias_value(f.effect.parameters[tail].value, root);
    check(!eval::prepare(f.effect, f.program), "alias cycle refuses at preparation");
    Fixture e;
    EffectExpression expression; expression.byte_offset = 444U; e.program.preshaders.push_back(expression);
    const auto pres = eval::prepare(e.effect, e.program);
    check(!pres && pres.error().code == shader_preshader::diagnostic_codes::structure && pres.error().column == 445U
        && pres.error().logical_path == "invented/dynamic.fxo", "an unframed PRES refuses even with empty stage constants, with source location");
    e.program.preshaders.clear();
    // A tag-only marker carries no P1 expression descriptor.
    e.program.comments.push_back({EffectCommentKind::preshader, 0x53455250U, 12U, {}});
    check(bool(eval::prepare(e.effect, e.program)), "empty PRES marker is not executable arithmetic");
    const auto param = e.parameter("Dynamic", "", 1U); e.constant(param, 0U);
    e.effect.expressions.push_back(expression);
    EffectInitializer init; init.kind = EffectInitializerKind::expression; init.value = 0U; init.expression = 0U;
    e.effect.values[0].initializer = 0U; e.effect.initializers.push_back(init);
    const auto expr = eval::prepare(e.effect, e.program);
    check(!expr && expr.error().column == 445U && expr.error().code == eval::diagnostic_codes::unsupported, "referenced parameter expression has located refusal");
}
void matrix_packing() {
    Fixture f;
    const auto matrix = f.parameter("Matrix", "WORLD", 4U);
    auto& shape = f.effect.types[0]; shape.rows = 4U; shape.value_class = EffectValueCategory::row_matrix;
    f.constant(matrix, 0U);
    f.program.constant_types[0].rows = 4U;
    f.program.constant_types[0].value_class = static_cast<std::uint16_t>(EffectValueCategory::column_matrix);
    f.program.constants[0].register_count = 4U;
    const auto prepared = eval::prepare(f.effect, f.program);
    check(bool(prepared), "engine matrix plan prepares without freezing default storage"); if (!prepared) return;
    auto output = eval::make_output(prepared.value());
    std::array<std::uint32_t, 16> values{};
    for (std::size_t i = 0U; i < values.size(); ++i) values[i] = bits(static_cast<float>(i + 1U));
    const std::array input{eval::EngineInput{shader_bindings::EngineInput::world, {EffectValueKind::floating, values}}};
    check(bool(eval::update(prepared.value(), {{}, input}, output)), "matrix updates with logical rows");
    check(output.words[0] == bits(1.0F) && output.words[1] == bits(5.0F) && output.words[4] == bits(2.0F)
        && output.words[15] == bits(16.0F), "reflected column register packing is preserved");
    values[0] = 0x7f800000U;
    check(!eval::update(prepared.value(), {{}, input}, output) && !output.valid, "nonfinite engine input refuses");
}
void independent_budgets() {
    Fixture f;
    const auto first = f.parameter("First", "", 1U, bits(1.0F)); f.constant(first, 0U);
    const auto second = f.parameter("Second", "", 1U, bits(2.0F)); f.constant(second, 1U);
    eval::Limits limits; limits.links = 1U;
    check(bool(eval::prepare(f.effect, f.program, {}, limits)), "one-link alias budget does not cap two constants");
    limits.constants = 1U;
    const auto capped = eval::prepare(f.effect, f.program, {}, limits);
    check(!capped && capped.error().code == shader_bindings::diagnostic_codes::limit, "constant count has its own independent budget");
    limits.constants = 2U;
    f.alias_value(f.effect.parameters[first].value, second);
    const auto linked = eval::prepare(f.effect, f.program, {}, limits);
    check(!linked && linked.error().code == eval::diagnostic_codes::limit, "alias depth is still bounded independently");
}
void state_only_engine_parameter() {
    Fixture f;
    const auto time_parameter = f.parameter("SceneClock", "TIME", 1U, bits(0.0F));
    const auto alias = f.parameter("ClockAlias", "", 1U, bits(0.0F));
    f.alias_value(f.effect.parameters[alias].value, time_parameter);
    // No stage constant for SceneClock: P3 must resolve the state dependency
    // independently of stage CTAB coverage. The material alias also reaches it.
    f.constant(alias, 0U);
    const auto root = f.parameter("BiasRoot", "", 1U, bits(0.0F));
    f.alias_value(f.effect.parameters[root].value, time_parameter);
    EffectState state; state.identifier = 98U; state.value = f.effect.parameters[root].value; state.byte_offset = 160U;
    f.effect.states.push_back(state); f.pass.states.push_back(0U);
    const auto normalized = shader_states::normalize_pass(f.effect, f.pass);
    check(bool(normalized), "engine-semantic parameter state normalizes"); if (!normalized) return;
    const auto prepared = eval::prepare(f.effect, f.program, normalized.value());
    check(bool(prepared), "state-only engine parameter prepares through shared P3 semantics"); if (!prepared) return;
    auto output = eval::make_output(prepared.value());
    std::array values{bits(3.0F)};
    const std::array engine{eval::EngineInput{shader_bindings::EngineInput::time, {EffectValueKind::floating, values}}};
    check(bool(eval::update(prepared.value(), {{}, engine}, output)) && output.words[0] == bits(3.0F)
        && output.states[0] == shader_states::Literal{3.0F}, "uniform alias and state both consume current engine input");
    values[0] = bits(7.0F);
    check(bool(eval::update(prepared.value(), {{}, engine}, output)) && output.words[0] == bits(7.0F)
        && output.states[0] == shader_states::Literal{7.0F}, "state engine value changes between draws without freezing");
    const auto missing = eval::update(prepared.value(), {}, output);
    check(!missing && missing.error().code == eval::diagnostic_codes::missing_input && !output.valid,
        "state/alias semantic never substitutes its default for absent engine input");
    check(!missing && missing.error().message == "required engine input is absent: TIME; explicit fallback required",
        "the refusal names the absent engine input once even when a uniform alias and a state both reach it");
    f.effect.types[0].semantic = "SHADOW_EXTRUSION_DISTANCE";
    check(!eval::prepare(f.effect, f.program, normalized.value()), "an engine semantic the original binds but this renderer lacks refuses rather than freezing a default");
    // A semantic outside the original's engine table is never bound by it: the parameter is a plain one with its own default.
    f.effect.types[0].semantic = "UNKNOWN_SCENE_INPUT";
    check(bool(eval::prepare(f.effect, f.program, normalized.value())), "a semantic the original's engine does not bind is a plain parameter");
}
// A state assigned from an effect expression of an engine input (the shape of AlphaBlendEnable in retail colorize and glow
// effects): the expression runs at update and its float result becomes the state's boolean. Words are those a Windows compile
// emits for the invented `AlphaBlendEnable = LightScale.x`; retail data is not embedded.
void state_expression() {
    namespace tb = tests::preshader;
    Fixture f;
    const auto scale = f.parameter("m_lightScale", "LIGHT_SCALE", 4U, bits(1.0F));
    tb::Builder b; b.prsi = false; b.code = {{0x10000001U, {{2U, 4U}, {4U, 20U}}}};
    EffectExpression expression = b.build();
    EffectConstantType vector_type; vector_type.kind = static_cast<std::uint16_t>(EffectValueKind::floating);
    vector_type.value_class = static_cast<std::uint16_t>(EffectValueCategory::vector); vector_type.rows = 1U; vector_type.columns = 4U; vector_type.elements = 1U;
    expression.constant_types = {vector_type};
    EffectConstant input; input.name = "m_lightScale"; input.parameter = scale; input.type = 0U;
    input.register_set = EffectRegisterSet::floating4; input.register_index = 1U; input.register_count = 1U;
    expression.inputs = {input};
    f.effect.expressions.push_back(expression);
    const auto flag = f.parameter("Flag", "", 1U, 0U, EffectValueKind::boolean);
    const auto value = f.effect.parameters[flag].value;
    EffectInitializer init; init.kind = EffectInitializerKind::expression; init.value = value; init.expression = 0U; init.byte_offset = 120U;
    f.effect.values[value].initializer = f.effect.initializers.size(); f.effect.initializers.push_back(init);
    EffectState state; state.identifier = 13U; state.value = value; state.byte_offset = 96U;
    f.effect.states.push_back(state); f.pass.states.push_back(0U);
    const auto normalized = shader_states::normalize_pass(f.effect, f.pass);
    check(bool(normalized), "expression-assigned state normalizes"); if (!normalized) return;
    const auto prepared = eval::prepare(f.effect, f.program, normalized.value());
    check(bool(prepared), "an effect expression of an engine input prepares for a state"); if (!prepared) {
        std::cerr << prepared.error().code << " " << prepared.error().message << std::endl; return; }
    auto output = eval::make_output(prepared.value());
    std::array values{bits(2.0F), bits(0.0F), bits(0.0F), bits(0.0F)};
    const std::array engine{eval::EngineInput{shader_bindings::EngineInput::light_scale, {EffectValueKind::floating, values}}};
    check(bool(eval::update(prepared.value(), {{}, engine}, output)) && output.valid && output.states[0] == shader_states::Literal{true},
        "a nonzero expression result enables the state");
    values[0] = bits(0.0F);
    check(bool(eval::update(prepared.value(), {{}, engine}, output)) && output.states[0] == shader_states::Literal{false},
        "the next draw re-evaluates it to disabled");
    const auto missing = eval::update(prepared.value(), {}, output);
    check(!missing && missing.error().code == eval::diagnostic_codes::missing_input && !output.valid,
        "an absent engine input refuses instead of using a default");
    // A stage constant aliased to an expression still refuses: only states evaluate effect expressions.
}
void palette_alias_refusal() {
    Fixture f;
    const auto alias = f.parameter("PaletteAlias", "", 3U);
    const auto palette = f.parameter("Palette", "SKINMATRIXARRAY", 3U);
    for (auto& shape : f.effect.types) {
        shape.rows = 4U; shape.array_count = 24U; shape.value_class = EffectValueCategory::row_matrix;
    }
    f.alias_value(f.effect.parameters[alias].value, palette); f.constant(alias, 0U);
    auto& reflected = f.program.constant_types[0]; reflected.rows = 4U; reflected.elements = 24U;
    reflected.value_class = static_cast<std::uint16_t>(EffectValueCategory::column_matrix);
    f.program.constants[0].register_count = 72U;
    const auto result = eval::prepare(f.effect, f.program);
    check(!result && result.error().code == eval::diagnostic_codes::unsupported
        && result.error().message.find("skin-palette alias") != std::string::npos,
        "numeric alias cannot bypass P3 skin input-policy admission");
}
// The effects declare FOG_VALS and DISTANCE_FADE_VALS as float2 and the light object vector as float3; the engine supplies
// four components and a narrower vector takes the leading ones. A vector wider than the engine input still refuses.
void narrower_engine_vectors() {
    Fixture f;
    const auto fog = f.parameter("Fog", "FOG_VALS", 2U); f.constant(fog, 0U);
    const auto fade = f.parameter("Fade", "DISTANCE_FADE_VALS", 3U); f.constant(fade, 1U);
    const auto prepared = eval::prepare(f.effect, f.program);
    check(bool(prepared), "a float2 fog and a float3 fade vector prepare against the four-component engine inputs");
    if (!prepared) return;
    auto output = eval::make_output(prepared.value());
    const std::array fog_values{bits(0.25F), bits(1.5F), bits(9.0F), bits(9.0F)};
    const std::array fade_values{bits(0.5F), bits(0.75F), bits(0.125F), bits(9.0F)};
    const std::array engine{eval::EngineInput{shader_bindings::EngineInput::fog, {EffectValueKind::floating, fog_values}},
        eval::EngineInput{shader_bindings::EngineInput::distance_fade, {EffectValueKind::floating, fade_values}}};
    check(bool(eval::update(prepared.value(), {{}, engine}, output)) && output.valid, "narrower engine vectors update");
    check(output.words[0] == bits(0.25F) && output.words[1] == bits(1.5F) && output.words[2] == 0U && output.words[3] == 0U
        && output.words[4] == bits(0.5F) && output.words[5] == bits(0.75F) && output.words[6] == bits(0.125F) && output.words[7] == 0U,
        "the leading components land in their registers and the rest stay zero");
    Fixture wide;
    const auto time = wide.parameter("Clock", "TIME", 2U); wide.constant(time, 0U);
    check(!eval::prepare(wide.effect, wide.program), "a vector wider than the engine input still refuses");
}

// A stage with a preshader: effect parameters Extrusion (float, preshader register 1) and LightVector (float3, register 0)
// feed `Extrusion * LightVector`, which lands in stage register 6 that no stage constant names; a second preshader result
// lands inside a named stage constant. Words are those a Windows compile of the invented HLSL emits.
void preshader_stage() {
    namespace tb = tests::preshader;
    Fixture f;
    const auto extrusion = f.parameter("Extrusion", "", 1U, bits(1.0F));
    const auto light = f.parameter("LightVector", "", 3U, bits(0.0F));
    const auto tint = f.parameter("Tint", "", 4U, bits(0.5F)); f.constant(tint, 5U);
    // The preshader's own constant table: LightVector at register 0, Extrusion at register 1.
    tb::Builder first_builder; // owns the section bytes the expression views
    first_builder.code = {{0xa0500003U, {{2U, 4U}, {2U, 0U}, {4U, 24U}}}, {0x10000001U, {{2U, 4U}, {4U, 20U}}}};
    EffectExpression expression = first_builder.build();
    EffectConstantType scalar_type; scalar_type.kind = static_cast<std::uint16_t>(EffectValueKind::floating);
    scalar_type.value_class = static_cast<std::uint16_t>(EffectValueCategory::scalar); scalar_type.rows = 1U; scalar_type.columns = 1U; scalar_type.elements = 1U;
    auto vector_type = scalar_type; vector_type.value_class = static_cast<std::uint16_t>(EffectValueCategory::vector); vector_type.columns = 3U;
    expression.constant_types = {vector_type, scalar_type};
    EffectConstant vector_input; vector_input.name = "LightVector"; vector_input.parameter = light; vector_input.type = 0U;
    vector_input.register_set = EffectRegisterSet::floating4; vector_input.register_index = 0U; vector_input.register_count = 1U;
    EffectConstant scalar_input; scalar_input.name = "Extrusion"; scalar_input.parameter = extrusion; scalar_input.type = 1U;
    scalar_input.register_set = EffectRegisterSet::floating4; scalar_input.register_index = 1U; scalar_input.register_count = 1U;
    expression.inputs = {vector_input, scalar_input};
    f.program.preshaders.push_back(expression);
    const auto prepared = eval::prepare(f.effect, f.program);
    check(bool(prepared), "a qualified preshader prepares"); if (!prepared) { std::cerr << prepared.error().code << " " << prepared.error().message << std::endl; return; }
    const auto& plan = prepared.value();
    const eval::Uniform* hidden = nullptr;
    for (const auto& uniform : plan.uniforms)
        if (uniform.binding.source == shader_bindings::ConstantSource::preshader) { check(!hidden, "one hidden register"); hidden = &uniform; }
    check(hidden && hidden->binding.first_register == 6U && hidden->binding.register_count == 1U && hidden->words == 4U,
        "the register no stage constant names becomes a preshader uniform");
    check(plan.uniforms.size() == 2U && plan.preshaders.size() == 1U && plan.preshaders[0].targets.size() == 4U, "plan shape");
    auto output = eval::make_output(plan);
    const auto* words_pointer = output.words.data();
    std::array extrusion_words{bits(2.0F)};
    std::array light_words{bits(1.0F), bits(2.0F), bits(3.0F)};
    std::array tint_words{bits(0.25F), bits(0.5F), bits(0.75F), bits(1.0F)};
    const std::array parameters{eval::ParameterInput{extrusion, {EffectValueKind::floating, extrusion_words}},
        eval::ParameterInput{light, {EffectValueKind::floating, light_words}}, eval::ParameterInput{tint, {EffectValueKind::floating, tint_words}}};
    check(bool(eval::update(plan, {parameters, {}}, output)) && output.valid, "the preshader runs with the draw inputs");
    const auto& hidden_offset = hidden->offset;
    check(output.words[hidden_offset] == bits(2.0F) && output.words[hidden_offset + 1U] == bits(4.0F)
        && output.words[hidden_offset + 2U] == bits(6.0F) && output.words[hidden_offset + 3U] == 0U, "the hidden register holds extrusion times the vector");
    const auto& named = plan.uniforms[0];
    check(named.offset == 0U && output.words[0] == bits(2.0F) && output.words[1] == bits(0.5F) && output.words[2] == bits(0.75F)
        && output.words[3] == bits(1.0F), "a preshader result overwrites its element of a named stage constant and the rest keep their values");
    extrusion_words[0] = bits(-1.0F);
    check(bool(eval::update(plan, {parameters, {}}, output)) && output.words[hidden_offset] == bits(-1.0F)
        && output.words[hidden_offset + 2U] == bits(-3.0F) && output.words.data() == words_pointer, "the next draw reruns it without allocating");
    const auto work = output.work;
    check(bool(eval::update(plan, {parameters, {}}, output)) && output.work == work, "work is deterministic");
    light_words[0] = 0x7f800000U;
    check(!eval::update(plan, {parameters, {}}, output) && !output.valid, "a non-finite input refuses");
    light_words[0] = bits(1.0F); extrusion_words[0] = bits(3.0e38F); light_words[1] = bits(100.0F);
    const auto overflow = eval::update(plan, {parameters, {}}, output);
    check(!overflow && !output.valid && overflow.error().code == eval::diagnostic_codes::unsupported, "a result that overflows float refuses");
    auto limited = plan; limited.limits.work = 8U;
    check(!eval::update(limited, {parameters, {}}, output), "preshader work is bounded");
    // The preshader writes into a named stage constant: stage constant at register 5 is overwritten in element 0.
    tb::Builder b; b.code = {{0x10000001U, {{2U, 4U}, {4U, 20U}}}};
    Fixture g;
    const auto g_extrusion = g.parameter("Extrusion", "", 1U, bits(1.0F));
    const auto g_tint = g.parameter("Tint", "", 4U, bits(0.5F)); g.constant(g_tint, 5U);
    auto g_expression = b.build(); g_expression.constant_types = {scalar_type};
    auto g_input = scalar_input; g_input.parameter = g_extrusion; g_input.type = 0U; g_expression.inputs = {g_input};
    g.program.preshaders.push_back(g_expression);
    const auto g_prepared = eval::prepare(g.effect, g.program);
    check(bool(g_prepared) && g_prepared.value().uniforms.size() == 1U, "a result inside a named constant adds no hidden register"); if (!g_prepared) return;
    auto g_output = eval::make_output(g_prepared.value());
    std::array g_tint_words{bits(0.25F), bits(0.5F), bits(0.75F), bits(1.0F)}; std::array g_extrusion_words{bits(9.0F)};
    const std::array g_parameters{eval::ParameterInput{g_extrusion, {EffectValueKind::floating, g_extrusion_words}},
        eval::ParameterInput{g_tint, {EffectValueKind::floating, g_tint_words}}};
    check(bool(eval::update(g_prepared.value(), {g_parameters, {}}, g_output)) && g_output.words[0] == bits(9.0F) && g_output.words[1] == bits(0.5F)
        && g_output.words[2] == bits(0.75F) && g_output.words[3] == bits(1.0F), "the result lands in the named constant");
}
} // namespace
int main() { preshader_stage(); dynamic_draws(); narrower_engine_vectors(); aliases_and_refusals(); matrix_packing(); independent_budgets(); state_only_engine_parameter(); state_expression(); palette_alias_refusal(); return checks.finish(); }
