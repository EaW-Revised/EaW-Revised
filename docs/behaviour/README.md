# Behaviour notes

These notes record format and runtime semantics used by the implementation. A rule describes its stated scope only; an explicit unknown is not a compatibility claim. Source material and test progress belong outside this directory.

## Evidence trust

For new facts, state the trust level or use the equivalent existing evidence wording:

- **Confirmed**: observed in a retail or debug-build capture or Lua debugger, or stated by the game's own strings or XML. A data value confirms that value, not an untraced runtime consumer.
- **Strong**: read from debug-build code paths but not yet observed in a capture; existing wording includes “verified (debug build)” and a “confirmed” verdict based on a debug-build code read. Cite the opaque evidence ID where available.
- **Weak**: inferred from neighbouring code, naming or similarity; existing wording includes “inference”.
- **Hearsay**: an old note or community claim; do not implement a behaviour on this alone.

Per-document Source tags map as follows: “data” is Confirmed for the value itself, “debug build” is Strong for a code read, “recording” and “capture” are Confirmed for what they show, and “inference” is Weak. Other tags, including “research”, need their underlying evidence and scope examined before assigning a level.

“Not verified”, “unverified” and “capture needed” identify a gap, not a trust level by themselves; an evidence ID identifies a source, so its source and scope determine the level. A behaviour change built on a Weak or Hearsay fact names the capture that would confirm it, or files an owner-capture. Keep evidence IDs opaque and follow the [clean-room rules](../clean-room.md).

## Formats and runtime

- [Deliberate deviations](deviations.md): where the remake intentionally differs from the original, with evidence level and owner decision
- [Asset-name resolution](asset-name-resolution.md): how an authored texture, model, sound or movie name becomes a file (extension retry, model suffix, case), the one shared resolver rule and its named deviations
- [A refused animation or model never aborts a start](asset-degrade.md): ASD-01, the start-path sites that keep the object, play no clip and publish one load note
- [Texture parameters a material leaves unset](unset-material-textures.md): UMT-01 to UMT-04, the null texture the original binds and the texel a ps_1_x or ps_2_0 stage reads from it (legacy EAWR-9684)
- [A unit type is never refused for a value this build does not model](unit-type-content-policy.md): SKP-01 to SKP-17, the combat and ability parts a lenient load clamps, drops or ignores while the type stays
- [Galactic frame service schedule](galactic-frame-service-schedule.md): galactic order, cadence, same-frame dependencies and synthetic frame cases; qualified arrival/control and tactical-return probes
- [Galactic AI frame service schedule](gc-ai-frame-schedule.md): six-system timing, retained-galaxy perception, budget producers and action-admission qualifications for S4
- [XML registry](xml-registry-edge-cases.md), with [retail admission](xml-registry-retail-addendum.md) and [file-service limits](xml-registry-file-service-addendum.md)
- [PGLua chunks](pglua-chunks.md), [Lua host](lua-script-model.md), and [declaration index](lua-api-declarations.md)
- [Tactical logical tick rate](tactical-tick-rate.md): 30 frames per second pinned from the debug build (TR-01); independent retail cadence measurement remains open (TR-U1)
- [Land pathfinding](land-pathfinding.md): the cell search over the land terrain and occupancy grids (footprint and width admission, giant detour limit, sliced work, admission throttle, checkpoints), with the deviations from the original rectangle search
- [Frame service schedule](frame-service-schedule.md): command ties, modifier/countdown endpoints, creation and removal boundaries, ship/weapon scan gates, combat timer resets, and rate/recharge/fog/repair, hazard/contact and capture dependencies; TIE first/second-pulse refusal and muzzle advance; waypoint arrival/repeat timing and formation ownership (timing changes after M2 sign-off; captured-pad regression and HUD waypoint seams marked separately)
- [Tactical time controls](tactical-time-controls.md): pause, fast forward and the game-speed steps (pause and speed controls); [battle end](battle-end.md): the win/lose message and the end 7 s after the outcome (victory display and battle-end delay)
- [Space targeting](space-targeting.md), [space weapon fire, ship-level target choice and attack orders](space-weapon-fire.md), [space sensor visibility and query order](space-visibility.md), [hull and hardpoint damage, loss, death and repair](space-hardpoints.md), [projectiles, damage types, shields and regeneration](space-damage.md), [ship movement: move, turn in place and stop](space-movement.md), [orders: attacking out of range, attack-move and guard](space-orders.md), [unit abilities: power modes, timers and multipliers](space-abilities.md), [fixed-force victory and defeat](space-victory.md) and [fighter deaths: explode or spin away](space-fighter-deaths.md) (fighter death outcomes)
- [GC co-op mate colours](gc-coop-colours.md): the PROVISIONAL `Coop_Player_Colours` Factions.xml list (legacy EAWR-8359) and the shade default (legacy EAWR-8355)
- [FoC tactical space AI](foc-tactical-ai.md): architecture, the selected XML and Lua, and the tactical AI host function subset
- [Space tactical super weapon: debug-build walk answers](space-tactical-superweapon-walks.md): the Death Star planet default, facing, target-prop destruction, battle-end cues and the switch button
- [Debug-build audit](debug-build-audit.md): per-claim verdicts of the simulation, Lua, AI, registry, camera and river notes against the FoC debug build (debug-build behaviour audit)
- [Retail console commands](retail-console-commands.md): RCC-001 to RCC-159, every command of the FoC debug build's console (arguments, mode, observable behaviour) and its status in our console; RCC-M01 to RCC-M08, how the console matches and runs a line
- [Loader numeric strictness, galactic tags](loader-strictness-galactic.md): retail parse rules per parser type and where our GC loaders reject values retail accepts (legacy EAWR-4994)
- [Loader numeric strictness, land tags](loader-strictness-land.md): how the land loader and content adapter read and apply every value retail accepts (legacy EAWR-4994)
- [Land ground layers](land-ground-layers.md): which textures a ground cell shows, their order and weights, and hard-edged ones
- [Land ground relief](land-ground-relief.md): the relief textures and the sun's highlight of the ground
- [Land sky dome](land-sky-dome.md): cloud fade, light and scroll of the land sky
- [TED environments](p1-effective-environment.md) and [terrain-water selection](terrainwater-technique-selection.md)
- [Tactical story cinematic camera, screen fades and environment calls](tactical-story-cinematic.md): the Lua key calls, the return to the player's camera, the fades and the environment calls of a battle script, all presentation only
- [Tactical camera input](tactical-camera-input.md) and [battle selection, orders and the tactical overview](foc-battle-selection.md) (battle camera, selection and orders)
- [Tactical camera tether](tactical-camera-tether.md) (the follow-a-unit camera, TT-1..TT-13, and what a unit card double click does)
- [Battle UI in the world: selection circles, bars, squadron icons, hardpoint reticles](foc-battle-world-ui.md) (battle world UI and squadron selection)
- [Skirmish battle loading screen](loading-screen.md): the load dialog's content from the game data, the bar that follows the battle's preparation and the Begin that starts it
- [Front end shell](front-end-shell.md): the main menu, single-player and multiplayer menus built from the dialog data, the navigation between them and the setup and settings screens, the menu music and button sounds

## Subsystem walks

- [Squadrons](walks/squadrons.md): the fighter and bomber squadron per frame, in FoC's evaluation order, with the gaps against the remake (walk 1)
- [Capital-ship combat](walks/capital-combat.md): capital ships, frigates and corvettes in combat per frame (targeting, shields, hull, hardpoints, damage routing, death), in FoC's evaluation order, with the gaps against the remake (walk 2)
- [Weapons and projectiles](walks/weapons.md): a weapon hardpoint, a unit's own weapon and their projectiles per frame, in FoC's evaluation order, with the gaps against the remake (walk 3)
- [Fighter dogfight and time to kill](walks/dogfight.md): the fighter-versus-fighter loop end to end (acquisition, cells and chases, the targeting state that permits fire, the shot, hit and damage), measured against the S-97/S-98 recordings, with the ranked divergences behind the fighter time-to-kill gap
- [Ship movement](walks/movement.md): a ship's locomotor, its order's formation and its turn toward a target per frame, in FoC's evaluation order, with the gaps against the remake (walk 4)
- [GameConstants absent-tag values](walks/game-constants-defaults.md): what retail uses when a mod omits a space-motion GameConstants tag (initial value kept, no refusal), per tag against the remake's stock fallbacks (finding F1 of the 2026-11-30 hardcode sweep)
- [Skirmish production](walks/production.md): credits and income, the build queues, the population cap, reinforcements and the station's upgrades and level-up in a space skirmish, in FoC's evaluation order, with the gaps against the remake (walk 5)
- [Tactical AI](walks/tactical-ai.md): the computer player's tactical decisions in a space battle (goals, plans, TaskForces, the unit-level AI service, damage tracking and the flee response, difficulty), in FoC's evaluation order, with the gaps against the remake (walk 6)
- [Skirmish AI economy](skirmish-ai-economy.md): live goal inputs, production selection, reinforcement commands, station level-up and scripted cash drops
- [Space abilities](walks/abilities.md): every ability of the M2 space units (switching, the expiration and recharge countdown, autofire and the AI's use, the ion shot, `HUNT`, the interactions), in FoC's evaluation order, with the gaps against the remake and the finding from the MC80 shield-boost duration verification (legacy EAWR-670) (walk 7)
- [Sensors, selection and battle UI](walks/sensors-ui.md): sensors and fog, picking and selection, and the battle UI rules (icons, bars, grids) per frame, in FoC's evaluation order, with the gaps against the remake (walk 8)
- [Space heroes and unique units](walks/heroes.md): skirmish roster, carried identities, command bonuses, hero abilities and UI, death and build limits, with sourced rules and implementation gaps (walk 11)
- [Space build pads and pad structures](walks/build-pads.md): capture, damageable construction children, mining income and upgrades, merchant production, destruction/rebuilding, selling and UI/AI interfaces, with sourced rules and implementation gaps (walk 12)
- [Projectile blast-area damage and SPECIAL hardpoints](walks/area-damage.md): detonation triggers, recipients, falloff and hardpoint shares, all stock blast payloads, ordinary and charged SPECIAL guns, and BARRAGE/manual-cannon interfaces (walk 16)

## Presentation

- [Shader translation](shader-translation.md) and [MeshGloss](meshgloss-programmable.md)
- [Unit animation](unit-animation.md): the clip FoC plays for each tactical state, death clones and the clip naming rule (tactical unit animation)
- [Unit cards in the tactical command bar](foc-unit-cards.md): card grouping, stacking, bars and card clicks (selected-unit command-bar cards)
- [Battle mouse pointers](foc-cursors.md): install art, animation, hot spots and input-state priority
- [Vegetation effects](vegetation-effects.md) (Tree.fx, Grass.fx)
- [Sky dome effect](skydome-effect.md) (Skydome.fx: SKD-01 to SKD-07, base and cloud layer, light, scroll)
- [Nebula effect](nebula-effect.md) (Nebula.fx: NBE-01 to NBE-07, wave, rim, scroll; on skies and on land objects)
- [Checked versions of an effect file](checked-effects.md): CEV-01 to CEV-09, how a version is recognised by its content, the table, how a version is checked, and what draws the others
- [Stock effects that stay undrawn](undrawn-effects.md): UDE-01 to UDE-04, why map markers, collision meshes and the light visualiser are left out, and what is unknown
- [Merged decorations](batch-mesh-light.md) (BML-01 to BML-07: which map objects the original merges at load and in which groups, the light on them, their place in the drawing order, grass on slopes)
- [Terrain mesh effects](terrain-mesh-effects.md) (TerrainMeshBump.fx, TerrainMeshGloss.fx: land rocks, mountains and city paving)
- [Land fog of war: drawing](land-fog-of-war-draw.md) (what it darkens, and the order of a land frame)
- [Open water, ice and lava on land maps](land-water-draw.md) (LWD-01 to LWD-26: mesh, soft shore, waves, colour, mirror and below pictures, holes, sky cube)
- [Map cloud layer](map-cloud-layer.md) (the moving cloud shadows of land maps: which effects read them and how)
- [Land ground marks](land-ground-marks.md) (scorch marks, walker footprints, vehicle tracks and infantry footprints: LGM-01 to LGM-16, what lays them, how they fade)
- [Lens flare of the sun](sun-lens-flare.md) (LFL-01 to LFL-09: the list, the texture, where the parts stand, how strong, what covers it)
- [MeshAdditive shader and reference billboard](meshadditive-sun-billboard.md), with [retail mode-7 placement](meshadditive-sun-mode7-retail.md)
- [Map effect admission](map-effect-admission.md), [mesh emission](particle-mesh-emission.md), [parent lifecycle](particle-parent-lifecycle.md), [attachment visibility](particle-attachment-visibility.md), and [system detach](particle-system-detach.md)

[TEMPLATE.md](TEMPLATE.md) gives the format for a new note. Lua declaration inventory entries establish presence in the stated scan scope; they do not establish signatures or prove absence from the engine.
