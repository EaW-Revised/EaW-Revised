# Should the AI scripts draw from one shared random stream?

Design note (legacy EAWR-2241), 2026-12-28. Accepted by the owner on 2026-12-29 and recorded as
[DEV-67](../behaviour/deviations.md). No code is changed. Line numbers are those of main `58d0b3a49`.

**Answer: no.** A script cannot see the difference, no player can point at it, and sharing the stream between scripts alone
would still not give the original's numbers. The rule GR-01 should stay, as a decided deviation instead of an open gap.
There is one real difference in this area, small and separate: see "Recommendation".

This note rests on reading code and documents and on counting calls in the stock scripts. Nothing was run or measured for it.

## 1. Who draws today

A script's word depends only on the seed, the tick, the script instance and the number of draws that instance made in the
tick (`src/script/authoritative/clock_rng.cpp:62`, set for each service in `scheduler.cpp:372`). So one script never moves
another's numbers, and the worker count cannot matter. In a battle these calls draw from it:

| Call | Where | Draws |
|---|---|---|
| `GameRandom`, `Free_Random`, `GameRandom.Get_Float` | `src/script/foc/plan_bindings.cpp:1132`, `:1174` | one, more after a rejected word; none for equal bounds |
| `FindTarget`, `FindTarget.Reachable_Target` | `plan_bindings.cpp:1021` | one if at least two candidates have a weight and the fraction is not 0 |
| guarding a TaskForce; `Get_Most_Defended_Position` | `plan_bindings.cpp:126`, `:1489` | one; one for each coin |
| `Find_Best_Local_Threat_Center` | `src/script/foc/tactical_ai_bindings.cpp:764` | two for each start point |
| `Sample` of a weighted list | `src/script/foc/discrete_distribution.hpp:120` | one |

**Skirmish (space).** One tick runs in this order (`src/script/authoritative/tactical_bridge.cpp:389`, `:409`, `:428`):

1. The world step. Due object scripts run inside it, partitioned (`scheduler.cpp:1750`). Calls that need the finished world
   wait for a serial round after it (`src/script/foc/tactical_ai.cpp:192`).
2. The AI engine, one player after another (`tactical_ai.cpp:580`). Its choices of goal, plan and team use a stream for each
   **player**, not for each script (`src/script/foc/ai_engine.hpp:1592`, GFS-A24).
3. The freestore scripts, alone, in player order (`tactical_ai.cpp:596`).
4. The plan scripts, partitioned (`scheduler.cpp:1549`). Those that asked an evaluator script finish in a serial round, in
   instance order (`tactical_ai.cpp:605`).

On land object scripts run with step 4 (`tactical_ai.cpp:505`). Evaluator scripts have a scheduler of their own, and an
equation's `#` draw is seeded afresh each time (PE-12); neither is in these streams. The
scoring script runs before the world step, also on its own stream (`src/platform/scoring_environment.cpp:81`).

**How often.** Counted in the stock scripts, comments left out:

- The 26 space plans call `GameRandom` **not once** themselves and `FindTarget` at 13 places. The shared library adds
  five more `FindTarget` places and `GameRandom.Get_Float` for a space unit at two places, both a coin for one ability when a hurt unit retreats or keeps its distance.
- The space freestore calls `Reachable_Target` at three places: two in its pass every 20 s, one in its per-unit pass every 2 s.
- Of the 72 object scripts 8 call `GameRandom` and 3 the threat center. Most belong to demonstrations and story missions.

Most ticks should therefore have no script draw at all. The number in a real battle is **not measured**, and mods differ.

**Space battle of a campaign.** The same host and order. The battle's story script joins step 4 as one more instance
(`src/campaign/story_battle.cpp:213`).

**Galaxy.** Not touched by a change for battles, and it should stay so. It has its own schedulers, seeds and saves. GR-01 covers the
galactic AI's scripts too, but those already run in order, player by player (`scheduler.cpp:1317`, GFS-A25). Story scripts have
their own binding (`src/campaign/galactic_story_random.hpp:35`). The galactic AI may run on a thread beside the simulation, and
a stream shared with the story would tie the two together.

## 2. Who else draws in the original's tick

Our documents give this order for a battle (`docs/behaviour/walks/frame-order.md`):

1. Commands (WFO-02), then the scoring script (WFO-05).
2. All objects, the last registered first (WFO-11, WFO-12). Each object does its movement, targeting and weapons that belong to
   it, then its abilities, then **its Lua script**, then its hardpoints (WFO-15 to WFO-23). Scan times, first service times and the first
   offset of an object script are known to be synchronized draws (FS-09, FS-11, WFO-22).
3. The players in ascending order. Each does its AI, then its build queue (WFO-31). Inside the AI: perception, goals, plans,
   execution with the freestore, learning (FC-76, FD-86).
4. The global game scripts, then the story (WFO-32).

**Not known:** how many draws each of these steps takes; the order inside a step where the rows above do not give it; and
what a failed script call has consumed. The AI engine's own choices (goal, plan, start team, target) are in this stream too, in
the galaxy as in battle (AI-53). Only the `#` draw of an equation has a stream of its own, reseeded for each evaluation (PE-12).

**Our battle has no such stream to join.** Combat draws are keyed by unit, frame and purpose (`src/sim/tactical/combat.cpp:442`),
at about 45 places, many in partitioned phases. The world's one running stream serves only losses in a retreat
and survivors (`session_step_commands.cpp:92`, `session_destruction_survivors.cpp:163`). "The shared stream" could therefore
only mean "shared among scripts". The original's order is also out of reach, since our phases differ from it by design (WFO-11, WFO-14).

## 3. Three ways to share it

All three give the same result on 1, 2, 4 and 8 workers if built correctly. For all three:

- **A script** sees numbers of the same distribution. It cannot tell which stream they came from.
- **A save** needs the stream's position (a single number), and so does the script state hash. Today each instance saves its own
  count (`src/script/authoritative/persistence.cpp:242`). A player who joins gets the position with the saved state.
- **A replay** needs nothing: it carries the AI's commands and does not run the scripts (`docs/replay-format.md:161`).
- **In multiplayer** one wrong extra draw on one machine shifts every later script draw. Today it stays in one script and one tick,
  which also makes the fault easier to find.

| | A. Draw only in the ordered phase | B. Suspend the draw, answer it in the serial round | C. Reserve positions in instance order |
|---|---|---|---|
| How | Every script that may draw runs alone, like the freestores | The thread stops at its first draw. The serial round answers it and finishes that script, as `EvaluatePerception` does (legacy EAWR-10229) | Before the partitioned phase each due script gets a block of positions |
| Cost of a tick | All plan and object Lua on one thread | Only scripts that draw. But `FindTarget` draws last: it is either scored alone as a whole, or scored twice | Almost nothing |
| What can go wrong | We cannot know beforehand who draws, so it means all. The object turn refuses this option today (`scheduler.cpp:1660`) | A call inside `pcall`, a metamethod, a callback or outside a thread cannot stop (`src/script/authoritative/bindings.cpp`, `eligible`). It would need a second rule | The number of draws is not known beforehand. A full block needs a fallback; unused positions are skipped |
| Is it the shared stream? | Among scripts, in our order | Among scripts, in our order | In name only: a block for each script is what we have now under another key |

The costs are judged from the code, not measured. In the M2 battle the whole Lua service stays under 1 ms at p99
(`foc-tactical-ai.md`, "Cost"); a heavy mod can be far above that.

If it must be done, B is the least bad, with `FindTarget` split so that only its last step, the draw, is serial.

## 4. What would change

- **Replays:** none of the recorded ones, so the 76-replay comparison should not move. (The issue expects
  all AI replays to change; that holds only if combat draws moved too.) A new live battle with the same seed would play out differently.
- **Tests:** `foc_ai_contract_bindings_tests.cpp`, `foc_ai_contract_objects_tests.cpp` and `lua_scheduler_tests.cpp` compute the expected
  words from the instance's stream and need new expectations. Every test that plays a live AI battle from a fixed seed (the burn,
  schedule and soak tests) must be checked again.
- **Save:** yes, the script save needs a new version, and MM would give the number. Older battle saves would be refused or need a rule.
- **Would a player notice?** To measure it, play at least 100 seeds with each variant (`foc_soak_tests`, `docs/nightly-soak.md`), and
  the unchanged game again with 100 **other** seeds. Compare winner, length, first attack order and plan starts per goal (the
  last two from the AI journal). Only a difference clearly larger than that between the two unchanged runs counts. The
  staggered schedule, measured on ten seeds, made the battles drift apart, yet gave 241 against 238 plan starts and 218
  attack orders in both (`foc-tactical-ai.md`, fidelity list). I expect no more here.

## 5. Recommendation

**Leave the stream as it is.** The original's numbers stay unreachable while combat, phases and draw order differ. The price
would be a new save version, more Lua on one thread, a harder search for desyncs and a round of rechecked tests.

Come back to this only if a measurement against the original shows a difference in how often the AI makes a choice. Even then
look at the ranges and weights first; a stream changes neither.

Proposed instead, each small:

1. In GR-01 and the fidelity list of `foc-tactical-ai.md`, call it a decided deviation and point here. That settles the question (legacy EAWR-2241).
2. Give `GameRandom()` without arguments its right range in every script host, as a ticket of its own. Ours is wrong,
   the original 0 to 32766 (RGC-198's cut). Our story and scoring scripts
   answered 0 to 32767, one value too many, and the battle and AI scripts 0 to 65535
   (`plan_bindings.cpp:1134`). One ticket fixes all of them (legacy EAWR-13455).
   **This one a script can see.** No stock script makes the call, a mod may. It needs no save version.
3. Settled: AI-53 is right; the evidence sentence of RGC-194 is corrected in this PR.
