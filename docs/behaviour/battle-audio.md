<a id="space-battle-audio-p2-21-84"></a>

<a id="space-battle-audio-p2-21"></a>

# Space battle audio

BA-86: A Harmonic Bomb payload projectile does not request the source unit's
`SFXEvent_Fire`; other ability payloads keep the fire cue until their own rule is sourced. Harmonic Bomb creates its object directly and starts its countdown,
recharge and optional `SFXEvent_Target_Ability`; clicking the ability uses its
`SFXEvent_GUI_Unit_Ability_Activated` through the existing GUI route. Slave I's
stock activation requests `Unit_Ability_Boba_Fett`, while its drop requests no
`Unit_Slave_1_Fire`. Ordinary weapon projectiles retain BA-14. Evidence: debug
build spawned-object activation, WHE-61, effective ability XML and owner audio observation.

**BA-85:** A countdown-spawned projectile enters ordinary death presentation and
requests `Death_SFXEvent_Start_Die` once at its own position, independently of
blast recipients. This route does not request `Projectile_SFXEvent_Detonate`,
even when authored: that cue belongs to ordinary projectile contacts (BA-15).
Consequently, adding countdown death audio leaves those contact cues unchanged
and does not double-play a projectile that authors both. Evidence: debug build
(countdown service, death initialization and death-effect selection); effective
projectile XML. Muted output retains the same request bookkeeping.

## BA-L-01 Live land skirmish effects

The viewer consumes published land events once per completed tick after Begin.
Pause holds existing playback under BA-13 and discards new deliveries. The
cursor, prepared cues and loop state live only in the viewer. This is a
presentation policy for the owner-reported silence (legacy EAWR-10870). Exact land
timing and mix relative to the original remain unverified.

- A proximity mine requests its ability's `Activate_SFX` once, on the frame it
  arms (WHZ-61), when the mine is in the local player's view. A mine that
  already stands in a loaded battle does not repeat it. A mine's blast requests
  the blast projectile's `Projectile_SFXEvent_Detonate` (WPJ-35).
- Read combat events from every newly completed snapshot, even on ticks
  absent from the presentation event log. The log omits ordinary shots
  and retains some ability shots. Reading both sources for fire would
  double those ability cues. Use the log for deaths and the loss ledger.
- Use the emitting body's effective definition. Preload the land combat
  profiles even when the start roster names only their companies. A
  `weapon_fired` receipt uses its own origin and weapon slot (LC-69,
  WWP-47, BA-14). A mount uses `Fire_SFXEvent` with the body's
  `SFXEvent_Fire` fallback. A positive `Projectile_Appearance_Delay_Frames`
  suppresses its launch cue. The object weapon uses the body's cue directly.
- A contact uses the shot slot's `Projectile_SFXEvent_Detonate` at the
  contact point, preferring `Projectile_SFXEvent_Detonate_Reduced_By_Armor`
  on an armor reduction (BA-15). A deflection substitutes the defender's
  block cue if bound (WRB-12). An absorbed shot substitutes the absorb cue when
  it healed and is silent at full health (WABS-07). Ground and lifetime expiry require an admitted,
  created effect of the same projectile at the same particle pose (WPJ-31,
  WPJ-35/37/40). Each receipt is consumed once.
- The blast of a dropped, sticky or remote bomb requests the bomb object's own
  `Death_SFXEvent_Start_Die` at the bomb (BA-85, WLAB-26), when that place is in
  the local player's view. The unit that left the bomb may be gone by then. A remote bomb
  has no countdown (WLAB-39): its blast is the step in which it leaves the published spawned objects.
- A visible death uses `Death_SFXEvent_Start_Die` on the dying body.
  Published hardpoint losses use BA-17. `SFXEvent_Unit_Lost` follows the
  exact local owner's loss ledger (BA-65). Death copies, end-of-death
  triggers and command responses are outside this event path.
- A land `SELF_DESTRUCT` also plays its blast object's
  `Projectile_SFXEvent_Detonate` at the body, before the death cue (WLAB-23,
  WSD-11) (legacy EAWR-12900). The simulation applies that blast without creating the
  object. The viewer therefore reads the body's last snapshot: a countdown at
  zero in the tick of the death is the blast, also when a shot takes the body
  in that tick. A body lost earlier, or after a cancel, plays only its death.
- Attached `SFXEvent_Engine_Idle_Loop` and `SFXEvent_Engine_Moving_Loop`
  switch on horizontal displacement between consecutive body snapshots.
  Disabled engines stop both. `SFXEvent_Turret_Rotating_Loop` follows
  object-turret rotation (BA-89). The displacement test is a viewer rule.
  Cinematic focus requires a separate trigger.
- Animation-driven sound (walker footsteps, hydraulics, vehicle motors) comes
  from `Data/XML/AnimationSFXMaps.txt`, not from unit tags: `SOUND <clip> <time>
  <SFXEvent>` and `SURFACE <clip> <time> <trigger> <bone>`, keyed by the `.ala`
  stem, time in hundredths of a frame. Each land motion tick records the clip
  span it advanced; every row inside the span plays once at the unit. A SURFACE
  trigger plays the `SoundFX_Name` of the SurfaceFX `Surface_Settings` row of
  the terrain surface under the unit (WLEN-32/33 numbers and names, water plane
  included), else the `default` row; an authored `NONE` is silent (the original's
  rule for `NONE` and for a missing row is unverified). Fields of the map file
  separate on any blank (one stock row has a space). Deploy and pack-up clips
  play their rows too, and so do death clips (ground slam, fall), at the body. A death clip's
  sounds belong to the wreck: a row whose event has `Kills_Previous_Object_SFX` ends what the
  same wreck's clip started before (SND-19), so an AT-ST's ground slam cuts its fall.
  The idle clip plays its rows too, but the viewer only plays `idle_00`, so
  the walker motor rows on `idle_01` stay silent until it alternates idle
  variants. Bone positions and blended outgoing clips are not read.
- A landing transport sounds only through these rows, on its LAND and TAKEOFF
  clips (LR5-08/18). No unit tag names a landing or takeoff sound, and the
  engine loops are started by a locomotor, which a landing variant does not
  have (debug build). Each row plays once at the ship while its owner sees the
  landing point. A row that passed in the fog is not replayed. Stock rows sit
  within the first two frames of each clip. The clips of five stock hero ships
  have no row, so those ships land and leave silently. Unloading has no sound
  of its own.
- Gate a shot on its shooter and a hit on its recipient against the local
  visibility mask at delivery, including script and stealth hiding. A ground or
  lifetime impact needs its created effect. A fogged shooter, or one that died
  while the shot was in flight, still names the gun for a hit on a visible
  recipient or a created impact; a script-silenced shooter does not. Only an
  explicit death permits the immediately preceding pose of a removed unit.
  Missing history, or a shooter absent from both snapshots and from the shot's
  launch record, suppresses the effect. Hidden loops detach before
  voice service. Neither reveal overrides nor remembered positions grant
  admission. Ordinary playback retains sample loading, filtering, instance
  limits, fades and user mix controls. Missing assets stay silent.

The report's bounded `battle_audio.land_sfx_starts` lists actual sample
starts. `allocations` distinguishes requests, admission and audible samples.
These counters can advance with Master muted.

## BA-L-03 What a land battle shares with the space pass

A land battle runs the same code as a space battle for the sounds below, on the
same presented tick. The rules were read from space battles or from code both
battles use. The original's land battle was not compared.

- Ability switches (BA-50, BA-51) with the land ability names, so the rows for
  `DEPLOY`, `STIM_PACK`, `SWAP_WEAPONS` and `FORCE_CLOAK` count. Ability effects
  that the simulation starts (BA-54), including the start sound of a
  self-destruct countdown (WSD-08, WSD-11). The blast is not part of this.
- Purchases, finished and cancelled builds and the caps (BA-60, BA-61, BA-63).
  A company is bought by its company object, so that object's own lines are
  read. "Full" compares the companies held and in flight with what the held
  points grant at that moment (LC-46 to LC-48).
- Pads and points: captured, lost, built, sold (WHZ-48, WBP-20, WBP-32). The
  build pad line (`SFXEvent_HUD_Build_Pad_Captured`, `_Lost`) is asked for only
  when the point is a build pad, and not a second time when the type's own line
  is the same event. Without this, a reinforcement point would also be announced
  as a build pad. This limit is a project choice; the space pass has none.
- Sightings (BA-70, BA-71), once per body. A company's command root is skipped.
- Low and critical health calls (SND-33). The land step returns its damage
  deliveries for this. They are not part of the state, the hash or a save.
- Healing and aura pulses (WSH-08) on a recipient the player sees, and the
  warning when a detection opens a cloak (WST-14).

What a loaded save or a held start already bought is not announced again.
Shots, hits, deaths, engines, music and ambience keep their own land passes
(BA-L-01). Buzz droids stay with the space pass.

## BA-L-04 Reinforcement point lines on land

Thirteen faction tags, always taken from the local player's faction and played
without a position. Read in the debug build.

**Domination countdown.** While a Domination hold runs (LC-71), a line plays when
the remaining time is exactly 60, 30, 15 or 5 seconds. The four times are fixed
in the original. It tests them when a hold starts and again after each service.

| Who holds | Tags |
|---|---|
| the local player | `SFXEvent_HUD_Reinforcement_Point_Owned_60_Seconds`, `_30_`, `_15_`, `_05_` |
| an ally | `SFXEvent_HUD_Reinforcement_Point_Ally_Owned_60_Seconds`, `_30_`, `_15_`, `_05_` |
| an enemy | `SFXEvent_HUD_Reinforcement_Point_Enemy_Owned_60_Seconds`, `_30_`, `_15_`, `_05_` |

- The stock hold lasts 30 seconds, so the 30 line comes with the handoff, before
  the captured point's own line, and the 60 line is never due.
- A new hold starts the lines again.
- Stock land skirmish uses another victory condition, so a stock battle has no
  countdown unless Domination is chosen.

**Contested.** `SFXEvent_HUD_Reinforcement_Point_Contested` plays when a point with
`REINFORCEMENT_POINT` behaviour that the local player owns starts to turn neutral:
the first capture service that moves it from rest. If it falls back to rest and
starts again, the line plays again. An ally's point is silent.

The land step returns these as notices beside its damage deliveries, and the event
log keeps them for the viewer. They are not part of the state, the hash, a replay
or a save, and a loaded battle does not repeat them. The campaign does not pass
them on yet; it has no playable land battle.

## BA-L-05 Authored sound tags the original does not play

The debug build parses these and then leaves them unused, so we do not play them.

- `SFXEvent_Unit_Under_Attack`, `SFXEvent_HUD_Landing_Zone_Lost`,
  `SFXEvent_HUD_Last_Landing_Zone_Lost` and `SFXEvent_HUD_Landing_Zone_Captured`
  have no accessor, while every sound tag that is used has one. The handlers traced
  for attacks and captures do not read them. A direct field read would not show up
  in that search, so this is strong evidence and not proof.
- The accessor of `SFXEvent_HUD_Special_Weapon_Charging` has no caller.
- `SFXEvent_Activate` of `Maximum_Firepower_Attack_Ability`: this handler never
  calls the routine that plays such a sound.

The "landing zone" lines are still heard: the same events are listed under
`SFXEvent_Tactical_Lose_Friendly_Control` and `SFXEvent_Tactical_Gain_Friendly_Control`
(WHZ-48). Ours reads `SFXEvent_HUD_Landing_Zone_Captured` only to find the
faction's advisor voice.

## Applicability

What FoC plays for a space battle: the sound events of shots, hits, deaths and hardpoint deaths,
the unit responses to the local player's selections and orders, and the ambient and battle
music. The viewer plays them from the live session's presentation events
(`--eawr-live-session`, live space-battle presentation), so the audio can never change the simulation: the session's hashes
are the same with or without it. Sources: the FoC debug build `corruption/StarWarsI.exe` read in
GhidrAssist (evidence IDs AU-01 to AU-31; the map with addresses is private under
`out/research`), and the FoC XML: `SFXEVENTFILES.XML` and the `SFXEVENTS*.XML` it lists,
`AUDIO.XML`, `MUSICEVENTS.XML`, `FACTIONS.XML`, `GAMECONSTANTS.XML` and the unit, hardpoint and
projectile files. Library behaviour that the binary hands to the Miles Sound System (MSS 6.6)
is marked as such.

## Interface

- `presentation::audio` (engine-free, `include/eawr/presentation/audio/sfx.hpp`) holds the
  registry, the voice rules, the falloff, the listener, the unit-response speaker and the music
  director. The viewer's `BattleAudio` owns the Godot players and reads the session.
- `--eawr-audio on|off` (live sessions only): `off` mutes the output while every rule and the
  report still run. Default: on in the interactive view, off in a capture run (tests).
- The report's `battle_audio` member lists every start request by reason and event, what each
  resolved to, the samples played, and every missing or undecodable sample and unknown event.

## Rules

### Sound events

| ID | Rule | Evidence |
|---|---|---|
| BA-01 | The SFXEvents load in `SFXEVENTFILES.XML` order (the presets file first). An event without the fields below is 3D, priority 3, probability 100, play count 1, one instance, volume and pitch 100 and saturation distance 300. Priority is clamped to 1..5, probability to 0..100, pitch to 50..200. The remake also clamps volume to 0..100 and lets a later event of the same name replace an earlier one (the catalog reports the duplicate); neither is read from the debug build yet (legacy EAWR-804). The shipped data has three ground death events with volumes of 400 to 450 and seven repeated names. | AU-01 |
| BA-02 | An event's fields apply in document order. `Use_Preset` copies the whole preset over what is there (the event keeps its name and is no preset); empty and `TBD` values are skipped. An integer field reads its leading integer, so the weapon events' `Probability` of `80, 20` is 80. | AU-02, AU-01 (a one-byte field) |
| BA-03 | Presets never play; a play count of 0 never plays. | AU-03 |
| BA-04 | `Max_Instances` 0 never plays. A 2D event with `Max_Instances` playing is refused; a 3D one goes on to BA-05. | AU-03 |
| BA-05 | A 3D event with `Max_Instances` playing plays only when it is not farther from the listener than the farthest of them, which it stops. Of equally far ones (one flyer repeating its fly-by) it stops the first in the active list. The list is re-sorted in place at every sound service, 2D sounds first and 3D ones by distance; the comparison never calls two 3D sounds level and the sort is not stable, so equally far copies change places from service to service. The stopped copy can be the oldest, a middle one or the newest: there is no age rule. While an event with the same `Overlap_Test` plays, the new one is refused. | AU-05, AU-03; debug build (list sort, its comparison and the limit scan) |
| BA-06 | A `Probability` under 100 is a roll of 1..100 that must not exceed it. | AU-03 |
| BA-07 | A sound whose object the local player does not see (fogged) does not play. | AU-03, AU-13 |
| BA-08 | Volume and pitch are drawn uniformly from `Min_Volume..Max_Volume` and `Min_Pitch..Max_Pitch` (percent); pitch scales the playback rate. The sample is drawn uniformly, or the next in turn with `Play_Sequentially`. | AU-04 |
| BA-09 | There are 32 3D voices. With all busy, the candidate is the playing sound with the highest priority number, the farthest among equals (switching to a higher number keeps the distance of the one it replaced, as FoC's loop does). It is stopped for the new sound when its priority number is not lower and it is farther; otherwise the new sound does not play. The 2D pool's size is not modelled (16 voices; the battle's 2D sounds are the one-instance unit responses). | AU-07, AU-08 |

### 3D

BA-10 presentation policy: the stock numbers are authored values, with no sourced missing-tag defaults. Missing or invalid spatial settings produce EAWR-AUDIO-0301 and preserve playback through the existing 2D path without spatial attenuation. This degraded mode is a project choice for incomplete mods, not a claim about retail fallback. SND-46 supplies silent ambient moving-delay defaults for absent tags; EAWR-AUDIO-0302 reports invalid ranges.

| ID | Rule | Evidence |
|---|---|---|
| BA-10 | Space mode reads `Audio_Space_3D_Saturation_Distance_Mod` (1.5), `Audio_Space_3D_Rolloff_Distance_Mod` (2.0) and `Audio_Space_3D_Listener_Z_Pullback_Dist` (60) from `AUDIO.XML`. | AU-06, AU-09, AU-10 |
| BA-11 | A 3D sample's minimum distance is its `Volume_Saturation_Distance` times the saturation factor (at least 1), its maximum distance 15000, and the driver's rolloff factor the rolloff factor. The gain is Miles' inverse-distance law: 1 inside the minimum distance, then `min / (min + rolloff * (d - min))`. Past the maximum distance the sound is silent (library behaviour, unverified: MSS may hold the gain there instead; at 15000 it is already below 2 %). | AU-06, AU-09; MSS documentation |
| BA-12 | The listener stands where the camera's view line meets the plane z = 60, pulled back along the line to `|camera z - 60|` from the camera when that point is farther. It faces the camera's forward flattened onto the plane (FoC passes up (0, 0, -1) to Miles' left-handed frame; the viewer keeps screen left on the left). During a cinematic it would be the camera itself (not used). | AU-10, AU-11, AU-12 |
| BA-13 | A sound's volume is its drawn volume times the object's visibility (0 when fogged or hidden). While a speech stream is retained without an active GUI dialog, starting SFX gain is capped at 0.3 before category/master gain. Ongoing ordinary 2D and attached spatial gain writes apply the same ceiling; fixed-position spatial sounds keep their starting gain outside their separate fade path. WAV unit responses alone do not activate the cap. | AU-13; SND-61 |
| BA-85 | **Project deviation (PA-01), not a retail rule.** A cue the project data marks never falls below a floor of -9 dB (0.355) on the BA-11 distance law, so a far arrival stays audible. The data (`apps/viewer/project/config/project-audio.xml`) holds the level (`Distance_Gain_Floor_Db`) and the marked SFX events (one `Distance_Gain_Floor_Event` per event name; the stock file marks `Unit_Ship_Hyperspace_Enter` and `Unit_Ship_Hyperspace_Exit`, the events behind the faction hyperspace arrival and exit cues). The code names no event: when it plays any event it asks the data for that event's floor, so the marking follows the data and a mod that renames its hyperspace events lists the new names. The floor applies after the distance law and before event volume and the BA-13 speech cap. It also holds past the maximum distance: BA-11's silence beyond 15000 units does not apply to a marked cue (stated rule, tested). `Max_Instances` (BA-05), priority (BA-09) and fog silence (BA-07) are unchanged. Reason: arrivals happen at the map edge, 6000 to 9000 units from the fight, where the law gives -17 to -21 dB (the sample itself is full scale); the floor only bites beyond about 3000 units. Only the arrival cue plays today; the exit cue (SND-70) is not implemented in tactical, so its marked event is inert until it is. A missing or invalid file turns the floor off and reports EAWR-AUDIO-0303. | Owner ruling in the ticket (legacy EAWR-5603): retail loudness is overruled for a clearly too quiet cue; measurement: 1900 u = -3.7 dB, 5000 u = -15 dB, 9000 u = -21 dB under BA-11 |

### Battle events

| ID | Rule | Evidence |
|---|---|---|
| BA-14 | A shot plays at the new projectile's position: a hardpoint's `Fire_SFXEvent`, else its parent type's `SFXEvent_Fire`, when `Projectile_Appearance_Delay_Frames` is below 1; a unit's own weapon plays the type's `SFXEvent_Fire`. With a delay of 1 or more the cue is stored and plays when the projectile appears (WPJ-07): in the shipped data the Krayt's damage gun (30 frames, WAD-37) and the Underworld station's main cannon (15). The shot still counts for the battle music when it is fired. The firer's visibility decides BA-07, for a stored cue on the tick it plays; a firer destroyed before then leaves the cue silent (viewer rule, unverified). A land battle drops the stored cue instead (BA-L-01). | AU-14, AU-15; WPJ-07 |
| BA-15 | A projectile hit plays at the contact point: `Projectile_SFXEvent_Detonate_Reduced_By_Armor` when the hull armor multiplier was at most 0.75 and the projectile names one, else `Projectile_SFXEvent_Detonate`. A hit the shield took whole counts as multiplier 1 (BP-13) and plays the plain detonation. | AU-16 |
| BA-16 | In space the wreck's type supplies `Death_SFXEvent_Start_Die` at the destroyed unit's position (UA-17). A craft that spins away instead plays `Spin_Away_On_Death_SFXEvent_Start_Die` attached to the moving dead copy; any remaining attached sound stops before the ordinary death cue plays at its final position when the spin ends (SP-03, SP-08). The attached voice's current position drives its falloff and voice culling. | AU-18; debug build |
| BA-17 | A destroyed hardpoint plays its `Death_Explosion_SFXEvent` at the hardpoint's world position, else the `Death_SFXEvent_Start_Die` of its `Death_Breakoff_Prop` type. | AU-17 |
| BA-18 | Battle sounds are heard when the local player sees the unit, as the battle effects are drawn (BP rules of `battle-presentation.md`); an event fires on the first frame whose presented tick reaches its tick minus one. | viewer rule, mirrors live space-battle presentation |

BA-16 distinguishes the start of death from the end of a persistent death copy.
The Coruscant weapons captures confirmed the visual choice for the Star Destroyer,
Rebel level 1 station and a corvette without a clone (BP-14). They recorded no sound.
The original game's audible start cue remains open, including the Nebulon-B whose
hull and wreck name different sounds. The viewer requests the wreck's
`Unit_Star_Destroyer_Death_SFX` for that frigate.
The debug build requests `Death_SFXEvent_End_Die` when that copy shuts down, after
detaching its attached sounds. The field supplies an event, not a duration: a
persistent copy waits for its death animation to finish and then for
`Death_Persistence_Duration` before removal or fading. A completed fighter spin
instead requests the ordinary `Death_SFXEvent_Start_Die` (SP-08).
The effective FoC XML authors no nonempty `Death_SFXEvent_End_Die` for a
`SpaceUnit`, including inherited variants. Its authored `UniqueUnit` entries
belong to land death copies. The Krayt and Vengeance space death copies author
only `Death_SFXEvent_Start_Die` and `Remove_Upon_Death`; they have no end cue.
M2 therefore has no stock end-of-death event to schedule on this route.
Both space and land battles play the cue of the wreck's type when the wreck leaves
([unit-animation](unit-animation.md) UA-17).

### Moving ambience

| ID | Rule | Evidence |
|---|---|---|
| BA-80 | A live space object with `SFXEvent_Ambient_Moving` initializes a uniform delay from its current logical frame. The authored `SFXEvent_Ambient_Moving_Min_Delay_Seconds` and `_Max_Delay_Seconds` default to 5 and 10 seconds (150..300 frames); positive, ordered values are required. Only objects with `AMBIENT_SFX` run this service, once per 30 logical frames on a phase of their own (FC-50, FS-11), so a cue starts up to 29 frames after its delay ran out; when due, only a team's current leading live craft services the cue. A locomotor with movement remaining requests the event attached to that craft; idle orbiting alone does not qualify. An object with buzz-droid behavior and no locomotor also qualifies; when a locomotor exists, its movement result takes precedence. Reschedule from the current frame even when stationary or playback is refused. | SND-46; FC-50; fresh debug-build path/idle/combat cross-check |
| BA-81 | Moving ambience uses the ordinary event's finite play count, random sample/pitch/volume, instance admission and 32 spatial voice limit. Its attachment follows the interpolated height-adjusted craft pose; ongoing local fog or hidden arrival sets gain to zero. Removal stops the attached voice and retires its timer. Timers and random delay state are presentation-only, bounded by live authored objects; movement presence is published during the existing snapshot pass, outside canonical state. | SND-11, SND-46; BA-05/08/09 |
| BA-82 | Ordinary space engine audio enables the authored idle loop on engine enable, then services the sampled walk speed against `SpaceIdleMovementSpeed * 1.1`. At or above the threshold enable moving before disabling idle; below it disable moving before enabling idle. Stock threshold is zero: stopped service writes zero and still selects moving. Engine disable switches both off. State changes survive missing events or refused admission; no per-frame retry. Hyperspace does not run ordinary locomotor service. | SND-45/67; fresh debug-build moving switch and stopped-service cross-check |
| BA-83 | Engine idle/moving events must be spatial loops. They share ordinary event admission and the 32 spatial voices, retain object attachment and use authored `Loop_Fade_In_Seconds` and `Loop_Fade_Out_Seconds`. Fogged attached starts are admitted at zero gain; ongoing fog/hidden arrival mutes them, reveal restores gain, and removal detaches immediately. Fades and source ownership cannot stop a slot stolen by another event. Presentation reads existing sampled speed published in the existing worker snapshot slots, outside canonical bytes. | SND-04/11/45; BA-05/08/09/13 |
| BA-89 | An object turret's authored `SFXEvent_Turret_Rotating_Loop` is an attached loop. Each presented frame the type's loop starts once when the turret's desired angle differs from its current angle and stops once when they match; it uses ordinary event admission, object attachment, the authored fade-in/out seconds and the fog-muted admission of BA-83. A cue that is not a loop is refused with a load note. It reads the instance's turret state, so the XML element label does not restrict it (SG-CLS-01/02); objects without a turret behaviour never request it. | Debug-build turret service and the object's rotating-loop setter (the only caller of the type getter); synthetic satellite witness with a loop-authored overlay |
| BA-90 | **Voice limits of the original (debug-build walk, behaviour only).** The original opens one Miles Sound System 2D digital driver and one 3D digital driver (a multichannel request with the stereo configuration as fallback) and names no provider in the open; a hardware or EAX path is Miles' own choice. The 3D manager has 32 fixed sample slots and asks the 3D driver for 32 sample handles, stopping at the first refusal; the 2D manager has 16. No path can give more than 32 3D or 16 2D voices, only fewer (a claim of 128 voices on EAX hardware is not backed by the executable). A steal or an instance replacement ends the old sample at once, with no fade. There is no skip of inaudible or far sounds: distance only enters through BA-05 and BA-09. | debug-build walk (11-27); BA-05, BA-09, SND-06, SND-07 |
| BA-91 | **Project deviation (the Audio option Battle sound channels), not a retail rule.** The 3D voice pool is 128 voices by default and a player can choose 32 (the original), 64, 128 or 256; the 2D pool stays 16. Every BA-05 and BA-09 rule holds at any size. In a 1000-unit space battle the demand peaks at 80 voices (the 32 pool refused 54 starts per second and cut 24 audible one-shots per second to a steal; 64 left under 1 per second; 128 and 256 left none). The size applies when the next battle starts. | measurement 11-27, see the deviation entry |
| BA-92 | **Project deviation, soft cut.** A stolen or replaced 3D voice that had been playing is muted and kept on its player for 30 ms (Godot ramps the volume change over one mix buffer) while the new sound starts on one of 24 spare players, instead of ending mid-sample. A voice that started in the same frame never sounded and is stopped at once; without a free spare the cut is the original's immediate stop. Which sound is cut is unchanged (BA-05, BA-09). | project decision (owner 11-26) |
| BA-93 | **Retired experiment.** The former scaled per-sound limits choices are removed; legacy selections retain their 128 or 256 voice pool with the original per-sound limits. | owner decision 11-30 |
| BA-94 | **Project deviation, voice-count gain (a Revised mix rule, not a retail value).** The SFX bus carries a gain that follows the 3D voices in use: 0 dB up to the original's 32 voices, then `-4.3 * log10(voices / 32)` dB (floor -4.0 dB), smoothed with a 100 ms attack (gain falling) and a 500 ms release. It exists because the 128-voice default (BA-91) plays sounds a 32-voice pool refuses and makes a busy battle about 0.9 dB louder than the original; with the gain the whole battle lands near the 32-voice loudness and the mix limiter engages far less. The constants are named in `eawr/presentation/audio/voice_gain.hpp`. A 32-voice pool never takes gain. Applies to the battle's SFX bus only (not speech or music); presentation only, no simulation state. | owner decision 12-04 (option c), measurement out/sk/loudness-1202 and 1204 |
| BA-95 | **Project behaviour (memory), not a retail rule.** A unit type's effect samples are not all read before Begin. They are read by a background worker when the type is on the field or in a build queue, reinforcement pool or unrestricted reserve; another player's types bring their world (3D) cues only. An event whose file is not in yet keeps its place and starts when it is, so it is late and never dropped. Samples read during play are capped at 96 MiB of PCM, least recently started first out. Each seat's faction cues that are looked up by name when they happen (hyperspace arrival and exit, building, ability toggles, caps, starbase upgrades) are read ahead as soon as the seat is in the battle. Faction, interface, projectile, ambient and weather cues still load before Begin. `--eawr-audio-demand off` restores the full load. Presentation only. | PF measurement 12-21 (5,213 files preloaded, 98 played in 90 s) |

The ordinary engine path consumes idle and moving loops for live space locomotors.
`SFXEvent_Engine_Cinematic_Focus_Loop` belongs to the separate cinematic-focus interface.
`SFXEvent_Ambient_Loop` has authored ship entries, often duplicating engine events, but its
getter cross-references only establish parse-time validation; continuous playback remains
unverified (SND-U05). It is not started in addition to the sourced engine loops.
Effective `Ambient_Map_Sounds` has seven land environments and no Space mapping (SND-47),
so stock space maps add no generic ambient bed. Custom space-bed execution remains unverified.

**BA-LA-01** Live land ambience is a viewer policy. After Begin, each uniquely
resolved TED Marker with a spatial, infinite `SFXEvent_Ambient_Loop` requests
its loop at the authored point. Other objects require a current live body,
a local visibility bit and a live pose. Stealth, script hiding, arrival hiding,
silence or lost visibility stops the attachment immediately, including pending
samples. A matching idle or moving engine event stays with the engine service.
Space and the unresolved SND-U05 retail attachment question are unchanged.

**BA-LA-02** For land only, read the selected TED record's scenario (R-WX-03).
Resolve `Weather_Scenario` by name and take the first `Phase` name and
`Emitter_Intensity` (WLEN-06 through WLEN-08). For active weather the first
eligible sampled `Weather_SFXEvent_Loop` and `Weather_SFXEvent_Intermittent`
in authored order win independently (WLEN-26/27). The loop follows the listener.
At clear or zero intensity, only an exact record-name match on
`Ambient_SFXEvent_Intermittent` supplies a burst. The viewer has no terrain
selector for unmatched records, so a music fallback cannot pick ambience.
A separate presentation draw places each burst 50 units around the current
listener after its authored delay. Ordinary SFX admission, volume, pause and
teardown apply. Results retire loops with their authored fade, while loss of
visibility cuts them immediately. OPC-25 holds weather independently.

No phase progression, easing, scripted weather changes or local affected-player
state is published here. The opening selection persists. There are no inferred
begin/end announcements (WLEN-28), fabricated storms or generic map sounds
from the unverified SND-47 mapping.

Stock X-wings and TIEs author flyby events rather than normal idle/moving engine loops.
Their moving event uses `Preset_EGB`: priority 5, two instances, volume 70%, saturation
distance 400, pitch 95..105% and one play. TIE events override pitch to 100..110%.
Cinematic-focus loops use a separate retail path and do not replace ordinary flybys.
The report's `battle_audio.ambient` records timer work, due ticks, movement eligibility,
follower skips and attachment updates. Delay randomness is independent of voice admission.

The attached-event retail overload admits hidden cues and applies ongoing zero gain;
attached starts use ongoing gain rather than a generic fog refusal (SND-04/11).
Story-cinematic fog bypass and explicit attached silencing are presentation interface facts.
Audio clips verify audible output; XML and admission counts alone establish no retail mix parity.

### Reinforcement feedback

| ID | Rule | Evidence |
|---|---|---|
| BA-84 | Local pane opening requests faction `Reinforcements_Selection_SFXEvent`; closing, an idempotent open and permission refusal add no selection cue. A valid pooled-type placement start requests `Reinforcements_Pick_Landing_Zone_SFXEvent`; an already active drag adds none. A valid arrival submitted to the local scheduler requests type `SFXEvent_Fleet_Move`, else faction `Reinforcements_Enroute_SFXEvent`. Invalid drops and refused submission add no en-route cue. These are ordinary nonspatial starts, separate from authoritative cap refusal and frame-35 spatial arrival. Muting output leaves cue admission/reporting active. | WR-07/11/16; debug-build placement/drop cross-check and fleet-move tag-table lookup |

`Reinforcements_Ready_SFXEvent` services a pending-garrison countdown, not ordinary space
skirmish pool completion. The local player hears it once when the free-garrison countdown runs out
([station lifecycle](walks/station-lifecycle.md) WSL-29), and never for another player's countdown.
`Reinforcements_Cancelled_SFXEvent` is sourced on a placement-end request with its
cancel flag set and a selected type, plus a separate transport dialog. Successful
submission clears placement with that flag unset. The ordinary space drop callback
ends placement with cancellation set even after a failed placement or room check;
invalid drops and explicit right-click cancellation request the authored faction cue.
Ordinary overlap admission may refuse playback. Pane closure has no established
cancellation requirement, and `Reinforcements_Requesting_SFXEvent` runtime use remains
unverified.

### Unit responses

#### BA-L-02 Land skirmish acknowledgements

The local click, box, group and card selection paths feed the same response
queue as space. Storing a control group is silent. The viewer acknowledges
move, attack and stop on successful submission to the local input sink.
Only selected squad IDs in the submitted list can answer. A later simulation
refusal cannot retract a line. Debug orders and autonomous fire supply no
gesture. Guard and attack-move payloads are unsupported on land. A hostile
click that resolves to an ordinary attack still uses the attack line.

The LC-01 command root has the authority and its first eligible physical
member supplies the category, ranking, ability state and voice. Use the
live roster, including reinforcements, and count a squad once. Standalone
selectable objects can answer selection directly. Require local ownership,
control of the root and raw sight of the root and speaker. Skip removed,
hidden, script-silenced or unselectable speakers and require a visible
attack target. Neither fog memory nor developer reveal grants sight.

Apply BA-20 through BA-24, BA-26, BA-29 and SND-77 to those speakers.
For a missing select, move or attack line, the selectable container fallback
uses the authored team type, or the company when no team type is named.
Group variants and the single optional assist use distinct squad speakers.
The assist cancels if its original speaker loses eligibility. An accepted
Spread Out button or key uses BA-52 once for the admitted roots. Missing
events stay silent. Shared speech, script switches, instance limits and
sample selection still apply. Space hazard and hardpoint responses have
no corresponding land order here. This viewer policy uses the existing
selection and sound contracts without a separate land timing claim.

The focused case in `tests/presentation/renderer/test_land_voice.py` checks
authored names against loaded 2D samples and voice bus levels. It uses
stock Naboo for selection, assignment, a hidden pick, repeated moves, stop and Spread Out,
then brings the two start markers together for a visible attack click.

The same module's land mixer case isolates a placed Corellia marker type and
a positive authored opening weather phase in a test mod. Both loops start in
both runs. Only the marker carries signal in the first run and only weather
carries signal in the second. The short generated samples must sustain SFX
and Mix output upstream of muted Master, with higher RMS for the louder input.
This checks routing and repetition. Stock sample levels remain unverified.

#### Shared rules

| ID | Rule | Evidence |
|---|---|---|
| BA-20 | One unit speaks for a selection: the one whose first category in `GAMECONSTANTS.XML` `Unit_Command_Rankings_By_Category` comes first; a later unit with a lower `Ranking_In_Category` (default 25) takes over whatever its category, as FoC's loop is written. | AU-19, AU-20, AU-21 |
| BA-21 | A selection by click, drag box, double click (type on screen) or control group plays the speaker's `SFXEvent_Select`. | AU-19, AU-23 |
| BA-22 | A move order plays `SFXEvent_Group_Move` when more than one unit is selected and the type has one, else `SFXEvent_Move`; an attack order `SFXEvent_Group_Attack` or `SFXEvent_Attack` the same way. | AU-22 |
| BA-23 | Unit responses are 2D (`Preset_UR`: one instance, `Overlap_Test` per unit type), so a second response of the same type while one plays is refused. | data, BA-04, BA-05 |
| BA-24 (squadron voice responses) | A squadron's team container carries no response sounds or ranking category of its own (every M2 squadron: the craft carry those, the squadron entry does not). Selecting or ordering a squadron therefore ranks and sounds as its leading live craft: FoC's category ranking (BA-20) and its select/move/attack sound both resolve a selected object that belongs to a team to that team's current leader before reading its own sound and ranking fields (debug build), so an X-Wing squadron speaks with the X-Wing craft's own lines. The select, move and single-attack getters take the leader type's cue first and fall back to the cue of the type they were called on (the container type) when the leader type authors none or the team has no member (debug build: the type's command select, move and attack getters and the team-leader accessor, which returns the first member). The stock squadron entries author no cue and are not selectable, so M2 never reaches the fallback. A mod container that authors `SELECTABLE` is a selected object itself (selecting a team selects its container when the container is selectable, plus its members): it speaks with its leading craft's cue and falls back to the container type's own cue when the craft type authors none or the team is empty. The viewer does the same for the select, move and single-attack cues (`BattleAudio::respond`, `TypeSounds::selectable`). The group-move, group-attack, asteroid, nebula and hardpoint cues are read from the type of the highest-ranking selected object; whether a selectable container outranks its craft is not established, so the viewer keeps reading them from the leading craft. FoC keeps its leader slot live by reassigning it the instant the leader dies; the remake instead walks the squadron's registered roster order and skips a craft once it leaves the tactical snapshot, landing on the same craft in practice. The group-move/group-attack sounds are read from the resolved craft's own type (no M2 craft or squadron sets them, so BA-22 always falls through to the resolved single-unit sound for a squadron). | AU-32 |

| BA-25 | An attack aimed at a hardpoint first requests the speaker's repeated `SFXEvent_Attack_Hardpoint` entry for that target hardpoint's authored type. A missing entry falls through to the group or ordinary attack response (BA-22). This includes shields, engines, hangars and weapon kinds where the speaker authors a line. | SND-20, SND-21; XML data |
| BA-26 | Accepted stop and guard orders request the ranked speaker's `SFXEvent_Stop` and `SFXEvent_Guard`, respectively. A missing event is silent; arming or cancelling a mode alone does not request its response. Squadron speakers resolve through BA-24. | SND-23 |
| BA-27 | Command-bar attack, attack-move, guard and move presses request the corresponding Audio `SFXEvent_Command_Bar_*` only when their mode becomes armed. Disarming and executing the world order are silent on this route. Stop requests `SFXEvent_Command_Bar_Stop` after the stop action, separately from its unit response. The mouse and order hotkey routes share this transition. A click on a damaged hardpoint's repair reticle that issues the repair order plays the local faction's `SFXEvent_HUD_Repairing`, unattached; a refused click or a hardpoint already under repair is silent. | Fresh debug-build button handlers; OR-01; debug-build click handler for the repair line (2026-12-28) |
| BA-28 | A left ability press with no eligible unit, or a mixed inactive/recharging group with no ready unit, requests Audio `SFXEvent_GUI_Negative_Feedback` and sends no ability. An all-active group may deactivate; one ready member permits activation without refusal feedback. Targeted abilities also refuse recharging presses before targeting. Autofire right clicks have their separate route. | Fresh debug-build ordinary and targeted ability handlers |
| BA-29 | An admitted group move or attack response may chain one other selected unit's `SFXEvent_Assist_Move` or `SFXEvent_Assist_Attack`. Draw uniformly from the original selection, excluding the speaker with at most 51 draws; test the resulting object's different type and lack of `EJECT_VEHICLE_THIEF` once. Both lines must be 2D. The assist starts at completed primary event end and re-enters normal admission; refused or explicitly cancelled primaries cannot release it. Sample stealing and backend failure still complete the admitted loop and preserve its chain. The chain retains the assist source independently of the primary's attachment; removing that source cancels it before completion. Stop, guard and single selections add no assist. | SND-08/09/18/19/22; fresh debug-build random-selection, completion and chain-detachment cross-check |

Space move destinations test live static obstacle circles using the bound motion footprint,
including authored scale and rotated, unscaled offset (WHZ-03/05). Asteroid containment wins
over nebula containment. The selected environment line precedes group and ordinary move;
a missing asteroid line skips nebula and falls through to those defaults (SND-24/25).
These checks use the presentation snapshot and add no simulation state. Runtime chains use
fixed voice slots and completion scratch storage, without frame-time storage growth.
The assist candidate's type and assist fields belong to the selected object itself;
the BA-24 leading-craft proxy is used for the primary speaker, without transferring
craft assist fields to a selected squadron container (debug build).

An invalid targeted ability action also requests BA-28 feedback. Right-click and Escape
cancellation remain silent on this route. Land garrison, galactic movement and other unsupported
refusal callers are outside the local space command bar. Waypoint arming has the same sourced
cue rule as BA-27, but its queued-order semantics remain deferred (legacy EAWR-1503).
Build-pad refusal checks are separate: a local request blocked by fog, non-allied ownership,
an occupied pad or insufficient credits plays feedback, whereas a pad cooldown is silent
(debug build). Those land-pad callers are outside this space implementation.
Stock Audio command-mode fields and M2 space assist fields are empty; test overlays use
existing events to prove the consumers without changing shipped data.

<a id="ability-sounds-559"></a>

### Ability sounds

An ability has two sounds in FoC and they come from two places (debug build, evidence AU-33 to AU-36):
the faction's *toggle sound*, played when the switch happens (the S-foils' "swhoong", the shields
rising), and the unit's *voice line*, played when the command bar's button or key is pressed (the
pilot shouting to lock the S-foils, the Nebulon-B's officer engaging the shields).

| ID | Rule | Evidence |
|---|---|---|
| BA-50 | **Toggle sound.** When an ability switches on or off, the owner's faction plays the `SFXEvent_GUI_Toggle_Non_Hero_Ability_On` or `_Off` entry it lists for that ability (`FACTIONS.XML`, one `<ability>, <event>` row per ability), once per switch however many units it carried (a squadron's craft, a selected group), as a 2D sound. The Rebel rows: `DEFEND` `GUI_Toggle_Shields_On`/`_Off` (`GUI_Shields_Up_1`, `GUI_Shields_Down_1`), `TURBO` and `SPOILER_LOCK` `GUI_Toggle_Turbo_On`/`_Off` (`GUI_Toggle_17`, `GUI_Toggle_18`); the Empire's `TURBO` and `DEFEND` rows are the same events. `POWER_TO_WEAPONS` (the row is `BARRAGE`, blank) has none. A sound plays only when the switch happened: a refused command plays none. When the switch is an enemy's (another team than the local player's) the faction's `SFXEvent_GUI_Enemy_Toggle_Non_Hero_Ability_On`/`_Off` entry plays instead, and every one of those is blank, so an enemy's abilities are silent; an ally's are heard, fog or no fog. An AI or Lua `Activate_Ability` plays the same toggle sound as a button (the event it builds is started with the same sound flag as the button's in every caller traced; only the refusal sound is left to the button), so the local player's own script-driven `DEFEND` is heard. | AU-33, AU-34, AU-35, data |
| BA-51 | **A timed ability that runs out is silent.** FoC's expiry handler deactivates the ability and starts the faction's *enemy* off-event, not the plain one, for the local player's units; every enemy off-entry is blank in the M2 data. Only a switch-off (button, script) plays the off sound. The remake tells the two apart from the snapshot: a timed ability (one that has read frames left while active) whose last read, the final active tick's 0 included, had two frames or fewer left and that is then off ended by itself; an untimed ability's end always plays the off sound. A switch-off within the last two frames of a timed ability is taken for a natural end, silently. A switch that the engines or the shield end (AB-16, AB-17) is not told apart from a switch-off and plays the off sound (**unverified**: the debug build's deactivation for those was not traced). | AU-36 |
| BA-52 | **Voice line.** A press of an ability's button or key that reaches the simulation plays a voice line from the first pressed unit that has the ability (a squadron resolves to its leading live craft, BA-24): its `SFXEvent_GUI_Unit_Ability_Activated` when the press switches the group on (not every unit was on), its `SFXEvent_GUI_Unit_Ability_Deactivated` when it switches it off. The line is a plain 2D start of the event, not a unit response: it takes no part in the speaker ranking (BA-20) and no acknowledgement follows it. The events are `Preset_UR` ones (BA-23: one instance, `Overlap_Test` per unit type), so a line is refused while another line of the same type plays, and there is no cooldown beyond that. The M2 lines: the Corellian corvette's `TURBO` `Unit_Speed_Corvette`, the Nebulon-B's `DEFEND` `Unit_Defend_Nebulon`, the X-wing's `SPOILER_LOCK` `Unit_Ability_On_X_Wing` and `Unit_Ability_Off_X_Wing`, the Tartan's and the Acclamator's `POWER_TO_WEAPONS` `Unit_Barrage_Tartan` and `Unit_Barrage_Acclamator`; no other M2 ability has a deactivation line. Script and AI switches play no voice. | AU-33, AU-37, data |

Refused ability presses follow BA-28. The starting M2 roster authors no
`SFXEvent_Special_Ability_Loop`; expanded space units use authored beam loops
as described in BA-87. No default loop is supplied.

BA-50's faction effect and BA-52's command-bar voice have separate callers.

**Owner decision (legacy EAWR-2415), deliberate deviation from BA-50:** ability GUI
toggles and activation cues are requested only for units owned by the local viewer
seat. Allied AI and other players, including LAN teammates, are silent on this
viewer; their own viewer uses its own seat. This includes S-foils, TURBO, DEFEND,
POWER_TO_WEAPONS, Lure and Buzz Droids' `GUI_Buzz_Droids_SFX`. Local script/AI
switches still play once per switch. Unit voices and world effects retain their
existing admission rules. BA-50 above records the original FoC rule; SND-26 in
the audio walk records this override.
The debug build's successful faction-effect route does not check the UI-request
flag, selection, fog or camera distance. Lua activation retains its enabled
sound flag while clearing the UI-request flag; that flag gates refusal feedback
only. The issuing player's faction supplies the table, and the local player's
enemy relationship selects the enemy entry. A nonempty plain entry is required
before that selection, even if an enemy entry is authored. Arming autofire
changes its setting without starting an activation sound. These predicates do
not grant an AI or script activation the command-bar unit voice.

**BA-87:** Tractor, energy and superlaser handlers request the authored
`SFXEvent_Special_Ability_Loop` attached to both the source and target. Superlaser
requests it when firing begins; repeated requests for the same event on the same
object do not restart it. The request has no owner gate; ordinary attached-sound
visibility applies. Only loop events are admitted; their authored loop fade-in
and fade-out times apply. The viewer follows its existing published beam state
and uses the superlaser fire-delay seam, which does not model the original's
attack-animation and fire-frame gate. Each handler stops the loop at both
endpoints when the effect is removed (release, cancel, target loss) and while its service no longer
admits the beam; the object holds one loop slot, so a repeated request for the same event does nothing.
In the original, a request for a different loop event while the slot is busy stops the running loop
and starts nothing until a release clears the slot (debug build; unverified in play: it needs two
different loop events on one object, which no stock pairing is known to produce). The remake
deliberately differs: `ability_loop_audio::reconcile` stops the old loop and starts the newest event
in the same pass, the least visible choice. The tractor loop is requested only while the ability is on and enabled and
the target is outside a nebula, which the simulation's own admission already enforces (WHZ-25).
Stealth's nested activation cue is never played by the original (WST-14, EST-18). Evidence: debug build;
WHE-26/27, WSPL-04, WLS-05, SND-04/11, EST-18.

### Ability payload cues and superweapon scope

| ID | Rule | Evidence |
|---|---|---|
| BA-53 | A valid player confirmation of a targeted ability requests the first source object's `SFXEvent_Target_Ability`, attached to that source, rather than the target or terrain point. Arming, cancelling, deactivating and autofire changes do not request it. Invalid targeting uses BA-28. The event's authored 2D/3D mode, admission and sample rules remain in force. This acknowledgement precedes simulation success; it is not an activation notification for every affected unit or for AI/script beam commands. | debug build: targeted action acknowledgement; effective XML |
| BA-54 | A successful spawned-object ability also requests its source's `SFXEvent_Target_Ability` on the source object, including script/AI activation. Owner deviation (2026-10-10): ability voice lines are heard only for the local player's orders, decided per viewer seat. The resolved event's `Localize`, `Is_Unit_Response_VO`, `Is_HUD_VO` or `Is_Ambient_VO` flags identify speech; other world/effect cues remain audible for AI. This applies to buzz droids, harmonic bomb, weaken enemy, cluster bomb, reveal ping, corrupt systems, blast and self-destruct start, including craft-authored cues used by squadron containers. Suppress this request if that same event is already playing anywhere, so player confirmation and the spawn do not double it. The viewer observes changes to the existing `started_tick` of HARMONIC_BOMB and WEAKEN_ENEMY through each retained logical snapshot; inactive instant slots still carry the birth. The zero-position fallback controls where the payload spawns, not where this cue attaches. | debug build: spawned-object ability execution; WHE-61; effective XML; owner ability-voice decision (legacy EAWR-2870) |
| BA-55 | No implemented M2 action invokes cluster-bomb or maximum-firepower payload effects; point-laser defense is implemented (WLD-05, WLD-12: its zap sound is started on the Crusader at each shot it shoots down, its on/off voice lines are BA-52). Space stealth is implemented (WST-01 to WST-15); its on and off voice lines are the ordinary ability presentation and its reveal cue is WST-14, and the handler's own `SFXEvent_Activate` is never played (WST-14, EST-18: the original's cloak handler requests no sound, so the Phantom's authored projectile-block event stays silent and the Vengeance's blank one is moot). Maximum-firepower authoring belongs to the land AT-AT; merely recognizing its nested type does not implement its action. Their effect cues have explicit deferred or land scope, rather than being treated as applied. None of the reachable nested concentrate/beam/ion payloads authors `SFXEvent_Activate`. | effective XML survey; implemented ability consumers in `src/sim/tactical/abilities.cpp` and `src/sim/tactical/session_step_commands.cpp`; debug-build payload type lookup |
| BA-56 | TSW button feedback belongs to a tactical superweapon stage request. On an in-range, ready, destroyable-target power-up transition, activation voice and weapon power-up start as unattached SFX, followed by the authored music override. Approach, 60/30/15/5-second warnings and arrival in range use the local faction's speech entries, selected for the owner or enemy relationship. Special-weapon readiness is separate: after its ready frame, with battlefield special weapons enabled, local/allied sources use their own `SFXEvent_Special_Weapon_Ready`, else the local faction's indexed `SFXEvent_HUD_Special_Weapon_Ready`; enemies use the indexed enemy entry. Stock space skirmish authors planetary ion-cannon and hypervelocity use upgrades at higher station levels, and land has its own weapons. M2 has the superweapon option and purchase filtering, but no implemented weapon firing/readiness or TSW stage. Existing upgrade-completion audio remains BA-60; a purchase never synthesizes TSW power-up or a second readiness cue. | debug build: stage request, power-up, approach speech and special-weapon service routes; effective XML; current space command consumers |

Reachable ability cue audit (effective XML, including the expanded M2 hero roster):

| Ability group | Authored separate cue and route |
|---|---|
| DEFEND, TURBO, POWER_TO_WEAPONS, SPOILER_LOCK | BA-50/52 only; no payload activation cue |
| ION_CANNON_SHOT | No target cue; weapon fire/detonation retains BA-13/14 |
| BARRAGE | Broadside `Unit_Barrage_Interdictor`, Marauder `Unit_Barrage_Corvette` would use BA-53; both actions are disabled by the current RG-03 release gate, so no confirmation is reachable in space skirmish. |
| INVULNERABILITY, REPLENISH_WINGMEN | No authored payload cue; no default |
| CONCENTRATE_FIRE | Home One `Unit_Barrage_Ackbar`; BA-53 |
| ENERGY_WEAPON | Accuser `Unit_Energy_Blast_Piett`; BA-53 |
| TRACTOR_BEAM | Accuser and tractor satellite `Unit_Tractor_Beam_Star_Destroyer`, Admonitor `Unit_Tractor_Beam_Thrawn`, Executor `Unit_Tractor_Beam_Vader_Executor`; BA-53. Generic destroyer target entries are blank. |
| HARMONIC_BOMB | Slave I has no authored target cue; BA-54 remains silent unless data authors one |
| WEAKEN_ENEMY | Sundered Heart `Unit_Energy_Flux_Antilles`; BA-53/54 |

Cluster-bomb is authored on MC30, but its action consumer is unavailable. Point-laser defense
(Crusader) plays its authored zap sound per shot it shoots down (WLD-12). Space stealth on Vengeance, Phantom and
Peacebringer is implemented (WST-01 to WST-15). Land payloads (force powers, grenade, repair, hack,
shield flare, maximum firepower) and galactic corruption/credit effects stay outside
this space audit. Existing hero beam-loop authoring does not justify a general loop.
The underlying barrage consumer does not override the disabled ability entries in
`data/skirmish/roster-gate.json`; its authored sound remains unavailable in this release.

The stock space upgrades `RS_Ion_Cannon_Use_Upgrade` and
`ES_Hypervelocity_Gun_Use_Upgrade` enable battlefield special weapons and are
listed at higher-level skirmish stations. Their build-complete and readiness tags
are separate even where both name the same availability line. The current build
does not apply their enable/firing/readiness state, so readiness entries are
deferred, rather than classified as land-only. Death Star TSW stage and range
speech likewise have no current playable state. Future state consumers must
publish their actual transitions before presentation can request these cues.

### Production and hyperspace

| ID | Rule | Evidence |
|---|---|---|
| BA-60 | An accepted local buy plays the type's build-underway speech, else `SFXEvent_Tactical_Build_Started`, else `SFXEvent_Build_Started`; local completion uses build-complete speech, then the corresponding tactical/generic complete events. Stock M2 types author SFX events rather than production speech. Pad completion keeps its separate spatial and local cues. Accepted types and completions are retained in immutable presentation metadata, outside canonical state, so a render stall does not infer purchases from queue length. | WPR-22/30; debug build WP-09/11; effective XML |
| BA-61 | Local tactical queue cancellation queues build-stopped speech, else plays `SFXEvent_Tactical_Build_Cancelled`, else `SFXEvent_Build_Cancelled`. The stock M2 path uses SFX fallback. A refused cancellation plays nothing. | debug build WP-A01, retained in ignored research; WPR-31; SND-38/44 |
| BA-62 | Each arriving ship or squadron craft requests its owner's faction `SFXEvent_Arrive_From_Hyperspace` at logical arrival frame 35, spatially on the object. Human and AI owners use the same route; the squadron container adds no extra sound. Retain the pose and visibility at frame 35 so late presentation still applies the ordinary fog and voice rules. | WR-37; WPR-40 |
| BA-63 | A local reinforcement command refused for lack of population room plays `SFXEvent_Tactical_Unit_Cap_Reached`. The local population becoming full plays `SFXEvent_Tactical_Pop_Cap_Reached` once until room becomes available again; the type-less room query costs one population. Buying or pooling a unit does not reserve population. | debug build WP-A02/A03, retained in ignored research; WR-02/05/16 |
| BA-64 | Hardpoint destruction warns only the local owner while the parent lives, excluding self-destruct. A weapon loss with no weapons standing prefers `SFXEvent_Hardpoint_All_Weapons_Destroyed`; absent that cue, or while another weapon class stands, the last loss of a class uses its `SFXEvent_Hardpoint_Destroyed` entry. Derived blank entries clear inherited cues. These are ordinary WAV SFX requests, subject to authored overlap/instance and voice admission, with no separate timer or speech-stream retry queue. The bounded presentation journal retains ownership, type and standing hardpoints before snapshot eviction. | WCC-63; SND-31; debug build, destruction and SFX admission cross-check; synthetic audio and journal contracts |
| BA-65 | A unit's death requests its authored `SFXEvent_Unit_Lost` only for its exact local owner, independently of selection, visibility, camera, spin-away or the lifetime of its death effects. Space structures use the same type lookup as ships. This is an ordinary unattached SFX request after the kill sequence, with authored instance/overlap admission and no additional cooldown or retry. The bounded presentation journal retains the completed tick's ordered type/owner loss rows before snapshot eviction, outside canonical state. | SND-32; WCC-70; fresh debug-build kill caller and type lookup cross-check; synthetic listener/admission and journal contracts |

`SFXEvent_Unit_Under_Attack` has a recognized event-reference parser entry and no
accessor (BA-L-05). The base warning (SND-40) uses its own global timer and faction
event. The type tag stays unwired: substituting the faction warning would give it
an unsupported trigger.

The BA-25 acknowledgement and BA-64 loss warning use the same authored type
lookup for loaded space structures, including `SpecialStructure`, as for ships
and stations. The debug-build callers impose no XML-class restriction.
`SFXEvent_Attack_Hardpoint` belongs to the selected speaker's order acknowledgement,
not to a hardpoint firing: weapon fire uses BA-14's `Fire_SFXEvent` / `SFXEvent_Fire`.

### Announcements and streamed speech

| ID | Rule | Evidence |
|---|---|---|
| BA-70 | A logically visible type with `Play_SFXEvent_On_Sighting` is retained once per battle before testing the whole WAV 2D pool for busy voices. Resolve the local faction's first exact-type `SFXEvent_Unit_Type_Spotted`, else `SFXEvent_Generic_Unit_Spotted`. A matching blank does not fall back. Missing, busy or refused playback never restores the type. Requesting an authored type cue suppresses first-enemy handling for that service call only. This is not a radar edge, model fade threshold or per-unit first-reveal rule. | debug build SND-E37/38/54; SA-E02 |
| BA-71 | A logically visible enemy owned by a battle party can consume the battle's first-enemy flag. Set the flag before resolving the local faction `SFXEvent_Enemy_Spotted`; missing/refused playback never retries. This route has no whole-pool busy test. A type-cued enemy may trigger it at a later service while still visible. Projectiles are excluded by the caller; heroes are not a generic exclusion. | debug build SND-E39/54 |
| BA-72 | Standalone space skirmish does not automatically queue attacker/defender tactical intros or their conditions. The intro requires a parent campaign, a 10-second wait, no cinematic and an empty speech queue. A battle the story links (`LINK_TACTICAL`) has none at all: the debug build clears the intro gate when the story launches the battle and sets it again when that battle resolves, so a story battle's cinematic does not merely hold the line back (Underworld M12: no hologram after the hand-back in the original). A corruption mission keeps it. Campaign conditions evaluate OR before AND, with the third object an exclusion. Automatic hero respawn and its local planetary-spawn sound are campaign behavior. Network-only victory-near and scripted/story speech remain separate interfaces. | SND-41/49/65; SND-E35/36/57; WHE-38 |
| BA-73 | Authored speech events append FIFO, including duplicates, and service only the front. Draw one file uniformly, use its volume, normal priority, no fade and centered output. Failed playback or a finished/interrupted stream removes the front without retry. One stream is independent of WAV response slots; lower numeric priority is more important, and equal/more important replacement retires the old stream before opening a file. Pause retains the stream and suspends queue cleanup. There is no additional speech cooldown. | debug build SND-E25/26/27/61; SND-44/48 |
| BA-74 | Speech files resolve from the queued language's speech directory. Authored production speech can name PCM WAV files as well as MP3; the stream route, not the filename extension, determines speech ducking. The current viewer supports English and preloads reachable production speech at preparation. Associated text/movie consumers are campaign/story scope under SND-69; other languages remain unimplemented. | SND-E26; SND-62/69; XML/sample header SA-E01 |
| BA-75 | The inspected music start/update routes apply authored track volume, fade level and music/master sliders without a speech-active predicate or 0.3 ceiling. The shared category-gain getter only multiplies its slider by master. The sourced speech cap belongs to SFX; this change does not add a music cap. | debug build SA-E03 |

The viewer reads existing logical visibility from snapshots; no new simulation facts or
canonical bytes are needed. Stable observation uses the sourced 30-frame fog-service cadence
with one presentation phase for the roster. The original per-object phase and accelerated
service while the fog fade moves are not reproduced by this observer; this timing difference
remains a fidelity gap. Type/enemy eligibility never resets on hiding or re-reveal.
The speech queue has 256 preallocated entries; saturation increments a report counter and
drops the new request. This bound is viewer policy, not an original-game cooldown.
The report includes queue completion/failure/overflow counts and capped SFX start/update counts.

#### Speech text and command-bar movies

SND-69 is a consumer interface, not automatic subtitles for every voice line. The
associated `Text_ID` is available only for a now-playing front speech event with
a valid selected-file index and equal `Files`/`Text_ID` list lengths. A pending,
failed or removed event supplies no text. The external hologram consumer displays
that indexed text in the command bar's tutorial/message text area, using
`Message_Text_Color`, only when its pending event is the playing event. Its text
has no elapsed-time expiry; the consumer removes remembered text when the
tracked event name is no longer queued or playing. A speech replacement completes the interrupted
front through the ordinary queue service; pause holds that service and the
retained speech stream (SND-13/44/48). Movies pause through the separate movie
hook (WBF-53). See the [speech text/movie scope audit](walks/audio.md#speech-text-and-movie-scope)
for the start, conflict and cleanup distinctions.

Effective stock XML authors `Build_Speech_Underway`, `Build_Speech_Completed`,
`Build_Speech_Stopped` and `Build_Speech_Countdowns` only on `Death_Star` in
`SPACEUNITSSUPERS.XML`. That object's `Tech_Level` is 99, above the stock
`MP_Default_Max_Tech_Level` of 5. The viewer's synthetic production-speech cases
exercise the existing stream interface; they do not establish stock M2 subtitle
or movie authoring. The faction `Tactical_Intro_Command_Bar_Movie_Name` belongs
to the parented briefing (SND-41); standalone skirmish marks that briefing done
without queuing speech. External hologram callers are galactic corruption
results and initiation, not ordinary space production or WAV responses.

Stock M2 therefore adds no speech subtitle, talking head or movie lifecycle.
The indexed-text query, explicit campaign/story text consumer and command-bar
movie playback remain work for those modes. No new text/movie tags are applied
by the M2 viewer on the strength of their presence in the global registries.

### Music playback

| ID | Rule | Evidence |
|---|---|---|
| BA-40 | A music event plays its `Files` in order from where that event last stopped (a per-event index from 0 at game start), at `Volume_Percent`, looping to the next file when `Loop` is Yes. Without `Loop` it ends after one file and its next start plays the next one (SND-53). | AU-28 |
| BA-41 | The battle's music comes from the local player's faction: `Music_Event_List_Ambient` and `Music_Event_List_Battle` entries for `Space`, one drawn at random. | AU-27 |
| BA-42 | Every weapon fire whose firer or target is the local player's starts the battle music unless it plays, and restarts the quiet count. | AU-25, AU-26 |
| BA-43 | Battle music returns to ambient once the quiet count reaches `Music_Space_Battle_To_Ambient_Peace_Seconds` (15) times 30 logical frames. The battle opens with ambient music (the call at tactical start was not traced; unverified). | AU-24 |
| BA-44 | A new track fades in over its event's `Fade_In_Seconds` while the previous one fades out over the new event's `Fade_Out_Previous_Seconds`. | AU-28 |

### Mix

| ID | Rule | Evidence |
|---|---|---|
| BA-45 | The volume sliders (master, music, speech, SFX) start at 0.75, and a channel plays at its slider times the master's: every sound at 0.5625 of its data volume, so the data alone balances the SFX against the music. The viewer has no slider UI yet and plays the defaults: the 3D SFX, the unit responses and the music each go to their own bus at 0.75 into a mix bus at 0.75. A hard limiter at -0.3 dBFS on the mix bus is a viewer choice, not FoC's (Miles' clamping was not traced), for the rare peaks of many shots over loud music. | AU-30, AU-31 |
| BA-46 | The tactical super weapon's music mode. The power-up of the super weapon (docs/behaviour/space-tactical-superweapon.md, TSW-15) starts the object's `TSW_MusicEvent_Activation_Start` event (a single non-looping track in stock). While the mode runs, neither the quiet count (BA-43) nor a weapon fire (BA-42) changes the music. When the activation track ends, the local faction's `Music_Event_Space_Battle_Super_Weapon` event takes over as the battle's music, looping through its files (BA-40), until a victory or defeat result replaces it; a faction without that tag goes straight to the battle playlist. When the super weapon battle track ends and does not loop, the music continues the way battle music does, from the battle playlist (a looping track loops; with no playlist the track repeats), and never ends in silence; the mode itself stays until a result, so the quiet count and the shots still do not pick the music. A second power-up (two super weapons) does not restart the mode. Unverified: the debug-build played runs saw the super weapon's battle music start about 570 frames after the click, which is the activation track's length as the remake plays it; what the original does when that track ends before the battle does (a return to ambient after peace, or a repeat) is not settled, so the remake keeps the battle music going from the playlist (coordinator decision 11-15). | Debug build (played run TSW-C4); XML (musicevents, factions). |

<a id="viewer-notes-443"></a>

### Viewer notes

- Godot's 3D players find their listener only through a Camera3D of their world, and the renderer
  draws with a bare camera of its own. The listener therefore sits in a never-drawn viewport on the
  same world, with a camera that makes it a listener. Without it every 3D sound mixed to silence.
- Godot starts a player's stream on its next physics step. A voice asked to play counts as playing
  for 0.1 s before its player reports it, so a frame without a physics step cannot free the voice
  for the next sound to cut.
- The report's `battle_audio` meters each bus (`levels`: the run's RMS from a capture after the
  bus's effects and before its own slider; over the frames with sound the RMS of the per-frame
  peaks, the loudest peak and the clipped frames; a muted Master still meters the buses feeding
  it) and lists each start's distance and gain by reason and the voices' lifetimes in frames. At
  the duel camera the SFX run 3.7 dB above the music (RMS -15.8 against -19.5 dBFS); the SFX-to-music
  balance follows from FoC's data volumes, falloff and equal sliders, not checked against a retail
  recording (unverified).
- capture audio pacing investigation: a capture run paces which tick a frame shows from the frame count (`--eawr-live-step`),
  not from real time, so any host shows the same tick on the same frame. How much *real* time each
  frame takes is not pinned down, though, and Godot's audio engine genuinely mixes in real time:
  a host that draws frames faster reaches more ticks, and so asks BattleAudio to start more sound,
  in the same real second. Sound a slow host spreads over real seconds (each mostly finishing
  before the next starts, near FoC's data balance) instead overlaps far more in Godot's mixer on a
  fast one, reading louder against the music and, at the extreme, clipping the SFX bus itself
  (it has no limiter; only the mix bus does, BA-45). `--eawr-live-audio-pace on` caps the render
  rate to the tick rate (`logical_frames_per_second / step`) so a frame's real duration matches
  the battle's own, on every host; a test that reads `battle_audio.levels` needs it, one that only
  reads the deterministic counts does not. Without it, the RTX 4070 Laptop host read SFX RMS -12.0
  against music -24.3 dBFS (over the +12 dB tolerance) with 28 SFX-bus frames clipping at up to
  +3.3 dBFS; the rig (GTX 970) stayed within tolerance at its own, slower, natural frame rate. With
  `--eawr-live-audio-pace on`, three runs each: the rig read SFX RMS -14.27 dBFS against music
  -19.37 dBFS (+5.1 dB), the laptop -14.28 against -19.36 (+5.1 dB) -- the two hosts agree to a tenth of
  a dB, and both sit closer to the doc's own -15.8/-19.5 duel-camera reference than either host's
  unpaced reading did.

### Samples

| ID | Rule | Evidence |
|---|---|---|
| BA-30 | The effective FoC `Data/Audio/SFX` tree contains 11,959 WAVE files (recursive file count of the effective tree). This file count is distinct from the authored-name resolution totals below. An SFX sample reaches the file service as authored; the audio layer adds no directory. ML-04/05 establish that bare names do **not** search loose `Data/Audio/SFX` files: only Data-rooted names enter alternate Data-root lookup. An ordinary Data-rooted read **does** search public archives after loose/native misses, but ML-10 retains the complete requested archive path; `Data/Audio/SFX/x.wav` cannot select the bare entry `x.wav`. The viewer qualifies original archive names independently of VFS mount prefixes. Data-rooted samples can occupy any authored folder. The decoder reads 16-bit PCM, 8-bit PCM and IMA ADPCM, mono or stereo (PCM WAVE_FORMAT_EXTENSIBLE included), yielding 16-bit frames. Music and speech prepend `Data/Audio/Music/` or `Data/Audio/Speech/<language>/`; battle and galactic share content selection for WAVE versus MP3, independent of extension. The executable registers the conventional SFX archive set (ML-48), rather than MegaFiles.xml; mods replace these archives or author rooted loose-file paths. Missing and undecodable files are reported with totals and per-cause maps (`sample_diagnostics`); missing causes aggregate by stream category and VFS diagnostic code. Stock FoC resolves 9539/9610 names: 71 names are absent from stock data, so 100% is not a stock acceptance criterion. | Debug-build walk ML-04/05/10 (EML-02/04/07), audio callback ML-49 (EML-22), audio start SND-62; original synthetic lookup/decoder/count tests; installed sample corpus |

## Event playback lifecycle

SND-03/04/05/08/09/18 separate an admitted event from its current sample. Admission
returns a presentation identifier before decoding or allocating a voice. Delayed events
count toward the 2D instance and overlap limits; fading events do not. Repeating events
already attached to the same source are refused. Attached replacement detaches before
admission (SND-19), including queued events and runtime chains sourced by that object.

Every event loop draws volume, pitch, 2D pan and pre/post delays, then progresses through
predelay, optional pre sample, main sample, optional post sample and postdelay. A positive
predelay enters a waiting stage; initialization with zero predelay and predelay expiry
select main directly when no pre sample is authored (SND-08, debug build). The selected
sample starts on the following service, without a separate empty pre-stage wait.
`RHD_Battle_End` and `RHD_Defeated` inherit `Preset_HUD`, which authors neither predelay
nor pre samples; both therefore use zero predelay and start their main sample on that
next service. Their outcome request remains tied to the deciding frame (WBF-38).
Positive play counts count completed event loops; an infinite main sample loops continuously in
the backend. Pre and post samples remain finite. Sequential pre/main/post cursors advance
independently and equal-sized stage lists synchronize to the main cursor at admission.
Elapsed presentation milliseconds drive delays; spatial events and infinite 2D events
retain their stages through game pause. Each service makes at most one stage transition
per event, preventing a stalled frame from draining repeated empty or failed samples.

Natural event completion releases a runtime 2D chain ahead of the authored
`Chained_SFXEvent`. The destination re-enters ordinary admission. Cancelled events
cannot release a chain; a removed assist source clears its runtime chain before
completion. Stealing releases the former event's slot and completes its current loop,
retaining finite repeats and chain precedence without controlling the new slot owner.
Backend failure likewise completes the admitted loop and retains runtime-before-authored
chain precedence; admission refusal never creates an event to complete.
The report distinguishes admitted events, allocated samples and decoded starts.

SND-11 attached spatial events refresh their height-adjusted visible pose and logical
fog/arrival-hidden state while queued and playing. Explicit attached silence can be
supplied through the presentation interface. Story cinematics bypass fog, while explicit
silence and model hiding still mute. Removal detaches queued and playing events, including
engine loops and construction-owned continuous playback. Spinning dead copies retain
their published pose until their end notification. Fixed-position and ordinary 2D samples
do not inherit this attached gain multiplier. Fogged sources without a published visible
pose retain their snapshot position; exact hidden pose interpolation remains unverified.

The private cross-check refreshed SND-E02/E03/E21/E33/E34 and the spatial allocation
policy in the debug build. The effective XML includes pre/post speech and creature
samples; custom space overlays exercise these stages without redistributing retail assets.
The 2D panner uses the backend's pan effect per slot; its acoustic curve is not claimed
to match the original library.

## Base warning and construction unlock

SND-40 base warnings read the existing firing notifications, without requiring damage,
selection or fog visibility. A `DUMMY_STAR_BASE` or `DUMMY_ORBITAL_STRUCTURE` target
must belong to the local player, or be allied community property, and the attacker must
be hostile. One logical-frame cooldown covers all bases: the authored
`Delay_Between_Space_Base_Attack_Announcement_Seconds` is truncated after multiplying
by 30. The timer resets before the local faction's
`SFXEvent_Space_Base_Under_Attack_Announcement` is attempted. This is an ordinary WAV
SFX request, not a production speech stream. An authored event also places the
`radar_blip` component's `Icon_Texture_Name` (`i_radar_focus.tga` in stock) at the base's
notification position for four presentation seconds, even when sound admission fails.
The marker retains its texture colour without player tint; its alpha and size pulse
at the debug build's observed rate. No world highlight or object tracking is requested.
The platform captures base attack ownership, type and position in its bounded presentation
journal before snapshot eviction. Audio services the cooldown and consumes those immutable
notifications in logical tick order, so a render stall preserves the warning/reset tick.
The journal's existing tick/byte bounds and explicit gap reporting also cover these rows.

The viewer covers published weapon-fire notifications; attack paths without an existing
fire notification remain outside this presentation observer.

SND-68 is a qualified construction unlock, not a universal station-upgrade announcement.
The debug build requires requested unlock processing and notification, plus an affiliated
type with `Build_Initially_Locked` and `Build_Can_Be_Unlocked_By_Slicer`, below the
resulting tech level and absent from the player's unlocked list. Only a newly added type
allows local faction `SFXEvent_New_Construction_Options_Available`, once per assignment
even when multiple types were added (WGEP-130/147). The platform retains the setter's
qualified recipient in its bounded presentation journal; the viewer resolves the
authored local faction SFX through its existing sound path. Empty faction events,
unchanged unlock lists and nonlocal recipients are silent. The skirmish economy
has no slicer unlocked-list state; ordinary station or tech upgrades therefore retain
their own cues and stay silent on this route. Strategic research requests unlock
processing and notification; a successful theft advance below the maximum tech level also uses the shared setter with both flags
(WGCH-34, WGEP-148). A story buildable reward can also reach the setter with both flags through its slicer check (WST-64, WGEP-148). Tactical tech completion requests neither (SND-68). Starbase upgrade remains outside the ported walk scope.

## Not modelled (fidelity list)

- Waypoint command semantics and unsupported land/galactic refusal routes (BA-27/28).
- Cinematic-focus engine loops and continuous `SFXEvent_Ambient_Loop` playback (SND-U05).
  Custom space map beds remain unverified; stock space has no configured bed (SND-47).
- Exact backend panning law, distance/clipping parity and an audible retail loop/chain comparison
  remain unverified (SND-U02); lifecycle tests establish timing and stage order.
- A volume slider UI (the defaults of BA-45 play). The super weapon's music mode (BA-46) keeps battle music (its own track, then the battle playlist) to the end of the battle.

### Cinematic focus and friendly control cues

[BCAM-23](walks/battlecam.md) binds the focused subject's
`SFXEvent_Engine_Cinematic_Focus_Loop` independently of ordinary engine loops.
The presentation frame switches or clears the attached loop even when no
logical tick advances; ordinary pause, fog and attached-source lifecycle
admission still apply. A refused request is not retried while focus is unchanged.
Both focus transitions request the authored ambient-moving event. Non-loop
focus events are reported and silenced.

[WHZ-48](walks/hazards.md) binds repeated faction type/event pairs for
`SFXEvent_Tactical_Gain_Friendly_Control` and
`SFXEvent_Tactical_Lose_Friendly_Control`. Capture completion uses the local
faction and exact captured type, preserves first-match and blank-match silence,
and gives an allied previous owner's loss precedence. The cue has no position.
Build-pad HUD capture/loss playback remains a separate request. Space and land
capture (BA-L-03) and the local battle camera are covered; enemy-control cues
remain open.


### Mod sound-tag spelling audit

**BA-88:** The common object-definition parser has no entry for the exact root spellings `SFXEvent_Barrage`, `SFXEvent_Patrol`, `SFXEvent_Spawn`, `SFXEvent_Move_Into_Asteroids` or `SFXEvent_Enemy_Damaged_Health_Critical_Warnin`, nor for `Projectile_SFXEvent_Detonate_Reduced_By_Shield`, `Projectile_SFXEvent_Detonate_Shield`, `Projectile_SFXEvent_Shield_Detonate` or `Projectile_SFXEvent_Detonate_Blueuced_By_Armor`. A different object class does not turn these spellings into aliases. BA-15 retains the plain detonation for a fully shield-absorbed contact and the distinct authored armor-reduction cue. `SFXEvent_Ambient_Loop` does have an event-reference parser entry; its unresolved continuous attachment remains SND-U05, so it is not part of the ignored-spelling correction. Evidence: fresh debug-build object-definition parser-table audit, with the accepted ambient-loop entry as a control.
