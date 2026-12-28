#include "eawr/presentation/shader_evaluation.hpp"
#include "shader_diagnostic.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>

namespace eawr::presentation::shader_evaluation {
namespace {
using assets::EffectValueKind;
using namespace diagnostic_codes;
struct Failure final { std::string_view code; const char* message; std::size_t offset; };
[[noreturn]] void fail(std::string_view code, const char* message, std::size_t offset = 0U) {
    throw Failure{code, message, offset};
}
struct Budget final {
    std::size_t left, used{};
    void step(std::size_t count = 1U) {
        if (count > left) fail(limit, "numeric update work budget exceeded");
        left -= count; used += count;
    }
};
std::uint32_t word(std::span<const std::byte> bytes, std::size_t at) {
    std::uint32_t bits{};
    for (unsigned i = 0U; i < 4U; ++i) bits |= std::to_integer<std::uint32_t>(bytes[at + i]) << (8U * i);
    return bits;
}
using ExpressionBuilder = std::function<std::shared_ptr<const ExpressionRun>(std::size_t)>;
// expressions: only a state operand may be assigned from an effect expression; every other operand refuses it.
Operand operand(const assets::EffectView& effect, std::size_t index,
    std::optional<std::size_t> root, const shader_bindings::NumericShape& expected, Limits limits, Budget& budget,
    const ExpressionBuilder* expressions = nullptr) {
    Operand result; result.kind = expected.kind;
    const auto dependency = [&](std::size_t parameter) {
        budget.step();
        auto engine = shader_bindings::parameter_engine_input(effect, parameter);
        if (!engine) throw engine.error();
        result.parameters.push_back({parameter, engine.value()});
    };
    if (root) dependency(*root);
    // Each alias consumes a link and work. No recursive traversal or stack growth.
    for (std::size_t depth = 0U; depth < limits.links; ++depth) {
        budget.step();
        if (index >= effect.values.size()) fail(descriptor, "numeric value index is invalid");
        const auto& value = effect.values[index];
        if (value.type >= effect.types.size()) fail(descriptor, "numeric value type is invalid");
        const auto& shape = effect.types[value.type];
        if (shape.kind != expected.kind || shape.rows != expected.rows || shape.columns != expected.columns
            || std::max(1U, shape.array_count) != expected.elements || !shape.members.empty()
            || shape.value_class > assets::EffectValueCategory::column_matrix
            || !value.members.empty() || !value.object_slots.empty() || !value.sampler_elements.empty())
            fail(descriptor, "numeric alias shape disagrees with its binding");
        // P3 engine semantics overwrite the parameter's stored default, even
        // when this parameter appears only in a state or terminal alias.
        if (!result.parameters.empty() && result.parameters.back().engine_input) return result;
        if (!value.initializer) {
            if (shape.value_class == assets::EffectValueCategory::column_matrix)
                fail(unsupported, "column-matrix default storage is not established");
            const auto count = std::uint64_t{expected.rows} * expected.columns * expected.elements;
            if (count > limits.words) fail(limit, "numeric default word budget exceeded");
            budget.step(static_cast<std::size_t>(count));
            if (count * 4U != value.bytes.size()) fail(descriptor, "numeric default storage has an invalid size");
            for (std::size_t at = 0U; at < value.bytes.size(); at += 4U) result.defaults.push_back(word(value.bytes, at));
            return result;
        }
        if (*value.initializer >= effect.initializers.size()) fail(descriptor, "numeric initializer index is invalid");
        const auto& init = effect.initializers[*value.initializer];
        if (init.value != index || init.program) fail(descriptor, "numeric initializer target is invalid", init.byte_offset);
        if (init.kind == assets::EffectInitializerKind::expression) {
            if (!init.expression || *init.expression >= effect.expressions.size() || init.parameter)
                fail(descriptor, "numeric expression link is invalid", init.byte_offset);
            if (!expressions || expected.rows != 1U || expected.columns != 1U || expected.elements != 1U)
                fail(unsupported, "referenced expression arithmetic is not qualified; explicit fallback required",
                    effect.expressions[*init.expression].byte_offset);
            result.expression = (*expressions)(*init.expression);
            return result;
        }
        if (init.kind != assets::EffectInitializerKind::parameter_reference || !init.parameter
            || *init.parameter >= effect.parameters.size() || init.expression)
            fail(descriptor, "numeric parameter reference is invalid", init.byte_offset);
        budget.step(result.parameters.size());
        if (std::any_of(result.parameters.begin(), result.parameters.end(), [&](const ParameterDependency& item) {
            return item.parameter == *init.parameter;
        }))
            fail(descriptor, "numeric parameter alias cycle", init.byte_offset);
        dependency(*init.parameter);
        index = effect.parameters[*init.parameter].value;
    }
    fail(limit, "numeric alias link budget exceeded");
}
void check_numeric(NumericInput input, EffectValueKind kind, std::size_t count, Budget& budget) {
    if (input.kind != kind || input.words.size() != count) fail(descriptor, "numeric input kind or shape disagrees with binding");
    budget.step(count);
    for (const auto bits : input.words) {
        if (kind == EffectValueKind::boolean && bits > 1U) fail(unsupported, "numeric boolean must be zero or one");
        if (kind == EffectValueKind::floating && !std::isfinite(std::bit_cast<float>(bits)))
            fail(unsupported, "numeric floating input must be finite");
    }
}
NumericInput resolve(const Operand& item, Inputs inputs, Budget& budget) {
    for (const auto& parameter : item.parameters) {
        if (parameter.engine_input) {
            for (const auto& engine : inputs.engine) {
                budget.step();
                if (engine.input == *parameter.engine_input) return engine.value;
            }
            fail(missing_input, "required alias engine input is absent; explicit fallback required");
        }
        for (const auto& input : inputs.parameters) {
            budget.step();
            if (input.parameter == parameter.parameter) return input.value;
        }
    }
    return {item.kind, item.defaults};
}
} // namespace

core::Result<Plan> prepare(const assets::EffectView& effect, const assets::EffectProgram& program,
    const shader_states::Plan& states, Limits limits) {
    try {
        Budget budget{limits.work};
        auto bindings = shader_bindings::make_program_bindings(effect, program,
            {.constants = limits.constants, .register_words = limits.words, .work = limits.work});
        if (!bindings) return core::Result<Plan>::failure(bindings.error());
        if (states.version != shader_states::policy_version) fail(descriptor, "state policy version mismatch");
        // Texture/shader assignments need the established resource/stage path.
        // This numeric API must not make those prerequisites disappear.
        for (const auto state_index : states.shader_states) {
            budget.step();
            if (state_index >= effect.states.size() || !effect.states[state_index].shader)
                fail(descriptor, "shader state index is invalid");
            const auto& state = effect.states[state_index];
            if (state.shader->kind == assets::EffectShaderAssignmentKind::expression)
                fail(unsupported, "dynamic shader expression requires explicit fallback", state.byte_offset);
        }
        Plan plan; plan.source = program.source.logical_path.empty() ? effect.source : program.source; plan.limits = limits;
        const auto make_uniform_at = [&](const shader_bindings::ConstantBinding& binding, std::size_t& total) {
            budget.step();
            Uniform uniform; uniform.binding = binding; uniform.offset = total;
            uniform.words = std::size_t{binding.register_count} * (binding.register_set == assets::EffectRegisterSet::boolean ? 1U : 4U);
            if (uniform.words > limits.words - total) fail(limit, "uniform output word budget exceeded");
            total += uniform.words;
            if (binding.parameter && !binding.engine_input) {
                if (*binding.parameter >= effect.parameters.size()) fail(descriptor, "uniform parameter index is invalid");
                uniform.operand = operand(effect, effect.parameters[*binding.parameter].value, binding.parameter, binding.shape, limits, budget);
                if (std::any_of(uniform.operand.parameters.begin(), uniform.operand.parameters.end(), [](const ParameterDependency& item) {
                    return item.engine_input == shader_bindings::EngineInput::skin_palette;
                })) fail(unsupported, "engine skin-palette alias requires qualified input policy; explicit fallback required");
            }
            return uniform;
        };
        const auto make_uniform = [&](const shader_bindings::ConstantBinding& binding) { return make_uniform_at(binding, plan.words); };
        // An effect expression assigned to a state: its input constants are bound like a stage preshader's, in words of its own.
        const ExpressionBuilder build_expression = [&](std::size_t index) {
            budget.step();
            const auto& expression = effect.expressions[index];
            assets::EffectProgram synthetic; synthetic.source = effect.source; synthetic.stage = program.stage;
            synthetic.preshaders.push_back(expression);
            auto expression_bindings = shader_bindings::make_program_bindings(effect, synthetic,
                {.constants = limits.constants, .register_words = limits.words, .work = limits.work});
            if (!expression_bindings) throw expression_bindings.error();
            auto parsed = shader_preshader::parse(plan.source, expression);
            if (!parsed) throw parsed.error();
            auto run = std::make_shared<ExpressionRun>();
            run->program = std::move(parsed).value(); run->byte_offset = expression.byte_offset;
            for (const auto& binding : expression_bindings.value().expressions.at(0U).constants)
                run->inputs.push_back(make_uniform_at(binding, run->words));
            for (const auto element : run->program.read) {
                const bool covered = std::any_of(run->inputs.begin(), run->inputs.end(), [&](const Uniform& input) {
                    return input.binding.register_set == assets::EffectRegisterSet::floating4
                        && element / 4U >= input.binding.first_register
                        && element / 4U - input.binding.first_register < input.binding.register_count;
                });
                if (!covered) fail(descriptor, "state expression reads an input register no constant binds", run->byte_offset);
            }
            if (run->program.written.empty()) fail(descriptor, "state expression writes no result", run->byte_offset);
            run->element = run->program.written.front();
            return std::shared_ptr<const ExpressionRun>(std::move(run));
        };
        for (const auto& binding : bindings.value().constants) plan.uniforms.push_back(make_uniform(binding));
        if (bindings.value().expressions.size() != program.preshaders.size()) fail(descriptor, "preshader binding plan disagrees with the program");
        for (std::size_t index = 0U; index < program.preshaders.size(); ++index) {
            budget.step();
            const auto& expression = program.preshaders[index];
            auto parsed = shader_preshader::parse(plan.source, expression);
            if (!parsed) return core::Result<Plan>::failure(parsed.error());
            Preshader run; run.program = std::move(parsed).value(); run.byte_offset = expression.byte_offset;
            for (const auto& binding : bindings.value().expressions[index].constants) run.inputs.push_back(make_uniform(binding));
            const auto covering = [](const std::vector<Uniform>& uniforms, std::uint32_t reg) -> const Uniform* {
                for (const auto& uniform : uniforms)
                    if (uniform.binding.register_set == assets::EffectRegisterSet::floating4
                        && reg >= uniform.binding.first_register && reg - uniform.binding.first_register < uniform.binding.register_count)
                        return &uniform;
                return nullptr;
            };
            for (const auto element : run.program.read)
                if (!covering(run.inputs, element / 4U)) fail(descriptor, "preshader reads an input register no constant binds", run.byte_offset);
            auto domain = shader_bindings::UpdateDomain::immutable;
            std::vector<ParameterDependency> dependencies;
            for (const auto& input : run.inputs) {
                domain = std::max(domain, input.binding.update);
                for (const auto& dependency : input.operand.parameters) {
                    budget.step();
                    if (std::none_of(dependencies.begin(), dependencies.end(), [&](const ParameterDependency& item) {
                        return item.parameter == dependency.parameter && item.engine_input == dependency.engine_input;
                    })) dependencies.push_back(dependency);
                }
                if (input.binding.engine_input) dependencies.push_back({0U, input.binding.engine_input});
            }
            for (const auto element : run.program.written) {
                budget.step();
                const auto reg = element / 4U;
                const auto* owner = covering(plan.uniforms, reg);
                if (!owner) {
                    if (plan.uniforms.size() >= limits.constants) fail(limit, "uniform count budget exceeded");
                    Uniform hidden;
                    hidden.binding.name = "preshader.r" + std::to_string(reg);
                    hidden.binding.register_set = assets::EffectRegisterSet::floating4;
                    hidden.binding.first_register = reg; hidden.binding.register_count = 1U;
                    hidden.binding.shape = {EffectValueKind::floating, assets::EffectValueCategory::vector, 1U, 4U, 1U};
                    hidden.binding.source = shader_bindings::ConstantSource::preshader;
                    hidden.binding.update = domain;
                    hidden.operand.kind = EffectValueKind::floating; hidden.operand.parameters = dependencies;
                    hidden.offset = plan.words; hidden.words = 4U;
                    if (hidden.words > limits.words - plan.words) fail(limit, "uniform output word budget exceeded");
                    plan.words += hidden.words;
                    plan.uniforms.push_back(std::move(hidden));
                    owner = &plan.uniforms.back();
                }
                run.targets.push_back({element, owner->offset + std::size_t{reg - owner->binding.first_register} * 4U + element % 4U});
            }
            plan.preshaders.push_back(std::move(run));
        }
        for (const auto& assignment : states.assignments) {
            budget.step();
            if (assignment.state >= effect.states.size() || effect.states[assignment.state].value != assignment.value)
                fail(descriptor, "state assignment does not belong to the effect");
            // Resolve even when defaults exist; aliases may be overridden at
            // either the first or terminal parameter on each individual draw.
            shader_bindings::NumericShape scalar{assignment.source_kind, assets::EffectValueCategory::scalar, 1U, 1U, 1U};
            State state; state.assignment = assignment; state.byte_offset = effect.states[assignment.state].byte_offset;
            state.operand = operand(effect, assignment.value, {}, scalar, limits, budget, &build_expression);
            plan.states.push_back(std::move(state));
        }
        return core::Result<Plan>::success(std::move(plan));
    } catch (const Failure& failure) {
        return core::Result<Plan>::failure(shader_detail::diagnostic(effect.source, failure.code, failure.message, failure.offset));
    } catch (const core::Diagnostic& issue) {
        return core::Result<Plan>::failure(issue);
    }
}
Output make_output(const Plan& plan) {
    Output output; output.words.resize(plan.words); output.states.resize(plan.states.size());
    for (const auto& run : plan.preshaders) output.preshaders.push_back(shader_preshader::make_workspace(run.program));
    output.state_words.resize(plan.states.size()); output.state_expressions.resize(plan.states.size());
    output.state_results.resize(plan.states.size());
    for (std::size_t i = 0U; i < plan.states.size(); ++i) {
        const auto& run = plan.states[i].operand.expression;
        if (!run) continue;
        output.state_words[i].resize(run->words); output.state_expressions[i] = shader_preshader::make_workspace(run->program);
    }
    return output;
}
namespace {
// The refusal text for a missing engine input: every engine input this plan needs and the caller did not supply, in first-use order
// (the probe ranks them by the surfaces they block), where the per-uniform check stops at the first. Failure path only: update() does
// not walk the plan a second time while nothing is absent.
std::string absent_inputs_message(const Plan& plan, Inputs inputs) {
    std::vector<shader_bindings::EngineInput> absent;
    const auto note_absent = [&](shader_bindings::EngineInput wanted) {
        const auto supplied = std::any_of(inputs.engine.begin(), inputs.engine.end(), [&](const auto& item) { return item.input == wanted; });
        if (!supplied && std::find(absent.begin(), absent.end(), wanted) == absent.end()) absent.push_back(wanted);
    };
    // The same walk resolve() makes: a supplied material override reached first wins over a later engine identity.
    const auto scan_operand = [&](const Operand& item) {
        for (const auto& parameter : item.parameters) {
            if (parameter.engine_input) { note_absent(*parameter.engine_input); return; }
            if (std::any_of(inputs.parameters.begin(), inputs.parameters.end(), [&](const auto& supplied) { return supplied.parameter == parameter.parameter; })) return;
        }
    };
    const auto scan_uniform = [&](const Uniform& uniform) {
        const auto& binding = uniform.binding;
        if (binding.source == shader_bindings::ConstantSource::preshader) return;
        if (binding.engine_input) { note_absent(*binding.engine_input); return; }
        if (binding.source == shader_bindings::ConstantSource::compiler_default) return;
        scan_operand(uniform.operand);
    };
    for (const auto& uniform : plan.uniforms) scan_uniform(uniform);
    for (const auto& run : plan.preshaders) for (const auto& input : run.inputs) scan_uniform(input);
    for (const auto& state : plan.states) {
        if (const auto& run = state.operand.expression) for (const auto& source : run->inputs) scan_uniform(source);
        else scan_operand(state.operand);
    }
    std::string message = "required engine input is absent: ";
    for (std::size_t i = 0U; i < absent.size(); ++i) {
        if (i) message += ", ";
        message += shader_bindings::engine_input_name(absent[i]);
    }
    return absent.empty() ? std::string{} : message + "; explicit fallback required";
}
} // namespace
core::Result<void> update(const Plan& plan, Inputs inputs, Output& output) {
    output.valid = false; output.work = 0U;
    try {
        Budget budget{plan.limits.work};
        if (plan.version != policy_version || output.words.size() != plan.words || output.states.size() != plan.states.size()
            || output.preshaders.size() != plan.preshaders.size() || output.state_words.size() != plan.states.size()
            || output.state_expressions.size() != plan.states.size() || output.state_results.size() != plan.states.size())
            fail(descriptor, "numeric output storage or policy version mismatch");
        if (inputs.parameters.size() > plan.limits.inputs || inputs.engine.size() > plan.limits.inputs)
            fail(limit, "numeric input count budget exceeded");
        for (std::size_t i = 0U; i < inputs.parameters.size(); ++i)
            for (std::size_t j = 0U; j < i; ++j) {
                budget.step();
                if (inputs.parameters[i].parameter == inputs.parameters[j].parameter) fail(descriptor, "duplicate parameter input");
            }
        // Engine identities are a closed set. Preserve the plan's conservative work charge
        // without comparing every scene provider with all the preceding ones in both stages.
        constexpr auto last_input = static_cast<unsigned>(shader_bindings::EngineInput::wind_grass);
        static_assert(last_input < 64U);
        std::uint64_t providers{};
        for (std::size_t i = 0U; i < inputs.engine.size(); ++i) {
            budget.step(i);
            const auto index = static_cast<unsigned>(inputs.engine[i].input);
            if (index > last_input) fail(descriptor, "unknown engine input");
            const auto bit = std::uint64_t{1} << index;
            if (providers & bit) fail(descriptor, "duplicate engine input");
            providers |= bit;
        }
        const auto fill = [&](const Uniform& uniform, std::vector<std::uint32_t>& target) {
            const auto& binding = uniform.binding;
            budget.step(uniform.words);
            if (uniform.offset > target.size() || uniform.words > target.size() - uniform.offset)
                fail(descriptor, "uniform output range is invalid");
            auto destination = std::span(target).subspan(uniform.offset, uniform.words);
            if (binding.source == shader_bindings::ConstantSource::preshader) { std::fill(destination.begin(), destination.end(), 0U); return; }
            if (!binding.engine_input && binding.source == shader_bindings::ConstantSource::compiler_default) {
                if (binding.default_words.size() != destination.size()) fail(descriptor, "compiler default size mismatch");
                std::copy(binding.default_words.begin(), binding.default_words.end(), destination.begin());
                return;
            }
            auto input = resolve(uniform.operand, inputs, budget);
            if (binding.engine_input) {
                bool found = false;
                for (const auto& engine : inputs.engine) {
                    budget.step();
                    if (engine.input == *binding.engine_input) { input = engine.value; found = true; break; }
                }
                if (!found) fail(missing_input, "required engine input is absent; explicit fallback required");
            }
            const auto& shape = binding.shape;
            const auto count = std::uint64_t{shape.rows} * shape.columns * shape.elements;
            if (count > plan.limits.words) fail(limit, "uniform input word budget exceeded");
            // An engine input is supplied at the engine's width; a vector declared narrower takes its leading components.
            const bool engine_sourced = binding.engine_input
                || std::any_of(uniform.operand.parameters.begin(), uniform.operand.parameters.end(),
                    [](const auto& item) { return item.engine_input.has_value(); });
            if (engine_sourced && shape.rows == 1U && shape.elements == 1U && input.words.size() > count)
                input.words = input.words.first(static_cast<std::size_t>(count));
            check_numeric(input, shape.kind, static_cast<std::size_t>(count), budget);
            const bool column = shape.value_class == assets::EffectValueCategory::column_matrix;
            const auto vectors = column ? shape.columns : shape.rows;
            const auto lanes = column ? shape.rows : shape.columns;
            if (!vectors || lanes > 4U || binding.register_count > std::uint64_t{vectors} * shape.elements)
                fail(descriptor, "uniform packing shape is invalid");
            const std::size_t stride = binding.register_set == assets::EffectRegisterSet::boolean ? 1U : 4U;
            std::fill(destination.begin(), destination.end(), 0U);
            for (std::size_t reg = 0U; reg < binding.register_count; ++reg)
                for (std::size_t lane = 0U; lane < lanes; ++lane) {
                    const auto row = column ? lane : reg % vectors;
                    const auto col = column ? reg % vectors : lane;
                    destination[reg * stride + lane] = input.words[((reg / vectors) * shape.rows + row) * shape.columns + col];
                }
        };
        for (const auto& uniform : plan.uniforms) fill(uniform, output.words);
        for (std::size_t run_index = 0U; run_index < plan.preshaders.size(); ++run_index) {
            const auto& run = plan.preshaders[run_index];
            auto& workspace = output.preshaders[run_index];
            std::fill(workspace.input.begin(), workspace.input.end(), 0.0);
            for (const auto& input : run.inputs) {
                fill(input, output.words);
                if (input.binding.register_set != assets::EffectRegisterSet::floating4) continue;
                for (std::size_t reg = 0U; reg < input.binding.register_count; ++reg)
                    for (std::size_t lane = 0U; lane < 4U; ++lane) {
                        const auto element = (std::size_t{input.binding.first_register} + reg) * 4U + lane;
                        if (element < workspace.input.size())
                            workspace.input[element] = static_cast<double>(std::bit_cast<float>(output.words[input.offset + reg * 4U + lane]));
                    }
            }
            budget.step(run.program.instructions.size());
            auto ran = shader_preshader::evaluate(plan.source, run.program, workspace);
            if (!ran) return ran;
            for (const auto& target : run.targets) {
                budget.step();
                const auto narrowed = static_cast<float>(workspace.output[target.element]);
                if (!std::isfinite(narrowed)) fail(unsupported, "preshader result is not finite; explicit fallback required", run.byte_offset);
                output.words[target.word] = std::bit_cast<std::uint32_t>(narrowed);
            }
        }
        for (std::size_t i = 0U; i < plan.states.size(); ++i) {
            budget.step(); const auto& state = plan.states[i];
            NumericInput input;
            if (const auto& run = state.operand.expression) {
                auto& words = output.state_words[i]; auto& workspace = output.state_expressions[i];
                std::fill(workspace.input.begin(), workspace.input.end(), 0.0);
                for (const auto& source : run->inputs) {
                    fill(source, words);
                    if (source.binding.register_set != assets::EffectRegisterSet::floating4) continue;
                    for (std::size_t reg = 0U; reg < source.binding.register_count; ++reg)
                        for (std::size_t lane = 0U; lane < 4U; ++lane) {
                            const auto element = (std::size_t{source.binding.first_register} + reg) * 4U + lane;
                            if (element < workspace.input.size())
                                workspace.input[element] = static_cast<double>(std::bit_cast<float>(words[source.offset + reg * 4U + lane]));
                        }
                }
                budget.step(run->program.instructions.size());
                auto ran = shader_preshader::evaluate(plan.source, run->program, workspace);
                if (!ran) return ran;
                const auto narrowed = static_cast<float>(workspace.output[run->element]);
                if (!std::isfinite(narrowed)) fail(unsupported, "state expression result is not finite; explicit fallback required", run->byte_offset);
                // The system effect runtime stores the expression's float result in the state as a truncated integer (recorded in
                // preshader_oracle_state_cases.inc); a boolean state is that integer being nonzero.
                if (std::fabs(narrowed) >= 2147483648.0F) fail(unsupported, "state expression result is outside the integer range; explicit fallback required", run->byte_offset);
                const auto truncated = static_cast<std::int32_t>(narrowed);
                output.state_results[i] = state.operand.kind == EffectValueKind::boolean ? (truncated != 0 ? 1U : 0U)
                    : state.operand.kind == EffectValueKind::integer ? std::bit_cast<std::uint32_t>(truncated)
                    : std::bit_cast<std::uint32_t>(narrowed);
                input = {state.operand.kind, std::span<const std::uint32_t>(&output.state_results[i], 1U)};
            } else input = resolve(state.operand, inputs, budget);
            check_numeric(input, state.operand.kind, 1U, budget);
            auto converted = shader_states::convert_scalar(plan.source, state.assignment, input.kind, input.words[0], state.byte_offset);
            if (!converted) return core::Result<void>::failure(converted.error());
            output.states[i] = converted.value();
        }
        output.work = budget.used; output.valid = true;
        return core::Result<void>::success();
    } catch (const Failure& failure) {
        if (failure.code == missing_input) {
            // The Failure type borrows its message, so the composed text goes out as the finished diagnostic.
            const auto named = absent_inputs_message(plan, inputs);
            if (!named.empty()) return core::Result<void>::failure(shader_detail::diagnostic(plan.source, failure.code, named, failure.offset));
        }
        return core::Result<void>::failure(shader_detail::diagnostic(plan.source, failure.code, failure.message, failure.offset));
    }
}
} // namespace eawr::presentation::shader_evaluation
