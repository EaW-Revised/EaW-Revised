# Occlusion silhouettes

A unit hidden behind other geometry is drawn as a flat, half-transparent silhouette in its owner's colour (legacy EAWR-9822).
The row WGUI-187-S7 of `walks/gc-ui-sensors.md` lists it, and `graphics-features.md` listed it as later M3. Presentation only: nothing
here reaches the simulation, a save or a replay.

Evidence: the debug build (type tag table, type constructor, game-constants constructor and reset routine, the object's
silhouette setup routine and its callers, the shader manager, the setup-phase clone routine) read by a headless
query and saved under the worktree's ignored `out/research/`; the retail effect files `MeshOccludedUnit` and
`RSkinOccludedUnit` (strings and pixel-shader instructions only). The retail capture rows are in the last section.

| Rule | Behaviour | Source |
|---|---|---|
| OS-01 | The per-type tag `Occlusion_Silhouette_Enabled` is an ordinary object-type boolean (AU-82 spellings). A type without the tag does not show a silhouette (default off). In stock data only land units, turrets, heroes and a few structures author it as 1; no space type does, so a space silhouette needs a mod. | debug build: tag table row, type default constructor, type getter |
| OS-02 | The game constant `Occlusion_Silhouettes_Enabled` (GameConstants) is read as a boolean. A game-constants file without it keeps the engine default, on. A unit shows a silhouette only when the type tag AND the constant are on. | debug build: tag table row, constants constructor and reset routine |
| OS-03 | The decision is taken whenever the unit's model is set up or refreshed, when its owner changes, and when a model clone is made for the setup phase. A death-sequence clone and a dead unit never show one: any silhouette pass the model carries is removed. | debug build: the object's silhouette setup routine and its three callers; the setup-phase clone routine |
| OS-04 | The silhouette colour has alpha byte 0x80 for every owner and mode (blend factor 128/255). | debug build: setup routine and clone routine both set it |
| OS-05 | Colour: in a multiplayer mode the owner's lobby player colour (the lobby palette entry of the player's colour index); otherwise the owner faction's resolver colour with the plain flag false (WGUI-187: the ordinary `Color`, or `Player_Color` / `Enemy_Color` under the simplified-colours option or the tutorial). A multiplayer mode is LAN, internet or Steam: a solo game and a skirmish are NOT multiplayer modes, so a skirmish silhouette takes the faction colour. | debug build: the mode predicate (solo and skirmish false; LAN, internet, Steam true) and the setup routine's two branches |
| OS-06 | Mechanism: the model gets one extra render pass per vertex-processing kind (rigid mesh and rigid skin), whose effect is the `Occluded` technique of `MeshOccludedUnit` / `RSkinOccludedUnit`: ordinary vertex transform plus fog, and a pixel stage that outputs the pass colour constant unchanged. The passes are cached per colour and kind, are shared by every model of that colour, and are switched as a whole by one global flag (the rendering toggle console command, and the cinematic camera, BCAM-04). | debug build: shader manager (pass creation, cache, global enable); effect files |
| OS-07 | A model that carries the pass is flagged opaque and non-occluding; the flag is cleared when the pass is removed. The scene's segment occlusion test skips such models. | debug build: setup routine; scene occlusion test |

## What the remake does (renderer)

| Row | Behaviour |
|---|---|
| OS-R1 | `GodotRenderer::set_occlusion_silhouette(entity, rgb, alpha)` and `clear_occlusion_silhouette(entity)`. The viewer sets it for the pieces of a live ship whose type is enabled (OS-01, OS-02), recomputed each frame from the owner and the mode (OS-05, owner changes included) and sent when the style changes or a land slot binds a different entity. In a played land skirmish, fog ghosts lose the overlay while the ordinary model fades. |
| OS-R2 | Two chained transparent passes through the engine's material overlay, one shared pair per distinct colour: a mark pass (depth tested, invisible, marks the stencil where the unit's own fragment is the nearest surface) and a draw pass (no depth test, where the stencil is not marked, blended at the colour's alpha, marking what it draws so the unit's own overlapping surfaces blend once). Pieces of enabled types never join a batched multimesh. No per-frame allocation: materials exist per colour, created at first use and freed with the last user. |
| OS-R3 | A player in a standalone land skirmish sees each visible, occluded unit silhouetted in its current owner's chosen lobby colour. Owners without a lobby colour retain the tactical faction resolver. This overrides the OS-05 solo rule for this view only. Observers and space retain OS-05. The land override awaits pixel verification (legacy EAWR-10876). |

## Tags

| Tag | Where applied |
|---|---|
| `Occlusion_Silhouette_Enabled` (object types) | `src/presentation/ui/occlusion_silhouette.cpp#occlusion_silhouette_type_enabled` (OS-01), read once per type at battle preparation |
| `Occlusion_Silhouettes_Enabled` (GameConstants) | `src/presentation/ui/minimap.cpp#minimap_settings` (OS-02) |

Not wired: the rendering toggle console command and the cinematic-camera switch-off (OS-06; BCAM-04 lists the shot rule), the
non-occluding flag's effect on the scene's segment test (OS-07; the remake has no such test), and the setup-phase clone
(the remake has no setup-phase model clone). Props and scenery that author the tag (static map objects, not unit-table
types) are not drawn through the live unit path and stay `todo` in the tag registry.

## Retail capture rows and what stays unverified

| Row | Finding |
|---|---|
| OS-C1 | Selection does not matter: the decision and the colour read only the type, the constant, the owner and the mode (OS-01 to OS-05); no selection state is an input. Source: debug build. |
| OS-C2 | Space and land: the decision is taken for every object model, so a space type shows one when it authors the tag. Stock data authors the tag on land types only (OS-01), so stock space battles show none. Source: debug build (callers), data. |
| OS-C3 | UNVERIFIED against a capture: which geometry hides a unit enough to show the silhouette, the depth comparison of the extra pass, and whether a unit's own overlapping surfaces tint. Three retail debug-build staging runs on Naboo (spawned blockers and Rebel troopers through the Lua console, a skirmish, so the faction colour) never put a tagged trooper behind a blocker in a still: the troopers walked off or stood beside it. The remake draws the silhouette wherever any depth-buffer geometry is nearer than the unit's own nearest surface, tints no overlap of the unit's own surfaces, and lets silhouette-carrying units not hide each other's silhouettes (OS-07). Least visible choice until a capture settles it. |
