# Damage stages and empty build pads

How the model and the effects of a building, a turret, a vehicle or a defence satellite follow its health, in land and in space
battles. Presentation only: no simulation state, hash or save format depends on these rules.

| ID | Rule | Evidence | Ours |
|---|---|---|---|
| WBS-01 | `Land_Damage_Thresholds` (health fractions) and `Land_Damage_Alternates` (model alternate numbers) pair by position. `Land_Damage_SFX` names one sound event per alternate, `null` for none. All three are read from the effective object. | data; debug build | `load_damage_stages` |
| WBS-02 | A type without thresholds never changes its alternate, so it keeps the one the model loads with (0). There is no built-in threshold list. | debug build | same |
| WBS-03 | The shown alternate is that of the last listed threshold at or above the current health fraction, and 0 when no threshold is. The model's highest alternate is counted over all its meshes and effect attachments: turrets and most vehicles author their stages as effects alone. An index above it, or any index on a model without alternates, changes nothing and plays nothing. It is evaluated after damage, after every kind of repair or healing, when the object starts dying and when the battle's objects are placed. | debug build; rig capture | `ui::damage_alternate`, `ui::admitted_alternate`, `scene::highest_alternate`, every presented frame |
| WBS-04 | The build-pad types author one threshold, 1, with alternate 3. A pad therefore shows its building's destroyed model while it is empty: before the first construction, and again after the building on it is destroyed. A finished building hides the pad (WBP-35). A slot known from the start (`Initial_State_Visible_Under_FOW`) stands in the fog as the destroyed model too, without its fire and smoke. | data; debug build; rig capture | a pad without a hull counts as whole |
| WBS-05 | Model meshes and effect attachments with an `_ALT<n>` suffix show only for alternate n. The models author fire, smoke, electrical damage and explosions this way, and buildings the blinking lights of stages 0, 1 and 2. | data (model files); rig capture | meshes and emitters follow the shown alternate; effects a stage hides drain. In space the effects without a suffix run too |
| WBS-06 | A change of the alternate starts that alternate's `Land_Damage_SFX` event on the object, whether health fell or rose (rig sound recording: also on the repair from stage 2 to 1). The stock list names a grenade detonation for alternates 1 and 2. | data; debug build | `BattleAudio::damage_stage_cues` |
| WBS-07 | An effect attachment can be marked to stay hidden when the alternate falls. The stock buildings mark their fire, smoke, electrical damage and explosion effects. It shows when damage raises the alternate to its number, not when repair lowers it. A construction child hides every marked effect from its first update. | debug build; data (model files); rig capture (repair) | `ui::alternate_effect_held` |

Objects drawn from the map itself, on a still map and as scenery in a battle, show the effects of alternate 0 with the
intact meshes (`scene::static_effect_alternate`). In a battle every object with a unit row is drawn by the session
instead, so the rules above change its effects with its damage. Effects of a `_LOD<n>` level follow the mesh detail
(`scene::effect_detail_level`); no scanned model tags an effect that way, and the original was not checked for it. A
construction effect (`p_girder_*`) with a visible bone runs as authored; most have a hidden one.

A construction child follows WBP-17 instead ([build pads](walks/build-pads.md)): its alternate comes from its health by
the model's alternate count, not from these lists.

## Comparison with the original game

Captures of the original on the Naboo land map (debug build, scripted damage, health read around each picture):

- Barracks at 42 % health: light damage model with fire and smoke. After it is destroyed: rubble that still burns and
  smokes a minute later. After its self repair past 66 %: the intact model again, without fire.
- Heavy Vehicle Factory destroyed from full health: rubble without fire.
- Slots nothing was ever built on: the neutral bunker slots show the wrecked model and smoke, the turbolaser tower slot
  is burning rubble.
- The neutral small shield slot, never seen and still neutral: in the fog the destroyed model without fire, out of the fog the
  same model with fire and smoke. Ours keeps the same copy in the fog (FW-25, FW-26) and draws the slot once.
- Command Center brought to 28 % health and repaired back above 33 %: the light damage model (dented dish, lights out)
  without fire or smoke, the WBS-07 case. Ours draws the same model at this stage.
- Barracks held at 20 to 25 % health: the heavy damage model with fire in the same places as ours, one light still blinking.
- Whole Barracks: two lights blink, on the mast and on the right-hand roof.
- Anti-infantry turret and T2-B tank at 50 % health: both trail dark smoke.
- Sounds: a recording of one Barracks has the grenade detonation at the change to stage 1, to stage 2, and back to stage 1
  by repair. Ours plays the same three.
- Rebuild on the destroyed Barracks' slot: scaffolding around the rubble, the model improves with the child's health, no
  fire, and the finished building has its lights.
- A base building repairs itself by several per cent within seconds, so a picture shows the stage of the health at that
  moment, not of the health the damage left.
- Rebel laser satellite in space, on the Coruscant map: no fire when whole, a small fire on the turret at 54 % health, more fire
  and sparks around the body at 27 %. Ours shows the same at the same places.

## Not covered

- The missile and repair satellites have not been compared with a capture; they author effects for stages 1 and 2 as the laser
  satellite does. The tractor beam and sensor satellites author none, so nothing changes on them.
- A damaged construction child plays no `Land_Damage_SFX`.
- A vehicle's effects ride its model origin and bind pose, not a moving bone.
- A finished building's effects without an `_ALT<n>` suffix do not run in a land battle. The original has not been
  compared for them.
- The moment an effect stops has not been compared with a capture.
