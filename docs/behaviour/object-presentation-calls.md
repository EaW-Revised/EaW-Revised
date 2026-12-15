# Presentation calls of battle scripts (audio, music, movie, camera, fog, GUI, radar blips, particles)

The Lua calls a battle object script, plan or story script uses for sound, music, movies, the camera, fog, the GUI, radar blips and particle
effects. Stock and mod scripts call them from object scripts (Halo, Tactics Reborn, Remake chain, BFC and the stock library); before this
rule the tactical object host did not register most of them, so the first call raised a script error and retired the script
(legacy EAWR-8636, EAWR-8639, EAWR-8640).

## Applicability

The tactical script host in a space or land battle (object scripts, plan scripts and story scripts alike). The galactic host binds none of
them here: its radar-blip calls check their arguments and note that no battle radar is hosted.

## Interface

Each accepted call stages ONE presentation request of the verb `foc.presentation_call` and returns nothing. The first word is the Lua call
name, the rest are the call's own words as text (a flag as `1` or `0`, a position as three raw fixed-point integers, an object as its ID or
`-`). The live session hands the requests, with the tick of the script service that made them, to the viewer in script order. The viewer
plays or draws them; a viewer that takes none (a headless run) loses nothing.

## Rules

| ID | Rule | Evidence |
|---|---|---|
| OPC-01 | **Presentation only.** None of the calls is a world command: not recorded in the replay, not saved, not hashed, not routed as input. A headless run makes the requests and drops them. Replays, checkpoints and the 76-replay baseline are unaffected. | project rule (the calls change no simulation field); same path as the story cinematic requests |
| OPC-02 | **Call shape.** The calls take what the stock scripts pass: a flag is a Lua Boolean (a number is read as a flag, above zero is on), a name is a string, the rest take nothing. A call of another shape is a script warning that stages nothing and the script goes on; it is never a script error. | **unverified**: the original's answer for a wrong shape was not read in the debug build; the least visible behaviour is chosen (a raised error would retire the calling script) |
| OPC-03 | `Allow_Localized_SFX(flag)` and `Weather_Audio_Pause(flag)` switch localized sound events and the weather audio loop. Stages the call name and `1` or `0`. | stock script library (40 and 13 call sites, always a Boolean) |
| OPC-04 | `Stop_All_Music()`, `Resume_Mode_Based_Music()`, `Stop_All_Speech()` and `Master_Volume_Restore()` take no parameters and stage the call name only. | stock script library (every call site has no parameters) |
| OPC-05 | `Play_Music(event name)` starts a music event by name. Stages the name as written. | stock script library (name strings of music events) |
| OPC-06 | `Play_Bink_Movie(movie name)` plays a movie by name; `Stop_Bink_Movie()` stops it. | stock script library |
| OPC-07 | `SFXManager.Allow_Ambient_VO`, `.Allow_Enemy_Sighted_VO`, `.Allow_HUD_VO`, `.Allow_Localized_SFXEvents` and `.Allow_Unit_Reponse_VO` (the original's spelling) take one flag and switch that voice-over or sound class. | stock script library and mod scripts |
| OPC-10 | `object.Attach_Particle_Effect(effect name[, bone])` puts a named particle effect on the object. The viewer looks the name up in the particle data. The bone is optional (unverified: no stock script passes one). The call answers nothing (no stock script keeps a result). A dead receiver is ignored. Words: the object ID, the name, the bone when given. | stock script library (one string parameter, result unused); bone form **unverified** |
| OPC-11 | `Add_Radar_Blip(position or object, name)` adds a permanent radar blip under the name; `Remove_Radar_Blip(name)` removes it. The argument checks follow BHR-04 and BHR-05. Words: the name, the three raw position integers, the object's battle ID (a script reference resolves to the object it names) or `-` when there is none or the object is still being created (add); the name (remove). The viewer keeps the blips outside the simulation state. | BHR-04/05 (debug build); presentation words are a project rule |
| OPC-13 | `Point_Camera_At(object or position)` moves the battle camera to the position at once (the look-at point; zoom and yaw stay). Under a story cinematic it moves the player's camera behind the cinematic, which a later `Transition_To_Tactical_Camera` returns to (TSC-04; Underworld M12's intro ends so). The viewer takes it in the one ordered queue of the story camera calls, in script order within a tick and across ticks: `Start_Cinematic_Camera(); Transition_To_Tactical_Camera(5); Point_Camera_At(B)` hands back to where the player's camera was and then moves it to B (`live_session_tests`). Words: three raw position integers and the object ID or `-`. A parameter without a position is a warning (OPC-02). | stock script library (an object or a position); retail M12 hand-back (bench 12-04); answer to a missing position **unverified** |
| OPC-14 | `Enable_Fog(flag)` sets the map's fog master flag and re-applies the environment (R-FOG-03). It is valid only in a land battle; in a space battle it is a warning and stages nothing. | R-FOG-03 (debug build: the call is valid only in a land battle); the space-battle answer (a warning, not a script error) is **unverified**, the least visible choice (OPC-02) |
| OPC-15 | `GUI_Component_Enable`, `GUI_Component_Visibility`, `GUI_Component_Text` and `GUI_Button_Icon` accept any arguments, do nothing and note an unsupported-API diagnostic per call. | **unverified** argument forms; the battle has no GUI component layer to address |
| OPC-19 | `object.Stop_SFX_Event(name[, fade-out seconds])` ends the named sound event the object plays, at once or fading out over the given seconds (none when omitted). It takes one or two parameters, a string and an optional number, and the name must be a known sound event; each failure is a script error and stages nothing (the checks of `Play_SFX_Event`, TL-05). It answers nothing. When no such event plays on the object the original raises a script warning (it names the event and asks whether it was playing) and goes on; the battle keeps no playback state, so it never raises that warning, which changes no script state. Words: the event name as written, the object ID, and the fade-out as the number's text when given. A dead receiver is ignored. | debug build (the call's wrapper and the sound manager's stop routine, read 2026-12-09); the missing warning is a known difference |
| OPC-20 | `Scroll_Camera_To(position or object[, object])` is a battle call: no parameter is a script error; a first parameter that gives no position is a script warning and nothing else happens; otherwise the battle camera scrolls toward the point, and when the second parameter is an object the camera follows it on arrival. A second parameter that is no object is ignored. It answers nothing. The camera scroll moves the look-at point toward the target in steps of ten distance units on each camera service and snaps onto it once it is within one step; under a story cinematic the scroll goes through the cinematic camera. Words: the three raw position integers and the object to follow by ID or `-`. | debug build (the call's Lua command and the camera manager's scroll handler, read 2026-12-09) |

## Open (fidelity list)

- The viewer does not yet play, draw or apply any of these requests: sound and music playback, movies, the camera move, the fog flag, the radar
  blip layer and the particle attachment are follow-ups. Until then the calls are accepted and silent.
- Particle detach and lifetime of an attached effect, bone naming, and a returned handle are not modelled (unverified).
- The wrong-shape answers of OPC-02, the space-battle answer of `Enable_Fog` (OPC-14), the blip name matching (case) and the GUI argument forms need a debug-build read.
- `GUI_Component_Flash` (seen in Halo scripts) is not bound.
- The viewer takes no `Scroll_Camera_To` request yet (OPC-20): the scroll, its arrival snap, the follow and the cinematic path are not drawn. It
  plays `Play_SFX_Event` sounds but takes no `Stop_SFX_Event` request yet (OPC-19): a sound a script stops plays on until it ends.
