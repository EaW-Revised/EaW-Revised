# Tactical camera: tether (follow a unit) and what a unit card click does

The tactical camera of a space or land battle can be tethered to one unit: it then looks at that unit every frame. This note
records how FoC starts, holds and ends it (debug build reads) (legacy EAWR-9832), what a click or a double click on a unit card does to the
camera, and what the remake wires. Clean room: behaviour only, our own rule IDs; no engine names or addresses.

Related: [tactical camera input](tactical-camera-input.md) (scroll, zoom, rotate), [unit cards](foc-unit-cards.md) (C-1..C-4),
[minimap](foc-minimap.md) (MM-11), [hero tray](walks/heroes.md) (WHE-75), [key map](../ui/keyboard-map.md) (index 77).

## Unit cards do not move the camera

- TT-1. A left double click is offered first to the cinematic and camera-effect handlers (they act only while a cinematic or
  movie plays), then to dialogs, then to the command bar. The command bar claims it whenever the pointer is over any of its
  components, so the world never sees a double click that lands on a card.
- TT-2. The command bar finds the component under the pointer, follows the component's link when it has one, and presses it with
  the double-click flag set (the tutorial may veto the event). The radar and the hero tray's grab bar are special-cased before
  that; a unit card is neither.
- TT-3. A card's press action is one function for single and double click: the button component ignores the flag, so a double
  click presses the card twice. The release after a double click does nothing (C-1).
- TT-4. The action: in tactical build mode it places the build item; for a garrisoned unit in limbo it ungarrisons or plays the
  negative sound; with Shift it removes the unit from the selection; otherwise it selects (C-2). No branch calls the camera,
  starts a tether, zooms or sets a camera object.
- TT-5. The hero tray is the one card-like control whose double click moves the camera: WHE-75, a one-shot look-at on the hero
  plus the same-type selection, no tether.
- TT-5a (rig, retail exe, 1600x900). Observed with real double clicks: a fighter squadron card, a two-squadron stack, a hero card and a
  land company card select and leave the camera where it is for 50 s, whether the unit is idle or flying away; a double click on a unit
  in the world does the same; the hero tray's double click centres the camera on the hero once, and a later single minimap click moves
  it away for good (no tether). A single click on a card or the tray never moves the camera.

## The tether

- TT-6 (start). The TETHER_CAMERA key (default ScrollLock, key map index 77) in a tactical mode, outside a story cinematic: with
  the tether off it needs a non-empty local selection (without one the key does nothing and is not consumed); the camera object
  becomes the FIRST selected unit's id and the tether is on. With the tether on, the key clears the object and turns it off. The
  Lua call `Camera_To_Follow` also sets the camera object (nil clears it); it is not wired here (story work, on hold).
- TT-7 (per frame). Space and land mode alike, skipped while a cinematic plays. With a camera object set: when the object no
  longer resolves, or the local selection is empty, or its first entry is not the object, the tether ends (object cleared);
  otherwise the camera's look-at X/Y is written to the object's position, directly, with no easing; the camera's own smoothing
  (distance, FOV, height) and the ground snap run after it.
- TT-8 (what it holds). Only the look-at X/Y. Zoom, pitch, yaw and FOV stay with the player, so wheel zoom, orbit and rotate keep
  working while tracking.
- TT-9 (end by scroll). Any non-zero scroll for the frame (held scroll keys, edge scroll, push scroll) while the tether is on
  ends it. A scroll key going down while a force-scroll flag is already set ends it too. A grab drag is treated as scroll here
  (unverified: the build routes it through the same scroll calculation).
- TT-10 (end by minimap). A DOUBLE left click on the minimap ends the tether and points the camera there (MM-11). A single
  press points the camera only for that frame: TT-7 pulls it back to the object next frame.
- TT-11 (end by selection). A selection whose first entry is another unit, or an empty one, ends it at the next frame (TT-7).
  Adding units behind the first entry does not.
- TT-12 (end by loss). The object id no longer resolving (destroyed, retreated away, removed) ends it (TT-7). A unit still
  resolvable but in limbo or hyperspace keeps it (unverified).
- TT-13 (cinematic, C camera). While a cinematic, a movie shot or the unit preview plays, TT-7 does not run and the state is
  left as it is, so tracking resumes by itself afterwards when TT-7 still holds (unverified in play). The tether key is handled
  before the battle-camera key and works in a movie mode but not in a story cinematic.

## Ours

| Row | State |
| --- | --- |
| TT-1..TT-5 | A card's click and double click select only (C-1). The hero tray double click moves the camera once (WHE-75). Unchanged. |
| TT-6 | TETHER_CAMERA is a key-map consumer (`battle_key`, "tether camera"); `Camera_To_Follow` is not wired (story hold). A script scroll that arrives on an object follows it through the same model, without TT-9 (object-presentation-calls.md, OPC-20). |
| TT-7, TT-8 | `BattleInput::update_tether`, once per frame after the live step composed the unit's presented position (space: the finalize-camera hook; land: right after the battle input frame). It sets the look-at only. |
| TT-9 | The map camera counts steps that consumed scroll or grab-drag input (`scroll_serial`); a change since the key ends the tether. |
| TT-10 | The minimap passes the press's double-click flag; a double click ends the tether. |
| TT-11, TT-12 | `ui::TetherCamera::frame` against the selection order and the unit's presence. |
| TT-13 | `live_camera_movie()` (battlecam shot, C preview) skips the update; story-locked controls skip it too. |

Tag registry and docs: no XML tag drives this; `TETHER_CAMERA` is a key-map row (docs/ui/keyboard-map.md).
