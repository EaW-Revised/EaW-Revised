#pragma once

// The FoC tactical AI of a live M2 battle (#79) as LiveSession::Options::scripts. Opaque: the
// view that starts the session names no session or script type (UI-07).

#include "eawr/core/result.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs_fwd.hpp"

#include <memory>
#include <vector>

namespace eawr::script::foc { struct AiJournal; }
namespace eawr::skirmish { struct LandStart; struct LandStartInputs; }

namespace eawr::platform {
class BattleScoring;

struct LiveAi {
    std::shared_ptr<const LiveScripts> scripts;
    std::vector<sim::tactical::PlayerId> players; // the players the AI commands
    std::vector<core::Diagnostic> load_notes; // SOS-46: frozen optional object-root warnings
};

// The retail freestore of each non-human lobby player (skirmish::ai_setup) and, in a battle that outlives a departure, of
// each human one for when its human leaves (skirmish::prepare_departure_ai), its Lua files read
// from the mounted FoC view (skirmish::ai_modules).
// The optional journal observes the same production host; normal callers leave it null.
[[nodiscard]] core::Result<LiveAi> live_ai(const skirmish::SkirmishStart& start, const skirmish::StartInputs& inputs,
    const units::UnitTables& tables, const vfs::Vfs& files,
    std::shared_ptr<const BattleScoring> scoring = {},
    std::shared_ptr<script::foc::AiJournal> journal = {}, bool trace_proposals = false);

// Checks the save's section versions, then the mounted AI closure, before replacing an existing battle with a save.
[[nodiscard]] core::Result<void> validate_live_ai_save(const skirmish::SkirmishStart& start,
    const skirmish::StartInputs& inputs, const units::UnitTables& tables, const vfs::Vfs& files,
    std::span<const std::uint8_t> bytes);

// #3207 G1-b: the same for a land start (skirmish::land_ai_setup). The scripted session wraps the land
// TacticalSession exactly as it wraps a space one; land stays behind EAWR_ENABLE_LAND_SKIRMISH in the viewer.
[[nodiscard]] core::Result<LiveAi> live_land_ai(const skirmish::LandStart& start, const skirmish::LandStartInputs& inputs,
    const units::UnitTables& tables, const vfs::Vfs& files,
    std::shared_ptr<const BattleScoring> scoring = {},
    std::shared_ptr<script::foc::AiJournal> journal = {}, bool trace_proposals = false);

} // namespace eawr::platform
