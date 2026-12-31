# Player settings and the options screen

The Options screen provides main-menu and in-game hubs (legacy EAWR-2927, EAWR-2923).

The facts come from the FoC debug build (profile reading and defaults, each options dialog's
activation and button handling) and from the effective data's dialog resources
(`guidialogs.rc`: the controls and their `TEXT_*` captions). Nothing here quotes original code,
names or addresses; evidence cells say "debug build".

## 1. The record

One versioned record, `PlayerSettings` (`eawr/presentation/ui/settings.hpp`, engine-free), holds
the option set of the options dialogs. Its text form is `eawr-settings <version>` followed by
`section.key=value` lines; a file of another version, or one that is not a settings file, loads
as the defaults. No compatibility is kept before 1.0: change the format, bump the version.

| Rule | Behaviour | Source |
|---|---|---|
| ST-S1 | Loading never fails: an empty, unreadable or foreign file is the defaults; a bad line is dropped and a bad value keeps its default, each with a note; an out-of-range value is clamped with a note. | project |
| ST-S2 | The first line carries the version (1). Any other version loads as the defaults. | project |
| ST-S3 | Numeric fields are integers (percent, step, permille, 0/1), so a round trip is exact and a slider's stop is the stored value. Online service text uses bounded single-line values. | project |
| ST-S4 | Settings are UI state (UI-C2): they never enter a replay or a hash. A setting that changes a game's rules goes through the setup and command seams, not into the simulation from the screen. | project; UI-C2 |

## 2. What is stored, and its default

| Rule | Option (retail control) | Stored as | Default | Source |
|---|---|---|---|---|
| ST-A1 | Master, effects, speech and music volume sliders | percent, 0..100 | master 37; effects, speech and music 75 | retail release capture: 75 each; owner-requested quieter master |
| ST-A2 | Movie subtitles check | 0/1 | on | debug build |
| ST-V1 | Full-screen mode size, windowed size, windowed check | integers, 0/1 | 800 x 600 both, windowed off | debug build |
| ST-V5 | Vertical sync check | 0/1 | on (FIFO) | owner-requested default; retail defaults off |
| ST-V1 | Gamma slider | permille | 1000 (1.0) | debug build |
| ST-V1 | Widescreen check, hardware cursor check | 0/1 | off, on | debug build |
| ST-V3 | Basic detail slider | 0..3 | 2 | debug build |
| ST-V4 | Eleven advanced detail values (texture, shader, water, shadow volumes, soft shadows, heat distortion, bloom, particle, mesh, shadow, environment) | -1 or a value | -1: follow the basic level | debug build |
| ST-P1 | Render profile (project-authored; see section 4) | automatic, retail, enhanced | automatic | project |
| ST-G1 | Tactical and galactic game speed sliders | step 0..4 (five steps) | 2 and 2 | debug build |
| ST-G2 | Camera scroll speed slider | stop 0..9, a value 0..3 in ten stops | stop 3 (1.0) | debug build |
| ST-G1 | Absolute scrolling, delayed tooltips, right-button scroll, both-buttons rotate, alternate mouse controls, simplified faction colours, ability autofire, ask for auto-resolve | 0/1 | on, off, off, off, off, off, on, off | debug build |
| PD-01 | Reinforcement areas only while placing | `gameplay.reinforcement_areas_only_while_placing`, 0/1 | on | owner request (legacy EAWR-5136) |
| CU-15 | Cursor size (Options > Tweaks, project-authored; `docs/behaviour/foc-cursors.md`) | `gameplay.cursor_size`, 1..3 | 1 (the art's own pixels) | owner request, 12-09 |
| ST-N1 | Network port (1234 is "use the default port"), NAT negotiation, firewall bypass, UPnP | integer, 0/1 | 1234, on, on, on | debug build |
| ST-N1 | Quickmatch default, connection speed, preferred faction, lobby locale | integers | 1 (land), 0 (modem), 0 (random), -1 (the game language) | debug build |
| ST-N2 | Online service (project-authored) | host, port, trust mode, certificate pin or CA file, relay-only preference, TURN provider | eaw.ernst.work, port 27020, system trust, empty pin and CA file, relay-only off, TURN auto | owner-requested public service defaults |
| ST-K3 | Camera keys | arrows / WASD | arrows (retail) | owner request |
| ST-P3 | Render thread: removed (Separate is the only mode; no Options entry) | none | Separate | owner request, 11-28 |
| ST-K1 | Key overrides (command name to key text) | map | empty: the project's keys | project |

The retail anti-aliasing level is not stored: its slider drives the render profile (section 4).
The full-screen mode's refresh rate, the audio provider name and the profile's name, colour and
last-game fields are not options and are not stored here.

ST-N2 applies those online defaults to new installs and older records with a missing or empty
`network.online_host`. A nonempty player host and its service settings are preserved. Clearing
the host field in Network Options saves
`network.online_unconfigured=1` beside the empty host, so that deliberate unconfigured choice
survives loading. The marker has no effect on a nonempty host. Migration changes no LAN options.
The Network page's Defaults action restores all seven online service defaults, including TURN auto;
it preserves LAN choices and clears the explicit opt-out when saved.

ST-A1 deliberately departs from the retail release's fresh-profile master of 0.75: the owner
requested that the master output be reduced by at least half. Master 0.37 scales every channel to 37/75 of its previous
default output, preserving their relative balance and BA-45's slider-times-channel model.
The new default fills missing values only; stored sliders retain their values. The front end's
continuous sound is menu music; the demo battle suppresses its own 3D effects and speech at
the source (MAT-18).

## 3. What each retail control does today

A control the build cannot honour is built disabled, with its reason as a tooltip (ST-O1). The
table of controls and reasons lives next to the record (`find_option_status`) and is a test.

| Rule | Control | Today |
|---|---|---|
| ST-A3 | Volume sliders | Heard at once on the run's shared audio buses (BA-45, section 5), with or without a battle; Cancel and Esc put the saved levels back; Accept saves; Defaults restores ST-A1 and previews. The front end, a battle and the demo battle start at the saved levels. The startup movies follow the master slider alone (FES-16). |
| ST-V2 | Resolution list | Windowed: applied to the window. Full screen: stored, and the window system keeps the display's own resolution. The list is the project's common sizes that fit the screen, the screen's own size, the window's current size and the saved sizes. |
| ST-V5 | Windowed check, vsync check | Apply applies changed values and stays; Accept applies changed values and leaves; Cancel leaves without applying. An unchanged Accept makes no video calls, including when accepting another page. Vsync, window mode/size, texture detail and render profile are compared independently against the last committed values. Apply is disabled until something changes. The shared engine apply also checks current mode, size, vsync and texture detail, including at startup. Vsync on requests FIFO directly. Render-profile setters compare current viewport values. Retail release capture confirms no visible display reset on unchanged Accept. |
| ST-P1 | Anti-aliasing slider | Four AA levels: Off, Low, Medium and High; independent supersampling Off / 1.5x / 2x (section 4). |
| ST-G3 | Tactical game speed | The battle's speed step (TM-01) unless `--eawr-live-speed` chose one. |
| PD-01 | Reinforcement areas only while placing | Enabled Tweaks checkbox. On: red no-drop areas appear only during placement; off: follows the retail/mod panel-or-drag rule. Accept saves immediately, Cancel discards edits, Defaults enables it. Presentation only. |
| ST-O1 | Gamma, detail sliders, advanced page, widescreen, hardware cursor, subtitles, audio provider | Disabled: the detail levels and cursor kind are not built, the layout follows the window already. |
| ST-O1 | Galactic speed, auto-resolve | Disabled: the galactic game is not part of this build. |
| ST-G4 | Scroll speed, absolute scrolling, right-button scroll, both buttons rotate (legacy EAWR-9031) | Live. Scroll speed is the profile scale (stop 0..9 over 0..3, floored at 0.1, WGUI-140) on the battle camera's key, edge and push scroll; the galaxy map already took it. Absolute scrolling (default on) moves the map with the pointer in a battle scroll drag; off it is a push: a speed from the pointer's distance from the press beyond a dead region of 5 x `Tactical_Edge_Scroll_Region`, full at `Tactical_Offscreen_Scroll_Region` further, with `Push_Scroll_Speed_Modifier` (WGUI-140, WGUI-141; the speed curve is ours). Right-button scroll (default off): a battle right drag scrolls the map instead of giving the compass facing (WGUI-139); a right click still orders. Both buttons rotate (default off): left and right held together turn the battle camera as Ctrl plus the middle drag does, and cancel the selection box and the order. On the galaxy overview, the default mouse mapping scrolls on a right drag only when right-button scroll is on; the saved alternate mapping scrolls on a right drag regardless (WGUI-139). The other galaxy switch behavior is unverified. A right click orders the fleet at release; a drag or a second button never orders, see docs/behaviour/tactical-camera-input.md. Save impact: the four existing `gameplay.*` settings keys, nothing else. |
| ST-O1 | Alternate mouse controls | Disabled: the alternate button layout is not known from the original game yet (U-04), so there is nothing to apply it to. |
| ST-G5 | Simplified faction colours | Selectable and saved in the existing gameplay setting. Changes apply when accepted. The profile option feeds the one faction colour resolver (WGUI-187), which the game asks without its plain flag from many surfaces. Wired: the galactic planet display colour (names, income, radar blips, rings, the selection cursor, tooltip pips), the galactic fleet stack icons, the galactic fleet route line, the tactical drag-select box, and the trade routes and hero icons under WGP-11 and WGSI-3. In stock data the drag box is the neutral UI colour whatever the option says. Retail leaves the unit model tint, selection circles, health bars and, in skirmish and multiplayer, the radar and unit icons on their own colours. Not wired yet (legacy EAWR-9305): campaign-battle radar, unit icons and battle graphs, planet icon, hyperspace-jump colour, ability text and the galactic dialogs. |
| ST-G6 | Abilities default to autofire | Selectable and saved (default on, as a new retail profile). It decides how the local player's new units start (AB-45) from the next solo battle or campaign session, or the next multiplayer room; a running battle and a loaded battle keep the value they started with. |
| ST-N2 | Network page | The main Options hub adds a clearly labeled Network entry immediately before Back, unless the loaded dialog already authors that button (a mod's own Network button is used as it is, and the same holds for the added Performance and Tweaks entries), with a column spaced from the live skin sizes and bounded by the viewport. Retail has no main-hub Network button: this is the owner-approved online-service addition (legacy EAWR-3675). Loaded mod entries and button styles remain in use. The page configures the online service host, port, certificate trust and relay-only preference. An empty host leaves Online unconfigured. Accept validates and saves; Cancel discards changes. All authored retail Network controls retain their positions and existing behavior; the service fields occupy an added column beside them. |
| ST-K1, ST-K2 | Keyboard pages 1 to 5 | Each key row whose command has a consumer that reads the key map (the ability rows, the order rows, select all, the ten group-select rows, the tactical overview, the four camera scroll rows (KM-B6: the Camera keys choice below the rows fills them, a rebound one scrolls on its own key only, and changing the choice fills them again), and the keys of KM-B5: reinforce, camera home, battle camera, unit preview, quick save and load, holocron) is editable: click it, or focus it and press Enter (the pad's A), then press the new key; Esc (the pad's B) cancels, a modifier alone waits, a click elsewhere or any button ends the capture without a binding. A row without a consumer is disabled with the reason as the tooltip: it shows the key it holds, or "Not available"; an editable row keeps its full text colour. A chord another command with a consumer already holds is allowed with a warning on both rows (retail's editor does the same, KM-I6; the lower index answers in battle, KM-S5); a chord a project key holds (SH-01, build tray, console) or the camera preset pans on is refused with a message. SH-01, the build tray and the console refuse a chord a retail row answers to now. The retail key map (153 entries, index to command and default), the binding, Accept/Back/Restore and import rules are in [keyboard map](keyboard-map.md) (KM-*). **Restore** (`IDC_RESTORE_DEFAULTS`) drops every retail-command override from the draft, on all five pages; the project keys (SH-01 selection keys, build tray, console: their own **Reset selection keys**) and the camera preset (a preset, not a binding) are left alone (KM-M2, a project decision). Nothing is saved until Accept; Back saves and leaves, as before PR 3 (retail's Back drops the draft; changing it is a later decision, KM-M5). |

The retail difficulty radios appear only in a campaign game (debug build); this build has no
campaign, so they are hidden.

Reinforcement areas only while placing is enabled by default in **Options > Tweaks**.
The red no-drop grid appears during placement and disappears when placement ends, even with the panel open.
Turn it off to follow the retail/mod panel-or-drag rule. Accept saves the choice; Cancel discards edits; Defaults enables it.
This changes presentation only and takes effect without restarting.

## 4. The render profile

The video page's anti-aliasing slider offers Off, Low (2x MSAA), Medium (4x MSAA plus SMAA, default)
and High (8x MSAA plus SMAA).
Supersampling is a separate option: Off (default), 1.5x or 2x, saved as `video.supersampling` step
0, 1 or 2. It works with every AA level. It is a slider (Off .. 2x) in **Video > Advanced**, one row
below the detail sliders; Apply and Accept there save it and apply it at once. The Video dialog keeps the
AA slider and the frame-rate limit only. No options screen shows a cost, GPU time or performance number
(owner rule); the measured figures live in [rendering.md](../rendering.md#render-profiles) only.
The full settings table and VRAM guard are in [rendering.md](../rendering.md#render-profiles).
Until the player moves the AA slider the setting is `automatic`, using Medium for a player's view
and retail for captures and tests. Old saved `retail` migrates to Medium with supersampling Off;
old `high` and legacy `enhanced` migrate to Medium with 2x supersampling, and old `max` to High with 2x.
The presence of the supersampling field distinguishes new High from old High. An explicitly saved
supersampling step takes priority over migration. The guard reduces supersampling before MSAA.
An explicit `--eawr-render-profile` still wins at start-up.

## 5. Where the settings apply

- **Start-up of a player's view.** Without a valid settings file (missing, damaged or another version), FIFO vsync is enabled while the
  launcher's window geometry is preserved. With a stored file, the window mode and size, vsync
  and an explicit render profile apply before the first mode starts, and the file's volumes and
  tactical speed are kept for the battle. A capture, report or test run never reads the file, so
  evidence runs do not depend on the machine.
- **Where the window opens.** A windowed or full-screen player's view opens on the monitor it last used, at
  the position it last had (full screen keeps the monitor and the windowed position it had there; a minimized window keeps the earlier place). That place is the game's own: `eawr-window.cfg`,
  beside the settings file, written when the viewer exits and read only by the viewer (the launcher's window and a
  launcher hint play no part; the launcher keeps its own place and reads only which monitor this file names, to stay off it). The monitor is
  found by its rectangle; a missing file, a damaged one or a monitor that is gone centres the window on the current
  monitor. The whole frame stays inside that monitor's usable area (`ui::place_window`); a size larger than the usable
  area shrinks to it. A size change from the options page keeps the position and only pulls the window back onto the
  screen when it would hang off it. Capture and test runs keep their pinned geometry and never write the file.
- **Audio buses.** One layout per run, made at the viewer's start and shared by the front
  end and BattleAudio (`apps/viewer/src/audio_buses.hpp`): `EAWR_SFX`, `EAWR_Voice`, `EAWR_Music`
  and `EAWR_Mix`, which feeds Master. A player sees: the master slider is the Mix bus, so it
  scales everything; the effects slider is the SFX bus (battle effects and the menu's button
  clicks); the speech slider is the Voice bus (localized speech); the music slider is the Music
  bus (the menus' music event and a battle's music). The slider levels live on the buses only; a
  sound's own volume stays on its player. The mapping of effects, speech and music to the three
  channel sliders is the retail category rule (SND-13); which slider retail drives the menu's
  button sounds is not captured, so they ride the effects slider (open point). The demo battle
  mutes no bus (MAT-18): it refuses its own 3D sound events and speech at the source, so the
  menu's clicks and the effects slider's preview stay audible on the shared buses under the saved levels.
- **The options screen.** Accept saves the file and applies the page's section at once; a
  slider moves the buses while it is dragged and Cancel puts the saved levels back.
- **Files.** `user://eawr-settings.cfg` in the user data folder, or `--eawr-settings-file <path>`.
  It is written to a sibling file and renamed over the target.

## 6. The screen

`EawrOptionsScreen` (`apps/viewer/src/options_screen.hpp`) builds the hub and the pages from the
dialog resources through the kit's dialog builder, so captions come from the text database and the
skin from the data, as every other screen. The hub is the main menu's options list
(`IDD_MAIN_OPTIONS_DIALOG`, full screen) or the in-game menu's (`IDD_IN_GAME_OPTIONS_DIALOG`,
centred, with the network page); the pages are centred dialogs. It is a modal layer (UI-I1), emits
`closed` when the hub is left and removes itself.

- `build(Options)` loads the data and the settings once; `show(parent, page)` opens it.
- `--eawr-options` is the standalone mode: `--eawr-options-page`, `--eawr-options-context
  main|game`, scripted steps `--eawr-options-do page:<page>`, `set:<IDC_ID>=<number>`,
  `press:<IDC_ID>`, `show:<page>` (reopen after close), `snapshot`, and `--eawr-settings-file`, `--eawr-report`, `--eawr-capture`.
- The GPU case is `tests/presentation/renderer/test_options_screen.py`: change a volume and the
  full-screen and vsync state, Accept, restart, and read the saved values back.

## 7. Open points (fidelity list)

- The main menu's own page placement (`IDD_MAIN_OPTIONS_DIALOG` full screen) and the pages'
  placement presets are unverified until the retail captures of the options pages are compared.
- The video page's resolution confirmation (a 20-second countdown that reverts the mode) is not
  built; a resolution applies at once and the window is resizable.
- The volume slider's test sound on release (effects and speech) is not played.
- Which slider drives the menu's button sounds in retail is not captured; they ride the effects slider.
- Full-screen resolution is not applied (ST-V2); the window system keeps the display's.
- The disabled reasons and the render-profile mapping are project-authored English strings and
  choices, not text-database keys.
- Rebinding keys (ST-K1), camera scroll speed and mouse options, tooltip delay,
  the detail levels and gamma each need their own feature.
- The options hub omits the retail Mods button: the owner decided on 12-01 that there will be no in-game Mods page.
- The keyboard pages' Accept (`IDC_APPLY`) stays disabled until the draft differs from the saved keys or camera preset (ST-K1, ST-K3), and disables itself again after it saves. Page 1 has "Import from game": the keys and settings the player changed in the retail game go into the draft under the [keyboard map](keyboard-map.md) rules (KM-I1..KM-I9); Accept saves them, Cancel and Back drop them.
- The in-game menu (legacy EAWR-3925) is a page of this screen: `Page::game_menu` (`--eawr-options-page game` with
  `--eawr-options-context game`) is `IDD_GAME_OPTIONS_DIALOG`. Its Options button opens the in-game hub, whose
  Back returns to it; Resume (and Esc) closes the screen; Quit Game asks `TEXT_QUIT_SURE` first and closes
  the screen with `quit_requested()` set, which the battle's owner turns into leaving for the main menu.

The online service fields are also reachable from Multiplayer → Network Options. Online uses the saved service only when selected; LAN keeps its existing transport. Certificate trust is explicit: `system` verifies a DNS host through the operating system certificate store; `pin` requires 64 hexadecimal SHA-256 digits, and `ca-file` requires a certificate file and verifies the service host. Invalid trust settings never fall back. Service addresses, certificate paths and pins are omitted from UI reports. Password-room invitations are sent privately to the service and handed to one admitted guest; public rooms may also display an invitation code.

The options-mode regression report counts actual display setter calls made by the settings
apply and render-target/filter setters made by the profile apply. It snapshots counters after
mode setup. `swapchain_requests` sums our vsync, mode and size setters; it does not claim to
measure the engine's internal swapchain recreations. Three unchanged main-menu and in-game
menu cycles must leave all these counters at zero. Scripted `apply-video` and `apply-profile`
steps also exercise the shared current-state guards directly, independently of draft comparison.

### Owner-requested frame pacing (ST-P2)

The Graphics page adds a frame-rate limit to the loaded dialog: Off, Display refresh rate,
30, 60, 90, 120, 144, 165 or 240 FPS. The row sits in the free band between the check boxes and the
Cancel / Apply / Accept buttons, so the dialog keeps the retail size. This is a project addition requested by the owner;
retail has no corresponding row. A fresh profile defaults to 120 FPS, a predictable ceiling
that also works when the window system cannot report a refresh rate. Existing saved values
are retained, including Off. Files without the field acquire 120 without replacing other settings.

Front-end menus, setup and their demo battle use at most 60 FPS; unfocused or minimized
windows use at most 30. The lower of these limits and the selected cap wins. With vsync enabled,
Off, Display refresh rate or a cap within 3% of the refresh rate limits to the refresh rate rounded up
(119.88 Hz gives 120, never 119, which would repeat a refresh about every 1.1 s); a cap clearly below
the refresh stays as chosen. Display refresh falls back to 60 when unavailable; with vsync, Off then
still limits to 60 (an explicit cap is kept), so a vsync loop is never unlimited. Positive
hand-edited limits below 30 use 30 at runtime. Vsync uses FIFO presentation. Changes take
effect at runtime and unchanged effective caps do not call the engine setter again.
The 30 Hz simulation advances from elapsed time independently of presentation pacing.
The proposed connection between uncapped rendering and AMD driver timeouts is unverified.

A diagnostic run may name its own pacing with `--eawr-diagnostic-max-fps` and `--eawr-diagnostic-vsync` (legacy EAWR-4978).
A named frame rate replaces every limit above, menus and unfocused windows included; 0 is uncapped. A named vsync value
alone replaces only the stored vsync choice in these rules. Neither is written to the settings file.

Driven audio recordings keep their explicit audio-pace render clock, including rates below
30 FPS. Their map owns pacing while active; the player limit resumes after returning to a menu.

### Performance options (ST-P3)

Both Options hubs add **Performance**. This project-owned page uses the loaded dialog skin and
button styles. The panel is tall enough to show every row without a scroll bar; the scroll area is only
a fallback for a screen too short to hold the panel. There is no render-thread entry (Separate is the only mode, owner decision 11-28; an old saved `video.render_thread` key is ignored). Frame-rate limit and vsync
remain under Video. Apply and Accept
save only this page's preferences; Cancel discards them; Defaults resets them and saves only after
Apply or Accept. Other Video settings are preserved.

**Use system memory for textures** (`video.system_memory_textures`, 0 or 1, default 0) (legacy EAWR-13761) is for graphics cards with
little memory. Off: a battle that does not fit on the card is loaded with less detailed textures. On: up to
512 MiB may lie in main memory, less when little of it is free (nothing with 2 GiB free or less). That can keep the detail, and it
can make the game much slower. What is beyond it still loses detail. It is read as a battle loads, so a change counts from
the next battle on. It belongs to the rule described in [gpu-memory.md](../performance/gpu-memory.md) and does nothing when that
rule is switched off for a run. A settings file without the entry means off.

The [performance-deviation registry](../behaviour/performance-deviations.md) defines the approved
policy and the checked metadata table. It starts empty; this page adds no simulation or match option.
CLI and manager-profile startup precedence remains as described in the [launcher guide](../../apps/launcher/README.md).

### Camera keys (ST-K3)

Options > Keyboard adds a saved Camera keys preset: Arrows (default, retail) or
WASD (ZQSD on AZERTY). Existing profiles retain their saved preset and other settings;
a profile missing the field receives only the arrows default. Arrows remain available
in both presets. Bare physical WASD positions pan in space, land and galactic views;
modified ability and selection chords keep their original bindings and do not pan.
The preset fills the four scroll rows of keyboard page 4, which the player may rebind
([keyboard map](keyboard-map.md) KM-B6).
Keyboard labels follow the active layout, so physical WASD displays as ZQSD on AZERTY.

The debug-build default map assigns bare W/A/S/D to Waypoint/Attack/Stop/Previous Unit;
Z/Q and the replacement destinations U/X/V/H have no bare assignments. With WASD on,
Waypoint/Attack/Stop move to physical U/X/V. Previous Unit's D/H mapping is reserved,
but cycling itself is a separate feature (legacy EAWR-4500). The preset validates competing
camera chords before installing the binding table. Keyboard options and tactical order
tooltips show the same resolved command keys. Menu text entry keeps GUI-first routing.
Applying this preset commits only the keyboard choice and makes no display or renderer
setter calls. Camera/input presentation changes do not enter simulation hashes.

### Optional bulk selection (SH-01)

Options > Tweaks has a default-on **Selection hotkeys** toggle. In Options > Controls,
**Select own units** defaults to Ctrl+Q and **Select own units on screen** defaults to Q.
Each row is a press-to-bind button (legacy EAWR-5131): click it, then press a letter key, alone or with Ctrl,
or a side/extra mouse button, optionally with Ctrl/Shift/Alt; Esc cancels. Mouse buttons display as Mouse 4,
Mouse 5 and higher. Left and right remain reserved for selecting and orders; middle conflicts with the camera.
A chord the other action holds, or that the command, camera-preset or ability maps already use (for example
Ctrl+A, G, Ctrl+D), is refused with a message under the rows and the binding stays.
Selection hotkeys are suspended while the development free camera is active.
Labels follow the active keyboard layout; stored chords refer to physical keys.
Every save writes `migrate.selection_hotkeys_default_on=1`. On an unstamped profile, a saved OFF
override is discarded once and an installed XML enable default of No migrates to ON. The XML migration
persists an ON override so the old XML cannot turn it off again after restarting. This also resets genuine
old opt-outs once; choices made after migration, including OFF, survive subsequent loads.
These feature rows persist through Apply/Accept; Cancel discards changes and Reset selection keys restores
the active XML defaults (Ctrl+Q/Q without a layer override). The retail rows above them are editable too (ST-K1); a
capture here also refuses a chord a retail row answers to at its current binding, so a row the player moved counts at its
new chord and not at its old one. See
[SH-01](../behaviour/performance-deviations.md#sh-01-optional-selection-hotkeys) for admission.

### Revised game-data layer (SH-02, SH-03)

Build private sources with `python tools/install_selection_advisor.py --source <private-source>
--destination <layers-folder>/Revised`. The builder selects 7 all-units and 4 local-units takes
per faction, uses processed Empire/Underworld and plain Rebel takes, and excludes the rejected
local-units take. Output must be outside the repository. Audio never ships with the code.

The launcher enables the built-in **Revised** layer by default; its switch can disable the layer.
Other mods take precedence over Revised and can override its files.
The layer contains Data/Audio/SFX files and normal Data/XML SFX event definitions, registered
additively by SFXEventFilesAdditions.xml alongside the winning primary SFX registry. Removing
or disabling Revised restores ordinary selection responses; existing game events remain loaded.
The folder is general project-added data and can hold future Revised additions.

SelectionControls.xml supplies optional XML defaults: Selection_Advisor_Enabled (Yes),
Selection_Action Name (SELECT_OWN_ALL or SELECT_OWN_SCREEN), Default_Key (Ctrl+Q / Q), and
repeatable Faction_SFXEvent text (`faction,event`) for an explicit override, Advisor_SFXEvent (`advisor event,event`) for derived voice, and Default_Faction_SFXEvent (`faction,event`) for fallback. Candidates merge from lower to higher layers; faction overrides apply only above Revised when it is present. An unmapped advisor falls back to the faction default, then silence. A layer can author just one action. Mods with custom advisor events can add mappings or an explicit faction override.
Options > Tweaks overrides the default enable switch; Controls rebinding overrides XML
keys, and Reset selection keys restores the active XML defaults. Heroes (including team heroes)
join both selections; an action's optional Include_Heroes (Yes by default) set to No leaves them
out. Structures and decorations stay excluded. Audio uses normal SFX Play_Sequentially, Is_HUD_VO and Localize policies.

The built-in Revised data layer uses `revised_layer_enabled` (0 or 1, default 1 when absent) and an optional `revised_layer_path` development override in the same settings file (for example `revised_layer_path=<workspace>/eawr-layers/Revised`); it names the folder containing `Data`. Service changes apply on the next start, and the launcher disables the switch while a game runs.

**Fit radar to galaxy** (WGUI-177, owner decision) (legacy EAWR-5967) is a checkbox
in Options > Tweaks, **on by default** (owner decision 2026-11-13; DEV-9), stored as
`gameplay.fit_radar_to_galaxy`. Apply/Accept saves it, Cancel discards edits and
Defaults switches it on. It expands the galactic radar from the loaded planet
positions; turning it off gives the original's fixed frame. A galaxy inside the
fixed frame looks the same either way. This is a presentation deviation for large
mod galaxies, shared by the normal and advanced radar and their click transforms.
Every settings file the game writes carries the line `migrate.fit_radar_default_on=1`.
Before the default turned on, every save stored the old default (off), so a stored
off could not be told from a choice: a file without that line has its radar value
reset once to on when it is read (a note says so), and the next save writes the
line. After that a stored off is the player's own choice and wins. A fresh profile,
and a file from before the option existed, start with it on.

**Space pauses the galactic game** (DEV-13, owner decision) (legacy EAWR-6291) is a default-on checkbox
in Options > Tweaks, stored as `gameplay.space_pauses_galactic`. Apply/Accept saves
it, Cancel discards edits and Defaults switches it on. Off is the original's Space on the
galaxy map: it starts the cinematic tour (on its release) and never pauses. On, Space only
pauses and resumes (on its press, like the clock panel's pause button) and never starts the
tour, which stays on the camera button. The pause button, the paused banner and its Resume
Game button work in both settings. The key reads the setting each time it is used, so a
change applies without a restart.

**Galactic build tray** (GBT-13) is a row with three choices in Options > Tweaks, stored as
`gameplay.galactic_build_tray`: -1 untouched, 0 Off, 1 Tray, 2 Replace bar. An untouched value follows the
active layer's `Enabled_By_Default` and `Replace_Bar_By_Default` in `RevisedBuildTray.xml`, so a mod can ship
the tray off; picking a choice stores it, and it wins. Apply/Accept saves it, Cancel discards edits and
Defaults returns to the untouched state. The layer default is never saved. The row applies at once. A file
without the `migrate.build_tray_choices` stamp comes from the old check box: its 1 (on) is read once as
Replace bar ([spec](galactic-build-tray.md)).

**The Tweaks page's order** (owner decision 2026-12-28): the check boxes first, then the lists. Check boxes: energy bars,
owner names, reinforcement areas, Space pauses, fit radar, the battle prompt's Retreat button, animated loading
background. Lists: selection hotkeys, unit icon colours, galactic battle colours, galactic build tray, cursor size. In both
groups the battle rows come first, then the galaxy rows, then the row for everything else. `RevisedTweaks.xml` moves the
galactic battle colours row and the lists under it away from their places: 278 (the list) and 280 (its label) mean no move.

**Developer console** (DC-2): always available, without a setting (owner decision 2026-12-28; before that a default-on
checkbox here). Options > Controls binds its key (`key.CONSOLE_TOGGLE`, default `QuoteLeft`, the physical key below Esc);
a new key applies at the next key press without a restart. A settings file that still holds the old switch
(`gameplay.developer_console`, or `developer_console` in `tweaks.chosen`) loads as before, whatever the value; the console
is on and the next save leaves the switch out. Only a run started with `--eawr-debug-console=off` goes without the
console. See [the console](../debug-console.md).
The console's bottom edge can be dragged between 25% and 80% of the window height. These limits are our presentation
choices, not retail values; 25% was the original height. The fraction is saved as
`gameplay.developer_console_height_permille` (default 250).

**Retreat button on the battle prompt** (DEV-43) is a checkbox in Options > Tweaks, stored as
`gameplay.pending_retreat_button`. It starts at the project's one default for this feature
(`campaign::pending_retreat_default_on`, shared with the multiplayer room rule; **on** since the owner's
decision of 2026-12-08, a deliberate deviation from the original's prompt, which offers Fight and Auto-Resolve
only). A settings file without the key also reads as that default. On, a solo campaign's battle prompt shows the Retreat
button to a side that could retreat; off, the prompt shows no button. Apply/Accept saves, Cancel discards,
Defaults returns to the default, and the prompt reads it each frame. It is a local view choice for solo
games: a multiplayer prompt is not changed by this checkbox (it shows the button as before; the room-rule change gives it the host's room rule instead).

### Revised features file

`Data/XML/RevisedFeatures.xml` (source `tools/revised_features/`) says which Options > Tweaks settings exist and how they
start. The project's file offers every entry; offering a setting does not switch it on. A mod changes entries by shipping
the same path in its own `Data/XML` with only the entries it changes:

```xml
<Revised_Features>
    <Feature Id="fit_radar_to_galaxy" Offered="No"/>
    <Feature Id="cursor_size" Fixed="2"/>
    <Feature Id="energy_bars" Default="Yes"/>
</Revised_Features>
```

| Rule | Behaviour |
|---|---|
| RF-01 | The file is read once at start-up from the mounted mod chain. Without any file the project's own rules apply, which are the shipped file's, except the story-event entry: the shipped file sets it on, the built-in value with no file is the original rule (off). |
| RF-02 | Rules merge per `Id`: the project's file first, then every other layer from low to high precedence. An entry a mod leaves out keeps the project's rule; a higher mod's element for an id replaces a lower mod's. |
| RF-03 | `Offered="No"` hides the setting and the game takes the original game's behaviour (table below). |
| RF-04 | Otherwise `Fixed` wins, then the player's own choice, then `Default`. Readers get the resolved value; the player's settings file never receives a mod's value. |
| RF-05 | A stored value other than the project's default is the player's choice. A choice equal to it is recorded in the `tweaks.chosen` line, so it still outranks a mod's `Default`. Selection hotkeys and the build tray keep their own untouched markers; a `Default` a mod names for them outranks `SelectionControls.xml` and the tray's layout file. |
| RF-06 | On the Tweaks page a hidden row's space closes up; a fixed row is shown disabled with the tooltip "Set by the mod." |
| RF-07 | Multiplayer galactic games take the host's value through the room setup. A new room opens with the retreat entry's value and the two auto-resolve entries' values (the lobby's rows stay; a mod hides or locks them) and with the story-event entry's value (no control anywhere). A loaded save keeps the values it was played with; a save or replay that carries no story-event flag reads as off, only a new room takes the file's value. |
| RF-08 | An unknown id, element, attribute or value, or a file that is not XML, logs `EAWR-UI-FEATURES` and is skipped; the rest applies and the mod loads. The retired id `developer_console` is skipped without a log line: a mod can no longer hide or lock the console. |

| `Id` | Values | Project default | When not offered |
|---|---|---|---|
| `selection_hotkeys` | Yes, No | Yes | No |
| `hover_owner_names` | Yes, No | Yes | names in multiplayer only (unverified against the original) |
| `reinforcement_areas_only_while_placing` | Yes, No | Yes | No (the data's panel-or-drag rule) |
| `animated_loading_background` | Yes, No | Yes | Yes (the original loops the loading planet, WGP-32) |
| `fit_radar_to_galaxy` | Yes, No | Yes | No |
| `space_pauses_galactic` | Yes, No | Yes | No |
| `galactic_build_tray` | off, tray, replace_bar | replace_bar | off |
| `energy_bars` | Yes, No | No | No |
| `pending_battle_retreat` | Yes, No | Yes | No |
| `gc_battle_colours` | faction, player | faction | faction |
| `unit_icon_colours` | tinted, frame_only | tinted | tinted |
| `cursor_size` | 1, 2, 3 | 1 | 1 |
| `space_fleet_grouping` (Keep fleets together) | Yes, No | No in ordinary builds, Yes in owner kits. The shipped entry leaves Default unset. Multiplayer uses the host choice. | No (DEV-66) |
| `modern_auto_resolve` | original, modern | original | Campaign space battles. Solo: a change applies from the next battle. Multiplayer: the host's room value. |
| `auto_resolve_difficulty` | Yes, No | Yes | Apply battle difficulty modifiers when Modern is selected. |
| `untagged_story_events_mp` (no setting) | Yes, No | Yes in the shipped file (owner 2026-12-11); No when no file is read | No (WST-14, WST-D1) |

### Tweaks defaults (owner decision 2026-11-17)

All six Options > Tweaks preferences now default on: selection hotkeys, owner names
(including solo), reinforcement areas only while placing, animated loading background,
fit radar to galaxy, and Space pauses the galactic game. Binding values stay unchanged.
Animated loading keeps the planet background moving while loading; owner names show
the known player name when hovering a visible unit. In a single-player story campaign's
battles an AI side shows its faction's name rather than its AI level.

New profiles and missing keys receive the new defaults. Existing stored OFF values
for loading animation, owner names and Space pause remain OFF: these records carry no
per-field authored-choice information. A saved owner-names value of -1 still follows
the old multiplayer-on/solo-off policy. Selection hotkeys already distinguish an
explicit player choice from an untouched XML default: untouched records inherit the
active layer default (now Yes for the built-in Revised template and when no XML
exists), while an explicit player OFF or a mod-authored No stays OFF. The existing
radar migration is unchanged. These settings do not change match rules or public
export contents.
