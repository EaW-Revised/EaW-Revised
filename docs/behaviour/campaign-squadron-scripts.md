# Scripted squadron deployment in campaign space battles

Some carriers use object scripts for the initial complement and for replacements.
The script chooses a type, checks eligibility and issues `Spawn_Unit`. Native
`SPAWN_SQUADRON` launch rules do not supply a missing scripted complement.

Evidence comes from mounted mod data, campaign battle diagnostics in the preview
and synthetic engine tests. The following are compatibility rules for this engine.
Exact retail scheduling and the retail result of a human player's bay query in
these scripts are unverified.

## CSQ-01. Loadout names

A script can read a squadron name from a separate Lua table or add a size suffix
before calling `Find_Object_Type`. The normal same-module scan misses both cases.
If a space campaign module calls both a dynamic type lookup and `Spawn_Unit`, the
campaign scan also considers declared `Squadron` names found as whole short
strings across mounted tactical modules. A name may combine such a string and
an underscore suffix found in a dynamic spawning module. The scan collects
possible names without executing Lua. The ordinary closure keeps its
order. Extra types still require successful battle admission and are lookup-only.
The same scan runs for standalone campaign replays. See SSU-09.

Test a direct loadout entry, a size variant, a group and an ordinary fleet type.
Exclude an unauthored suffix, a non-squadron, a commented name, a story-only name
and a data table without a spawning module. Check that skirmish still uses the
existing same-module scan.

## CSQ-02. Campaign parent

To choose a regional loadout an object thread can ask its retained campaign
parent one or more questions. Suspend before touching the parent. In the same
turn's ordered round, run the normal `Evaluate_In_Galactic_Context` binding with
the original player and equation. Missing parent data still yields no value.
Calls that cannot suspend retain the object-turn guard. See WGA-80 and SOS-48.

Test two queries followed by a same-turn action. A protected call must never
reach the parent or commit the action.

## CSQ-03. A human carrier's own bay

Some scripts test their own fighter bay before scheduling launches. In a campaign
space battle, an object owned by a human without AI can evaluate a defined
equation whose sole lookup reads the object's own fighter bay health. The
equation must use a constant bay type and no random operation. The completed
view and the usual PE-38 evaluator supply the health. This limited exception to
SOS-48 requires neither a tactical AI controller nor an AI target registration.
It creates no AI, orders or craft. The script still decides whether to launch.

Test identical equations on a ship with a bay and one without. Check that a
different no-AI query and a query about the other ship still end their scripts.
Compare results across worker counts.
