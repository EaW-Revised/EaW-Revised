#include "eawr/presentation/lighting/effect_inputs.hpp"

#include <algorithm>
#include <cstddef>

namespace eawr::presentation::lighting {

bool effect_takes_input(const assets::EffectView& effect, const std::span<const std::string_view> semantics) {
    const auto takes = [&](const std::span<const assets::EffectConstant> constants) {
        return std::any_of(constants.begin(), constants.end(), [&](const assets::EffectConstant& constant) {
            if (!constant.parameter || *constant.parameter >= effect.parameters.size()) return false;
            const std::size_t value = effect.parameters[*constant.parameter].value;
            if (value >= effect.values.size() || effect.values[value].type >= effect.types.size()) return false;
            const std::string_view semantic = effect.types[effect.values[value].type].semantic;
            return std::find(semantics.begin(), semantics.end(), semantic) != semantics.end();
        });
    };
    return std::any_of(effect.programs.begin(), effect.programs.end(), [&](const assets::EffectProgram& program) {
        return takes(program.constants)
            || std::any_of(program.preshaders.begin(), program.preshaders.end(),
                [&](const assets::EffectExpression& expression) { return takes(expression.inputs); });
    });
}

} // namespace eawr::presentation::lighting
