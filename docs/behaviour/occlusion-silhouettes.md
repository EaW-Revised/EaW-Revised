# Occlusion silhouettes

A unit hidden behind a model is drawn as a flat, half-transparent silhouette in its owner's colour (legacy EAWR-9822).
The row WGUI-187-S7 of `walks/gc-ui-sensors.md` lists it, and `graphics-features.md` listed it as later M3. Presentation only: nothing
here reaches the simulation, a save or a replay.

Evidence: the debug build (type tag table, type constructor, game-constants constructor and reset routine, the object's
silhouette setup routine and its callers, the shader manager, the setup-phase clone routine) read by a headless
query and saved under the worktree's ignored `out/research/`; the retail effect files `MeshOccludedUnit` and
`RSkinOccludedUnit` (strings and pixel-shader instructions only). The retail capture rows are in the last section.

| Rule | Behaviour | Source |
|---|---|---|
| OS-01 | The per-type tag `Occlusion_Silhouette_Enabled` is an ordinary object-type boolean (AU-82 spellings). A type without the tag does not show a silhouette (default off). In stock data only land units, turrets, heroes and a few structures author it as 1; no space type does, and a space type that did would still show none (OS-10). | debug build: tag table row, type default constructor, type getter |
| OS-02 | The game constant `Occlusion_Silhouettes_Enabled` (GameConstants) is read as a boolean. A game-constants file without it keeps the engine default, on. A unit shows a silhouette only when the type tag AND the constant are on. | debug build: tag table row, constants constructor and reset routine |
| OS-03 | The decision is taken whenever the unit's model is set up or refreshed, when its owner changes, and when a model clone is made for the setup phase. A death-sequence clone and a dead unit never show one: any silhouette pass the model carries is removed. | debug build: the object's silhouette setup routine and its three callers; the setup-phase clone routine |
| OS-04 | The silhouette colour has alpha byte 0x80 for every owner and mode (blend factor 128/255). | debug build: setup routine and clone routine both set it |
| OS-05 | Colour: in a multiplayer mode the owner's lobby player colour (the lobby palette entry of the player's colour index); otherwise the owner faction's resolver colour with the plain flag false (WGUI-187: the ordinary `Color`, or `Player_Color` / `Enemy_Color` under the simplified-colours option or the tutorial). A multiplayer mode is LAN, internet or Steam: a solo game and a skirmish are NOT multiplayer modes, so a skirmish silhouette takes the faction colour. | debug build: the mode predicate (solo and skirmish false; LAN, internet, Steam true) and the setup routine's two branches |
| OS-06 | Mechanism: the model gets one extra render pass per vertex-processing kind (rigid mesh and rigid skin), whose effect is the `Occluded` technique of `MeshOccludedUnit` / `RSkinOccludedUnit`: ordinary vertex transform plus fog, and a pixel stage that outputs the pass colour constant unchanged. The passes are cached per colour and kind, are shared by every model of that colour, and are switched as a whole by one global flag (the rendering toggle console command, and the cinematic camera, BCAM-04). | debug build: shader manager (pass creation, cache, global enable); effect files |
| OS-07 | A model that carries the pass is flagged opaque and non-occluding; the flag is cleared when the pass is removed. Its solid surfaces then move from the opaque phase to a phase of their own right after the silhouettes (FOW-04 in [land-fog-of-war-draw.md](land-fog-of-war-draw.md)), so while silhouettes are drawn the depth holds the ground and the models without the pass only. Units that carry it therefore never hide one another. The segment test of OS-08 skips them too. | debug build: setup routine, phase list, scene segment test |
| OS-08 | The gate. Each frame, before the pass is submitted for a model, the game asks whether the unit can be hidden at all. It takes the ground vertex nearest to the unit's position and its four neighbours (20 units apart). From each it casts a segment, starting 2 units above the vertex and going 256 units towards the camera. The pass is drawn when one of the five meets a triangle of a collidable mesh of a model in the scene. Answers are kept per vertex, so units that stand together share them. | debug build: the pass's own render test, the land mode's answer, the two terrain routines, the scene's segment test, the three constants |
| OS-09 | Which surfaces take part: the pass is added to a model's submeshes of the opaque phase only (the phase its effect file names, S-42 in [shader-translation.md](shader-translation.md)), and only to those with the pass's vertex kind. A see-through surface, such as a unit's shield bubble, never gets one. | debug build: the mesh submit routine and the pass's phase mask; effect files |
| OS-10 | What opens the gate. **Buildings, props and units without the tag** do, when their model has collidable meshes. **The ground never does**: the terrain is not one of the scene's models and the segment is not tested against it, so neither a hill in front of a unit nor the ground over its lowest parts brings a silhouette. Units with the tag do not (OS-07). Shield domes do not: their collision mask never matches the segment's. A mode other than land always answers no, so a space battle never shows a silhouette, also when a mod's space type authors the tag. | debug build: as OS-08, the terrain's base class, the shield routines' masks, the base mode's answer |
| OS-11 | Once the gate is open, the pass itself compares depth: it is drawn where the surface lies behind anything in the depth of OS-07, the ground included, without writing depth. One stencil bit lets each pixel blend once. So a unit behind a building also shows a solid part that a slope hides. | effect files: the pass states |

## What the remake does (renderer)

| Row | Behaviour |
|---|---|
| OS-R1 | `GodotRenderer::set_occlusion_silhouette(entity, rgb, alpha)` and `clear_occlusion_silhouette(entity)`. The viewer sets it for the pieces of a live ship whose type is enabled (OS-01, OS-02), recomputed each frame from the owner and the mode (OS-05, owner changes included) and sent when the style changes or a land slot binds a different entity. In a played land skirmish, fog ghosts lose the overlay while the ordinary model fades. |
| OS-R2 | Two chained transparent passes through the engine's material overlay, one shared pair per distinct colour: a mark pass (depth tested, invisible, marks the stencil where the unit's own fragment is the nearest surface) and a draw pass (no depth test, where the stencil is not marked, blended at the colour's alpha, marking what it draws so the unit's own overlapping surfaces blend once). Only surfaces among the solid objects take the overlay (OS-09), decided again when a piece changes its asset. A unit whose silhouette is held back (OS-08) keeps the mark pass alone, so the silhouette of a unit behind it is not drawn over it (OS-07). Pieces of enabled types never join a batched multimesh. No per-frame allocation: materials exist per colour, created at first use and freed with the last user. |
| OS-R3 | A player in a standalone land skirmish sees each visible, occluded unit silhouetted in its current owner's chosen lobby colour. Owners without a lobby colour retain the tactical faction resolver. This overrides the OS-05 solo rule for this view only. Observers and space retain OS-05. The land override awaits pixel verification (legacy EAWR-10876). |
| OS-R4 | `OcclusionGate` (`src/presentation/ui/occlusion_gate.cpp`) answers OS-08 for each live unit with a silhouette, each frame, from the frame's camera; the renderer is told to show or hold the silhouette only when the answer changes. Blockers: the placed map models (reference pose) and this frame's visible live units and structures without the tag, both by the triangles of their collidable meshes. In a space battle no type is enabled (OS-10). |

## Tags

| Tag | Where applied |
|---|---|
| `Occlusion_Silhouette_Enabled` (object types) | `src/presentation/ui/occlusion_silhouette.cpp#occlusion_silhouette_type_enabled` (OS-01), read once per type at battle preparation |
| `Occlusion_Silhouettes_Enabled` (GameConstants) | `src/presentation/ui/minimap.cpp#minimap_settings` (OS-02) |

Not wired: the rendering toggle console command and the cinematic-camera switch-off (OS-06; BCAM-04 lists the shot rule),
and the setup-phase clone
(the remake has no setup-phase model clone). Props and scenery that author the tag (static map objects, not unit-table
types) are not drawn through the live unit path and stay `todo` in the tag registry.

## Retail capture rows and what stays unverified

| Row | Finding |
|---|---|
| OS-C1 | Selection does not matter: the decision and the colour read only the type, the constant, the owner and the mode (OS-01 to OS-05); no selection state is an input. Source: debug build. |
| OS-C2 | Land only: see OS-10. An earlier version of this note expected a space silhouette from a mod's tag; the gate rules that out. Source: debug build. |
| OS-C3 | Settled by OS-07 to OS-11: which geometry hides a unit, the depth comparison, and that a unit's own surfaces do not tint one another. |
| OS-C4 | UNVERIFIED: how often the original forgets the answers it keeps per vertex (ours: every frame), and whether decorations that it merges into one object (BML-01 in [batch-mesh-light.md](batch-mesh-light.md)) keep their collidable meshes in the segment test (ours: they count). Wrecks and death clones are no blockers in ours. |
| OS-C5 | Pictures of the original (debug build, a skirmish on Naboo, shielded Destroyer_Droid units of the local Rebel player): on open ground the shield bubble is cut off at the ground and nothing is tinted; behind a hill that hides most of the droid, its solid body included, nothing is tinted; behind a vehicle factory the hidden part of the body is tinted flat red, the faction colour (OS-05), and the shield bubble over the same roof is not. |
