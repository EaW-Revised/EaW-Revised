#include "eawr/assets/assets.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/animation/land_holster.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../support/check.hpp"
#include "../../support/env.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace eawr;
template<class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
bool near(const presentation::animation::HolsterVector& value, const presentation::animation::HolsterVector& expected) {
    for (std::size_t axis = 0; axis < expected.size(); ++axis)
        if (std::abs(value[axis] - expected[axis]) > 1e-4F) return false;
    return true;
}
} // namespace

// WLAN-20..25 on the installed FoC data: the lightsaber heroes and the Underworld dark side adept.
int main() {
    using namespace presentation::animation;
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) return 77;
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    testing::Checker checks;

    struct Expected {
        const char* name;
        float holstered_y;
        float transition;
        float minimum;
    };
    for (const Expected& expected : {Expected{"Darth_Vader", 4.365F, 0.17F, 15.0F},
             Expected{"Darth_Vader_Expansion", 4.365F, 0.17F, 15.0F}, Expected{"Emperor_Palpatine", -5.835F, 0.17F, 15.0F},
             Expected{"Obi_Wan_Kenobi", 5.8F, 0.17F, 15.0F}, Expected{"Luke_Skywalker_Jedi", -5.1705F, 0.17F, 15.0F},
             Expected{"Yoda", 5.8F, 0.2F, 0.5F}, Expected{"UM05_ADEPTGENERIC", -5.835F, 0.17F, 15.0F}}) {
        const std::string name = expected.name;
        const auto object = loaded.catalog.resolve(name, data::Category::game_object);
        checks.check(static_cast<bool>(object), name + " resolves", std::cerr);
        if (!object) continue;
        const auto type = holster_type(object.value());
        checks.check(type.holster, name + " has HOLSTER_WEAPON", std::cerr);
        checks.check(type.bone == "b_saber", name + " moves b_saber", std::cerr);
        checks.check(near(type.holstered, {0.0F, expected.holstered_y, 0.0F}) && near(type.drawn, {0.0F, 0.0F, 0.0F}),
            name + " translations", std::cerr);
        checks.check(std::abs(type.transition_seconds - expected.transition) < 1e-5F
            && std::abs(type.minimum_drawn_seconds - expected.minimum) < 1e-5F, name + " times", std::cerr);
        checks.check(type.disable_engine_loops, name + " silences its engine loops while holstered", std::cerr);
        // The bone is in the land model, so the setup holsters it.
        const auto model_name = object.value().single_text("Land_Model_Name");
        const auto model = assets::load_model(filesystem, "data/art/models/" + core::to_lower(model_name));
        checks.check(static_cast<bool>(model), name + " land model loads", std::cerr);
        if (model) {
            const bool found = std::any_of(model.value().bones.begin(), model.value().bones.end(),
                [&](const assets::Bone& bone) { return core::iequals(bone.name, type.bone); });
            checks.check(found, name + " model has " + type.bone, std::cerr);
        }
    }
    for (const auto* name : {"Stormtrooper", "Boba_Fett", "Tyber_Zann"}) {
        const auto object = loaded.catalog.resolve(name, data::Category::game_object);
        checks.check(object && !holster_type(object.value()).holster, std::string(name) + " has no HOLSTER_WEAPON", std::cerr);
    }

    // Vader attacks from frame 15 to 300: the blade is out on frame 20 and goes away on frame 750 (300 + 15 s at 30 frames).
    if (const auto object = loaded.catalog.resolve("Darth_Vader", data::Category::game_object)) {
        const auto type = holster_type(object.value());
        HolsterState state(type, true);
        std::vector<HolsterCue> cues;
        for (std::uint64_t tick = 1; tick <= 800; ++tick) {
            const HolsterInputs inputs{tick >= 15 && tick <= 300, false, false, false};
            if (const auto cue = state.service(tick, type, 30, inputs)) cues.push_back(*cue);
            if (tick == 20) checks.check(state.phase() == HolsterPhase::drawn && !state.engine_loops_blocked(), "drawn at 20", std::cerr);
        }
        checks.check(cues == std::vector<HolsterCue>{{15, HolsterCue::Kind::draw, false}, {750, HolsterCue::Kind::holster, true}},
            "Vader draws at 15 and holsters at 750", std::cerr);
        checks.check(state.phase() == HolsterPhase::holstered && state.engine_loops_blocked(), "holstered after", std::cerr);
    }
    return checks.finish();
}
