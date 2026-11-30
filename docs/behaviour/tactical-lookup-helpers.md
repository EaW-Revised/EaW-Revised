# Player.Is_Neutral and EvaluateTypeList in battle scripts

Two small helpers the tactical script host did not register, so the first call raised a script error and retired the calling script
(legacy EAWR-8641). `Player.Give_Random_Sliceable_Tech` is not covered here: it changes the player's tech state and moved to the sim-visible batch.

## Rules

| ID | Rule | Evidence |
|---|---|---|
| OPC-C1 | `player.Is_Neutral()` answers whether the player's faction is a neutral faction (the faction's authored neutral flag, FH-20). A player the battle does not know answers false, as `Is_Human` does (**unverified**: the debug build was not read for an unknown player; the galactic host answers a script error for an unregistered player instead, GA-10, so the two hosts differ here until a debug-build read settles it). It changes no state. | stock AI plan scripts (the flag, compared with `false`); the flag is the one `Is_Enemy` already reads; unknown-player answer **unverified** |
| OPC-C2 | `EvaluateTypeList(player, AI target, weighted type list)` answers, in the original, a table with one Boolean per list entry: the perception system's enemy-units bitfield at the target, for the entry's type or category. Its checks: a parameter count other than three is a script error; a first parameter that is not a player is a script error; a second parameter that is not an AI target answers nothing and raises nothing; an AI target whose object is gone is a script error; a third parameter that is not a weighted type list is a script error. | debug build (the call's argument checks and its tactical evaluation: a perception context with the target, the type and category parameters of the list, the enemy-units bitfield token) |
| OPC-C3 | **Remake behaviour.** The weighted type lists of this host are opaque (`Parse` keeps no entries) and the perception bitfield is not hosted. After the OPC-C2 checks the call records an unsupported-API diagnostic and answers nil, which the stock hero-plan weight function reads as a weight of zero, instead of retiring the script. No simulation state is read or written. | project rule; deviation on the fidelity list (the Open section below and the tactical AI behaviour note's fidelity list). The diagnostic is noted on every call; only more than 1,024 notes staged in one service window (the diagnostics quota) would fault the script, which a plan that polls the call once per service does not reach. |

## Open (fidelity list)

- Real list entries and the enemy-units bitfield, with the hero plan attachment that is their only consumer (its scripts are metadata only today).
- `Give_Random_Sliceable_Tech` (grants a random slicer-unlockable type or a tech level to the player: simulation state) is part of the sim-visible batch.
