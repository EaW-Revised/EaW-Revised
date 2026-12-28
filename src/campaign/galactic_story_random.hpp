#pragma once

// The random-number side of the galactic story-script host (docs/research/remake-gc-retail-rules.md RGC-190..199): the
// weighted list `DiscreteDistribution`, `GameRandom` and `GameRandom.Free_Random`. One included translation unit
// (galactic_story_scripts.cpp); nothing here is part of a public header.

#include "../script/foc/ai_equations.hpp"
#include "../script/foc/discrete_distribution.hpp"
#include "../script/foc/game_random.hpp"
#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::campaign::story_random {

namespace auth = script::authoritative;
using Number = script::numeric::LuaNumber;

// The module the story scheduler pins and runs in every instance before its script (ScriptScheduler::register_prelude).
inline constexpr std::string_view distribution_module = script::foc::distribution::distribution_module;
inline constexpr std::string_view distribution_source = script::foc::distribution::distribution_source;

// Registers the natives the prelude calls, the prelude itself and GameRandom, GameRandom.Get_Float and
// GameRandom.Free_Random on a story scheduler whose manifest already holds distribution_module. `multiplayer`: RGC-196, Free_Random warns and performs
// the plain GameRandom call on the synchronised stream.
[[nodiscard]] inline core::Result<void> register_story_random(auth::ScriptScheduler& scheduler, bool multiplayer) {
    using namespace script::foc::game_random;
    if (auto added = script::foc::distribution::register_discrete_distribution(scheduler); !added) return added;
    if (auto added = scheduler.register_binding("GameRandom", [](auth::BindingContext& context, const auth::ValueList& arguments) {
            return random_call(context, arguments, false, "GameRandom");
        }); !added) return added;
    if (auto added = scheduler.register_binding("GameRandom.Get_Float", random_float); !added) return added;
    return scheduler.register_free_random([multiplayer](auth::BindingContext& context, const auth::ValueList& arguments) {
        if (multiplayer) {
            context.report(auth::codes::script_warning,
                "GameRandom.Free_Random cannot give non-synchronised numbers from script in multiplayer; using GameRandom");
            return random_call(context, arguments, false, "GameRandom.Free_Random");
        }
        return random_call(context, arguments, true, "GameRandom.Free_Random");
    });
}

} // namespace eawr::campaign::story_random
