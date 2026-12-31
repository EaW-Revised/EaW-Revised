# Space skirmish command bar audit

## Scope and evidence

- **HCB-65:** Shared text presentation takes `Font_Name`, `Font_Point_Size` and
  `Text_Color` from the selected command-bar component. `Text_Outline` and
  `Text_Emboss` select its outline and emboss style where that presenter supports
  them. This covers the existing shell text models and tactical HUD text/font
  construction, including the encyclopedia and native Resume button; it does
  not establish that every authored component is active. Evidence: effective
  command-bar XML (X), existing consumers in `hud_shell.cpp` and
  `tactical_hud_build.cpp`, and HCB-19/31/64's presentation scope.

- **HCB-09a:** In a battle the shell draws from back to front: the droid, the faceplate, the radar's scan lines, the static panel
  art (the help button), the planet name, then the controls (options, pause, fast forward, holocron and the rest). The faceplate's
  ledge covers the droid's body; only the dome shows. Evidence: retail Coruscant space-skirmish captures (R1; 2026-12-20). In the viewer
  these are raw canvas items beside the HUD's child nodes. The engine sorts siblings by draw index only, and above 16 siblings it
  does not keep the order of equal indices, so each item has its own negative index. Without one, five more child nodes turned the
  whole order round: the help button, the options button and the planet name went behind the faceplate and the droid in front of it.
  The galactic build tray's back and frame, the art that rides on it and its queue strip's art are such items too, as many as the
  mod's bar has meshes there, and have their indices the same way (`layer_draw_index`) (legacy EAWR-12970).
- **HCB-78 (legacy EAWR-9082):** A command-bar text component without a `Font_Name` draws in the
  command bar's default font: `Command_Bar_Default_Font_Name` at
  `Command_Bar_Default_Font_Size` from `GameConstants.xml` (stock EmpireAtWar-Medium 7).
  FoC keeps one shared default font, made by the first text component built; a text
  button built first makes it from `Text_Button_Default_Font_Name` / `_Size` instead
  (stock the same face and size), and a text button without a face re-reads the
  command bar default name. Here a faceless text button takes the text-button default, modelling the first-button
  case; other faceless components and missing components take the command bar default
  (`command_component_font`). A
  component with a face but no `Font_Point_Size` takes the default size (unverified:
  FoC keeps the component's own unset size). The production panel's texts (the queue slots'
  percentages, the reinforcement pane's counts, population and close label) follow the same rule
  (`apply_production_fonts`). Evidence: debug build
  (text component and text button construction, text button display text).

- **HCB-66 (legacy EAWR-6757):** A galactic command-bar button's authored `Scale` resizes
  its artwork only: the art is the normal texture size times `Scale`, centred on the shell bone
  origin plus `Icon_Offset`. The hit rectangle is the shell mesh rectangle moved by the same
  offset and is never scaled. A component without `Scale` uses 1.0, so the stock buttons keep
  their rectangles (stock authors only 1.0). A mod that ships hi-res textures authors a small
  `Scale` to bring them back to the mesh size (Remake 4.0 authors 0.125 on its four map-filter
  buttons), so a scaled mesh rectangle left the click area at about 0.45 of the drawn button
  on the filters and about a quarter on the clock buttons; the mesh size is the authored
  button size in both cases. The two composite tabs (`b_space_tab`, `b_planet_tab`) keep their
  mesh rectangle where it is, as their art overlaps and carries an offset. **Unverified:** how
  the original sizes the hit area of a button whose `Scale` is not 1.0 (stock never authors
  one); the least-visible choice applies. Evidence: effective command-bar XML (X), the Remake
  4.0 command-bar XML (Scale 0.125 on `b_filters0..3`), viewer reports of the drawn and hit
  rectangles at 1920x1080 (stock hit/art 1.00, Remake filters 0.45 before the change), the
  synthetic contracts in `galactic_planet_hud_contracts`.
  Inside the hit rectangle the pointer takes only the shell mesh's triangles, moved with it
  (legacy EAWR-10766). The help button's mesh (`b_droid_help`, stock and Remake 4.0) is L-shaped:
  the button and the area above it under the droid. Its bounding rectangle also covers most of
  the story-arc button beside it, which answered only on its right third. No other button mesh
  of the galactic shell differs from its rectangle. The help button draws the same hover,
  pressed and disabled layers as every other command button. Evidence: the shell models'
  vertices (X); the original picks by a ray against the mesh (debug build, `ui-layer.md` 1.3).
  Retail capture (stock galactic map, 1280x720, highest preset): the help button lights on hover
  over the button and over the mesh's upper area under the droid, with the same tooltip at both;
  a click in the upper area opens the droid log; the story-arc button lights by itself.
  The galactic radar follows the same rule (legacy EAWR-11433): clicks, wheel, fleet drops and the organize
  panel ask its mesh, not its rectangle. Stock's radar mesh is the whole square, so nothing changes there. A mod
  may author a disc with buttons around its rim; the disc's bounding square covered most of each of them, and the
  radar took their clicks. Where a mesh of the radar and one of a button do overlap, the button built first stays below
  the radar as before; the original's order there is not read.
- **HCB-66a.** When a decorative galactic shell mesh needs a placeholder, the viewer's
  load note identifies the model that supplied its `BaseTexture` and the model's layer.
  It distinguishes missing art from a selected texture that failed to load. A shared
  texture reports its first requester. Unknown model sources keep the general lookup. The `galactic_planet_hud_contracts`
  fixture also checks a filename shared with an unrelated XML control. These diagnostics
  are project policy. Retail handling of missing art is unverified.
- **HCB-67:** The galactic command bar also builds mod-authored filter buttons: a
  `Button` component in a `Filter_*` group other than `Filter_Tab_*`. The control is placed
  from its shell anchor and takes its textures, tooltip, `Toggle`, `Disabled` and `Hidden`
  from the component; stock `b_filters0/1/3` (in `Filter_Tab_N` groups) keep their own
  paths and `b_filters2`, the map weather/ability filter, stays absent. **Unverified
  convention:** FoC authors only `Filter_Tab_0..3`, so treating other `Filter_*` groups as
  scripted production filters is inferred from mod data, not from FoC; the least-visible
  choice applies (built and drawn, no action of its own beyond the story click below). A filter authored with another `Type`
  (for example `TextButton`) is skipped. A click on any filter button is
  submitted as a `GuiClick` session command carrying the component name, and reaches the clicking
  seat's plots as a `STORY_CLICK_GUI` notice (WST-37), so a mod's filter events and their flag rewards work;
  notes are still published once at build time for a missing anchor or an unresolved texture. A filter's
  pressed state is not reset on planet change, as for the stock `b_filters` toggles.
  Evidence: mod command-bar XML, synthetic contract in `galactic_planet_hud_contracts`.
- **HCB-67a.** Command and filter build warnings use the effective component's source
  layer, file and line.
  The synthetic `galactic_planet_hud_contracts` case checks a mod filter, a stock command
  and an unspecified source. Layer attribution is a viewer diagnostic policy. Retail
  warning behavior is unverified.
- **HCB-68 (legacy EAWR-5857):** Story clicks and forced clicks, generic over any authored control (WST-37/75). A click on
  any command-bar control, stock or authored, is sent as a `GuiClick` when a `STORY_CLICK_GUI` event of the loaded plots
  names the component (any sub-plot, owner or state; a campaign whose plots name no control sends no click command). A
  `Button` the plots name that no other builder owns (not a production slot or queue) and that has a shell anchor is
  built as a plain control, with its authored sounds. The space and planet tabs raise their click as well. A
  `FORCE_CLICK_GUI` reward (parameter 1 the component name, case-insensitive) reaches the plot owner's seat as a
  presentation request; the HUD runs the named control's ordinary press path, so its own action and press state
  happen, but **a forced press does not raise a story click** (see the limit below). An absent, hidden or disabled
  control has no effect. A hidden parent also blocks a tab press without clearing the group (SGC-18).
  The viewer warns once per control and reason.
  The active production tab that authors no selected art is not drawn but keeps its hit area,
  so it can still be pressed by a human or a forced press. Press state of the authored controls: a `Toggle` control
  flips on a press; a `Tab` control selects and clears the other `Tab` controls of any group it shares; a control that
  is both clears again when pressed while selected. A press of the space or planet tab does **not** clear them by
  default (rule `domain_change_clears`, off): the capture's restored full list is an offer list the script owns, and
  the script clears its own filter button through a forced click, so a clear here would invert that button.
  Retail capture (2026-11-05, Galactic Warfare, one pair of space categories, one ground category): a second
  category replaced the first, a second click on the active category restored the full list, pressing the
  already-active space tab restored it too, and clicks made while the game was paused changed the offers only after
  resume (the tab change itself showed while paused). **How that capture's pause was made is not recorded.** The filter
  scripts of the shipped mods track the pause button (a pause click flips their own flag, and a filter pressed while that
  flag says paused makes them force the pause button off, let their game-time thread apply the filter, and pause again),
  so a capture paused another way would show exactly what was captured, while one paused with the on-screen button would
  contradict the dance. We follow the dance (see GFD-24; `galactic_story_filter_flow_contracts` asserts it), so this
  paragraph and that test agree only if the capture was not paused with the button. The live check is therefore: pause
  with the on-screen pause button, then click a category, and note whether the offers change while the game stays paused.
  The state rules sit in one place, `ControlStateRules`.
  **Forced-press limit (debug build):** the mouse handler of the command bar calls the component's click slot and then,
  as a separate call, raises `STORY_CLICK_GUI`; the `FORCE_CLICK_GUI` reward calls only the click slot, and no path from
  it to the story click appears in its cross-references (WST-75). The slot's own body was not read,
  so a direct story event raised inside it is not excluded. **Loop safety:** because a forced press raises no click,
  forced presses cannot feed each other; the session still executes at most `max_gui_clicks_per_tick` (8) `GuiClick`
  commands per seat per tick (a safety cap for human bursts and for a rule switched to raise) and reports the rest as a
  diagnostic. Forced presses are not under that cap: every one runs, as the original runs every reward, up to a runaway
  bound of 4096 a drain. Nothing aborts the match.
  **Forced press of the play/pause control (legacy EAWR-7826):** the session applies it itself at the agreed tick on every peer (paused to resume, running to pause, the same nested-counter rule as a human press) and hands the HUD no press for it. A mod's filter script presses that control twice (a brief unpause so its scripts run, then the re-pause); no seat command carries it, so the seats' human pause debounce neither meets nor restarts on it, and no client can send an exemption.
  **Whose plots (legacy EAWR-11433):** with one human seat a click reaches every plot, as the original's story click does (it
  dispatches without a player, WST-14); a mod keeps its button handling in the plot of a faction nobody plays. A forced
  press of a plot no human seat owns presses the local bar.
  **Deviations (named):** (1) with several human seats a click reaches the plots of the seat that made it and the plots no
  human seat owns, not another human's; (2) a forced press of a human's plot goes to that human's seats only, where retail
  presses the local bar whoever owns the plot; (3) a forced press that a seat's click caused in the
  same step (the click's events and the triggers that follow from them) goes to that seat only, so a filter click never
  moves a co-op partner's tab (legacy EAWR-10521). A press raised by a script, a timer or a delayed trigger reaches every seat
  of the plot owner, as before. **Gaps:** the press state of the
  authored controls is not saved (a loaded game shows no filter selected while the script state stays filtered), and a
  forced request not yet drained at save time is lost; story progress itself, flags and Lua edits are saved and the
  click listeners are rebuilt on load. A control that a later Lua edit names gets no button, because the controls are
  built once after the session starts. **Unverified:** exclusion across other groups, other domain transitions,
  button order, selected art apart from hover and response latency. The press path itself (human press, forced press, the drain
  of the requests, the guards) is one Godot-free class, `CommandPresses`, so the contracts below run the same code the HUD
  runs; the production filtering the scripts do with these clicks (TRIGGER_AI flags, `Check_Story_Flag`, `Story_Event`) is
  the story bridge of WST-49/55/56. Evidence: synthetic contracts `galactic_story_engine_contracts` and
  `galactic_planet_hud_contracts`.
- **HCB-69 (legacy EAWR-236):** Story-driven HUD state for the plot owner's seat (WST-49/75), generic over any component
  name. `FLASH_GUI` (parameter 1 the component name, case-insensitive; optional parameter 2 an auxiliary string that
  the HUD does not read) flashes the named control: its flash art is added over it in three pulses of 0.5 s, each full at
  its start and fading to dark (WST-144), then the control returns to its resting look; a build card or queue slot, which has
  no flash art here, pulses its own brightness instead. A new request for the same component
  restarts its pulse and the active list is bounded at 64. `LOCK_CONTROLS` (parameter 1 an integer, nonzero locks, zero
  unlocks) drops the human's mouse presses on the command bar, the map and the radar while locked, and the drag in progress
  when it starts; a forced press still runs. `SCROLL_LOCK`
  (same parameter) stops the keyboard and edge-scroll pan of the map camera. All three are local presentation: the
  session publishes a presentation request, nothing is saved, hashed or replayed. **A load does not recreate the lock
  or flash state** (local presentation state, not saved; the original also ends the story button's flash on a load, the lock is unread). **A lock never gets stuck:** the session remembers which plot set `LOCK_CONTROLS` or `SCROLL_LOCK`
  and publishes the release (parameter 0) once when that sub-plot stops being active; an explicit unlock from any plot
  clears the claim; a new or loaded session starts with nothing locked. A HUD that falls behind the bounded presentation feed still
  gets the latest `LOCK_CONTROLS`, `SCROLL_LOCK` and letterbox request it missed, so a long burst cannot lose a release. A battle leaves the galactic lock state as it
  is (the galactic HUD is not active in battle); that this matches the original is unverified. A reward without a component or without an integer is
  refused with its reason, a flash naming a control the HUD does not have is warned about once per name, and nothing
  aborts the match. **Walked scope (debug build, story HUD walk 2026-11-11):** the original's
  `LOCK_CONTROLS` drops every mouse event on the command bar and on the play field (no clicks, drags, orders or radar
  clicks; a wait pointer; drags in progress are cleaned up), locks while the options dialog is open, and gates the
  battle-camera hotkey; it hides nothing, and other hotkeys and the keyboard scroll are not gated by it. Here the
  lock drops the presses before the HUD and the map see them (`StoryLockGate`); a release passes, so nothing stays held down,
  and keys pass except the battle-camera (tour) key. Project choice: while a window is open (a menu, the battle prompt, a network dialog) its mouse works, so a lock cannot leave a
  prompt nobody can answer. A battle has its own lock (HCB-77). Not covered: the lock while the options dialog is open.
  Unread, so left working: wheel zoom and edge scroll under the lock, and whether the original's lock survives a load. The walk also
  describes `DUAL_FLASH`, `HIGHLIGHT_OBJECT`, `HIDE_TUTORIAL_CURSOR`, `HIDE_CURSOR_ON_CLICK`, `SHOW_COMMAND_BAR` and
  `START_CINEMATIC_MODE`/`STOP_CINEMATIC_MODE`; they are not implemented yet and stay declined with a once-per-type note. The state is one Godot-free class, `StoryHudState`. Evidence: synthetic contracts
  `galactic_story_hud_state_contracts` and `galactic_story_engine_contracts`; stock plots use `FLASH_GUI` 16, `LOCK_CONTROLS` 18
  and `SCROLL_LOCK` 11 times (count of plot files naming the reward in the installed data).
- **HCB-70 (legacy EAWR-236):** Story objectives and screen text on the HUD (WST-47/48/65/66/67), for the plot owner's seat.
  **Objectives:** `ADD_OBJECTIVE` (parameter 1 the text id, trimmed; an empty id is refused with its reason) appends an
  incomplete objective numbered from the owner's objective counter, which then increments and is never rewound by a
  removal; duplicate ids are admitted. `OBJECTIVE_COMPLETE`, `OBJECTIVE_FAILED`, `REMOVE_OBJECTIVE` act on the first entry
  with that exact id and change nothing when none matches (even when already in that status). `UPDATE_OBJECTIVE` (1 old
  id, 2 new id) renames the first match in place, resets it to incomplete and keeps its number, suggestion and position.
  `REMOVE_ALL_OBJECTIVES` clears the list. `ENABLE_OBJECTIVE_DISPLAY`: empty shows, integer zero hides, any other integer
  shows. The list, its numbers, the display flag and the counter are story state: they ride the checkpoint (campaign
  owner format 7 and later), stay outside the state digest like the holocron goals, are applied in a native replay too, and a loaded
  game republishes the restored list to the HUD. **Screen text:** `SCREEN_TEXT` (1 text id; 2 seconds, default 5, -1 until
  removed; 4 any text removes the line with that id instead of showing it; 5 teletype, 6 colour, 7 style word) is a
  local request: every seat's HUD gets it whoever owns the plot (WST-135), keeps at most 128 lines, resolves the id through the text database and shows a missing id as
  itself. **Unverified (debug build not read, WST-U10):** the objective counter's start value (1 is used), the display
  text frozen at add time (the HUD resolves the id when it draws, so a language change shows at once), whether a removal
  with several lines of one id removes the first (used) or all, the variable fill of parameter 3, and the look of the
  teletype, colour and style words, none of which are drawn. The objectives are the command bar's objective panel on the galaxy
  map as in a battle (WGP-209..212); the lines follow WGP-207. `SET_ADVISOR`, `MULTIMEDIA` and
  `SET_SANDBOX_OBJECTIVES` stay declined. The pure state is `StoryTextState`. Evidence: synthetic contracts
  `galactic_story_goals_contracts`, `galactic_story_hud_state_contracts` and `galactic_story_engine_contracts`; stock plots
  use `ADD_OBJECTIVE` in 72 and `SCREEN_TEXT` in 90 plot files (count of files naming the reward in the installed data).
- **HCB-71 (legacy EAWR-6681):** The story summary window behind the story-arc button (H088, WST-58/68/70, WGUI-36), built on the
  authored story summary dialog (545 by 572 dialog units, centred like the other centred dialogs): the title, the Active
  and Completed radio tabs (push-like), the goal list, the "incoming transmission" header, the recap list, the hint and
  Close; the abandon button is hidden because no goal can be abandoned (WST-58). Every string comes from the text database
  (the dialog's own keys, the goal's chapter title key as the header, the chapter's text keys as rows); none is authored
  in code. **Goals:** the list is newest first (WST-68: an insertion prepends, an update of a known tag keeps its place);
  the Active tab lists goals not yet completed and the Completed tab the others. A goal's name is its chapter's first
  text line (read from the original capture; the file grammar names no title for a goal). Choosing a tab selects its first
  goal, selecting a row shows that goal's chapter. **Recap:** every `TEXT` line of the chapter is a row word-wrapped to the
  list, in the colour of the last `TEXTCOLOR r g b [a]` before it (the colour stays until the next one; white before the
  first), and `NEWLINE n` adds n blank rows; leading spaces are kept (the victory conditions are indented). The chapter
  plays in steps: `WAIT n` holds the rest for n milliseconds of real time, and `EXTRA_TEXT` adds the lines a script gave the
  goal's event, read when the keyword runs (WST-56/137). The header stays when a chapter has no title. Goal names are drawn in
  the original's colours (WST-138), by the kit's list in its row-gradient mode. An `SFX` keyword
  starts its sound event as an ordinary interface sound when the playback reaches it (WST-137). `MOVIE` and `MOVIE_ONCE` play the
  speaker's hologram in the command bar's movie slot beside the window, `STOPMOVIE` ends it; `DIALOG` starts a speech and
  `WAIT_SPEECH` holds the page until it has ended. The hologram and the speech go on while the window pauses the galaxy, the end of a
  speech ends the hologram, and closing the window ends both. `IMAGE`, `CLEARIMAGE` and `MUSIC` are not read. **Opening:** the popup form opens
  at the goal's tab and chapter; the quiet form flashes the button until it is pressed, and plays the faction's mission sound (WST-70/144); the
  button opens the goal last shown, else the newest. The button is disabled while no non-hidden goal exists (WGUI-36).
  **Wheel:** while the window is open it is modal and the wheel never reaches the map: over a list it scrolls the list, and a list
  already at either end keeps the detent rather than handing it on (a scroll area under the pointer consumes the wheel).
  Keys follow the same rule: the window is a modal layer, so world keys (camera pan, stop) are dropped while it is open, as for
  every other modal window of the map. **Unverified:** whether the original also drops world keys while its story window is up.
  **Viewed (named deviation):** reading a goal's chapter marks it viewed, and closing the window drops the goals that are
  viewed and remove-after-viewed (WST-68), but both facts are local presentation state: the session's goal rows are not
  changed, and a loaded game starts with every goal unviewed. **Rewards:** `STORY_GOAL_COMPLETED` (parameter 1 the goal
  tag, trimmed) marks the first goal with that exact tag completed and keeps it, `REMOVE_STORY_GOAL` deletes it; a tag
  that matches nothing changes nothing and an empty tag is refused with its reason (WST-47/58/68, newest-first search).
  Both are story state like the objectives: they ride the checkpoint (the goal rows were already in the owner tail), stay
  outside the state digest and are applied in a native replay; a loaded game republishes its goal rows (oldest first) to
  the window without a summary request. A reader that fell behind the bounded feed rebuilds the list from the owner's
  published goals. **Unverified:** the order of goals the original shows (its list box is flagged as sorted in the
  dialog resource, so an alphabetical order is possible), the Completed tab's title text, whether closing keeps the
  selection, the sounds, and the exact placement of the hint. The pure model is `StorySummary`, the chapter reader
  `story_dialog_chapter`. Evidence: the `ui_model_contracts` story summary tests, `galactic_story_engine_contracts`
  `story_goal_rewards`, and the viewer capture against `gc-close_objectives` of the original.
- **HCB-72 (legacy EAWR-6634):** Story-script letterbox on the galaxy HUD (HCB-11c, BCAM-04). `Letter_Box_In(seconds)` and
  `Letter_Box_Out(seconds)` (stock scripts pass 0, an instant change, and 2) called by a story script of the galactic
  campaign slide the two opaque black bands in or out over `seconds`; each band is the authored
  `Camera_FX_Manager_Letterbox_Height` of the screen height (validated; with an unreadable value no bands are drawn and one
  warning is logged). The game GUI is hidden while the letterbox is on (it follows the target at once, the bands follow the
  slide) and returns when it is off. The call is staged like `Story_Event`, committed in the service's command order and
  becomes a local presentation request for the owner of the calling script's plot (the same channel as `FLASH_GUI` and
  `LOCK_CONTROLS`): unhashed, unsaved, not made in a replay, cleared with a new or loaded session; it changes nothing the
  simulation hashes. A call without exactly one finite, non-negative number is a named fault of that script thread
  (`EAWR-SCRIPT` diagnostic), never a match abort. **Not reached from the galactic scripts:** the stock galactic story scripts call none of the 267 stock call sites; the tactical ones are HCB-75. `LINK_TACTICAL`'s `Reward_Param11` ("start the scene letterboxed") has no effect yet: a space story battle runs and keeps the value with its queued conflict (WST-50), but nothing reads it when the battle opens, and a land mission runs no battle (WST-116). Pure state: `StoryHudState`; drawing: `story_letterbox.cpp`. Evidence:
  `galactic_story_letterbox_contracts` (script call to presentation request, faults, equal digests at 1/2/4/8 workers),
  `galactic_story_hud_state_contracts` (slide, instant, refusals). Not covered by a test: drawing the bands and hiding the GUI (`story_letterbox.cpp`); an eye check follows. A call that faults releases the plot's control locks, as any other thread failure of a story script does. If the band height cannot be read the bands are not built and the GUI stays shown.

- **HCB-75 (legacy EAWR-6634):** Letter_Box_In / Letter_Box_Out from a tactical script (an object script of a space or land battle; the
  tactical plot scripts that a solo story battle or space corruption mission runs, WST-55). **Evidence.** The debug build registers the four letterbox
  commands (`Letter_Box_In`, `Letter_Box_Out`, `Letter_Box_On`, `Letter_Box_Off`) among the engine's global script commands, which
  every script context shares, so a tactical script calls them exactly as a story script does (debug build, string and registration
  sweep). The installed FoC scripts call `Letter_Box_In` 126 times and `Letter_Box_Out` 141 times (none call `_On` or `_Off`): 16 calls in
  3 object scripts (the two demo controllers and the Underworld mission script) and 251 in 62 tactical story scripts (space and land
  missions, corruption missions); the seconds are 0 (188 calls), 2 (33), 0.5 (26), 1 (20). The Battle for the Core mod (GCW 1.1) ships the
  same three object scripts (16 calls) and no tactical story override; the Remake 4.0 chain has no loose script that calls them; four other
  installed workshop mods call 3, 26, 70 and 161 times. **Simulation effect of registering the calls.** Before this rule the tactical
  script host had no such function: a call was a script error that ended the calling thread at that call and rolled back what that
  resume had staged. The three object scripts therefore never ran past their first call. The Underworld mission script opens its
  cinematic with `Lock_Controls`, `Letter_Box_In(0)`, `Start_Cinematic_Camera`, fades and a sleep, then `End_Cinematic_Camera`,
  `Letter_Box_Out`, `Lock_Controls(0)` and `Suspend_AI(0)`, and the two demo controllers follow the same pattern. With the calls
  registered those scripts run on, so this IS a simulation change for a battle that runs one of them (the world hash differs from the
  old behaviour; running on past the call is the retail behaviour, by the debug-build registration in the evidence above). A battle whose scripts make no letterbox call is unchanged. **Rule.** A call stages one presentation command; the tactical script host
  validates it with the story host's binding (one finite, non-negative number of seconds, else a named script fault of that thread, never
  a match abort), and the session hands it to the viewer in script order, after the tick's world step. It never becomes a world command:
  nothing is recorded in the replay, saved, or hashed, a headless replay makes none, a restored battle starts without one. The request itself
  moves no world hash: a script that makes the call and a test binding that records the statement in its place give the same world hashes, equal at
  1/2/4/8 workers, and the statement after each call runs (`foc_ai_contract_tests`, `letter_box_contracts`; the simulation effect
  above comes from the script running on, not from the request). The viewer drives the battle camera's own two bands (HCB-11c: authored `Camera_FX_Manager_Letterbox_Height` of the height each,
  opaque black) and hides the tactical GUI (command bar, radar, overlay) while the letterbox is wanted, as BCAM-04's camera does; there is
  no second band path. `Letter_Box_In(s)` slides the bands in over `s` seconds and hides the GUI at once, `Letter_Box_Out(s)` gives the GUI
  back at once and slides the bands out over `s` seconds, 0 is instant (`CinematicBands`, tests/ui `hud_shell_tests`). **Overlap with the
  battle camera (unverified in the debug build, least visible reading):** the bands and the hidden GUI are on while the camera OR a script
  asks for them. A script's Out during a camera shot leaves the bands up until the shot ends; the camera's end (also its immediate end
  when the game stops playing) leaves a script's letterbox up; the owner whose request changes whether the bands are wanted sets the slide
  time (0.5 s for the camera). A script that ends a cinematic (TSC-16) clears both requests. All scripts of the battle share the one letterbox, as the engine's global command does; whether the
  original keeps one counter or two for the camera and scripts is open, so it is a fidelity-list line, not a claim. **Bands are not saved; after a load they start down (unverified in the debug build).**
  The viewer builds the battle HUD, and with it the one set of bands, again for every battle or restored battle (the bands belong to that
  HUD, so nothing a call did in one battle carries into the next), so a restored script that calls `Letter_Box_Out` later has no bands to lower for the rest of that
  cinematic, and one that is mid-cinematic when saved shows the GUI until its next `Letter_Box_In`. Whether the original keeps the
  letterbox across a load is not checked. The campaign's
  retained child battle carries the requests of its scripts, a story battle's plot scripts included, to the same HUD.
  **Not reached:** `Letter_Box_On` / `Letter_Box_Off` (no stock or BFC caller;
  the scripts that name them fault as an unknown function). **Evidence of the viewer part:** `test_tactical_script_letterbox` (GPU case: the calls are injected at a tick of the script service with `--eawr-live-letterbox <tick>:<in|out>:<seconds>`, through the same request path a script's call takes after the host; it checks the bands, the GUI hidden and restored, a slow slide, the overlap with the battle camera and an unchanged world hash). Not covered by a GPU case: an installed unit's object script making the call in a running skirmish (the contract test runs the script host directly).
- **HCB-77:** Tactical Lua `Lock_Controls(number)` owns a local camera-effects input lock, separate from HCB-69's story reward.
  A positive number locks; zero or a negative number unlocks; a non-number is diagnosed and unlocks. While locked, mouse
  button-downs and the wheel are consumed, as are key-downs other than Escape; an open dialog takes its own input. User camera
  updates, including edge scrolling and rotation, stop until unlock. The original skips the game UI's left-button release without
  clearing an existing drag; what that drag does after unlock remains unverified. Evidence: debug build, tactical Lua lock walk
  2026-11-23. This state is presentation-only and is neither saved nor replayed.
- **HCB-73 (legacy EAWR-6759):** Galactic pause (H102). Source: a rig capture of the original (galactic conquest, 1280 by 720), not the
  debug build. **Button:** the pause button of the clock panel is a toggle (`Toggle` in the command bar data); it is drawn lit,
  with its selected art, for as long as the game is paused and dim while it runs (two captures 33 s apart both lit, one running
  capture dim). Over that lit art it pulses for as long as the player's pause shows: a player's side-by-side recordings of the original and the remake
  report a small animation on the paused button that ours lacked (legacy EAWR-12117). The remake draws it as the same component's
  flash on the tactical time panel (the authored flash texture added over the button, fading every half second on wall time;
  TM-08, WBF-52); a disabled button does not flash. **Unverified:** that the galactic pulse has the tactical one's shape and
  speed (the two still captures cannot show it). **Banner:** while paused a
  yellow-framed panel at the top centre of the screen reads the text-database entry `TEXT_GAME_PAUSED` ("Game Paused") in the
  pending-message red, with a button under it reading `TEXT_BUTTON_RESUME_GAME`; pressing that button plays again, and the
  banner goes. While a battle prompt is up (side choice, fight choice, waiting for the sides, auto-resolve progress, summary)
  the banner and its button are hidden, also over the player's own pause; they return when the prompt closes and the galaxy is
  still paused (owner 2026-12-17) (legacy EAWR-10797). It is drawn like the tactical pause banner (TM-09: the same pause shell, component fonts and colour); neither has a
  Quit Game button under it (TP-07). It is a presentation of the host's paused
  flag: nothing is saved, hashed or replayed, and Resume Game is admitted exactly as the clock button is (where the button is disabled, e.g. a
  closed clock, it takes no press and is drawn grey: a project choice, the original's look there is unverified) and asks for the same pause change (multiplayer
  gating unchanged). **Not the pause key:** in the original the Space key toggles the cinematic view (HUD hidden, letterbox
  bars), not pause; the remake's earlier Space-pauses binding is replaced by the tour (HCB-74) unless Options > Tweaks > Space pauses the galactic game is enabled (default on, owner decision 2026-11-17, DEV-13), which gives Space back to pausing. **Unverified:** the banner over the
  planetary view (a pending battle prompt occupied the same slot in the only capture; it is drawn as on the galaxy view). **Whose pause:** the lit
  button, its pulse and the banner belong to the player's own pause, which the original keeps apart from the galaxy's pause counter: only the
  pause button, or loading a game saved in that pause, sets it, and only then do they show. The mission log and the Escape menu stop
  the galaxy without them, and a pause the player already had stays shown behind the window and after it (debug build, the pause
  button's two actions and every caller of the counter; a tester's clip of the original shows the banner behind the log over a
  player's pause). Ours: a view beside the pause state keeps what was shown before the window opened until the window's own level is
  gone, in a solo game; in a match a menu that pauses it shows the banner to every seat. A plot's `PAUSE_GALACTIC` (WST-49)
  shows neither, as in the original, unless the player's own pause lies on top of it. Our pause button still ends such a pause, and after
  loading a game saved in it both are lit (DEV-69). Evidence: `test_viewer_galactic_pause_banner_runtime.py` (button lit, banner text and place,
  Resume Game and the button both play again; Resume Game refused where the button is).

- **HCB-74 (legacy EAWR-6291):** The galaxy map's camera button `b_camera_g` and the Space key start the galactic cinematic tour
  (docs/behaviour/walks/gc-cinematic-tour.md, GCT-01..12): a looping, shuffled fly-by of the planets, the letterbox bands in
  (the bands of HCB-72 and HCB-11c), the game GUI hidden, the game running; any mouse press (or a pointer move of a twentieth of the
  screen or more) ends it, the click consumed. Space acts on its release and no longer pauses (the debug build has no pause key; the
  pause control is the clock panel's button, HCB-73); the Options > Tweaks switch "Space pauses the galactic game" (default on, owner decision 2026-11-17, DEV-13) gives Space back to pausing, and then Space does not start the tour (the camera button still does). The button was inert
  with a diagnostic before. **Unverified:** the speed profile and distances, the selected planet, Escape, the pointer, the Tab hold.
- **HCB-76 (legacy EAWR-8107):** A released command-bar button's selected mode, `Click_Shift`, and the pending battle prompt's choice
  buttons. **Evidence:** debug build (the generic button's release, per-frame update and draw, the text button's draw, the hover
  entry, and the release actions of the two prompt buttons); no capture of the original (the pending battle could not be staged on
  the rig). **Rule.** Releasing a button that is not a tab, not a drag-select source and not disabled puts it in its selected mode
  for 0.2 s (one literal in the debug build, no XML tag) and then runs its release action, after its authored `Click_SFX`, if any.
  The press (mouse-down) changes no mode: a held button looks as it does hovered. In the selected mode no rollover is drawn, because
  the rollover draws only in the hover mode and the hover mode starts only from the normal mode; the authored
  `Selected_Texture_Name` art is drawn instead when there is one; and `Click_Shift` moves every quad the component itself draws in
  that mode (base, effect, overlay, selected, disabled layers) one shell unit to the right and down. It never moves the shell mesh
  behind the component, and never the caption of a text button, which is placed from the shell bone and `Text_Offset` alone. When the
  0.2 s end the button is hovered if the pointer is still over it, otherwise normal. **Pending battle prompt.**
  `choice_button_left` (`Click_Shift` True), `choice_button_right` (True) and `attack_button_single` (none) are text buttons whose
  only authored art is a rollover texture and rollover sound (stock FoC and Remake 4.0 agree; no pressed, selected, disabled or base
  texture, no `Click_SFX`). Their release actions begin the battle or auto-resolve it and, in a single-player game, hide the prompt in
  the same event, so the selected mode is never seen there: the player sees the authored rollover while hovering, nothing different
  while holding, no click sound, and the prompt gone at once. Only in multiplayer does the prompt stay (the choice waits for the host),
  and then the 0.2 s show no rollover and nothing moves, after which the rollover returns while the pointer stays on the button
  (walk only, not verified on a capture). **Project implementation:** the pending prompt uses the authored rollover
  texture over the shell, using alpha blending when `Swap_Texture` is set and additive RGB otherwise (GCF-01, debug-build
  button draw), and retains it while held. This matters for mod art
  with low texture alpha: ordinary alpha blending nearly hides the Remake 4.0 rollover. A locally accepted choice hides
  the prompt at once in single player; multiplayer keeps its existing disabled waiting state. As an owner-approved
  usability deviation (2026-11-23), an accepted pointer choice plays the button's authored `Click_SFX` when present,
  otherwise the authored options-button `Click_SFX`; the original plays no click sound here. No pressed look or starting
  cue is added. The real-click runtime test checks hover, sound and prompt dismissal; `Click_Shift` remains unapplied.
  **Reconciling PU-70:** the same generic
  rule governs the reinforcement button, whose selected overlay and shift start at the release; the remake's `production_view.cpp`
  starts them at the press, a known deviation (legacy EAWR-8181). **Unverified:** a side-by-side capture of the original's prompt; the
  multiplayer window.

Audit dated 2026-10-09, against `f58f8f3d6b09f71f74de1c0a4305800f2f8a815c`.
The effective `CommandBarComponents.xml` contains 846 named components. This is an
inventory of controls and their consumers, not a claim that every authored field
is applied. Numbered families below include every member of the stated range.
`implemented` means the control has a working presentation and action/data path;
`partial` means a related path exists but the row names a remaining gap;
`missing` means there is no live presenter/action; `not-in-space-skirmish` names
an excluded mode or unsupported content. Unknown retail activation stays explicit.

Evidence references:

- **X**: effective XML component names, types, tooltip keys and authored art.
- **R1**: inspected retail Coruscant still, `ability-icon-probe/retail-corvette-selected.png`.
  Six command icons in two columns; help, holocron, pause/speed, reinforcement,
  retreat, movie-camera, planet name, credits, population, minimap, selected card,
  card ability and encyclopedia are visible.
- **R2**: inspected retail still, `ability-icon-probe/retail-nebulon-defend-on-hovered.png`.
  Empty selection disables the six commands; world health/ability marks remain.
- **R3**: retail Coruscant space-skirmish capture on 2026-10-09, highest graphics,
  fog enabled: the tech label is absent next to the population readout.
- **O**: debug-build evidence recorded in [space orders](space-orders.md), OR-01..17.
- **W**: debug-build and retail evidence in [world UI](foc-battle-world-ui.md), WU rules.
- **S**: debug-build and retail evidence in [selection](foc-battle-selection.md), S/O/P/V rules.
- **P**: debug-build evidence in [purchasing](space-purchasing.md), PU rules.
- **B**: debug-build evidence in [battle flow](walks/battle-flow.md), WBF rules.
- **D1**: 2026-10-09 read-only debug-build status-component audit: bracket
  creation, marker predicates, toggle admission, bounty award and flytext
  projection/age/alpha; checked against effective unit and component XML.
- **R4**: inspected stock Coruscant space-skirmish action captures, 2026-10-09.
  Movie mode hides the HUD and frames live fighters with letterbox bands; Escape
  restores the tactical view. The retreat control is dark and its click has no effect.
  The enabled beacon button arms point placement; the world click produces a blue
  world marker and minimap cue, which are absent in the later capture. This was a
  single-player capture; ally and enemy admission are sourced from the debug build.
- **R5**: inspected stock Coruscant space-skirmish action captures, 2026-10-10,
  Highest graphics, fog enabled, local Rebel versus Empire AI, empty selection.
  The help control was clicked twice; neither the immediate click images nor
  the settled captures show a help panel or text. The holocron click shows only
  the ordinary **Mission Holocron** hover tooltip, with no objective panel or list.
  Raw click receipts confirm input was sent to the owned retail game window.

Retail stills and raw lookup receipts stay in ignored capture/research storage;
the evidence index accompanying this audit records their exact locations.
X alone establishes authoring, not that a control is enabled in a retail match.
Rows without a retail observation identify that limit instead of treating an
unseen control as proved absent.

## Command buttons

| Rule | Component / action | Status | Our consumer or gap | Evidence |
|---|---|---|---|---|
| HCB-01 | `c_button00`: Attack, A | implemented | `hud_shell.cpp` order buttons; `tactical_hud_build.cpp`; `BattleInput::command_click`; `OrderInput::world_command`; `AttackPayload` | X, R1/R2, O OR-01/02, S O-1..5 |
| HCB-02 | `c_button01`: Attack Move, T | implemented | Same presenter/input chain; `AttackMovePayload`; ships retain their path, craft may divert | X, R1/R2, O OR-10..13 |
| HCB-03 | `c_button02`: Move, M | implemented | Same chain; `MovePayload`; explicit Move can target a point over a hostile unit | X, R1/R2, S O-3 |
| HCB-04 | `c_button03`: Waypoint, no default key; Alt queue modifier | implemented | Sixth authored slot, persistent point-placement mode, cursor/cue, retained move queue and repeat segment; retained coordinator membership includes unselected units and OF-05 draws the selected owner's path/flags; sourced phase in HCB-59 | X, R1/R2, debug build; HCB-57..60 |
| HCB-05 | `c_button04`: Full Stop, S | implemented | Same chain; immediate `StopPayload` | X, R1/R2, S O-4 |
| HCB-06 | `c_button05`: Guard, G | implemented | Same chain; `GuardPayload`; Ctrl+Alt shortcut | X, R1/R2, O OR-14..17 |
| HCB-07 | Requested Patrol / loop / return | partial | No separate button or default binding; Waypoint closes a repeating segment when a new point is within 80 planar units of an older queued destination | X, R1, debug build; HCB-58 |
| HCB-08 | Scatter / selectable formation / stance | not-in-space-skirmish | No such command in X or the six-icon retail strip. Formation spacing, fighter diversion and ability switches are separate mechanisms, not evidence for additional buttons | X, R1/R2; broader retail availability unverified |

The six slots share XML normal/hover/selected/disabled art and `Click_Shift`.
The six controls use their authored shell anchors; Waypoint fills its existing gap without compacting or moving the other slots. No queue
must be simulated by issuing later client-only moves: it must survive replay,
checkpoint, synchronization and selection changes in the simulation.

## Tactical shell, panels and overlays

Paths in this table are relative to `src/presentation/ui/`,
`src/presentation/godot/ui/`, or `apps/viewer/src/` as applicable.

| Rule | Components | Status | Our consumer / remaining work | Evidence |
|---|---|---|---|---|
| HCB-09 | `i_main_skirmish` | implemented | `hud_shell.cpp`, `tactical_hud_shell.cpp`: faction shell meshes, anchors and reference scaling | X, R1/R2, S V-5b |
| HCB-10 | `b_option_t` | implemented | `tactical_hud_build.cpp` options button; viewer options/menu callback | X, R1/R2 |
| HCB-11 | `b_camera_t` | partial | Shared `HudShell` / `TacticalHud` button, authored letterbox, local moving camera and Escape restoration; project orbit stands in for the retail shot director and reset-before-movie behavior | X, R1/R4; HCB-11a..11d |
| HCB-12 | `b_beacon_t`, `b_special_weapon2` | partial | `b_special_weapon2` arms point placement through the ordinary human command sink; replayed per-issuer replacement/expiry, allied authored world model, minimap icon and SFX. The button keeps its blank and icon under the hover, selected and disabled art (HCB-12g). `b_beacon_t` has no shell anchor to draw at (HCB-12h). The authored radar-event model animation is presented on the minimap | X, R4; HCB-12a..12h |
| HCB-13 | `b_special_weapon` | implemented | `hud_shell.cpp`, `tactical_hud_build.cpp`, `battle_input_special.cpp`: faction special weapon slot and targeted command | X; debug-build WSW rules in [weapons](walks/weapons.md); not exercised in R1 |
| HCB-14 | `b_reinforcement` | implemented | `production_view.cpp`: pane opening, admission/empty-pool state and notification flash | X, R1/R2, P PU-70/71 |
| HCB-15 | `b_retreat` | partial | `hud_shell.cpp`, `tactical_hud_build.cpp`: the authored slot, blank, first icon alternate, hover/selected/disabled art and lockout dial, disabled by default; skirmish never enables it (HCB-15a). `retreat_button.hpp` and `galactic_retreat.cpp` drive it from the campaign's published retreat view (HCB-15b). Negative-feedback and refusal-reason sounds remain unwired | X, R1/R4, owner scope decision; HCB-15a/15b |
| HCB-16 | `b_droid_help_tactical`, `text_tactical_help`, `help_back` | not-in-space-skirmish | In the observed stock standalone skirmish, clicking the visible help control opens no panel or text. Campaign/tutorial help admission remains separate | X, R1/R2, R5; HCB-16a |
| HCB-17 | `b_story_arc_t`, `objective_back`, `objective_header_text`, `objective_text`, `objective_icon` | not-in-space-skirmish | In the observed stock standalone skirmish, clicking the holocron opens no objective panel/list; its hover tooltip is not an objective. Authored story objectives remain separate | X, R1/R2, R5; HCB-17a |
| HCB-18 | `b_play_pause_t`, `b_fast_forward_t` | implemented | `tactical_hud_build.cpp`, time callbacks in `map_mode_hud.cpp` | X, R1/R2; battle time rules |
| HCB-19 | `Text_Planet_tactical` | implemented | `hud_shell.cpp` planet-name style and `tactical_hud` text setter | X, R1/R2 |
| HCB-20 | `Text_Credits_tactical` | implemented | `hud_shell.cpp`, `production_view.cpp`; live economy text in `map_mode_hud.cpp` | X, R1/R2, P PU-65 |
| HCB-21 | `Text_Pop_Cap` | missing | Main shell readout under time buttons absent. `r_pop_text` and economy population/cap are available but only shown in the reinforcement pane | X, R1/R2, P PU-21/67 |
| HCB-22 | `Text_Tactical_Tech` | implemented | Shared XML-authored text model and presenter; hidden in multiplayer space under HCB-61, shown in campaign space battles with the allied displayed maximum | X, R3, debug build; HCB-61 |
| HCB-23 | `radar`, `radar_blip` | implemented | `minimap_view.cpp`, `tactical_hud_build.cpp`, blip projection in `map_mode_hud.cpp`; click look/move and warning marker | X, R1/R2; minimap behavior note |
| HCB-24 | `s_select_00..23`, `s_health_00..23`, `s_shield_00..23` | implemented | `hud_shell.cpp`, `unit_cards_view.cpp`, `battle_input_cards.cpp`: cards, counts, health/shields, selection | X, R1, S P rules |
| HCB-25 | `special_border_00..11`, `special_button_00..23` | implemented | `hud_shell.cpp`, `ability_buttons_view.cpp`, `battle_input_cards.cpp`: selection ability presentation and activation | X, R1/R2; ability UI rules |
| HCB-26 | `tqueue00..09` | implemented | `hud_shell.cpp`, `production_view.cpp`: production progress/cancel by queue identity | X; P PU-63; queue absent from R1 |
| HCB-27 | `i_build_buttons`, `Build_00..05`, `tactical_sell` | partial | `unit_cards_view.cpp`, `battle_input_production.cpp` and pad sale command implement build-pad actions; not a generic authored tactical popup/sell presenter for all objects | X; build-pad walk; not exercised in R1 |
| HCB-28 | `i_main_reinforce`, `r_close`, `r_0000..0403` (five rows, four columns), `r_pop_icon`, `r_pop_text` | implemented | `reinforce_pane` in `hud_shell.cpp`, `production_view.cpp`: reserve cards, close/drag and pane population | X, P PU-66..68; pane not opened in R1 |
| HCB-29 | `reinforcement_counter`, `garrison_respawn_counter` | implemented / land caller excluded | XML-authored independent top-left timer indicators under HCB-62. The reinforcement timer is a land transport cooldown, with its land caller outside space scope. The garrison respawn counter is created, placed and updated like the other but never drawn (HCB-62); the live space free-garrison deadline is still published | X, debug build; HCB-62, WSL-24/29; owner 11-26: retail shows no garrison timer |
| HCB-30 | `skirmish_upgrade` | partial | The retained tactical research dock binds the authored frame variants, build dial, scale, font and text styling; inherited sidebar flags gate pending/completed allied upgrade rows. Interdictor/corruption overlays remain deferred | X; production rules; tactical retail capture |
| HCB-31 | `pause_shell`, `text_attack`, `attack_button` | implemented | `battle_overlay.cpp`, `tactical_hud_build.cpp`: native pause shell and Resume action | X; battle time rules; pause not opened in R1 |
| HCB-32 | `Movie_tactical` | implemented | `TacticalHud` plays movies at this slot through `movie_player.cpp`: the faction's hologram with the campaign battle's intro speech (SND-69) and a story plot's command-bar movies (WST-48), looped or once, and `STOP_COMMANDBAR_MOVIE` | X; live playback not observed in R1 |
| HCB-33 | `tutorial_text_back`, `tutorial_text`, `gui_dialog_tooltip`, `target_type_back` | missing | No generic tactical tutorial/dialog-tooltip/target-type panel consumer; general tooltip applicability must be captured before styling | X; not exercised in R1/R2 |

## Movie camera and retreat evidence

| Rule | Observed behavior | Evidence |
|---|---|---|
| HCB-11a | The movie-camera button activates automatic close-up shots of live battle objects. The tactical HUD and world selection markers disappear while letterbox bands are drawn; the battle continues. This is a local presentation mode, separate from tactical overview and pause. | R4; debug build, movie-mode initialization and letterbox activation |
| HCB-11b | Escape leaves movie mode and restores the tactical HUD and camera. A Space press in the observed movie mode leaves the mode active; it must not be treated as an exit command on that evidence. | R4 |
| HCB-11c | `Camera_FX_Manager_Letterbox_Height` controls each band's fraction of the screen height. Letterbox activation disables the game-mode GUI; the stock value is `0.085f`. The bands belong to the cinematic camera, not to the movie button: the project reads the height once for the whole HUD, so a command bar without `b_camera_t` still gets the bands when the camera starts from its key. They slide in and out over half a second (BCAM-04); retail capture of the steady state shows opaque black bands of 0.085 of the screen height each, the HUD fully hidden and the scene running under the band edge. The movie button can reset a tactical camera that differs from its defaults before attempting movie activation. | debug build, letterbox activation and camera button; effective constants XML; retail rig capture of the steady battle camera |
| HCB-11d | Project presentation-only fallback: follow the first own visible object, or the first visible object when none is own, with a gentle orbit. Radius is half the tactical camera's planar offset, bounded below by four near-plane lengths; height is one fifth of that radius and yaw advances 0.1 radians per second. Freeze and retain the tactical frame, cancel held inputs, hide tactical controls/world marks, and consume Escape to restore it. End the mode when its subject disappears. Retail interesting-object selection, shot cuts and reset-before-movie remain fidelity follow-ups; this is not a reconstructed retail director. | project policy, permitted presentation-only fallback; HCB-11a..11c |
| HCB-15a | No retreat action is offered in the observed stock standalone space skirmish: the button is disabled and its click has no effect. This observation does not qualify campaign retreat, a multiplayer surrender flow or every authored scenario. | R4 |
| HCB-15b | The space command-bar update enables `b_retreat` when the tutorial permits retreat, the local player is a conflict participant with a playable faction, the battle is not multiplayer tactical and no victory is pending; during the opening lockout it is disabled and its build dial shows one minus the remaining share of `Space_Retreat_Allowed_Countdown_Seconds`, otherwise the dial is full. Its press toggles: a local retreat underway is cancelled, otherwise retreat starts directly or through the retreat dialog (WAR-65). Starting blinks the button; the blink stops when no retreat is underway. A local forced countdown keeps the enabled blink, but its press queues neither cancellation nor a new start: the cancellation request returns without an event for a forced retreat (WR-74). A press while disabled plays the GUI negative-feedback event; a refused start plays the faction's not-allowed or reason event. Prevention and superweapon refusals therefore leave the button enabled. Project choices: the blink uses the selected art with the pause button's additive half-second flash, and our escape phase disables the button. Retail appearance of a campaign countdown remains a capture qualification (GHUD-C14). | debug build, tactical space command-bar update, retreat eligibility, retreat toggle, cancellation request and start; X |

## Help and objectives evidence

| Rule | Observed behavior | Evidence |
|---|---|---|
| HCB-16a | In the observed stock standalone Coruscant space skirmish with empty selection, clicking the help control opens no help panel or text. A second click also leaves the tactical view without a help panel; no panel-closing interaction is established because none opened. The XML-authored help art and text components alone do not establish tutorial, campaign or custom-scenario admission. | R5; X |
| HCB-17a | In the same skirmish, clicking the holocron opens no objective panel or objective list. Hovering it displays **Mission Holocron**, an ordinary tooltip rather than objective text. No generic skirmish objective wording or panel-closing interaction is established. Campaign and authored story-objective admission remain outside this observation. | R5; X |

The effective XML authors separate help and objective backgrounds, text styles
and objective-state icons. Their presence does not require showing an empty
panel or inventing a destroy-enemies objective in this skirmish. The observed
controls need no new panel presenter for standalone space skirmish; reusable
campaign/tutorial panels require evidence from those modes.

## Player beacon evidence

The combined retail session establishes standalone button activation. Debug-build
observations qualify ally visibility, replacement and lifetime. Activation
and expiry service ordering are separate questions; no service cadence is inferred
from the authored lifetime.

| Rule | Observed behavior | Evidence |
|---|---|---|
| HCB-12a | The beacon button activates point placement when its placement-delay gate is clear. Clicking it again cancels placement and clears the gate. Activation initializes that gate from `BeaconPlaceDelay`; this is not the beacon's lifetime. | debug build, button activation and mode setter |
| HCB-12b | Executing a placement removes the issuer's existing multiplayer beacon objects before creating the new faction beacon at the transmitted position and facing. Different issuers retain independent beacons. | debug build, placement execution |
| HCB-12c | Beacon visibility uses the owner's ally relationship to the observer. Placement sound and the authored radar event are also admitted for the local observer only when allied to the beacon. Enemy observers do not receive those visual/audio cues. | debug build, visibility admission and placement execution |
| HCB-12d | The deletion deadline is the current logical frame plus `Beacon_Lifetime_In_Secs` multiplied by logical frames per second and rounded to the nearest integer. Stock beacon authoring uses 10 seconds; replacements obtain a new lifetime. | debug build, deadline calculation; effective beacon XML |
| HCB-12e | The stock standalone button enables placement without a selected unit. The world click produces the faction beacon model and a minimap cue. The later capture no longer shows either marker. | R4; no two-human retail observation |
| HCB-12f | Project integration: the human command carries only a fixed-point position and no unit list. Agreed setup stores each issuer's resolved faction beacon type and rounded lifetime. Ordered command application replaces that issuer's beacon; expiry compares the agreed command tick with its stored deadline. State and metadata are bounded by the player limit, with no entity-service scan. Local activation uses the authored millisecond delay on the presentation clock; right click or Escape cancels placement as a project input policy. World/minimap/audio admission uses allied snapshots even outside sensor coverage. | project protocol and input policy; HCB-12a..12e; exact retail expiry-service order is not claimed |
| HCB-12g | The beacon button is a Button: its `Blank_Texture_Name` backing, its `Icon_Texture_Name` ping icon, then the hover, selected and disabled art, drawn in that order over the icon like the ability and reinforcement buttons (CBA-07, PU-70, TM-14). The stock hover and selected art (`i_button_heros_over.tga`) is a translucent frame and the stock disabled art (`i_button_disabled.tga`) a translucent dim, so the icon shows through each state, including the placement-delay window after a placement (HCB-12a). The special weapon button and the order buttons draw the same way. A component without `Selected_Alpha` (the order buttons) adds its selected art instead of blending it, as the reinforcement button does (PU-70), so its icon stays visible while the mode is armed; that armed look of an order button has no retail still yet (unverified). | debug build, button draw order (CBA-07, TM-14); effective command-bar XML and its texture atlas alpha |
| HCB-12h | `b_beacon_t` is a text button with an empty `Icon_Texture_Name` and the minimap button's state art. Its activation is the same radar-ping click as `b_special_weapon2`'s, and no shell model has an anchor for it, so retail draws nothing for it over `b_special_weapon2`. It stays unwired. A mod shell that anchors it is not supported yet (fidelity list). | debug build, component logic table (both names run the same click); effective shell models and command-bar XML |
| HCB-12i | Land battles (legacy EAWR-9426) use the same beacon as space: the tactical shell is shared, the faction tag `Multiplayer_Beacon_Type`, the object's `Beacon_Lifetime_In_Secs` and the `BeaconPlaceDelay` constant carry no domain, and the beacon object authors both a land and a space model (the same file in stock data). Our land session admits the beacon payload with HCB-12b..12d unchanged (one slot per issuer, allied publication, lifetime from the start's rule). A land placement carries the picked ground height as its z; a space placement keeps z 0. The land minimap is not built yet, so the minimap icon and radar-event ring wait for it (fidelity list). The debug-build reads of the click, the placement execution and the deadline calculation (HCB-12a, 12b, 12d) contain no battle-mode test: they take the active mode's object manager, so the rules are one set for both domains. Retail transmits the placement's z; the project did not until this row. No two-human land recording exists (unverified by picture). | debug build (click, placement execution, deadline calculation); effective faction, object and constants XML; shared shell; project input policy |

`Multiplayer_Beacon_Type` supplies the faction's object type. Its authored
`Space_Model_Name`, `Radar_Icon_Name`, `Radar_Icon_Size`,
`Beacon_Radar_Map_Event_Name` and `SFXEvent_Beacon_Placed` describe the separate
world, minimap and audio cues. The existing population, minimap and SFX presenters
apply the authored model, icon, size, radar-event animation and sound.
No facing is transmitted by the ordinary point-placement adapter; the beacon keeps
its default facing (retail's world-click caller also sends an all-zero facing, in space and land alike). The empty-icon `b_beacon_t` component has no shell anchor and stays unbound (HCB-12h).

HCB-12f wire format: coordinator-allocated order kind 24 uses replay opcode 29,
three signed 64-bit fixed-point coordinates and an empty unit list. Opt-in header
extension 9 stores version 1, a 32-bit row count and sorted rows of player ID
(32-bit), lifetime frames (32-bit) and type ID (64-bit). The canonical `BECN`
block appears only with active beacons: version 1, 32-bit count, then sorted
rows of player ID, reserved zero (both 32-bit), type ID, three fixed-point
coordinates, placement tick, expiry tick and sequence (all 64-bit). Unavailable
rules reject with reason 20. No beacon-specific event kind is required.

## Tooltips and world controls

| Rule | Components | Status | Our consumer / remaining work | Evidence |
|---|---|---|---|---|
| HCB-34 | `tooltip_back`, `tooltip_name`, `tooltip_price`, `tooltip_icon`, `tooltip_left_text` | partial | `HudShellButton::tooltip` retains only the first key, without a generic runtime presenter. Unit cards and hardpoint tooltips have dedicated paths; command/build/world-unit tooltips need shared coverage | X, R1, W WU-51/52; generic command hover not captured |
| HCB-35 | `encyclopedia_back`, `encyclopedia_header_text`, `encyclopedia_text`, `encyclopedia_icon`, `encyclopedia_right_text`, `encyclopedia_center_text`, `encyclopedia_cost_text` | partial | `tactical_hud_build.cpp`, `unit_cards_view.cpp`, `unit_cards.cpp`: delayed card popup with name/description/class/matchups. Some fields/placement are bespoke; not a universal world/build/button popup | X, R1, S P rules |
| HCB-36 | `zoomed_back`, `zoomed_header_text`, `zoomed_text`, `zoomed_right_text`, `zoomed_center_text`, `zoomed_cost_text` | missing | No expanded encyclopedia presenter; popup activation needs retail observation | X; not exercised in R1/R2 |
| HCB-37 | `st_grab_bar`, `st_health_bar` | partial | `world_ui_view.cpp`, `world_ui_bars.cpp`, `world_ui_prepare.cpp`: squadron icon/group text/health. Some world art/layout uses WU settings rather than every component field | X, W WU-23; R2 world marks |
| HCB-38 | `st_bracket_small`, `st_bracket_medium`, `st_bracket_large` | implemented | `world_ui_bars.cpp`, `world_ui_view.cpp`: selected/hover brackets by world UI rules | X, W WU rules |
| HCB-39 | `st_health`, `st_health_medium`, `st_health_large`, `st_shields`, `st_shields_medium`, `st_shields_large` | partial | `world_ui_bars.cpp` shows loaded-world-rule bars; not all XML overlay/animation flags applied | X, R1/R2, W WU-10..15 |
| HCB-40 | `st_control_group`, `st_ability_icon` | implemented | `world_ui_prepare.cpp`, `world_ui_bars.cpp`: group fonts and active-ability marks | X, R2, W WU-43/44 |
| HCB-41 | `st_garrison_icon` | implemented | `world_ui_bars.cpp`: garrison flag with WU-37..40 provenance | X, W WU-37..40; R1 has no inspected garrison |
| HCB-42 | `st_hero_icon`, `st_hero_health` | missing | No separate hero world portrait/health component consumer; ordinary unit/card/ability marks do not implement these components | X; hero behavior not exercised in R1/R2 |
| HCB-43 | `st_power`, `garrison_slot_icon` | not-in-space-skirmish | Power template has no lookup consumer in the inspected debug-build component callers; garrison slots are occupied land transport/bunker slots, not carrier reserves | X, D1, HCB-63 |
| HCB-44 | `good_hero_frame`, `evil_hero_frame`, `hero_slot_good00..10`, `hero_slot_evil00..10`, `hero_hb_good00..10`, `hero_hb_evil00..10` | partial | `hud_shell.cpp#hero_frame`, `hero_tray.cpp#collect_heroes`, `hero_tray_view.cpp`: each side is its own centred manual shell (`i_main_hero_frame_*`, art variant per hero count), slots draw ring, portrait and health bar; the galaxy hero bar (`hero_map_bar.cpp`) draws the same frame art (the variant of its first-row count) behind its portraits, WGUI-89. Placement (retail capture 10-20: local team top right, opposing top left), order, fog and overflow are `HeroTrayPolicy`/`Placement` values pending the retail capture (U-12); clicks are a later change (WHE-47/48) | X; hero-rich retail still required |
| HCB-45 | `generic_collision` | implemented: nonvisual hit fallback | Existing shared shell alpha/component hit mask consumes anonymous HUD-art hits (UI-I2); this empty Icon template is an input sentinel, not collision feedback art | X, D1, HCB-63 |
| HCB-45 | `generic_flytext` | partial | Shared XML readout presenter, logical-age view and gallery probe; real bounty awards await their accounting/caller feature | X, D1, HCB-64 |
| HCB-45 | `bribed_icon`, `surface_mod_icon`, `remote_bomb_icon` | not-in-space-skirmish | Bracket predicates are shared, but stock activation comes from land bribe, terrain surface effects and saboteur bombs | X, D1, HCB-63 |
| HCB-46 | `pb_switch`, `pb_switch_recharge` | not-in-space-skirmish | Bombardment requires land mode (HCB-46a/b) | X, D1, HCB-63 |
| HCB-46 | `sl_switch`, `sl_switch_recharge` | implemented: GC space | Independent local SUPER_LASER holder lookup without selection; tactical production hides the controls in skirmish | X, D1, HCB-63; (legacy EAWR-7230) |
| HCB-47 | `deathstar_switch`, `DS_Countdown_Timer` | partial | `superweapon_switch.hpp` (engine-free presenter from the snapshot's TSW-13 rows), `hud_shell.cpp`, `tactical_hud_build.cpp`, `battle_input_special.cpp`, `command_sink.cpp` (verb `tactical_superweapon`), `battle_audio_prepare.cpp`. The switch keeps its authored shell slot and shows while any super weapon object exists, whoever owns it; it is enabled only for the owner of a ready object (first alternate icon), shows the base icon otherwise, and a press sends the TSW-07 power-up request, plays the object's own press event on accept and the generic negative-feedback event on a refusal (the gate and phase are the simulation's own admission, TSW-07). An accepted press plays the five alternates once at Anim_FPS and the lever stays down (never reset). The readout (the dial art and font of `DS_Countdown_Timer`, text `' %03d.%03d'` seconds and thousandths, green approaching, red ready, hidden once fired) is placed by the shell's bone of the component's name (a bone without a mesh, like the hero health bars): the dial art keeps its texel size (220 x 97 in the atlas) around the bone, scaled by the shell placement, and the left-justified text starts at the bone plus `Text_Offset` (-46, 0) in the component's point size on the HUD reference height, with the shared command text-button bold request, full hinting and integer advances (GHUD-S66), and a one-device-pixel black outline (four stroke units in the pinned font renderer); a shell without the bone puts the dial at the top centre of the viewport (unverified). Unverified and marked: which tooltip key shows when (too far while not ready, the ready text while ready and once fired, since the played run showed the same text before and after the click, TSW-C3), the approach tint (retained light green until an approach capture exists; ready uses opaque red sampled from TSW-C2), the command bar's own conditions (space mode, the evil-faction name, no hide counter: none is wired, so the switch shows for any faction and mode), whether the second field is thousandths, whether the switch resets after the sequence, the shell anchor's 8-unit lift. The TSW-C2 ready reference puts the outer digits over the balance wedges, so the authored position and size are retained rather than shifting the dial. The ready and not-ready lever textures differ by the lamp; both keep the handle up, and only the click animation pulls it down. Deviations from the walked code, on owner feedback from a played run: a pull of the lever on an owned switch that is not ready (still approaching) answers with the generic negative-feedback event and sends nothing, where retail takes no click at all; once the sequence has run the lever is down and a pull stays silent; the pointer's rect is the whole lever panel (the shell's mesh slot and the drawn art, plus a 6-unit rim) rather than the mesh slot alone. Deviation: retail latches the fired flag on any click, even a refused one; here the lever goes down on the first snapshot that shows the sequence running (a click only queues a request), so a request the simulation refuses leaves the switch usable. Not wired: the `destroy planet` key command | X; debug build TSW-W7/W8, played runs TSW-C2/C3 (space-tactical-superweapon-walks.md), TSW-13; tooltip mapping and the attacker-case look not captured |
| HCB-48 | `lt_weather_icon`, `tooltip_icon_land` | not-in-space-skirmish | Land weather/land tooltip art; no space consumer | X |

| HCB-56 | `cs_ability_button`, `cs_ability_text` | missing | No generic world ability button/caption component presenter; space activation unverified | X; debug admission/capture required |

## Other XML components

The remaining names are excluded from this space-skirmish audit, not declared
implemented elsewhere. The exclusion index below lists exact singleton names and
numbered families from X so a component is not silently missed. GC implementations
must be checked on their own branch; absence here is not a GC verdict.

<!-- HCB-49 exclusion index is generated from the audited XML name set. -->

| Rule | Excluded component(s) | Status / mode |
|---|---|---|
| HCB-49 | `advanced_planetary` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Allegiance_A` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `attack_button_single` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `autoresolve_shell` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `b_camera_g` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_Create_00..b_Create_25` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_dial` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_droid_help` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_fast_forward` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_filters0..b_filters3` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_option_g` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_planet_left` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_planet_right` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_planet_tab` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_play_pause` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_quick_ref` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_scroll_left` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_scroll_right` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_space_tab` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_story_arc_g` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_underground` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_zoom` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `b_zoom_adv_map` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `back_button` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `balance_pip` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `bm_0000`, `bm_0001`, `bm_0100`, `bm_0101`, `bm_0200`, `bm_0201`, `bm_0300`, `bm_0301`, `bm_0400`, `bm_0401` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `bm_close` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `bm_frame` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `bm_tech_level` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `bm_text_steal` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `bm_title` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `bm_title01` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `bm_title_000`, `bm_title_001`, `bm_title_100`, `bm_title_101`, `bm_title_200`, `bm_title_201`, `bm_title_300`, `bm_title_301`, `bm_title_400`, `bm_title_401`, `bm_title_4010`, `bm_title_4011`, `bm_title_402`, `bm_title_403`, `bm_title_404`, `bm_title_405`, `bm_title_406`, `bm_title_407`, `bm_title_408`, `bm_title_409` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `bribe_display` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `build_pad00..build_pad79` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `building_cap_number` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `building_cap_text` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `c_filters0..c_filters3` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `c_option_g` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `choice_button_left` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `choice_button_right` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `corrupt_button_icon_a` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_button_icon_b` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_button_icon_c` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_close` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_cost_a` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_cost_b` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_cost_c` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_icon_00a`, `corrupt_icon_01a`, `corrupt_icon_02a`, `corrupt_icon_03a`, `corrupt_icon_04a`, `corrupt_icon_05a`, `corrupt_icon_06a`, `corrupt_icon_07a` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_icon_00b`, `corrupt_icon_01b`, `corrupt_icon_02b`, `corrupt_icon_03b`, `corrupt_icon_04b`, `corrupt_icon_05b`, `corrupt_icon_06b`, `corrupt_icon_07b` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_icon_00c`, `corrupt_icon_01c`, `corrupt_icon_02c`, `corrupt_icon_03c`, `corrupt_icon_04c`, `corrupt_icon_05c`, `corrupt_icon_06c`, `corrupt_icon_07c` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_planet_defiler_00`, `corrupt_planet_defiler_01` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_planet_title00`, `corrupt_planet_title01` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_text00a`, `corrupt_text01a`, `corrupt_text02a`, `corrupt_text03a`, `corrupt_text04a` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_text00b`, `corrupt_text01b`, `corrupt_text02b`, `corrupt_text03b`, `corrupt_text04b` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_text00c`, `corrupt_text01c`, `corrupt_text02c`, `corrupt_text03c`, `corrupt_text04c` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_title_a` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_title_b` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corrupt_title_c` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `corruption_shell` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Day_Counter_text` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `drage_drop_text` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_bounty_hunter` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_build` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_conflict` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_corruption_icon` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_corruption_text` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_credit_bar` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_enemy_hero` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_ground_icon` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_ground_level` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_ground_level_pips` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_ground_sell` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_hero` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_hero_icon` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_planet_ability` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_planet_fleet` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_planet_land_forces` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_planet_name` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_planet_ring` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_planet_value` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_political_control` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_radar_blip` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_radar_view` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_smuggled` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_smuggler` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_space_icon` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_space_level` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_space_level_pips` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_special_ability` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `g_weather` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `graph_left` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `graph_left_resolve` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `graph_right` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `graph_right_resolve` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `ground_forces_text` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `h_0000`, `h_0001`, `h_0100`, `h_0101`, `h_0200`, `h_0201`, `h_0300`, `h_0301`, `h_0400`, `h_0401`, `h_0500`, `h_0501` | not-in-space-skirmish: hero recruitment panel (X) |
| HCB-49 | `h_close` | not-in-space-skirmish: hero recruitment panel (X) |
| HCB-49 | `h_name_00..h_name_11` | not-in-space-skirmish: hero recruitment panel (X) |
| HCB-49 | `h_price_00..h_price_11` | not-in-space-skirmish: hero recruitment panel (X) |
| HCB-49 | `h_title` | not-in-space-skirmish: hero recruitment panel (X) |
| HCB-49 | `hack_close` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `hack_cost` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `hack_hack` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `hack_shell` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `hack_text_00..hack_text_06` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `hack_title01` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `i_blackmarket_encycl` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `i_corrupt_encycl` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `i_main_commandbar` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `i_main_organize` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `i_planet_image` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `icon_fleet01`, `icon_fleet02`, `icon_fleet03` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `land_art_ALT0` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `land_fleet_00..land_fleet_19` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `map_overlay_shell` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `map_shell` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `map_window` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `market_00..market_04` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `market_close` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `market_frame` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `market_tech_level00..market_tech_level04` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `market_title00..market_title13` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Movie_galactic` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Pad_00..Pad_09` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `pending_battle_shell` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `planet_bonus` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `planet_info` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Planet_name_text` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Planet_structure_00..Planet_structure_08` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Planetary_Income_number` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `q1_0000`, `q1_0001`, `q1_0002`, `q1_0003`, `q1_0004`, `q1_0005`, `q1_0006`, `q1_0100`, `q1_0101`, `q1_0102`, `q1_0103`, `q1_0104`, `q1_0105`, `q1_0106`, `q1_0200`, `q1_0201`, `q1_0202`, `q1_0203`, `q1_0204`, `q1_0205`, `q1_0206`, `q1_0300`, `q1_0301`, `q1_0302`, `q1_0303`, `q1_0304`, `q1_0305`, `q1_0306`, `q1_0400`, `q1_0401`, `q1_0402`, `q1_0403`, `q1_0404`, `q1_0405`, `q1_0406`, `q2_0000`, `q2_0001`, `q2_0002`, `q2_0003`, `q2_0004`, `q2_0005`, `q2_0006`, `q2_0100`, `q2_0101`, `q2_0102`, `q2_0103`, `q2_0104`, `q2_0105`, `q2_0106`, `q2_0200`, `q2_0201`, `q2_0202`, `q2_0203`, `q2_0204`, `q2_0205`, `q2_0206`, `q2_0300`, `q2_0301`, `q2_0302`, `q2_0303`, `q2_0304`, `q2_0305`, `q2_0306`, `q2_0400`, `q2_0401`, `q2_0402`, `q2_0403`, `q2_0404`, `q2_0405`, `q2_0406`, `q3_0000`, `q3_0001`, `q3_0002`, `q3_0003`, `q3_0004`, `q3_0005`, `q3_0006`, `q3_0100`, `q3_0101`, `q3_0102`, `q3_0103`, `q3_0104`, `q3_0105`, `q3_0106`, `q3_0200`, `q3_0201`, `q3_0202`, `q3_0203`, `q3_0204`, `q3_0205`, `q3_0206`, `q3_0300`, `q3_0301`, `q3_0302`, `q3_0303`, `q3_0304`, `q3_0305`, `q3_0306`, `q3_0400`, `q3_0401`, `q3_0402`, `q3_0403`, `q3_0404`, `q3_0405`, `q3_0406` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `q1_fleet`, `q2_fleet`, `q3_fleet`, `q4_fleet` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `queue00..queue09` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `radar_galactic` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `radar_galactic_adv_map` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `resolve_button` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `Slot_00` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `space_Pad_02`, `space_Pad_1` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `story_pending_battle_shell` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `Text_adv_help` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Text_Allegiance_A` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `text_attack_choice` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `text_attack_single` | not-in-space-skirmish: campaign pending battle / autoresolve (X) |
| HCB-49 | `Text_Credits` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Text_Day_Counter` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Text_Day_Credits` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `text_fleet1`, `text_fleet2`, `text_fleet3` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `text_galactic_help` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `text_hero` | not-in-space-skirmish: hero recruitment panel (X) |
| HCB-49 | `Text_Land_Fleet` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Text_Planet` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `Text_Planetary_Income` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HUD-POP-01 | `Text_Planetary_Pop` | space-skirmish registered population/cap readout below pause; effective component/bone and paired retail stills, see [unit cards](foc-unit-cards.md) |
| HCB-49 | `Text_Tech_Level` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `unit_cap_number` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `unit_cap_text` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `unit_pad00..unit_pad09` | not-in-space-skirmish: galactic / planetary / campaign (X) |
| HCB-49 | `weather` | not-in-space-skirmish: galactic / planetary / campaign (X) |

## Shared reuse and follow-up boundaries

**HCB-63: status-component applicability.** These are stock effective-XML
activation findings, not a prohibition on a mod defining different content.
The debug-build lookup audit covered the fixed component getter's 179 caller
names (190 overload bodies), with no failed exports. Bracket creation, update
and rendering were inspected together. No retail capture was needed to settle
these code gates.

| Component | Applies in space? | What shows, trigger and evidence |
|---|---|---|
| `st_power` | no | Authored 11-level Bar template. No lookup of this template occurs in the audited callers; bracket creation/update/render uses health and shields, with no power bar. No stock space unit or specialist activation found. X, D1. |
| `garrison_slot_icon` | land-only | One half-scale occupancy dot per `Num_Garrison_Slots`, alternate art for occupied slots computed from available slots; hidden for a death clone. Authored by land bunker, Gargantuan, HAV Juggernaut, Gallofree HTT and F9TZ transport types. Not free-garrison/carrier reserves. X, D1, effective unit XML. |
| `generic_collision` | yes, nonvisual | Empty Icon template returned for an unnamed/unbound shell collision or a tutorial-denied GUI component while HUD input is enabled. No unit/specialist trigger and no authored art. Existing shared UI-I2 hit masks already stop world input over anonymous shell art; tutorial admission belongs to its caller. D1, X; existing `hud_tests.cpp` opaque/transparent and screen-placement contracts. |
| `generic_flytext` | yes, tactical bounty feedback | Signed local credit award at the destroyed unit's retained position. No stock space-skirmish specialist grants its modifier; campaign racketeering and Nal Hutta's authored space upgrade can activate it in space battles. The land palace bounty upgrade is another source. Shared presenter implemented under HCB-64; bounty accounting/callers remain separate. D1; effective bounty/faction/planet XML. |
| `bribed_icon` | land-only | Admitted bracket's tactical-bribed predicate selects the authored bribe icon. The only stock ability holders are land Tyber Zann and his prologue variant; his space ship has no tactical bribe. D1; effective ability-holder XML. |
| `surface_mod_icon` | land-only | Uses the combatant's nonempty terrain modifier icon, falling back to the first team member that has one. Replaces the template's placeholder art with `Surface_Settings/Status_Icon_Name`; stock terrain surface events/holders are land-only and space units author no `SurfaceFX_Name`. D1; effective surface and unit XML. |
| `remote_bomb_icon` | land-only | Shows on an admitted bracket with a remote bomb attached. The stock placement holders are Underworld Saboteur and its team/demo variants, all land content; no stock space placement holder. D1; effective ability-holder XML. |
| `pb_switch` + `pb_switch_recharge` | land-only | Visible only with valid local-player planetary bombardment in land mode. Ready uses alternate switch art and enables it; waiting uses ordinary art and disables it. The skirmish bar tracks the enable term (HCB-46a). D1, X. |
| `sl_switch` + `sl_switch_recharge` | GC-only (space tactical) | Requires space mode **and no tactical production**, then a local SUPER_LASER holder (Eclipse or Death Star II). Ready uses alternate art/enables the switch; active/recharging disables it, and active forces recharge progress to zero. Death Star presence relocates this action to the first selected-card slot with the ability icon/dial. Hidden in stock space skirmish. Implemented by `superlaser_switch.hpp`, the shell adapter and the existing targeted ability request path (legacy EAWR-7230). D1; effective superweapon unit XML. |

- **HCB-64:** `generic_flytext` is local tactical bounty feedback. A positive
  bounty awarded to the local player produces a signed credit amount at the
  destroyed object's retained target position. The producer checks hostile
  final-blow ownership and the recipient's faction bounty modifier; an ally of
  the killer can receive its own modifier's award. It is not generic damage
  text, bribery feedback or the `generic_collision` component. Stock bounty
  sources are the land `UL_Bounty_Upgrade`, campaign racketeering and the
  `NalHutta_Planetary_Advantage` (authored for both space and land). No named
  stock space-skirmish specialist supplies a bounty modifier in the inspected
  effective XML. The shared presenter accepts prepared text, creation frame
  and a caller-projected retained position; the bounty accounting/caller
  remains a separate feature, tracked by the bounty tag registry.
  The XML authors its font, point size, colour, emboss, outline, text offset
  and justification. Stock uses yellow 7-point medium text with emboss and
  no outline. The text is centred at its projected point by default; authored
  left/right justification overrides that default. Relative logical age
  moves it up **70 screen pixels over 60 frames**, with no distance or UI-scale
  multiplier on that travel. It stays opaque through age 30, then its byte
  alpha falls linearly to zero at age 60; it is removed after age 60.
  Empty text and a projection behind the camera draw nothing. The presenter
  advances no clock and changes no game state. `hud_readout_style` and
  `HudIconTextRenderer` provide the same style/font/text-cell path as HCB-61;
  the flytext adapter adds measured text centring and caller alpha. Evidence:
  D1, effective component XML, bounty upgrade XML and `Space_Upgrade_Type`.

- **HCB-61:** `Text_Tactical_Tech` uses its shell bone, XML font, colour and
  left justification. The displayed value is localized `TEXT_TECH`, a space,
  then the highest displayed technology among allied players of the local
  faction. Multiplayer space hides it; Consortium campaign also hides it.
  Project rule: the Consortium is the faction `Corrupt_Side_Name` names
  (`Underworld` when the data names none), so a mod's own faction shows its
  level. Whether the original asks for that name or for the literal one is not
  verified; stock data gives the same answer.
  Campaign displayed levels include the faction's
  `Displayed_Tech_Level_Adjustment`; multiplayer displayed levels are raw tech.
  The shared presenter accepts the caller's prepared displayed level and mode.
  A playable land skirmish refreshes the label from the published local and
  same-faction allied ledgers. A queued upgrade counts only on completion.
  The label keeps its authored anchor above the radar and its text box ends
  before the adjacent credits. Spectator and replay views stay hidden.
  The space-skirmish caller supplies its published economy level and remains
  hidden. The campaign space-battle caller (the galactic host, at the hand-off)
  supplies the highest displayed technology among the local player and its allies,
  each player's internal current technology plus its own faction's adjustment
  (`allied_displayed_tech`); gameplay keeps the raw value. It is read once when the
  battle starts, so a technology change made by a story script during the battle
  does not refresh the label. A LAN/co-op campaign is a multiplayer game: its space
  battles get no value and keep the label hidden. Evidence: debug build, R3, effective XML.
- **HCB-62:** The two `No_Shell` timer components are independent top-left
  indicators, not selected-unit-card overlays or authored carrier reserve counts.
  `garrison_respawn_counter` reads the local player's free-garrison waiting
  timer under WSL-24/29. Committed deadlines and authored duration are copied
  into immutable presentation snapshots at initial and completed-tick publication;
  this metadata is excluded from canonical snapshot bytes, state hashes and replay.
  The viewer filters by local player and derives progress at the presented tick.
  **The garrison indicator is never drawn (legacy EAWR-3808).** The original's space and land
  grab-bar update creates the component, places it at the row start, and the
  free-garrison timer shows, updates and hides it (multiplayer tactical games only,
  local player only, WSL-23/24/29), but its grab-bar render pass walks only the
  per-unit grab-bar map and no render path reaches this component; the owner and a
  retail capture agree that no counter appears during the wait. The remake keeps
  the timer, the progress derivation and the row slot (the next timer is offset by
  the indicator's scaled icon width plus 5 once it has been created) and draws
  nothing for it. Evidence: debug build (EWSL-14/16 call sites, grab-bar render
  pass), owner 2026-11-26, retail comparison on the ticket.
  `reinforcement_counter` reads the elapsed fraction of
  a local land transport's reinforcement cooldown, and expires when that delay
  completes; it has no space reserve caller. The timer row starts at 30 reference
  units from the left and 60 from the top. The garrison indicator comes first;
  land transport indicators follow, separated by scaled texture width plus 5
  reference units. Both use their XML icon, blank art, build dial, scale and
  colour. XML blinking fields are retained in the shared style, but these
  inspected timer activation paths do not request blinking. Evidence: debug
  build creation, progress and space/land placement consumers; effective XML.

- **HCB-50:** GC can reuse `CommandBarCatalog`, shell anchors/reference scaling,
  atlas/texture resolution, component button states, `HudShellButton`, font/text
  providers, `EawrHudButton`, and the card/ability/minimap/production presenters.
  Keep the input adapter separate: tactical `TacticalIntent` is not a galactic command.
- **HCB-51:** A shared tooltip view should accept content/style/anchor data from
  callers. Existing card encyclopedia content and hardpoint names are useful inputs;
  neither proves command/build/world-unit hover coverage. Coordinate GC coverage
  with its WGUI and GHUD inventory rather than duplicating a tactical-only popup.
- **HCB-52:** HUD-POP-01 presents the published tactical economy count/cap through
  `population_text` and the authored `Text_Planetary_Pop` component. Effective
  command-bar XML and paired retail stills source the presenter; GC supplies its
  own population source and `Text_Pop_Cap` binding.
- **HCB-53:** Waypoint needs authoritative retained destinations, append/replacement
  admission, completion and cancellation, replay/checkpoint encoding and worker-count
  equality. Attack/guard/stop interactions must be sourced before implementation.
- **HCB-54:** HCB-11a..11d and HCB-12a..12h now source the camera and beacon
  integrations. Remaining fidelity work is retail shot selection/reset behavior,
  optional beacon facing and a mod shell that
  anchors `b_beacon_t`.
- **HCB-55:** HCB-16a/17a establish no help/objective panel activation in the
  observed stock standalone skirmish. Campaign/tutorial admission remains separate.
  Expanded encyclopedia, hero tray and specialized
  world marks each need a bounded activation capture and
  their own consumer. Unverified admission is explicitly retained in HCB-33/36/42..46;
  it must not become a guessed implementation.

The waypoint queue now consumes `MaxWaypointsPerPath`; its registry entry retains the unresolved formation/timing scope.


## Waypoint behavior and project integration

| Rule | Behavior | Evidence / limit |
|---|---|---|
| HCB-57 | Waypoint toggles its mode and clears the other armed command modes. Left world and minimap placement produces queued point movement, including over hostile objects; the mode stays armed. Right release cancels it unless Alt is held. Alt also queues ordinary point movement; Ctrl+Alt guard suppresses queuing. No default keyboard binding is authored. | debug build, effective command bar XML |
| HCB-58 | Admission first checks `MaxWaypointsPerPath` (effective value 6). The constant is read as a C integer (leading digits only, no sign or range check) into 32 bits and the queue count is compared with it as unsigned, so an authored `-1` (Alliance at War) is 4294967295, no practical limit, and `0` accepts no queued point; a fraction keeps its whole part and text without digits reads 0. At capacity it ignores the new destination; below capacity an exact duplicate of the newest is ignored. Search older queued points from newest to oldest: strict planar distance below 80 marks the matched point through the newest for repetition and adds no new point. Otherwise append the destination without replacing the current leg. Repeated completed legs return to the queue's end. Replacement move, attack, attack-move, guard and stop clear queued point movement; accepted queued moves still run ability cancellation. | debug build (constant parse and queue admission); existing order cancellation rules |
| HCB-59 | Project completion seam: partitioned readiness reads the post-movement snapshot, then a stable entity-order reduction advances each ready ship formation or squadron team independently before ordered planning of the next leg. Early completion evidence confirms all-member arrival is serviced after ordinary locomotion and targeting, with same-frame planning and no second movement. FS-37/38 and FC-66/67 define the arrival phase and per-formation boundary. Queue admission visits each existing movement group once, including unselected members; directly selected craft are promoted to their team for queued movement. Units without a group form a new one. Each per-unit route retains the original coordinator command identity, including after its points drain; a replacement movement order detaches its recipients. Ready legs are grouped by coordinator and point identity, without a selection-wide arrival barrier. A retail done-state retry checks its one-second logical-frame deadline, but that is not proof of path-arrival advancement cadence. | debug build; FS-37/38, FC-66/67, FD-61; queued group admission and destination propagation |
| HCB-60 | Project replay format: Move opcodes 2 and 20 accept an optional eight-byte little-endian tail after unit IDs: version 1 then flags 1 (append). Absent tail retains legacy bytes; unsupported values are rejected. Nonempty queues add optional canonical state block `WYPT`: version 1, capacity, sorted unit count, then unit ID, active flag, chronological points with destination, hazard/repeat flags and original player/tick/sequence. Empty queues add no state bytes. These are project formats, not original-game serialization claims. | project design; replay and state compatibility contracts |

WYPT version 2 stores each route's optional coordinator command identity before its
active flag and chronological points. Ordinary coordinated movement retains an
empty route for later subset-selection queue admission; this changes state hashes
without changing ordinary movement. No old-format reader is retained. Snapshot
waypoint points are presentation copies and never enter canonical encoding.
The existing publication pass derives the nonempty-route readiness gate, so
empty coordinator identities do not introduce a per-tick completion scan.
Command admission is exempt from partitioned tick work: its stable member scan runs once per queued command, never per tick.

Retail shows the HCB-30 tactical research dock in space 1v1, team skirmishes and land battles. The viewer adapter wires the dock into both space and land battles (legacy EAWR-4419). It forms a single column flush to the right edge, about 60 reference units below the top at reference height 768. It shows local and allied pending research with percentage complete, retains completed research without a percentage, and removes a completed starbase level-up when its authored completion flag is false. Completed rows appear first, in completion order, with pending rows in observed start order; cancelling through the production queue removes its pending row. Completed-row hover uses the usual encyclopedia panel, while left and right clicks are inert. WPR-70 through WPR-77 record the retail capture observations. Completion order is the order of the completed upgrade objects' stable IDs (WPR-22), which the session hands out across all players and a save keeps, so a loaded battle lists the same order. A view opened mid-battle seeds its pending rows in ledger order, because the snapshot has no historical start timestamp. The order the original shows after a load is unverified.

The captured anchor and 38-reference-unit vertical pitch are presentation policy. The component `Offset` (-19,309) and `Default_Offset` (50,-38) consumer is unknown and these fields are not applied by this dock; identifying that consumer remains follow-up work. Existing authored textures, `Scale`, `Size` icon scale, font and text styling remain changeable through the component catalog.

**HCB-63 implementation (legacy EAWR-7230).** Effective `spaceunitssupers.xml:146-148` gives Death Star II
`DUMMY_STARSHIP`, galactic `SELECTABLE`, and space `TACTICAL_SUPER_WEAPON, IDLE,
ABILITY_COUNTDOWN, TARGETING`: there is no tactical SELECTABLE behaviour. It remains
unselectable. Lines 151-158 declare SUPER_LASER and its 60-second recharge and
10-second expiration; lines 173-180 declare User_Input, Capital/Frigate targets,
and range 0..20000. These values remain in the ability data path, never in the HUD.
The debug-build command-bar audit (D1) establishes that the independent switch finds
a local countdown holder without selection only in space without tactical production.
The presenter discovers holders from published ability rows; the existing ability-state
adapter supplies readiness and pending-command admission. Ready uses alternate art;
active forces recharge progress to zero. The ordinary switch and horizontal bar move
8 shell units up; when the planet-destruction switch exists the action uses the first
card slot shifted 5 units left, the SUPER_LASER icon and the card's recharge dial.
A click arms a targeted activation for that holder through the same world-targeting,
command scheduler and simulation validation as a selected ability. Selection stays intact.
The planet-destruction lever and its irreversible sequence are a separate control (HCB-47).
The super-laser
component's animation metadata is retained in the catalog but does not drive a click
animation: the audited update chooses ready/base art directly. Synthetic presenter and
shell contracts cover this path; no retail visual capture was available for this change.

## Land support (legacy EAWR-13924)

| ID | Observed behaviour | Evidence and implementation |
| --- | --- | --- |
| HCB-46a | Land uses the fourth alternate in the special weapon slot for bombing runs, initially disabled. Zero readiness draws the full dial. The separate orbital switch and meter appear only for a valid local bombardment with superweapons allowed. Their eight-unit depth translation preserves the shell's screen positions and hit box. In skirmish each meter follows its own held enable term. Each button enables when its last service reports availability and no strike of that kind is active. The orbital switch changes from ordinary art to its first alternate when ready. Neither click charges credits. The support purchase, recharge and consumption govern reuse. | Debug build, stock and mod land captures, shell and faction data, LC-58–68. The snapshot publishes both kinds by player when superweapons are allowed. |
| HCB-46b | A ready action targets terrain independently of selection. Both use the bombing cursor and a green or red faction decal. Its side is the bombing size or twice the orbital size. Fog or the strict interior of any raised shield blocks the point (LBS-06). For bombing runs only, a live object owned by another player, including an ally, blocks points on or inside its positive 3D prevention radius (LC-63). A blocked click gives negative feedback and leaves the action armed. Right click cancels. An allowed click sends the player and 3D point and exits targeting. Losing availability also cancels. | Debug build and stock inside/outside captures. Targeting and command admission share the bombing prevention check. |

The viewer accepts `--eawr-live-order <tick>:bombardment:<player>@x,y,z` and
`--eawr-live-order <tick>:bombing_run:<player>@x,y,z`. Scheduled orders go directly
to simulation admission, including refused points. The land viewer case uses the
same raised shield for a scheduled refusal and a local HUD refusal.

## Interface toggle (TOGGLE_INTERFACE, key-map index 88)

Retail evidence: GTX rig captures of the stock shipping FoC, 1280x720, `out/pw/hide-ui-hotkey/phase2b-sessions/` (paths relative to that
folder); the command and its default come from the key map ([keyboard map](../ui/keyboard-map.md), debug-build queries GQ-9031-A..C).

| Rule | Behaviour | Evidence |
|---|---|---|
| HCB-I1 | The command `TOGGLE_INTERFACE` (default I, rebindable, unbound = off) hides the command bar with its tray and the radar together, one press each way. In a space and in a land player battle the second press restores both. The key reads the player's key map; the lowest index wins a shared chord (KM-S5). | Space: `<capture>-20261202T012832Z-47edf9/step-20261202T013319861Z-click` (before), `.../step-20261202T013354205Z-key` (after I), `.../step-20261202T013427307Z-key` (after the second I). Land: `<capture>-20261202T013718Z-36f006/step-20261202T014238441Z-click`, `.../step-20261202T014312744Z-key`, `.../step-20261202T014346668Z-key`. |
| HCB-I2 | The galactic map does not react to the key: no effect there. | `<capture>-20261202T014504Z-773b91/step-20261202T014834449Z-click`, `.../step-20261202T014909468Z-key`, `.../step-20261202T014947036Z-key`. |
| HCB-I3 | What stays: the selected units' brackets and health bar (space), the land selection circle and health bar, and the pointer. The pause menu is drawn while the interface is hidden. | Same space and land paths; pause: `<capture>-20261202T012832Z-47edf9/step-20261202T013529481Z-key`. |
| HCB-I4 | In a space battle the hidden state survives the pause menu and the resume. | `.../step-20261202T013529481Z-key` (hidden again and paused), `.../step-20261202T013603722Z-key` (resumed, still hidden). |
| HCB-I5 | Unverified in retail, so kept as today (drawn): shield bars of a damaged unit, a drag rectangle, floating text, messages. Also unverified: save and reload, persistence across another mode. Project choice (not retail): the hidden state is local, never saved, and reset when the battle ends. | Not staged in the Phase 2b captures. |
| HCB-I6 | Project rule (owner 12-02, not retail): the developer console, and the multiplayer roster and chat window when they exist, follow the same switch: not drawn, and holding no keys or focus, while the interface is hidden; they return as they were. They subscribe to the one switch (`InterfaceSwitch`, `apps/viewer/src/interface_switch.hpp`). The console's own key opens nothing while the interface is hidden. | `eawr/presentation/ui/interface_visibility.hpp`, `console_overlay.cpp`. |
| HCB-I7 | Composition: the shell shows only when no reason hides it (overview, movie camera, script letterbox, story cinematic, the toggle). A toggle never un-hides what another reason hides, and leaving that reason restores correctly. | `command_shell_visible`, `TacticalHud::apply_shell_visibility`; test `interface_visibility` (`tests/ui/battle_input_tests.cpp`). |
| HCB-I8 | In a space skirmish paused with the time control, I hides the pause shell and Resume along with the command bar; another I restores them while still paused. The Escape menu remains visible when opened while hidden. Our tactical HUD applies this to space and land battles, including GC tactical battles; land, GC tactical and a pause initiated after hiding are extensions whose retail behaviour has not been observed. The galactic map and its separate pause banner do not follow the switch: I has no effect on that map (HCB-I2). | Shipping FoC 1600x900, `out/pw/9494-paused-hide-ui/findings.md`, session `<capture>-20261204T140858Z-c1117d`, steps `141357984Z` (paused), `141440584Z` (I), `141528984Z` (restored), `141904393Z` (Escape while hidden). Galactic map: Phase 2b captures in HCB-I2. |


Beacon visibility extension: the battle model's authored scale is multiplied by the
project's `beacon_space_model_scale` (3) in a space battle and by `beacon_land_model_scale` (1.2, 40% of the space size) in a
land battle. This presentation choice is not a retail data value. The screen-edge arrow has its own size.
The white silhouette expands back faces about the model bounds centre by `beacon_outline_pixels` (2 screen pixels); its
`beacon_outline_priority` (-1) draws the shell before the fill. The nearly white shell's
`beacon_outline_uniform_epsilon` (0.00001) keeps the shared per-instance colour uniform active.
`beacon_outline_projection_epsilon` (0.00001) guards the screen-space projection.
These are project presentation choices.

## Scrolling shell meshes (MeshAlphaScroll) (legacy EAWR-9689)

A shell model's mesh can use `MeshAlphaScroll.fx`. Awakening of the Clone Wars (Workshop 3387971722) authors one in
`i_galactic_controls.alo`: a `Scroll` mesh over the command bar's lower panel, `BaseTexture` `w_galaxy_select_scroll2.dds`,
`UVScrollRate` (0, 0.1176, 0.1020, 0). Evidence: the compiled effect and the model's own parameters (CEM-17,
[compiled environment materials](compiled-environment-materials.md)); retail captures of that mod, retail FoC (not the debug
build), the retail capture rig, 1600x900 windowed, `out/pw/9689-hud-scroll/retail/` (paths relative to that folder).

| Rule | Behaviour | Evidence |
|---|---|---|
| HCB-M1 | `MeshAlphaScroll.fx` is the alpha program (CEM-17): the mesh blends by source alpha over what is behind it, like `MeshAlpha.fx`, and its first texture coordinate is the authored UV plus time times `UVScrollRate.xy`. The texture repeats, so the offset wraps. | CEM-17; retail captures `<rig>-20261207T115851Z-351a40/capture-*-r1`, `-r2`, `-r3`: the panel's grid art is drawn with a line that moves along V from frame to frame. |
| HCB-M2 | `UVScrollRate` is a float2 effect parameter with the initializer (0, 0): a mesh that authors none does not scroll. The model authors it as a float3 or float4, and only x and y are read. | Effect declaration (CEM-17); the AotCW model stores a float4. |
| HCB-M3 | Consumers: the world renderer's `MeshAlphaScroll` family (CEM-17) and the shell meshes of the command bars, the pause shell, the reinforcement pane and the hero frames (legacy EAWR-9883). The inventory of sky and environment models (`plan/inventories/sky-model-surfaces.json`) names the shader only in a land-map model; it does not list the shell models (`i_*.alo`), so "no stock shell uses it" still needs a scan of those files. | Inventory of the sky models only. |
| HCB-M4 | The scroll runs while the game is paused. | Retail: after the pause button, the week counter stays at 6 across two captures 100 s apart (`capture-*-p1`, `capture-*-p2`) while the line moved between them. The mod sets `Animate_During_Galactic_Mode_Pause` no, so the clock is not the galaxy animation clock. |
| HCB-M5 | Unverified in retail: the exact speed against wall time (the captures only show direction and motion), whether the scroll follows frames or wall time, and a MeshAlphaScroll mesh on the battle HUD. The viewer runs its own clock in seconds, wrapped at the retail effect clock's 28800 s (`space::effect_clock_wrap_ticks`). | Not captured. |

Project choice, not retail: the shell mesh is drawn through the HUD's canvas items, with only the first-UV statement shared with the
world adapter (`legacy::mesh_alpha_scroll::scroll_declarations`, `scroll_vertex_line`); the pixel stage is the HUD's plain alpha
draw, as for every other alpha shell mesh. The pause shell, the reinforcement pane and the hero frames draw several meshes with one
canvas item or without a material, so they move the UV themselves by the same amount (`scrolled_shell_uv`) and are redrawn every
frame only while they show such a mesh. Each of them runs its own clock from the moment it exists, so two shells are not in phase.
