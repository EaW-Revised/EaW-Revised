#pragma once

#include "eawr/core/result.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/tactical/snapshot.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::script::authoritative {

// FD-71/72: an owned scoring instance, visited on the simulation thread before
// mode work. Absence means no gate write; a retained hold survives that visit.
// A campaign owner may supply its retained instance and synchronization clock.
class TacticalScoring {
public:
    virtual ~TacticalScoring() = default;
    [[nodiscard]] virtual core::Result<std::optional<bool>> visit(
        const sim::tactical::TacticalSnapshot&) = 0;
    [[nodiscard]] virtual core::Result<std::string> save() = 0;
    [[nodiscard]] virtual core::Result<void> load(std::string_view) = 0;
    // L-55: one GlobalValue registry per game. The owner of the battle's registry hands the scorer its reader once,
    // before the first visit; from then on the scorer keeps no registry of its own: it reads the owner's and stages
    // its writes (global_value_command, in service order) for the owner to commit after each visit. The answer is the
    // registry the scorer built before it was shared (its start events), as writes in key order; a restore drops it.
    // A scorer belongs to one battle: a second call is refused and leaves the first owner's registry in place.
    [[nodiscard]] virtual core::Result<std::vector<ScriptCommand>> share_globals(GlobalValueReader) {
        return core::Result<std::vector<ScriptCommand>>::success({});
    }
    // The writes staged since the last call, in service order; empty for a scorer that was never shared.
    [[nodiscard]] virtual std::vector<ScriptCommand> take_global_writes() { return {}; }
    // FogOfWar.Reveal_All(player) asked by the scoring script since the last call, ascending player, each once: the
    // owner issues one reveal-all battle command per player, as it does for the same call of an AI script.
    [[nodiscard]] virtual std::vector<sim::tactical::PlayerId> take_reveals() { return {}; }
    // What the scoring script reported (script warnings, errors, missing host API) since the last call. The session goes on;
    // the owner forwards these into its own script report, as it does for every other script of the battle.
    [[nodiscard]] virtual std::vector<ScriptDiagnostic> take_diagnostics() { return {}; }
};

} // namespace eawr::script::authoritative
