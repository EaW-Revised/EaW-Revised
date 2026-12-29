# Scripted squadron deployment in campaign space battles

Some carriers use object scripts for the initial complement and for replacements.
The script chooses a type, checks eligibility and issues `Spawn_Unit`. Native
`SPAWN_SQUADRON` launch rules do not supply a missing scripted complement.

Evidence comes from mounted mod data, campaign battle diagnostics in the preview
and synthetic engine tests. The scan is a compatibility measure. The original's name discovery is unverified.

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
