#include "../../support/check.hpp"
#include "shader_adapter.hpp"
#include "eawr/presentation/lighting/lighting.hpp"

#include <array>
#include <cmath>

int main() {
    using namespace eawr::presentation::godot_backend;
    using eawr::testing::require;
    namespace lighting = eawr::presentation::lighting;
    const auto near = [](float a, float b) { return std::abs(a - b) < 1e-5F; };
    SphChannelMatrix constant;
    constant.columns[3][3] = 0.3F;
    SphChannelMatrix cross;
    cross.columns[0][3] = cross.columns[3][0] = 0.2F;
    for (const float x : {-1.0F, 1.0F}) {
        require(near(evaluate_quadratic(constant, {x, 0, 0, 1}), 0.3F)
                && near(evaluate_quadratic(cross, {x, 0, 0, 1}), x * 0.4F),
                "MeshGloss 1: retain both symmetric entries and negative irradiance");
    }

    const auto& raw = lighting::hemisphere_light_direction;
    const float length = std::hypot(raw[0], raw[1], raw[2]);
    const std::array light{raw[0] / length, raw[1] / length, raw[2] / length};
    const auto [x, y, z] = light;
    const float xy = std::hypot(x, y);
    constexpr std::array ambient{0.08F, 0.08F, 0.10F};
    constexpr std::array facing{2.08F, 1.96F, 1.82F};
    constexpr std::array side{1.08F, 1.02F, 0.96F};
    for (std::size_t i = 0; i < ambient.size(); ++i) {
        const auto matrix = meshgloss_hemisphere_matrix(ambient[i], lighting::hemisphere_directional[i], light);
        require(near(evaluate_quadratic(matrix, {x, y, z, 1}), facing[i])
                && near(evaluate_quadratic(matrix, {y / xy, -x / xy, 0, 1}), side[i])
                && near(evaluate_quadratic(matrix, {-x, -y, -z, 1}), ambient[i]),
                "MeshGloss 2: hemisphere irradiance before vertex colour saturation");
    }
}
