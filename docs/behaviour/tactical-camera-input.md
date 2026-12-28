# Tactical camera input and cinematic free camera (project policy)

## Three kinds of statement

| Kind | Examples | Where the authority lives |
|---|---|---|
| Permitted XML facts | Distance/pitch/yaw/FOV ranges, splines, `Distance_Per_Mouse_Unit`, `Yaw_Per_Mouse_Unit`, tactical scroll speeds and edge regions | `data/xml/tacticalcameras.xml` and `gameconstants.xml` through `eawr::presentation::camera`, see the tactical camera contract |
| FoC code and runtime facts | The middle-button law: mouse units as screen fractions times 100, the x4/x1 Ctrl factor, translate by the camera distance, the click reset | The FoC debug build and RO-7 (rotate-drag camera law); see [original camera facts](#original-camera-facts-foc-debug-build) |
| Local project policy | Every other binding, chord, trigger kind, the free-camera toggle, free-flight speeds, look sensitivity, pitch limits, the transition and cancellation rules below | `apps/viewer/project/config/camera-bindings.json` (schema v2, `provenance: project-authored`) and this note |
| Unresolved observations | Retail default bindings, input cadence, the original's display rate for the scroll law, spline and pan-speed fidelity, what the camera-lock flag blocks, whether the original has a comparable free camera | Open. Not implemented as fact anywhere. [Original camera facts](#original-camera-facts-foc-debug-build) lists what the debug build answers. |

The `Unlocked` XML definition does not supply free-flight bindings, speed, look sensitivity or
collision policy. The free camera does not read it.

## Original camera facts (FoC debug build)

Read in the FoC debug build for the [behaviour audit](debug-build-audit.md#tactical-camera-input)
(debug-build behaviour audit) and measured by runtime check RO-7 (rotate-drag camera law: FoC space and land, 1280 x 720 and
1920 x 1080, the default mouse scheme). The map cameras implement the middle-button part
as the [middle-button law](#middle-button-law-foc-pi-9) (PI-9). Implementation status is summarized below.

| Original fact | Implementation status |
|---|---|
| Lock tags | Not implemented; blocking behaviour untraced |
| Mouse units, middle drag, click and wheel | Implemented by the map camera; land tilt is a project deviation |
| Scroll ramp and release | Implemented (CAMIN-REL-1) |
| Free camera | Project free-flight mode; original availability unverified |
| Field of view | Project aspect rule described below |

- **Lock tags.** `Land_Tactical_Camera_Locked` and `Space_Tactical_Camera_Locked` set the
  tactical camera's lock flag when the mode starts and when a map loads. The same call resets
  pitch, yaw, field of view and distance to their defaults. What the flag then blocks was not
  traced.
- **Mouse units.** The UI hands the camera the change in screen position as a fraction of the
  screen (x of the width, y of the height, screen-up positive), times 4, or times 1 while Ctrl
  is held; the camera multiplies it by 100. RO-7 confirmed the normalisation: a full-width drag
  arrives as exactly 1.0 at 1280 and at 1920 wide.
- **Ctrl + middle drag rotates.** Horizontal motion turns yaw by `Yaw_Per_Mouse_Unit` per unit
  (150 degrees per full-width drag with FoC's 1.5); vertical motion tilts pitch by
  `Pitch_Per_Mouse_Unit`, clamped to `Pitch_Min`..`Pitch_Max`. Yaw is wrapped into [−180, 180]
  and clamped to `Yaw_Min`..`Yaw_Max`. In space (-1.5, -10..85) a full-height drag down stops at
  85 and one up at -10. Land's range is pinned at 50 with a rate of 0, so land never tilts.
- **A middle drag without Ctrl translates.** The camera moves by the motion times 4 in mouse
  units, each 1/100 of the smoothed camera distance, turned by the yaw, in the drag direction.
  Pressing or releasing Ctrl mid-drag switches mode (code reading, not measured).
- **Middle click and wheel.** A middle release whose net pointer travel since the press is at
  most 0.01 of the screen, with Ctrl not held at the release, resets pitch, yaw, distance and
  field of view to their defaults at once and keeps the camera position, its smoothed height
  included: the reset without the home flag leaves the location and its height smoothing
  alone. Only the per-frame eye lift over `Min_Height_Above_Terrain`, which FoC applies to
  every land frame, can still raise the view. The home command restores the saved position
  and height as well. The wheel zooms and is ignored while the middle button is held.
- **Held reinforcement unit (legacy EAWR-9910).** None of these camera controls (the middle drag and click, the Ctrl rotate and
  tilt, keyboard pan, edge scroll) is gated by a unit held out of the reinforcement pool; the middle button never
  goes through the command bar that owns that drag. The wheel zooms there in the original. The remake consumes wheel
  presses and releases until placement ends. Space units turn (WR-X01) and land companies keep the player's facing
  (LC-42, [reinforcements walk](walks/reinforcements.md#camera-controls-while-a-unit-is-held-legacy-9910)).
- **Scroll ramp and release (CAMIN-REL-1).** Keyboard pan and edge scroll are stepped once
  per rendered frame by the UI update. The wanted scroll speed for the frame already carries
  the frame's elapsed seconds (capped at one second), so holding a key or the edge pans at a
  frame-rate independent speed. While held, the scroll speed grows by the wanted speed times
  `Scroll_Acceleration_Factor` each frame and never passes the wanted speed. With nothing
  held it is divided by `Scroll_Deceleration_Factor` each frame and set to zero once both
  axes are under 0.1. The camera then moves by the scroll speed times 0.03 times 1/100 of the
  smoothed camera distance. Both factors are therefore per-frame gains, not seconds, and the
  original's ramp and coast get shorter in seconds as the frame rate rises. Source:
  debug build; the galactic scroll service uses the same per-invocation law (WGUI-141).
- **Free camera.** No free-flight mode was found in the tactical camera controller. That is not
  a claim that the original has none.
- **Field of view (hardpoint reticle scaling).** FoC's camera angle (`Fov_Default`, `Tactical_Overview_FOV`,
  `Tactical_Overview_FOV2`) is the horizontal angle of a 4:3 screen: the projection scales x by
  1 / tan(angle / 2) and y by the screen's aspect times that. On a screen wider than 4:3 the
  tactical camera first widens the angle once, to the one whose half-angle tangent is 4/3 of the
  original (the step from 4:3 to 16:9, applied whatever the real aspect). So 4:3 and 16:9 share
  one vertical angle, 2 * atan(0.75 * tan(27.5 degrees)) = 42.7 degrees for FoC's 55; 16:10 sees a
  little more vertically (46.9), 21:9 less, and a screen narrower than 4:3 keeps the horizontal
  angle (5:4: 45.2 vertically).
- **Field of view, project rule (hardpoint reticle scaling, aspect-correct UI layout).** The remake draws every tactical, overview and
  environment frame with the 4:3 vertical angle (`camera::vertical_fov_degrees`) on every aspect,
  so a window resize keeps the vertical angle (aspect-correct UI layout) and 4:3 and 16:9 match FoC exactly; 16:10,
  21:9 and 5:4 differ from FoC's widening quirk (fidelity list). The pointer drag below measures
  its frustum with the same angle. Before the hardpoint reticle scaling work the remake took 55 as the vertical angle, so every
  unit, land and space, drew about 25 % smaller than FoC at the same distance, and the minimap's
  camera outline, traced through the viewport corners, covered too much.

## Tactical XML source policy

The following declarations record the existing XML application contract in
`camera::solve`; they do not settle the unresolved retail spline fidelity above.

| Rule | XML application | Evidence |
|---|---|---|
| CAMXML-01 | `Distance_Min` and `Distance_Max` bound the solved camera distance. Without splines, zoom linearly interpolates between them; the solved distance also sets the held-key pan rate (pan rate section). | Tactical camera XML ranges; existing camera contract and `camera::solve`; project presentation policy. |
| CAMXML-02 | `Use_Splines` selects `Distance_Spline` and `Pitch_Spline` evaluation at the current zoom. Clamp the resulting distance to the distance range; retain the spline pitch without the linear-mode pitch clamp. Disabled splines do not participate. | Tactical camera XML curves; existing camera solve contract; project presentation policy, retail spline fidelity unverified. |
| CAMXML-03 | Initialize the solved field of view from `Fov_Default`, clamped to `Fov_Min` through `Fov_Max`. Projection interprets this angle under the field-of-view policy above. | Tactical camera XML defaults/ranges; existing camera contract; debug-build projection facts above. |

The Godot-independent loader reads the selected `Land_Mode`, `Space_Mode`, or `Unlocked`
definition from `tacticalcameras.xml` and the global scroll tags from `gameconstants.xml`.
The caller supplies VFS bytes, relative logical paths, and source SHA strings. Its ordered
per-field provenance records the logical file, digest, definition, tag, and whether the tag
was supplied or absent; host filesystem paths are not accepted. Required tags must be present.
Absent optional tags retain the camera model's inert zero or false value. A supplied optional
scalar must be a finite, whole-token decimal, even if its value would not affect the selected
camera. Surrounding ASCII space, tab, carriage return, and line feed are trimmed. `Use_Splines`
accepts only `yes`, `true`, `1`, `no`, `false`, or `0` after that trim, ignoring ASCII case.
Duplicate supplied known tags and duplicate matching camera definitions fail as ambiguous.
When splines are enabled, both spline tags are required and parsed; when disabled, their text
remains inactive as before. These are loader rules, not claims about retail camera behavior.

## Binding schema

`camera-bindings.json` is strict JSON: duplicate keys, trailing data, malformed UTF-8,
nesting deeper than 8 and files over 1 MiB are all rejected. A file is validated completely
before activation, and a rejected file keeps the previous table.

- **Version 1** (unchanged): contexts `land` and `space`. Actions `pan_left/right/forward/back`,
  `push_scroll`, `zoom`, `rotate_grab`, `rotate` and `reset_view`. A v1 file still rejects the
  `free` context, every free action and a `free_camera` block exactly as before.
- **Both versions** also accept the tactical pointer actions `pan_motion_x/y` (Alt pan),
  `orbit_pitch` (Ctrl tilt) and `translate_x/y` (plain middle drag), which cannot be bound in
  `free`; an optional top-level `pan_speed_scale`, a finite positive number that defaults to 1
  (see [land pan rate](#land-pan-rate)); and the optional booleans `click_reset` and
  `screen_mouse_units`, false when absent (see the
  [middle-button law](#middle-button-law-foc-pi-9)).
- **Version 2**: everything in v1, plus the following.
  - The `free` context.
  - The action `free_toggle`, which may be bound in any context. In land or space it enters
    free flight; in `free` it leaves.
  - Free-only actions, bound only in `free`:
    - movement: `free_move_left/right/forward/back`, `free_rise`, `free_descend`
    - look: `free_look_grab` (held), then `free_look_yaw` and `free_look_pitch` (pointer motion
      while the grab is held)
  - A required `free_camera` object with exactly five numbers: `move_speed`,
    `vertical_speed`, `look_degrees_per_unit`, `pitch_min_degrees` and `pitch_max_degrees`.
- **Rules that v2 adds.** Each rejects the whole file:
  - a tactical action bound in `free`, or a free action bound in land or space
    (`EAWR-CAMERA-0204`)
  - a gain other than 1 on a held, `reset_view` or `free_toggle` binding
  - look bound to anything except mouse motion, or movement bound to the wheel
  - a table that binds free flight, or an entry toggle, without also binding a `free` toggle to
    leave
  - settings that fail controller validation (the message carries `EAWR-CAMERA-0301`)
- Any other version gives `EAWR-CAMERA-0202`.

The committed table binds `F` in land, space and `free`. In `free` it binds:

| Control | Action |
|---|---|
| `W`/`Up` | forward |
| `S`/`Down` | back |
| `A`/`Left` | strafe left |
| `D`/`Right` | strafe right |
| `E` | rise |
| `Q` | descend |
| right mouse button | look grab |
| pointer X | yaw |
| pointer Y | pitch |

Its settings are `move_speed` 600, `vertical_speed` 400, `look_degrees_per_unit` 0.2 and a pitch
range of ±85. They are development values. Nothing claims they match the original.

## Free-camera controller

The controller lives in `include/eawr/presentation/camera/free_camera.hpp`. It is pure, uses
presentation-only `float`, and does no I/O, reads no engine state and keeps no global state.

- **Pose.** A pose is an eye position, a yaw and a pitch, using the same convention as the
  tactical `eye_position`:
  - Y is up.
  - Pitch is measured in degrees down from the horizon.
  - At yaw 0 the view looks along −Z, with screen-right along +X.
  - Yaw is always wrapped into [−180, 180). Pitch always stays inside the configured bounds,
    which themselves lie within ±89°, so the view never becomes vertical.
- **Settings.** Every setting must be finite. Speeds and look rate must be positive. Pitch
  bounds must satisfy −89 ≤ min < max ≤ 89. There are no default values.
- **Entry.** Entry copies the eye and pitch exactly and wraps the yaw. If the entry pitch is
  outside the bounds, entry is rejected rather than clamped, because clamping would turn the
  view.
- **Step order.** Each step applies look first, then translation.
  - Look: positive yaw units turn the view right, and positive pitch units tilt it down. Yaw
    wraps and pitch clamps. Look is not scaled by time.
  - Translation: forward and back follow the view direction, including its pitch. Strafe
    follows the horizontal screen-right vector. Rise and descend follow world up.
  - Normalisation: if the three-axis intent is longer than 1, it is scaled down to unit length
    before the per-axis speeds are applied. Shorter analog intent is kept as it is. Strafe and
    forward then use `move_speed`, and rise uses `vertical_speed`.
  - World-displacement cap: when the view is pitched, forward is not orthogonal to world up.
    Forward plus descend while looking down, or forward plus rise while looking up, would
    otherwise reinforce. For example, at pitch 60 with speeds 600/400 that pair flew about 684
    units per second. The step is therefore scaled uniformly, keeping its direction, so its
    world length never exceeds the length the same normalised intent would have on orthogonal
    axes: √((strafe² + forward²) · `move_speed`² + rise² · `vertical_speed`²) × duration. The same
    pair at pitch 60 now flies √((600² + 400²) / 2) ≈ 510 units per second. As a result:
    - A single axis is never scaled by the cap, so it keeps its authored speed at any pitch.
    - No step exceeds max(`move_speed`, `vertical_speed`) per second, including with unequal
      speeds in either order.
    - Axes that oppose, such as a downward view plus rise, partially cancel. They are left
      shorter and are never boosted up to the cap.
    - Negating the intent negates the displacement exactly. Backward plus rise mirrors
      forward plus descend.
    - Analog intent is capped by the same rule, in proportion to its length.

    This is local project policy. Nothing claims the original game moves this way.
- **Validation.** Each translation axis must lie in [−1, 1]. Every intent value and the step
  duration must be finite, and the duration must be at least 0. A duration of zero applies look
  but never translates.
- **Atomic rejection.** A step is rejected as a whole, with no new pose (`EAWR-CAMERA-0302`),
  in any of these cases:
  - the input is non-finite or out of range
  - the pose or settings are invalid
  - a product or sum overflows to a non-finite value

  `FreeCameraController::advance` commits only when the whole step succeeds.
- **No limits on position.** There is no collision, no smoothing, no acceleration and no map
  bound.

## Host transitions and lifecycle

- **Entering.** A step that carries a toggle performs only the transition. On entry the host
  saves the complete tactical state: the tactical pose, the interactive render camera and the
  binding context. It then builds the controller from the current eye, yaw and pitch, and
  switches the adapter to `free`.
- **No jump on entry.** The render camera is not rewritten on entry, so the first free frame is
  identical to the last tactical frame. The self-test checks that the camera is unchanged and
  that the controller's view direction matches the camera's view direction.
- **Refused entry.** If the controller refuses the pose (for example, the pitch is outside the
  bounds), the host stays tactical and records a `rejected` transition.
- **While flying.**
  - The render camera takes the free eye.
  - Its look-at point lies along the view direction at the saved tactical distance.
  - It keeps the entry FOV, clip planes and world up.
  - The tactical pose is not advanced.
- **Exiting.** The host restores the saved pose, render camera and context exactly. Nothing is
  clamped, because no valid typed map contract (TED map loading) is available. Provisional TED fields are
  never used to derive bounds or bindings.
- **Cancellation.** All of the following cancel every held control, pending wheel, rotate or
  look delta, pointer sample and pressed request at once:
  - entering or leaving free flight (a context change)
  - losing focus
  - locking capture
  - a table activation
  - any viewport publish, including a real `size_changed` signal

  Getting focus back or unlocking brings nothing back; a fresh press is required. Edge
  scrolling never applies in free flight.
- **Fixed capture.** A requested capture locks input before the first frame, for the entire
  run. Toggles, flight, look, focus changes and resizes are all ignored. The pinned capture
  camera, the capture PNG and the capture identity stay byte-identical to a run without
  interaction. Interaction code never writes the capture camera.
- **Report.** The report's `camera_input.free_camera` section records:
  - the controller identity (`eawr-free-camera-v1`) and provenance
  - the settings
  - whether free flight is active
  - entry, exit and rejection counts, and the last rejection
  - step and moving-step counts
  - every transition, with its host frame
  - the latest free pose

  `bounds` stays `null`, with its stated reason.

<a id="bounded-land-map-loop-p1-30-opt-in"></a>

## Bounded land map loop (P1 tactical camera controls opt-in)

`--eawr-map-camera-config <path>` activates the land MapMode camera loop. The committed
`apps/viewer/project/config/map-camera.xml` applies only to the synthetic scene fixture and
names a version 1, project-authored target rectangle, exact map path and SHA-256, initial
source X/Y target and render height, zoom, yaw, and a separate binding table. A mismatch or
malformed config fails activation. No TED volume or terrain footprint becomes a legal bound.
The version 1 map table includes only land controls; activation rejects a free toggle or
another context. The effective VFS supplies `tacticalcameras.xml` and `gameconstants.xml`
through the strict camera constants loader. The bridge transforms source `(x,y)` to render
`(x,height,-y)` once and clamps the target to the authored rectangle.

Godot key, button, wheel and pointer motion enter the existing `camera_input::Adapter`.
Focus changes, pointer exit and real viewport `size_changed` notifications cancel transient
input as specified by that adapter. MapMode steps the bounded controller with `_process`
delta before renderer submission and before particle camera-frame capture. Reset restores the
authored initial pose at the current viewport size. When `--eawr-capture` is supplied, the
bridge locks the exact fixed MapMode frame before the first draw; input and resize events
cannot replace it. The `map_camera` report section records config and binding hashes, source
and render bounds, initial and final pose, lifecycle counts, adapter receipts and self-test
checks. `--eawr-map-camera-selftest` drives real Godot event dispatch in the synthetic land
fixture; its explicit one-second pan step tests clamping independent of render cadence.

This is local policy. Bounds, speeds, bindings and input timing have no retail movement claim.
Space MapMode and live sessions use the same bridge and adapter in the space context; the simulation is separate from camera control.

<a id="bounded-space-map-loop-p1-30-opt-in"></a>

## Bounded space map loop (P1 tactical camera controls opt-in)

`--eawr-map-camera-config <path>` on a kind-2 (space) `--eawr-map` activates the space tactical
camera. It is a separate, strictly parsed schema, `eawr-space-map-camera` version 1, so a land
document can never activate in space and a space document can never activate on land. The
committed `apps/viewer/project/config/space-map-camera.xml` names only the synthetic space fixture
by logical path and SHA-256. It carries a `project-authored` source X/Y target rectangle with a
source ID, an initial target, height, zoom and yaw, and a version 1 binding table,
`space-map-camera-bindings.json`, whose every binding is in the `space` context. Live sessions use `space-live-camera-bindings.json`: it drops WASD, so arrows pan and battle input keeps the letter orders. It still binds C for unit preview and Space for battlecam.

- **Bounds authority.** The rectangle in that config is the only bound. No TED extent, volume,
  terrain footprint or pending TED map loading source-bounds ledger is read. The bridge converts source
  `(x, y)` to render `(x, height, -y)` once, through the existing controller, and clamps the
  target. Identity and bound validity are checked before activation.
- **Constants.** `camera::load_constants(..., Mode::space)` reads the `Space_Mode` definition
  from the effective VFS `tacticalcameras.xml` plus the global scroll tags in `gameconstants.xml`.
  It never falls back to `Land_Mode`.
- **Rejections.** Each of these fails activation with no partial state:
  - a land binding (`space map camera rejects incompatible land bindings`)
  - any `free` context binding, free action, `free_toggle` or `free_camera` block (`space map
    camera rejects unsupported free-camera bindings`)
  - a land config, a config for another map path or hash, or inverted or non-finite bounds
  - the free-flight opt-ins (`--eawr-map-free-selftest` and the free terminal tests)
- **Controls.** Held-key pan, edge scroll, Alt plus mouse motion pan, wheel zoom, the
  [middle-button law](#middle-button-law-foc-pi-9) and `Home` reset
  use the same `MapCameraBridge`, adapter and `BoundedTacticalController` as the land loop. The
  bridge is generalized by a fixed context (land or space); the land behavior is unchanged.
- **Lifecycle.** The host's real `_input`, focus, pointer-exit and `size_changed` callbacks
  reach the space adapter through `MapMode`. Focus loss, resize, minimize, pointer exit and
  capture lock cancel held and pending input; regaining focus revives nothing until a fresh
  press arrives.
- **Fixed capture.** With `--eawr-capture` and `--eawr-space-camera`, the bridge is locked to
  that fixed frame before the first draw. Input, focus and resize cannot alter the fixed pose or
  viewport. The sky controls, predeclared masks and comparison phases are those of the fixed
  camera, so its sky evidence stays valid.
- **Unlocked capture.** Without `--eawr-capture`, the authored pose in the host viewport is the
  camera; `--eawr-space-camera` and non-`none` `--eawr-space-control` are then refused.
  Advancement stops at the declared terminal frame, the pose stays frozen through three settle
  frames and readback, and the report's capture identity is the frozen pose at round-trip
  precision. Sky fidelity is reported `not_evaluated_interactive`: no fixed-camera mask,
  control or comparison is computed for an interactive pose. A separate drawn check compares the
  frozen pose with a sky-disabled submission at that same pose.
- **Report.** The `space_camera` section records mode, context and definition, bounds authority
  and identity, per-field constant provenance, config, binding and both XML SHA-256 values, the
  initial and final pose, lifecycle and adapter counters, and a bounded trace (64 entries, with
  a dropped count). Each trace entry is one consumed step: its duration, consumed pan, drag, zoom,
  rotate, orbit pitch, translate, reset and view-reset input, the target before and after, and
  zoom, yaw and pitch before and after. `resets` counts `Home` and `view_resets` middle clicks.
- **Terminal probes.** `--eawr-map-camera-terminal-hold-test` and
  `--eawr-map-camera-terminal-release-test` press pan-right one frame before the terminal step,
  which is a declared 0.05-second test step. They then hold the key through capture or release
  it after that step.

This movement law is project policy computed from the loaded XML constants. It is not a
measurement of original-game speed, zoom or defaults.

## Alt pointer pan is a drag displacement

This is project policy for the land and space map loops; the host tactical camera
(`camera_input::advance_pose`) applies the same displacement to any table that binds it.
`pan_motion_x/y` (Alt plus pointer motion in the committed map tables) moves the camera target
by a **displacement**, not a pan velocity.

- **Units.** The adapter divides the binding-scaled pointer pixels by the viewport height and
  hands the result on as `StepIntent.drag_x/y`, in viewport heights (+x screen right, +y screen
  up). A binding scale of 1 means one viewport height of drag moves the frustum height at the
  target, `2 * distance * tan(fov / 2)` with the vertical angle of the field of view rule above,
  at the step's live distance. A full-screen drag
  therefore moves about one screen of ground at every zoom. The committed map tables use 1 for
  x and -1 for y, so a drag right pans right and a drag down pans back.
- **Once per event.** The displacement is added once in the step that consumes it, rotated by
  the yaw like any other pan and clamped to the target bounds. It never enters the eased pan
  velocity, so an Alt drag neither ramps up nor coasts on release. Keyboard pan and edge scroll
  stay on the eased velocity path.
- **Frame-rate independence.** Pointer pixels per frame already scale with frame time. Treating
  them as a velocity would integrate the drag twice, so the same drag would travel about 4.8
  times less at 144 fps than at 30 fps. As a displacement, the same physical drag travels the
  same ground at any frame rate. The camera controller, adapter and bridge tests check this at
  30, 60 and 144 fps.

Nothing here claims the original game pans this way.

## Options > Game mouse choices (legacy EAWR-9031)

Four player options reach the battle camera through `camera_input::MouseOptions` (the adapter), all taken from the saved
settings on every camera event. Defaults are the retail profile's (ST-G1). The binding table stays project-authored; the
options only choose which physical controls feed its actions.

| Option | Effect | Evidence |
|---|---|---|
| Scroll speed | The profile scale (stop 0..9 over 0..3) multiplies the held-key, edge and push pan speed, floored at 0.1. A pointer drag keeps its screen-matched scale. | WGUI-140 (galaxy already applied it) |
| Absolute scrolling (default on) | On: a scroll drag translates by the pointer motion (the middle-button law). Off: the drag is a push: speed from the pointer's distance from the press beyond a dead region of 5 x `Tactical_Edge_Scroll_Region`, full at `Tactical_Offscreen_Scroll_Region` further out, times `Push_Scroll_Speed_Modifier`. | WGUI-140 and WGUI-141 give the dead region and the modifier; the speed curve between them is a project choice (unverified) |
| Absolute scrolling and the pointer | On: a scroll or turn drag holds the pointer at its press point. Off: a plain battle or galaxy drag leaves the pointer free; a Ctrl turn still holds it, from the point where Ctrl joined when it is pressed during the drag (that point is a project choice). Only where the host can put the pointer back (Windows). | debug build (legacy EAWR-5990, EAWR-6022) |
| Right-button scroll (default off) | The right button holds the scroll grab (plain middle drag). A right drag orders nothing and shows no compass; a right click still orders and never view-resets (only the middle click resets). | WGUI-139 (force-right-scroll chooses scroll tracking over the compass) |
| Both buttons rotate (default off) | Left and right held together hold the Ctrl rotate grab: yaw from x, tilt from y. Either button's release ends it. The battle input drops the selection box and the order of that press. | project choice; the existing space both-buttons compass cancel (O-2) is the same gesture |

Alternate mouse controls stays disabled: retail's alternate button layout is uncaptured (gc-ui-sensors U-04).

### The galaxy map and these switches (legacy EAWR-9286)

On the galaxy overview, the saved default mouse mapping admits a right drag for scrolling only when right-button scroll is on. The saved alternate mapping admits it regardless of that switch (WGUI-139); the alternate mapping option remains unavailable in the options screen. A plain middle drag pans and Ctrl tilts and yaws. Absolute scrolling off frees the pointer there too (table above); the drag itself still pans by the pointer motion. The other galaxy switch behavior, including a nonabsolute push curve and mixed-button turns, remains unverified.

A right click orders the selected fleet at release (project choice). Travel past the click threshold or a second button disarms the order, regardless of whether the right drag scrolls.

## Pan rate: the original's scroll law (debug build)

The held-key and edge pan rate is the original's, from its scroll request routine, its scroll service and its camera
translate routine (debug build; the same request routine serves the galaxy with the strategic constants).

- **Request.** In a window, a direction's speed is `Tactical_Min_Scroll_Speed` plus `Tactical_Max_Scroll_Speed` minus
  the minimum, times the pointer's penetration beyond `Tactical_Edge_Scroll_Region` (zero is no scroll) over
  `Tactical_Offscreen_Scroll_Region`, the penetration clamped to that region. A held key counts as full penetration, so
  it requests the maximum. Fullscreen uses the midpoint of the two for any nonzero direction. Opposing directions
  subtract. The pointer at the last window pixel penetrates by the edge region (stock 2 of 50): minimum plus 4 percent
  of the range. The request already carries the frame's elapsed seconds (capped at one second) and the profile scroll
  scale (floor 0.1, x1.0 at the default step).
- **Movement.** The scroll service eases the request (CAMIN-REL-1 below) and moves the camera by the eased speed times
  a fixed step factor 0.03 times the smoothed camera distance times a fixed distance unit 0.01. Both are literals in
  the original's scroll service and camera translate routine, not `GameConstants` entries, so they are named once in
  `camera.hpp` (`pan_step_factor`, `pan_distance_unit`).
- **Rate.** A held key therefore pans `Tactical_Max_Scroll_Speed x 0.03 x distance / 100` world units per second; the
  authored minimum matters only for the edge weighting. Stock at the opening distance 1200: 1440; at 1900: 2280; land at
  460: 552. A mod with maximum 17250 at 1320: 6831. The remake's earlier rule interpolated the two speeds over the
  distance range (stock 2765 at 1200, land 2000 after a 0.5 table scale): 1.9x the original for stock and 1.5x for an
  AAW-like row. It is replaced; the land table's 0.5 `pan_speed_scale` was a correction for that rule and is removed
  (the table key itself stays supported, absent is 1). The reported `pan_speed` is this rate at the live distance.
- **Diagonals.** A request keeps its size up to one; only a diagonal beyond one is brought back to one (project choice:
  the original adds the axes unnormalised; unverified whether the tactical caller normalises).
- **Not wired (fidelity list).** The original multiplies the screen-vertical request by 1.2 (code literal); the push
  scroll's penetration curve and the minimum-speed floor of a held key in a window are as above. Y x1.2 is not applied here.
  The Alt drag is a displacement and keeps its screen-matched scale.

## CAMIN-REL-1: pan ramp and release

Project policy over the [debug-build scroll law](#original-camera-facts-foc-debug-build).
The original steps ramp and release once per rendered frame, so it has no frame-rate
independent coast. The remake stays frame-rate independent on purpose and converts the two
per-frame factors to time constants of the eased pan velocity at a reference frame time of
1/60 second. The original has no fixed display rate, so 60 Hz is a project choice
(unverified against retail captures; on the fidelity list).

- **Release.** The original's coast is the geometric sum of the speed divided by the factor
  each frame, which is 1 / (factor - 1) frames of the speed at release. The release time
  constant is `(1/60) / (Scroll_Deceleration_Factor - 1)` seconds, so the total coast
  travel equals the original's at 60 Hz. A factor of 1 or less has no braking, so there is no
  coast (the original would divide by one and never stop; unverified).
- **Ramp.** After `k` frames the original reaches `min(k * factor, 1)` of the wanted speed,
  so its lag behind the wanted speed is the sum of `1 - k * factor` over the frames with
  `k * factor < 1`. The ramp time constant is that many reference frames. A factor of 1 or
  more reaches full speed in one frame; 0 or less is instant (the original would never start).
- **Both at any frame rate.** The pan velocity follows the closed form per step, so the same
  held-then-released pan travels the same at 30, 60 and 144 fps. The camera tests check
  ramp lag and coast against the per-frame law at those rates.
- **Data, before and after.** The factors come from `gameconstants.xml` through the loader;
  only the 1/60 reference is a project constant.

| Data | Factors (accel / decel) | Ramp lag before | Ramp lag now | Coast before | Coast now |
|---|---|---|---|---|---|
| Stock FoC | 0.08 / 1.5 | 0.080 s | 0.096 s | 0.053 s | 0.033 s |
| Remake 5.0 | 0.65 / 1.15 | 0.650 s | 0.006 s | 0.565 s | 0.111 s |

"Before" took the acceleration factor as seconds and the release as acceleration divided by
deceleration, which was right only by accident for stock data. At 60 Hz the original's coast
is 0.033 s for stock and 0.111 s for Remake 5.0; at 144 fps it would be 2.4 times shorter.

## Middle-button law (FoC, PI-9)

The land and space map cameras follow the [original camera facts](#original-camera-facts-foc-debug-build)
(debug build plus RO-7, rotate-drag camera law). The rates come from the loaded `tacticalcameras.xml`; the
factors 4, 1 and 100 and the click threshold are FoC UI and camera code constants. Both
committed map tables bind:

| Chord | Action | Scale |
|---|---|---|
| middle button, with or without Ctrl | `rotate_grab` (held) | 1 |
| pointer X (no modifier) | `translate_x` | 4 |
| pointer Y (no modifier) | `translate_y` | -4 |
| Ctrl + pointer X | `rotate` | -1 |
| Ctrl + pointer Y | `orbit_pitch` | -1 |

and set `click_reset: true` and `screen_mouse_units: true`.

- **Mouse units.** With `screen_mouse_units`, the adapter turns binding-scaled pointer
  pixels into mouse units: x
  divided by the viewport width, y by the viewport height, times 100
  (`camera_input::mouse_units_per_screen`). A full-width drag is 100 units at every
  resolution; the tests check 1280 x 720 and 1920 x 1080. The scale carries the FoC motion
  factor (4 without Ctrl, 1 with it) and the direction.
- **Ctrl + middle drag rotates.** A `rotate` unit turns `Yaw_Per_Mouse_Unit` degrees: FoC's
  1.5 gives 150 degrees per full-width drag. PI-9 wraps free yaw into [-180, 180)
  before clamping to the authored yaw limits, so sentinel limits such as -1000..1000
  do not introduce a discontinuous view turn. Narrow authored ranges remain clamp-only.
  The -1 keeps the owner's direction check (the
  scene follows the pointer). An `orbit_pitch` unit tilts `Pitch_Per_Mouse_Unit` degrees; the
  -1 makes screen-up positive, as FoC does, so with FoC's space -1.5 a drag down tilts toward
  overhead, 150 degrees per full-height drag. FoC's land rate is 0, so FoC land never tilts;
  the land map camera tilts anyway, see the [project deviation](#project-deviation-owner-337348).
- **A plain middle drag translates.** A translate unit moves the target 1/100 of the live
  (smoothed) camera distance along the yaw-turned screen axes, once per event like the Alt
  drag, without feeding the eased pan velocity. A drag right moves the camera right and a
  drag down moves it back, as in FoC. The target bounds still clamp it. The Alt drag keeps
  its own screen-matched law. Translate events are taken at the yaw they were made at, so
  the result does not depend on frame rate (PI-9): a move and a Ctrl turn in one long frame
  give the same camera as the same two events in separate frames.
- **Wheel while grabbed (PI-9).** A held middle grab suppresses wheel events during
  either translation or rotation. Release does not replay them; fresh wheel events zoom.
- **Chords.** Both motions are routed only while a middle grab is held, and by the
  modifiers of each motion event, so pressing or releasing Ctrl mid-drag switches between
  rotating and translating, as FoC's code does.
- **Pitch limits.** Pitch is in degrees down from the horizon.
  - Space: the XML `Pitch_Min`..`Pitch_Max` (FoC -10..85), limited to ±89 so the view never
    becomes vertical. The tilt may pass under the battle plane and look up from below.
  - Land: project range 5..85. It bounds the land tilt of the project deviation below and
    the terrain clearance.
- **After release.** The tilt is an offset on the zoom-linked pitch (`Pitch_Spline` on land,
  `Pitch_Default` in FoC space). A later zoom changes the pitch by the zoom curve's own
  change, following the eased live distance, so it never jumps back. Both resets clear it.
- **Middle click.** With `click_reset`, releasing a mouse-button `rotate_grab` whose net
  pointer travel since the press is at most 0.01 of the screen (x as a share of the width,
  y of the height), with Ctrl not held at the release, requests a view reset: the bridge
  rebuilds the controller at the current target, height included, with the config's initial
  zoom and yaw, so pitch returns to its zoom-linked default and the orbit offset clears. The
  reset neither snaps nor eases the height onto the ground; only the land eye floor may
  raise it, and terrain following resumes on the next step. Ctrl held at the
  release, a longer drag, a grab ended by pointer exit or any cancellation does not reset.
  `Home` keeps restoring the whole authored pose, target included.
- **Land safety.** Target bounds and terrain following still apply. When a rotate or zoom
  would take the eye below `Min_Height_Above_Terrain`, the bridge raises the pitch (a host
  tilt in degrees, independent of `Pitch_Per_Mouse_Unit`) up to the land range's 85, so the
  focus stays put.
- **Frame-rate independence.** Mouse units are a displacement per event. The same physical
  drag reaches the same yaw, pitch and target at 30, 60 and 144 fps, even during a zoom.
- **Cancellation.** Focus loss, capture lock, resize and table activation cancel the grab
  and any pending motion, as for every input. Pointer exit releases mouse-button holds,
  including the grab, and drops pending pointer motion. Held keys survive it. A new drag
  needs a fresh press.
- **Report.** `final` records `pitch_degrees`, `orbit_pitch_offset_degrees` and
  `orbit_pitch_range_degrees`; the sections count `resets` and `view_resets`. Each space trace
  entry records `consumed.rotate_units`, `orbit_pitch_units`, `translate_units` (the raw
  per-step sums as the adapter consumed them, not the start-yaw pair the controller applies)
  and `view_resets`. The land and space graphical self-tests drive a plain drag, a Ctrl drag, a
  Ctrl click and a middle click through real Godot events.
- **Scope.** The law belongs to the land and space map tables only. The host table
  (`camera-bindings.json`) and the free-camera fixture table (`map-camera-free-bindings.json`)
  set neither `click_reset` nor `screen_mouse_units`, so their plain middle drag still turns
  one `rotate` unit per scaled pixel at every resolution, as they were tuned. The host
  tactical camera (`camera_input::advance_pose`) applies no tilt, translate or click reset.
  The free-flight look keeps its pixel units.

<a id="project-deviation-owner-337348"></a>

## Project deviation (owner, middle-button camera eye check/land tilt and space zoom defaults)

Two deliberate departures from FoC, decided by the owner after the middle-button camera eye check. They are
project features, not fidelity gaps.

| Behaviour | FoC | Project |
|---|---|---|
| Ctrl + vertical middle drag on land | No tilt: `Land_Mode` `Pitch_Per_Mouse_Unit` is 0 and its `Pitch_Min`..`Pitch_Max` is pinned at 50 | Tilts as in space: -1.5 degrees per mouse unit (FoC `Space_Mode`'s rate), clamped to 5..85 |
| Coruscant map and live battle opening distance (not retail) (legacy EAWR-348) | `Space_Mode` `Distance_Default` (stock 1000 of 200..1900, zoom 0.470588) | Authored `Distance_Default` x 1.2, clamped to the authored `Distance_Min`..`Distance_Max` (stock 1200, zoom 0.588235294) |

- **Land tilt.** Owner: "I want the tilt on land battles as well, even though it's not in the
  basegame." When the loaded `Land_Mode` rate is 0, the land bridge tilts at
  `land_project_pitch_per_mouse_unit` (-1.5) instead; a mod that authors a nonzero land rate
  keeps its own. Everything else is the space law: same chord, per-event mouse units, the tilt
  kept as an offset on the zoom-linked pitch (`Pitch_Spline` on land), cleared by the middle
  click and `Home`. The land report's `final.orbit_pitch_per_mouse_unit` records the rate.
- **Land pitch limits.** FoC has no land tilt limits to reuse (its range is pinned at 50), so
  land takes the space range -10..85 with the minimum raised to 5: the eye stays above the
  target, never looks up from under the terrain, and near-horizontal is as low as it goes.
  This is the land range the earlier project controls (land camera speed and free orbit) already used. The terrain
  clearance still raises the pitch when the eye would go below `Min_Height_Above_Terrain`.
- **Opening distance (not retail) (legacy EAWR-348).** Owner: "I might put the standard zoom a bit further out."
  `coruscant-space-map-camera.xml`, `coruscant-live-session-camera.xml` and
  `coruscant-empire-live-session-camera.xml` say `<initial zoom="owner-opening">`, and the
  generated skirmish and campaign cameras do the same. The viewer resolves it from the effective
  `Space_Mode` constants: `Distance_Default` x `owner_opening_distance_ratio` (1.2,
  `apps/viewer/src/map_camera.hpp`), clamped to `Distance_Min`..`Distance_Max`. The opening is the
  zoom whose effective distance (the camera's own: `Distance_Spline` when `Use_Splines` is set,
  the linear range otherwise) equals that target, so a spline mod opens at the same distance; a
  spline that is not monotonic or cannot reach the target clamps to the nearest end and the
  viewer logs one line naming the mod's values. Stock data gives 1000 x 1.2 = 1200 (zoom 0.588235294, the same float the configs
  pinned before); a mod's own `Distance_Default` and range move it (default 1500 opens at 1800, a
  default past the range opens at the nearest limit). Start and middle-click reset share it (the
  live camera was 600 before this deviation (legacy EAWR-348)). The interim chief decision of 2026-12-01 keeps this deviation
  relative to the data; the owner may still drop it. The duel, hero and synthetic configs keep their
  own numeric framing zooms. `--eawr-camera-zoom` replaces the opening as before. Views without a
  map camera config (fixed captures, FoC comparisons) keep FoC's `Distance_Default`.

<a id="project-deviation-owner-390-close-zoom"></a>

## Authored space camera

The owner directed on 2026-11-30 23:50 that the authored camera be used. Space zoom, pitch and scroll speed come from effective TacticalCameras and GameConstants data, including mod overrides. Stock FoC sets the minimum distance to 200, minimum pitch to -10 and minimum scroll speed to 1000. The earlier wider range would be an opt-in Tweaks option if requested later.

<a id="map-constant-overrides-and-precedence-p1-30-work-item-1"></a>

## Map constant overrides and precedence (P1 tactical camera controls work item 1)

A land or space map camera config may end with one optional block after `<bindings>`:

```xml
<constant_overrides schema="eawr-map-camera-overrides" version="1"
  source_id="<non-empty id>" authority="project-authored">
  <override tag="Distance_Per_Mouse_Unit" value="160"/>
</constant_overrides>
```

The block is self-versioned, so the root `version` of either config schema keeps its meaning.
A config without the block parses and resolves exactly as before. The committed space map, live-session, Empire live-session, duel, hero-beams, hero-targets and synthetic space configs carry overrides. Each sets `<override tag="Tactical_Overview_Clicks" value="half"/>` (owner deviation, not retail) (legacy EAWR-413): each overview stage takes half of `Space_Mode`'s own `Tactical_Overview_Clicks`, rounded half up and at least 1 (`owner_overview_clicks`; stock 10 -> 5, a mod's 7 -> 4, 1 stays 1). A fixed count is refused, so a mod's count always counts. The generated skirmish and campaign cameras apply the same rule. Camera constants remain data-authored. The config parser handles the overview policy separately from `camera::apply_map_overrides`. Land and free configs carry no block.

**Precedence, lowest to highest.** This is project policy. TED map loading has not established any
retail per-map camera override format, so nothing here claims to be original precedence.

1. Effective-VFS XML: `camera::load_constants` reads the selected `tacticalcameras.xml`
   definition and the global scroll tags in `gameconstants.xml`, with VFS layer precedence.
2. The project-authored map override block: each entry replaces one scalar field.
3. The fixed capture frame. It is not a constants layer. `lock_capture` pins the whole
   frame, and the bridge ignores the constants while the frame is pinned. Overrides cannot
   move a fixed capture. The land override test compares frames with and without overrides. The synthetic space renderer case `test_fixed_capture_hostile_input_matches_untouched_fixed_baseline` compares PNG bytes and capture identity with and without the committed config; this is a test assertion, not a new run receipt.

**Rules** (`camera::apply_map_overrides`, diagnostic `EAWR-CAMERA-0005`, all-or-nothing):

- The authority must be `project-authored`. `original`, `retail-observed` and every other
  class are refused, because no original map-override source exists to cite.
- The source needs a relative logical name, a lowercase 64-digit SHA-256 (the config's own
  hash) and a non-empty source ID. The viewer reads the config from a host path, so it
  records only the config's file name, never a directory. That name is a label; the
  config's identity is the SHA-256, which equals the report's `config_sha256`. Two configs
  with the same file name are told apart by that digest.
- Tags use the exact canonical spelling of a scalar that `load_constants` reads. These are
  the nine required and thirteen optional camera scalars plus the seven global scroll
  scalars. A misspelled or case-folded tag is refused.
- `Use_Splines`, `Distance_Spline` and `Pitch_Spline` are refused, because spline activation
  and curves stay owned by the XML. `Land_Tactical_Camera_Locked` and
  `Space_Tactical_Camera_Locked` are refused, because their semantics are unresolved.
- Duplicate tags are refused, including a case-folded duplicate. So are a value that is not
  a finite whole-token decimal, an empty block and a second override layer.
- `Tactical_Min_Scroll_Speed` and `Tactical_Max_Scroll_Speed` overrides must not be
  negative ("`<tag>` must not be negative: an override cannot reverse panning"). If either
  is overridden, the layered pair must not be inverted ("overridden
  Tactical_Max_Scroll_Speed must not be below Tactical_Min_Scroll_Speed"), which also
  catches one end overridden past the other end's XML value. Zero is accepted. These are
  project override rules, not XML rules: the XML layer keeps only `camera::validate`'s
  domain, and no floor or default is invented for it.
- The overridden set must still pass `camera::validate`. If it does not, the result is that
  validator's own diagnostic (for example `EAWR-CAMERA-0001` "Distance_Max must exceed
  Distance_Min").
- `apply_map_overrides` sees constants only. The viewer's `resolve_map_constants` then
  dry-runs `BoundedTacticalController::create` with the config's bounds, initial target,
  zoom and yaw, and a 1x1 viewport. `create` only needs a nonempty viewport, so this
  refuses exactly what activation would. A refusal is `EAWR-CAMERA-0005` "the tactical
  controller refuses the overridden constants for this config's bounds and initial pose"
  and names the controller's own code and message, for example a resolved field of view
  (`Fov_Default` clamped into `Fov_Min..Fov_Max`) outside (0, 180) degrees or a `Yaw_Min` above the initial yaw (`EAWR-CAMERA-0402`). Without an
  override block no dry run happens, so default runs are unchanged.
- The config parser separately refuses:
  - a wrong block schema or version
  - an extra or missing block attribute
  - any child other than `<override tag value/>`
  - an override element with content
  - an empty block
  - a second block
  - a block placed before `<bindings>` or followed by another element

  Activation fails before any bridge state changes.

**Provenance.** The `constant_sources` rows always describe the XML layer. Each applied
override is reported separately in `map_camera.constant_overrides` (land) or
`space_camera.constant_overrides` (space) with:

- the tag, the new value and the replaced value
- the override file, SHA-256, source ID and authority
- a `replaced` object holding the XML row's file, source SHA-256, definition and
  supplied/absent status

- an `effect` marker with an `effect_reason`, describing this implementation's map camera,
  not the original game:
  - `consumed`: the solver, the bounded controller or the adapter reads the field.
  - `unbound`: an input rate (both scroll speeds, the push modifier,
    `Distance_Per_Mouse_Unit`, `Yaw_Per_Mouse_Unit`, `Pitch_Per_Mouse_Unit`, the edge and
    offscreen regions) that no bound action, and no enabled edge scrolling, reads.
  - `inert`: nothing on the map camera path reads the field. That covers
    `Distance_Default` and `Yaw_Default` (the config's initial zoom and yaw win),
    `Distance_Smooth_Time`, and
    `Scroll_Acceleration/Deceleration_Factor`. Under `Use_Splines` it also covers
    `Pitch_Min/Max/Default`, `Pitch_Per_Zoom_Unit`, `Pitch_When_Zoomed_In` and
    `Pitch_Zoom_Begin_Fraction`, because `Pitch_Spline` supersedes them.

  Inert and unbound overrides are accepted and marked, not refused.

An override of an absent optional tag records an inert zero as the replaced value, with
status `absent`. Both sections also report `constant_precedence` as
`["effective-vfs-xml", "project-authored-map-override", "fixed-capture-frame"]`.

## Input defaults: what is XML-sourced

The inventoried EaW, FoC and Remake XML corpus (`plan/inventories/xml-tags.json`,
`xml-manifest.json`) has no camera key or button binding table. The only hot-key tags are
the GameConstants `Debug_Hot_Key_Load_*` loader entries. The corpus defines no original
default control assignment, so the implementation does not fall back to one. Binding tables
still accept only `project-authored` provenance, and `original`, `original-xml` or `retail`
are refused with `EAWR-CAMERA-0201`.

The XML does define the **rate** each tactical action applies. The map camera reports
include an `input_defaults` ledger with:

- `control_provenance`, the active table's provenance
- `original_binding_source`, which is stated as `unresolved`
- `edge_scroll_rate_tags` when the table enables edge scrolling
- one row per bound action, naming the XML tags that scale it after any map override
- `pan_speed_scale`, the table's project scale on the pan speed (1 when absent)

| Action | XML rate tags |
|---|---|
| `pan_left/right/forward/back` | `Tactical_Min_Scroll_Speed`, `Tactical_Max_Scroll_Speed` |
| `pan_motion_x/y` | `Distance_Min`, `Distance_Max`, `Fov_Default` (a drag moves the frustum height at the live distance) |
| `push_scroll` | `Push_Scroll_Speed_Modifier` |
| `zoom` | `Distance_Per_Mouse_Unit`, `Distance_Min`, `Distance_Max` (a detent is converted over their span) |
| `rotate` | `Yaw_Per_Mouse_Unit` (per mouse unit, 1/100 of the screen width) |
| `orbit_pitch` | `Pitch_Per_Mouse_Unit` (per mouse unit, 1/100 of the screen height) |
| `translate_x/y` | `Distance_Min`, `Distance_Max` (a unit moves 1/100 of the live distance) |
| edge scrolling (table flag) | `Tactical_Edge_Scroll_Region`, `Tactical_Offscreen_Scroll_Region`, both scroll speeds |
| `rotate_grab`, `reset_view`, `free_toggle`, every free action | none (project policy or project `free_camera` settings) |

Pan reads the two speeds: the maximum gives the held-key rate (times the live distance, see
[pan rate](#pan-rate-the-originals-scroll-law-debug-build)) and both weight the edge scroll. Under
`Use_Splines` the distance at a zoom changes, so the rate at that zoom does too.

Phase 2 can add an action by extending the action vocabulary and this ledger, without
changing raw event types.

## Battlecam shot catalogue and feel settings (legacy EAWR-9411)

From a debug-build walk; not yet confirmed by capture.

The automatic battle cinematic camera is configured in engine code, not in XML or Lua. XML supplies only the `Movie_Object` eligibility flag, the seven `Saliency_*` weights, `Glory_Cinematics` file lists, the letterbox height and `In_Game_Cinematics`. Each shot builds camera and target key frames (attached object, offset, frame, spline/linear/cut/rotation transition, ease in/out; see [the walk](walks/battlecam.md), BCAM-10..14) and then sets up to four per-shot feel settings, which our viewer does not implement yet:

- **BCAM-24 camera lag.** Once per logical frame (30/s) the camera position becomes `previous*lag + key*(1-lag)`; the target is not smoothed. Chase uses lag 0.99 (time constant about 100 frames, 3.3 s): after 1, 2 and 3 s of a constant-speed subject the camera has covered about 26, 45 and 60 percent of the subject's displacement, so the camera sits nearly still and pans (a TV tracking shot). Hardpoint, circle, flyby, belly and frigate use 0.9; floating and the default use 0. Ours: each shot kind carries its lag in the shot table (`battlecam_shot_lag`, hardpoint `battlecam_hardpoint_lag`); the filter is stepped by the shot clock (`lag^(30 x seconds)`), so any render rate gives the same result, and the preview and authored sequences keep the exact eye. Debug build, 2026-12-08 (legacy EAWR-9895): the camera is evaluated once per logical frame and the result is kept for every render frame in between, the first logical frame of a shot is not smoothed, and the smoothed position is what the next frame smooths from; the preview's lag is 0.9 (BCAM-28). A recording of the retail C preview at 60 video frames per second shows the picture changing on every second video frame, 30 updates per second, whatever the render rate. A pointer burst in the retail preview responds faster than this law gives (50 percent of a 0.4 s burst's motion after 0.22 to 0.34 s, where the law gives about 0.47 s); the reason is not found, so the lag stays at 0.9 and no response number is taken from the recording.
- **BCAM-25 shake (handheld).** A noise effect on chase, floating, hardpoint and frigate, lasting the shot (hardpoint and frigate: twice the shot length). Defaults: frequency 10 (noise travel of frequency/1000 per frame over the shot), 20 left/right and 20 up/down amplitude, ease-in 0, ease-out 0.1. The effect moves the camera by one tenth of its offset; the view is aimed at a point 1000 units along its direction (not at the tracked subject) and that point is moved by all of the offset, so the view turns by about amplitude/1000 radians times the noise for a subject of any size and distance (legacy EAWR-9497). A fighter 100 units away used to be displaced by the whole offset, up to about 12 degrees. The noise is the debug build's own: 3-octave gradient noise (octave positions scaled cumulatively by 1, 1.9, 1.9 again, values divided by those weights, so octave frequencies 1, 1.9 and 6.859), a fixed permutation table with no seed, the right axis sampled at (x, 0, 0) and the up axis at (x, 0, 100) with x = frames * frequency / 1000, so a shot starts at zero (legacy EAWR-9500). Ours: `battlecam_shake.hpp` (the same noise, no random stream) with the per-shot table in `battlecam_shots.hpp`; the offset is along the view's right and up, applied after the lag.
- **BCAM-26 chase spiral.** A second noise effect on chase only: frequency 0.001 seeded by the camera's world position, amplitudes 10R, R and 10R (R as in BCAM-10), no easing, over the length of the chase. Its three axes are the camera matrix's own axes in the order of the shake's: the first two are the view's right and up, the third is its depth axis (the push in and out; the sign is not known). The noise is the shake's gradient noise (single octave): the first axis reads the position x 0.001, the second the same point with the last coordinate 100 further, the third 203.14159 further again; no noise offset. **The effect is not a camera move of its own** (legacy EAWR-9831) from the debug build camera transform: every active effect, this spiral and the shake of BCAM-25, adds its offset into one world vector; the eye then moves by a tenth of the sum and the view is aimed at a point 1000 units along its direction moved by all of the sum. The spiral therefore pushes the eye by at most 0.1 x |(10R, R, 10R)|, about 1.4 R, and turns the view by about its offset over 1000; applying it as a full camera move (10R, about the whole chase distance) put the eye through the subject and made the shot start anywhere from inside the subject to 3 x its distance. Ours: `battlecam_spiral.hpp` (`offset`, `world_offset`) and `apply_battlecam_effects`, which the ordinary shot calls once with the shake's offset.
- **BCAM-27 target overshoot.** Live in retail: the history is set up when a shot's first target key is added (outside the story mode), so it is ready before any shot turns the look-ahead on. Flyby (and belly), frigate, infantry and the flying shot turn it on (reaction 0.7 s, inertia 0.5 s defaults); chase, circle, hardpoint, floating and the rest aim at the exact target (the history is still kept, its result unused). The camera looks at the predicted point and the far aim point (the shake's far aim) is built from it too. Once per logical frame it keeps one second plus one frame of samples (newest first) of the true target, a smoothed copy (the mean of the last inertia-seconds of true samples, 15 at the defaults) and that copy's velocity and acceleration, all starting still at the first target. The aim is the smoothed copy from reaction-seconds ago (21 frames), plus the weighted mean velocity of the last 21 frames (weights grow with age, `i / samples + 1`) x (reaction + inertia / 2) x logical rate, plus the weighted mean acceleration. For a steady subject it leads by half a frame; a turning or accelerating one is looked at slightly early on the turn and late on the exit. Ours: `battlecam_overshoot.hpp` (stepped per elapsed logical frame, so any render rate gives the same result) with the per-shot choice in `battlecam_shots.hpp`; flyby, belly and frigate use it; infantry and flying arrive with the land shots.
- **BCAM-28 unit preview drift (C key).** The preview is not still in retail: it starts the same drift effect as BCAM-25 (frequency 10, 20/20, ease-in 0, ease-out 0.1) with a length of 0x3fffffff frames, so the ease-out is never reached and the drift runs as long as the preview is on, and it sets the camera lag to 0.9 (BCAM-24). The normal battle camera has no such effect: the camera effects are only started by the cinematic initializers and by explosion jitter (death explosions and the tactical superweapon while a cinematic plays). Ours: `battlecam_preview_lag` and `battlecam_preview_shake` in `battlecam_shots.hpp`. Moving subject (legacy EAWR-10044): the C camera felt locked on moving fighters (owner, 2026-12-09). the lag smooths the eye's offset from the subject, never the subject's own travel. A lag on the world position trails a craft flying 4.8 units per logical frame by about nine frames of travel (43 units, 44 percent of an X-wing's 97-unit orbit), which pulled the eye 25 to 113 units from a craft that should be 97 away and made the preview a chase camera whatever the azimuth (rig trace of the rc2 viewer, squadron on a long move). Debug-build video of a moving squadron under the preview (2026-12-08) keeps the craft about the same size through right/left/up/down bursts, i.e. the eye stays at the commanded distance. The orbit input and the subject's turn still go through the 0.9 law (stepped by the shot clock). Unverified: retail's exact lag law on a moving subject (no eye trace from retail, only the video); the owner's observation and the retail pictures decide it. Ours: `BattlecamLag::step_about` in `battlecam_lag.hpp`, used by `MapMode::State::movie_pose`; the test is the preview block of `camera_controller_contracts`.
- **BCAM-29 authored roll and shake keys.** A `.tec` file can carry two more key groups after the camera, target and field-of-view groups: group 3 holds roll keys (value keys like the field-of-view ones; the value is degrees; no key yet means 0, after the last key it stays on the last value, hold keys step) and group 6 holds shake keys (chunk 7 with the frame, duration in frames, frequency, up/down and left/right amplitude, ease-in and ease-out). Each shake key starts one BCAM-25 noise effect at its frame for its duration (noise travel frequency/1000 per frame), the camera moving by a tenth of its offset and the far aim point by all of it; several active keys add up. The camera is turned about its view axis by the roll, a positive roll tilting the camera's up vector towards its right (the sign is from the look-at code, not yet confirmed by a capture). Ours: `battlecam_tec.hpp` (`tec_roll`, `tec_shake_offset`; a malformed roll or shake group is dropped and the sequence still plays), the roll reaches the drawn camera through `live_camera_movie_roll`.
- **BCAM-30 hardpoint auto field of view.** The hardpoint shot draws a mode of 0, 1 or 2 (after its 120..180 frame length). Mode 0 never touches the field of view. Mode 1 waits until half the shot has passed (in frames), mode 2 until five frames before that; at that frame, and only if more than 35 frames of the shot remain, it measures 2 x atan(target box half-extent length / camera-to-target distance) in degrees. If that is more than 10 degrees from the current game field of view, eased keys (0.1 in and out) are inserted: a key on the current value one frame later, then mode 1 reaches the measured angle (clamped to 25..55) 6 frames after that; mode 2 reaches three quarters of the way there 6 frames after that, holds until frame 22, and reaches the measured angle at frame 28 (all counted from the trigger frame). It decides once per shot and never again. The base is the game's field of view when the shot began (55 degrees if the camera cannot be read, BCAM-14). Ours: `battlecam_auto_fov.hpp`, wired in the hardpoint pose and `movie_fov`.
- **BCAM-31 battle camera field of view.** The battle camera draws its angle as the horizontal angle of the screen at the screen's own aspect, like a story cinematic (TSC-15 in tactical-story-cinematic.md): the 16:9 widening of the player's camera ("Field of view" above) does not apply. With no field-of-view key and no automatic angle (BCAM-30) the angle is the controller's (`Fov_Default`, 55 in stock); a `.tec` key's value or the hardpoint's automatic angle replaces it. Capture of Underworld M09 at 16:9 (debug build, 2026-12-05): 55 degrees across on entering the battle camera, 45.5, 28.9 and 25 during keyed shots, and 69.5 again after leaving it. Ours: `EnvironmentView::movie_cinematic_fov`. The unit preview (C) takes the same path (not captured); the menu battle's locked view keeps the widened angle (not captured).
- **BCAM-32 C preview pointer input (legacy EAWR-9895).** The preview's eye orbits the subject in the subject's own frame (BCAM-19: azimuth about its up axis, elevation from its level, turned by its drawn rotation), while the picture keeps the world's up as the view's up. Debug build facts: the orbit is in the subject's frame; pointer motion and the wheel adjust it; the pointer's sensitivity is 0.25 degrees per pixel, one axis per event and an elevation limit of 80 degrees (BCAM-33). Not captured (unverified): whether the original's orbit follows a rolled subject's up axis or the world's. Ours (project rule, an input mapping and not a change of the orbit): 0.25 degrees per pixel, the original's value, but the pointer's direction is taken as the player sees it. Pointer right moves the eye to the view's right and pointer up moves it up on the screen whatever the subject's attitude: for a level subject azimuth follows horizontal and elevation vertical pointer motion exactly as before, for a subject that is rolled over the signs follow the screen (an upside-down fighter used to move the camera the wrong way on both axes), and on a subject lying on its side the two swap. Looking within about 3 degrees of the world's vertical keeps the plain mapping, held until the view is about 4.6 degrees clear of it, so a subject hovering at the edge does not flip between the two. Ours: `preview_pointer_step` in `battlecam_preview_input.hpp`; the test is the `preview pointer` block of `camera_controller_contracts`.
- **BCAM-33 C preview pointer reading (legacy EAWR-9895).** Debug build, 2026-12-08. While the preview is on, each pointer move event takes the pointer's offset from the screen centre as its movement and puts the pointer back on the centre; an event whose movement is under one pixel on both axes does nothing. The movement is scaled by 0.25 degrees per pixel. Only the larger axis of one event is used: when the horizontal movement is at least the vertical one it turns the azimuth (pointer right lowers it, wrapped to 0..360), otherwise it changes the elevation (limited to -80..80 degrees). The wheel moves the distance by 25 units per 120 wheel units, within 3 to 10 times the model-box half-extent length. The preview starts at azimuth 0 and 30 degrees elevation in space (45 on land), at 3 times that half-extent length, with the zoom of an earlier preview kept as a factor. It picks the hovered unit first, then the selected unit, and requires a local owner; nothing in the choice depends on the unit being drawn. Ours: the sensitivity and the pointer capture match; the start distance and zoom range are project rules (legacy EAWR-6569), see BCAM-19. The one-axis rule and the 80 degree limit are implemented (legacy EAWR-9895): `preview_dominant_axis` keeps the larger of the event's two screen axes (a tie keeps the horizontal one) and drops the other, and `preview_clamp_elevation` limits the elevation to -80..80 (`battlecam_preview_input.hpp`, used by the pointer handler in `map_mode_live.cpp`). How it combines with BCAM-32: the dominant axis is chosen first, on the screen axes (pointer right/left against pointer up/down), and only that one screen axis goes through BCAM-32's screen-direction mapping; so on a rolled or sideways subject a mostly horizontal event moves the eye along the screen's right alone (which may be a change of elevation, not of azimuth, on a subject on its side), and a mostly vertical event moves it along the screen's up alone. The near-vertical gate of BCAM-32 uses the same one axis. The elevation limit applies to the orbit angle in the subject's own frame, after the step. Difference kept: retail takes the rule per pointer message; Godot may add several motion events of one frame into one event (accumulated input), so ours decides on that per-frame sum, a little coarser than retail's per-message rule; accumulation is not turned off for the preview (untested). Retail's under-one-pixel dead zone is not copied (not needed to match what the player sees; unmeasured). Gap: none for the axis rule and the limit; the azimuth direction (retail lowers the azimuth with pointer right) is a convention of the orbit's angle, not a difference in what the player sees. Per event, not per frame (legacy EAWR-10044): Godot merges a frame's pointer moves into one event by default, which would keep only the larger axis of the whole frame's sum and drop a diagonal sweep's other axis (the "semi-locked" C preview of owner build f865f209); while the preview holds the pointer, `ViewerHost::_process` turns `Input.use_accumulated_input` off and restores it on exit, so the rule sees each move event as retail does. Unverified: whether retail receives finer events than one per frame; the one-axis rule itself is retail evidence (BCAM-33), so a mostly-horizontal sweep never changing the elevation is retail behaviour. A step that is not a number gives a zero step (`preview_pointer_step`).
- **BCAM-34 C preview subject (legacy EAWR-9895).** C starts the preview of the hovered unit, else the selected one, wherever the pointer is: retail starts it for a selected fighter squadron or a selected station with the pointer on empty ground (6 of 6 captures of the 12-08 rig session, debug build, IGNOREASSERTS; a press with nothing selected does nothing). Unverified: which craft of a squadron retail frames. Difference from retail (BCAM-33 says nothing in retail's choice depends on the unit being drawn): ours skips a unit without a drawn model box, because it cannot be orbited and taking it ended the key silently. Ours: the first craft of the selection (in the visible-unit order) that has a drawn model box; the squadron's own record has no model, and taking it as the subject ended the key silently (rig capture, squadron 2 selected by a click, far view: subject entity 2, ship 1, no box). Ours: `find_preview_candidate` in `battlecam_selection.hpp`, used by `MapMode::State::enter_unit_preview`; the test is the `selected squadron` block of `camera_controller_contracts`.
- Chase variant A picks the vertical offset sign at random (both start and end); our chase always uses the positive sign.
- Shots we lack: infantry, vehicle, building and flying shots on land maps, event cinematics (hero clash, bombing run, superweapons, base destroyed) and the GC arrival/retreat sets (see the GC docs).

Planned PRs: land shots after land skirmish is enabled (and with them the infantry and flying overshoot).

## Known limits

- The graphical self-test runs in a real window. Real OS focus changes or pointer motion
  during a run can disturb its exact checks. It is not a headless or CI-hardened test.
- DPI is not handled separately. Tactical rotate, tilt and translate units are shares of the
  viewport; free-flight look units are Godot viewport pixels.
- Retail map bounds, retail per-map camera overrides, collision, and gamepad or
  analog input are not implemented.
  The HUD, minimap and battle input are present. Over the command bar or minimap, edge scroll and wheel still reach the camera; battle input takes left and right buttons first. UI takeover does not cancel camera input.
- Apart from RO-7's middle-button measurements, no comparison with the original game was
  made, per tick or otherwise. Nothing else here is evidence of original camera fidelity.
- **CAMIN-FOV-1: wheel field of view.** Each wheel detent also turns the field of view by `Fov_Per_Mouse_Unit` degrees, beside the dolly and on its own (in narrows, out widens), clamped to `Fov_Min`..`Fov_Max` and eased with `Fov_Smooth_Time`. It goes on turning when the distance is at its limit, so wheeling out past `Distance_Max` widens to `Fov_Max`. The original's values when a tag is absent: `Fov_Default` 30, `Fov_Min` 10, `Fov_Max` 30, `Fov_Per_Mouse_Unit` 0.1, `Fov_Smooth_Time` 0.1 (debug build, 2026-12-17; ours takes the same). Unmodded space and land author 0, so their angle never changes. Awakening of the Rebellion authors 5 over 25..75 (55 at start), Remake 4.0 10 over 25..60. Original game, AotR skirmish, 2026-12-17: the minimap outline's shape follows 55 degrees narrowing 5 per notch to 25. The saved battle keeps the angle; the middle click returns to the camera's opening angle.
- **The original's closest zoom (AotR, 2026-12-17).** 20 notches in from the opening the distance is about 0 and 26 notches leave it at `Distance_Min` -200: the ships at the look-at point are behind the camera, the screen shows stars only and the minimap outline is a wedge opening forward. Nothing stops the camera before the authored limit.
- **The original's opening distance.** A space battle opens at `Distance_Max`, not `Distance_Default` (debug build: the map load sets the view distance to its full span; in the AotR skirmish above the outline's size agrees with 4000). Ours opens at the project's own distance (the opening-distance deviation above), so fewer notches reach the closest zoom.
- **Signed camera distance (CAMIN-NEG-1).** `Distance_Default`, `Distance_Min` and `Distance_Max` are signed decimals (the original's values when a tag is absent: 900, 300 and 900; our loader requires the three), and mods author negative ones (Awakening of the Rebellion's `Space_Mode` camera: 1000, -200, 4000; Alliance Rebellion: -500, -5000, 3500). Debug build, 2026-12-17: the wheel and every camera update clamp the distance to `Distance_Min`..`Distance_Max` and to nothing else (no positive floor). The view is built from the look-at point by yaw, then pitch, and the eye is then backed off along the view by the signed distance, so the view direction never depends on that sign: past zero the eye moves beyond the look-at point and looks the same way. The grab translate scales by the signed distance, so it moves the other way there. The minimap outline cuts the camera frustum with the radar's reference plane (MM-09), so it follows the view and does not turn round either. Ours: the same clamp and eye offset, and `view_target` keeps the view direction (the camera's pivot stays the pan, zoom and save point). Before 2026-12-17 we looked from the eye back at the pivot, which turned the picture and the outline round (legacy EAWR-10771). Unverified: what the original's orders and picking do while the eye is below the battle plane.
