#pragma once

// DC-5 #8378: the campaign executor of the debug verbs whose route is campaign_effect (money 202, spawn 203, kill 204,
// tech 205). The console encodes an envelope; the session gates and latches it at the agreed tick on every peer; this
// executor applies it through the same trusted writers the story rewards use:
//   money  add_credits, journaled here (native effect 24, op 1)
//   spawn  one direct placement per object (place_due_hero), each journaled here first (native effect 24, op 2)
//   kill   the scripted world removal (despawn_script_object), which journals itself (native effect 23)
//   tech   the story technology write (set_technology, maximum raised to the target), which journals itself (native effect 12)
// A replayed step never calls the executor: the journal carries the effects and the kind-24 replayer applies them.

#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/core/result.hpp"
#include "eawr/sim/galactic/session.hpp"


namespace eawr::campaign {

// How `spawn` creates objects. `stage` is a dry run asked before each object is journaled: it builds the placement on the
// live world without writing anything and reports whether it would make a primary object (a failure is the builder's
// refusal); a refusal or no object refuses the command with nothing written. `place` then creates the object at the
// planet's orbit for the player and reports whether a primary object was made. On replay only `place` runs, from the
// journal, and a no-object result is accepted there exactly as live accepted it.
struct DebugCreation {
    std::function<core::Result<bool>(const sim::galactic::GalacticSession&,
        const sim::galactic::GalacticSession::NativeProductionRequest&)> stage;
    std::function<core::Result<bool>(sim::galactic::GalacticSession&,
        const sim::galactic::GalacticSession::NativeProductionRequest&, const sim::PartitionExecutor&)> place;
};

// Binds the executor (GameSession::set_debug_verbs) and the kind-24 replayer on this session. An empty `creation` refuses
// `spawn` by name; the other verbs need nothing more.
[[nodiscard]] core::Result<void> bind_debug_console_verbs(GameSession&, DebugCreation creation = {});
// The stock binding: creation from the campaign plan's original types (the story rewards' direct placement).
[[nodiscard]] core::Result<void> bind_stock_debug_console_verbs(GameSession&, const CampaignSetupPlan&);

} // namespace eawr::campaign
