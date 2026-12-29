# Story GUI calls of the galactic story host (`GUI_Component_Visibility`, `GUI_Component_Enable`, `GUI_Component_Text`, `GUI_Button_Icon`, `GUI_Component_Stop_Flash`)

The five Lua calls a galactic story script uses to change a named command-bar component: show or hide it, enable or disable it, set its text,
set a button's icon or stop a flash. Tactics Reborn's campaign selector (`GCMenu_Rebel`, about thirty call sites plus `Start_GC`) drives every button of its
faction, era, map and difficulty pages with them (legacy EAWR-8791). Before this rule the story host did not register them: the
first call of the menu thread raised `EAWR-SCRIPT-0211` (call of a nil value) at tick 8 and the selector never showed.

## Applicability

The galactic story host: story-plot Lua scripts and the scoring module of a Galactic campaign. The tactical host keeps its separate inert
binding (OPC-15); the galactic object host does not bind them.

## The retail rule (stated first, owner rule 12-06)

Evidence: FoC debug build, read-only lookups recorded in the ticket (legacy EAWR-8791) (calls, component lookup, text service, script-error path), plus the
retail selector capture of the TR campaign. Retail validates, then applies:

| ID | Rule | Evidence |
|---|---|---|
| SGC-01 | **Valid name.** The call resolves the component by name (case-insensitive) among the components of the active command bar that are linked, then applies the update. `Visibility` and `Enable` take a Boolean and show/hide or enable/disable the component; `Text` takes a text ID or literal string and sets the component's text; `Icon` takes a texture name and four numbers (red, green, blue, alpha) and sets the button's icon and tint. The calls return nothing. | debug build (call sites), TR retail capture |
| SGC-02 | **Unknown or unlinked name.** A name that no linked component carries, including a name that exists in the XML catalog but has no linked instance in the active bar, takes the engine's script-error path (lua-script-model L-61): the call answers nothing, the calling thread runs on to its yield or return, and the script then ends (the error handler sets the script's exit flag whether or not an error callback is installed). The rest of the game and the other scripts go on. A host with no command-bar data has no linked component, so every call finds none. | debug build (script-error path, component lookup, command-bar initialisation) |
| SGC-03 | **Bad arguments.** The call checks the argument count (two; six for `Icon`) and the type of each: the name and the text/texture are strings, the flag is a Boolean (a number is not a flag), each colour channel is a number inside the inclusive range 0..1. A failed check takes the same script-error path as SGC-02. **Exception:** `GUI_Component_Stop_Flash` takes exactly one string, the component name, and returns nothing; a missing or extra argument and a value that is no string are script errors, and so is an unknown or unlinked name (SGC-02). Stopping an idle component does nothing and may be repeated. No form of the call stops every flash. | debug build (argument checks, channel range) |
| SGC-04 | **Text.** The text call resolves the string through the game-text service. An entry that does not match is inserted from the supplied string and looked up again, so an ordinary unmatched string, a runtime-composed string (`Create_Linebreak` substrings, concatenations) and the empty string are all accepted. TR passes all three. | debug build (text service fallback insertion); TR selector capture |

Not established (kept as unverified, the least strict behaviour is chosen): a NaN colour channel (the range check is two ordered comparisons; the
debug-build read of the branch for an unordered operand has not been done, so NaN is accepted here), hash collisions of the text key, and
non-ASCII conversion of an unmatched string.

## What this project does

For WST-144, `GUI_Component_Stop_Flash(name)` (SGC-03) stops the named component's current flash without pressing the
button or opening the summary. A later quiet mission can start another flash. The request carries only the component
name after the call name. Repeated stops coalesce and the viewer keeps no saved property for them. The presentation
feed keeps the latest stop of each component, so a viewer that fell behind the feed still gets it. Like a quiet
mission, the stop of a plot nobody plays reaches every human's screen. Quiet missions, `FLASH_GUI`, the build button
of `FLASH_PRODUCTION_CHOICE` and stops are applied one after another in the order of the feed, in one pass over one
snapshot that the story summary and the HUD share. So a stop before a new flash of the same component starts the pulse
again at full brightness, and a stop makes room for a later flash. A second quiet mission without a stop keeps the
running pulse. Whether a quiet mission flashes the button depends on whether the summary is closed at that mission's
place in the feed. A button press always stops the flash.

| ID | Rule |
|---|---|
| SGC-10 | **Presentation only.** An accepted call stages ONE request of the verb `galactic.story_gui` (call name, component, then the value or colour words). The session turns it into a local presentation request for the calling plot's owner (consumer `gui`, reward name = call name, parameters as text: a flag as `1`/`0`, numbers in shortest form). It is not a world command, not hashed, not part of the saved game state (the viewer keeps the result in its own hints, SGC-19), not replayed: a session in native replay makes none. No sim state, tick hash or replay changes. |
| SGC-11 | **One registry for every peer.** Whether a call succeeds decides whether a script thread ends, so every peer must agree. The registry is built in campaign preparation from the authored command-bar components: every shell, and every other component that has a matching bone in a shell's model. The names are upper-cased and sorted, so construction order and case cannot change it; its digest enters the runtime content fingerprint, and the data it reads enters the prepared-provider closure (the guarded VFS records the reads). Viewers never consult their own controls or language to decide success. |
| SGC-12 | **Text is not looked up in the host.** The host accepts any string (SGC-04) and passes it on; the viewer resolves a text ID against its own language database and falls back to the literal, as retail's service does. Local language can therefore not change simulation-side Lua. |
| SGC-13 | The identity change (SGC-11) changes the content fingerprint of a campaign whose scripts run: an event save made by an older build does not match a newer one. Checkpoint layout is unchanged. |
| SGC-14 | **One request per call kind and component.** The viewer applies each kind (visibility, enable, text, icon) as a state, so a later request for the same kind and component supersedes an earlier one: the story host keeps one staged request per (call kind, component, issuer) per script service and the session one per tick, the last value wins and the first appearance keeps its place (component names compared case-insensitively). The final state equals the uncoalesced one; a script that repeats a request cannot grow the list. The plots of an issuer and the owners of a plot are resolved once per tick, not per request. Past the story host's staged bound (32,768 per instance and service) further presentation requests are dropped with one warning diagnostic per service; the script goes on. |
| SGC-15 | **Dialog shells.** A command-bar shell that authors `Dialog_Scene` is built as its own panel above the main bar, from its `Model_Name` anchors: the button and text-button components with a bone in that model (and shown for the player's faction variant) become controls with their four textures, `Hidden`/`Disabled` state, font, colour, justification, `Scale` (a factor on the font size) and `Associated_Text` (resolved against the local language database, literal as a fallback). Nothing names a mod or a campaign; the staged requests of SGC-10 change these controls. Viewer-local, not hashed; a save keeps the script-set state (SGC-19). |
| SGC-16 | **One hit per pointer ray.** Retail tests the dialog scene before the main bar and yields one hit name for the ray, mapped to one component, with no fallthrough to a component behind it (debug build). A shell may author overlay components on a real button's bone, with the same rectangle at the same or a lower depth, listed after it. Here a control whose rectangle equals that of a nearer one (higher `z_max`), or of an earlier one at equal depth, gets an empty pointer rectangle, so the real button answers and the overlay never does; the overlay stays addressable by name for the story calls and forced clicks. **Unverified:** the nearest-mesh and first-in-bone-order tie-break is the observed outcome on the retail selector, not read from a retail pick trace. Only identical rectangles are shadowed, once at build: a later `GUI_Component_Visibility` of the nearer control does not unshadow the one under it (open). |
| SGC-17 | **Text in a dialog shell.** A text button's line is placed by the command bar's rule: the bold request on its authored face at the authored point size, the cell then scaled by `Scale`, and its anchor at the bone origin plus `Text_Offset`, where `Left_Justified` text starts, `Right_Justified` text ends and any other text is centred (debug build for the anchor; the raster-then-scale order is read from line widths in stills of the original's selector and is **unverified** in the program). A still of that selector shows lines starting inside the middle column; drawn from the button rectangle's edge they overlapped the map list (legacy EAWR-10763). Ours draws an outlined line that has no `Scale` of its own with a solid one pixel black ring, as stills of the original show. A line in a system face advances by that face's authored whole-pixel widths at its pixel size (the `hdmx` table): at 1280x720 the first description line then measures 448 px, as in a still of the original (the unhinted widths give about 431 px). |
| SGC-18 | **Selection in a dialog shell.** `Tab` and `Toggle` buttons keep a selection as on the command bar (WST-37, HCB-67), changed by the player's press and by `FORCE_CLICK_GUI`, and drawn with `Selected_Texture_Name` over the icon (added unless `Selected_Alpha`, its RGB then unweighted by the art's alpha as GCF-01), at the texture's own size times `Scale` and centred (GHUD-S73; the bars' size matches the stills); `Disabled_Texture_Name` lies over it the same way. A selection screen marks its choices with this, and its locked choices with invisible overlay buttons it forces into the selected state. Every forced press runs: the original's reward has no per-frame limit found. The presentation feed keeps forced presses outside its 256-event window, so a script's first burst is not lost. A forced press on a hidden tab or a tab under a hidden panel leaves the group selection unchanged. Visibility at the time of the press matters. See the ordered example below. Each control and its state art start on whole pixels, left edge floored and top edge ceiled with the scaled size kept (`Pixel_Align`, on by default; WSU-60). At 1280x720 this puts the lines under the picked difficulty and map row and the faction icons on the rows a still of the original shows. **Open:** the lines' colours still differ from the still (legacy EAWR-11021), and some elements are still one pixel off. |
| SGC-19 | **A save keeps what the script set.** A loaded script goes on where it stood and does not repeat the calls it made before the save. The viewer's save hints (`docs/checkpoint-format.md`) therefore keep, for the saving player, the last call of each kind (visibility, enable, text, icon) per control, whether each dialog shell is shown, and which of its `Tab` and `Toggle` buttons are selected. A load builds the shells and applies these before the first new call. Text is kept as the script gave it and resolved again (SGC-12). Not kept: the input gate (WST-136), and anything in an automatic save, which carries no viewer hints. Ours; **unverified:** what the original's command bar shows after loading such a save. |

## SGC-18 test case for a selector

The [project's debug-build check](https://github.com/EaW-Revised/EaW-Revised/pull/127#issuecomment-8182514675)
establishes the hidden-tab rule and the order of calls. A mounted selector script opens
several pages, requests tab presses and closes the other pages without an explicit
wait. Here is a synthetic example with two enabled tabs in one group, A selected.

1. Show and enable the page, force a press on B, then hide and disable the page.
   On reopening, B should be selected.
2. Start again with A selected. Hide the page before pressing B, then reopen it.
   A should still be selected. The same holds if only B is hidden.

The command press test exercises the visibility gate in call order. It does not
exercise delivery through the story feed. SGC-14 can leave only the final visibility
for the viewer to check. Whether that explains the selector's missed presses in a
running campaign is **unverified**.

## Open (fidelity list)

- Partial overlaps between a shell's controls follow the child order (last added on top), not nearest depth; unverified against retail (SGC-16).
- Which command bar is "active" for a campaign is approximated by the union of all authored shells; the exact retail action-registry admission
  is not read.
- `GUI_Component_Flash` and the other GUI calls (`Blink`, `Color`, `Play_Anim`, ...) are not bound.
