# Shader generation activation

This is project policy for CPU activation, not a claim of device qualification.
Renderer translation remains disabled until P9.

- **SAC-01:** A job owns a content snapshot, selected provenance, contributor
  policy and immutable identity. It checks content hashes before preparation.
  Blocked/absent inputs contain no bytes or hash. Exact repeated effects are
  deduplicated by effect plus the complete P7 key when available, including
  source includes, macros, provenance, schemas and backend policy. Without a
  complete key only byte-identical metadata/input snapshots can deduplicate;
  cache access is disabled. Conflicting winners for the same identity refuse. The
  effects of one layer run together; within a layer effects and variants run in
  canonical order, independent of worker step size. The result is ordered by effect.
- **SAC-02:** An activation worker calls `step()` with a finite work budget.
  One work unit is an effect preparation (including policy refusal), one
  variant admission/prewarm or one confirmation of it (SAC-42). Counters expose the discovered total separately
  from completed work. Preparation must return the complete supported finite
  technique/state variant set; instance values do not create code variants.
  Injected limits bound inputs, identifiers, variants and retained diagnostics.
  `variant_requests` caps each prepare result before sorting/deduplication;
  `variants` caps unique variants across the job. At the default 65,536 effects
  and 1,048,576 raw requests per prepare, the job-level raw-request bound is
  68,719,476,736 entries processed over the job lifetime, with at most
  1,048,576 raw entries (16 MiB of variant IDs) live in one prepare result.
  Owners may inject smaller resource policy for activation workloads.
  Foreign compiler/device internal execution is not a hard CPU-time bound.
- **SAC-03:** Contributor opt-out and malformed policy bypass preparation,
  including cache reads. Missing inputs select the green placeholder. Existing
  inputs use only their qualified same-name adapter or explicit omission on
  failure. Each failed variant falls back independently. No successful variant
  masks another variant's failed admission.
- **SAC-04:** An owner-supplied preparation operation owns cache validation,
  parsing, translation and supported variant planning. Admission must return
  success only after program admission and prewarm. P5 expression evaluation,
  cleanup qualification, binding/state realization and device checks remain
  prerequisites; a compiler result alone is never an admitted material.
- **SAC-05:** Reserve a monotonic generation ID before dispatch. Only a fully
  completed, noncancelled latest job can publish. Beginning a newer generation
  invalidates older pending jobs. Publisher cancellation serializes with
  publication. A worker exclusively owns stepping and inspecting progress;
  publication follows worker completion/join. Cancellation may be requested
  concurrently. Unexpected callback/allocator failure invalidates the whole
  candidate; expected shader failures return typed diagnostics individually.
- **SAC-06:** Publication replaces one immutable shared generation under a
  mutex. Readers retain old resources until their last generation reference is
  released. No disk-cache eviction invalidates these pins. Late/unknown variant
  lookup is a pure fallback and never schedules compilation or prewarm.
  The future renderer owner gates Start on completed publication, not on the
  first battle draw. P9 owns enabling and installed cold/warm performance proof.

- **SAC-07:** `capture()` inventories all effective compiled effects, followed
  by mod source-only effects with compiled precedence across the mounted chain.
  It separately counts reachable requested stems; missing requested stems get
  absent records. No model/effect filename whitelist selects the inventory.
  The caller captures every contributing layer's policy, using the mod adapter
  for real preserved modinfo metadata and explicit retail-layer declarations.
  Missing or duplicate policy identities invalidate capture. Policy refusal
  precedes byte acquisition, preprocessing and key/cache construction.
- **SAC-08:** Source preprocessing runs during capture through SOURCE-A's
  mounted provider; expanded text and dependency/compiler/macro identities are
  owned afterward. Root and expanded hashes are checked before retaining it.
  Source P7 identities reuse SOURCE-B's graph/closure identity builder. No
  includes reopen from the job or a draw. Individual acquisition/preprocessing
  failures preserve the existing-input route and typed phase, never green.
  Snapshot cancellation discards all candidate inputs. Callback limits and
  bounded foreign-output acceptance apply as in SOURCE-A; external files are
  not a transactional filesystem snapshot.
- **SAC-09:** Optional cached preparation uses P7's validated owned payloads.
  Warm hits skip fresh translation but still run real admission/prewarm for
  every planned variant. Corrupt/invalid/missing entries fall back to fresh
  preparation individually; recoverable read/write warnings do not change
  the route. The owner codec must validate complete payload schemas and return
  independently owned descriptors/resources, never borrowed cache bytes.
- **SAC-10:** Completed effects release raw root bytes and preprocessing
  context before publication. Default retained-input budgets are 64 MiB root
  data plus 64 MiB expanded source; these are injected resource policy, not
  content compatibility limits. Peak additionally includes one bounded parser
  temporary, VFS inventory, compiler outputs, metadata and admitted resources;
  backend owners must bound those independently. Published generations retain
  metadata and required resources only. Keeping an old generation does not
  keep all raw compiler input snapshots alive.
  Numerically, for N simultaneously retained capture/job snapshots, the known
  root-plus-source budget is 128*N MiB: 128 MiB for one activation, or 256 MiB
  if two activations overlap. Including live raw variant IDs gives 144*N MiB
  (144 MiB for one, 288 MiB for two), plus retained generation resources G,
  VFS/inventory/report metadata I and compiler/parser/backend temporaries T.
  Thus the budget expression is 144*N MiB + G + I + T, not a claim that total
  process RAM is 144 MiB. A Job runs only one prepare/admit callback at a time;
  the owner bounds N and cancels/discards stale jobs promptly. Old completed
  readers add to G, not to the 128*N MiB raw-input term. P9 must measure G/I/T
  on installed content before enabling the route on the 4-GB acceptance host.
- **SAC-11:** `complete()` projects P8 details and publishes exactly once.
  Cancelled, failed, stale or duplicate jobs deliver nothing. Reporting counts
  each effect once; any failed variant gives that effect its fallback summary,
  while every exact variant route remains in the generation. Failure Details
  identify technique/state variant IDs. UI delivery and Start gating consume
  this completion in P9; this CPU slice does not enable the renderer route.

## Which surfaces are translated

Project policy (legacy EAWR-3824). Without a switch a player on Windows gets `gaps`; on Linux and macOS, where there is no translator,
it is `off`. There is no entry in the options. For tests the switch `--eawr-shader-translation=<off|gaps|all>` names another policy;
the bare `--eawr-shader-translation` means `all`. An unknown value is reported and reads as `off`.

- **SAC-12:** `off` translates nothing. `all` tries the translated material first for every admitted effect, also one a hand
  adapter draws. `gaps` translates a surface that nothing else draws: `scene::shader_route` answers `unhandled` for its
  effect. It also translates a surface that a hand adapter, the planet or the environment route would draw when the mounted file of
  its effect is not a version our own shader was checked against (`checked-effects.md`, CEV-01..09); where that is refused, our own
  shader draws it as before. A missing-effect or shadow-volume surface, and one whose effect is a checked version, keeps its own
  route, material and report row. `scene::is_undrawn_effect`, beside that function, names effects that stay undrawn in `gaps` although they could be
  translated (map markers, collision meshes, the light visualiser): `shader_route` answers `intentional_skip` for them, with the
  reasons and the unknowns in `undrawn-effects.md` (UDE-01..04).
- **SAC-13:** `gaps` activates only gaps and unchecked versions. Without one, no runtime is opened, nothing is captured or compiled,
  and no generation is installed. Which they are is read from the mounted effect files alone (`scene::survey_effects`), at every
  start; no model is opened for it. A gap is an effect without a route whose file is there for models: only a mod has it, or the
  file says how the vertices of a model are prepared (`_ALAMO_VERTEX_PROC`). The effects the engine keeps for itself, such as the
  terrain and the screen passes, say nothing of the kind. The stock game has no gap: none of its models uses such an effect. Three
  effects look like ones for models and are never prepared: the two for the outline of hidden units (our own code draws it) and the
  one the game measures the graphics card with. Any other effect that no model uses may be translated too, because no model has been
  read yet; that costs a little time once and changes no picture. Until 2026-12 the names came
  from the headers of all models, which took seconds at the first start with a big mod. Translating on the first bind during a load
  was rejected: a type that first arrives in the middle of a battle would then stay undrawn or compile during play.
- **SAC-14:** In `gaps` the renderer asks the same rule before it tries a translated material, so an effect that is admitted
  under one spelling cannot take over a surface whose spelling has an adapter. For an adapter's surface it then looks up whether the
  effect is on the generation's list of unchecked effects. Both answers come from memory; no file is read for them.
- **SAC-15:** When the graphics vendor is not recognised or the translator refuses an effect, the surface
  is drawn, or left out, as in `off`. A `gaps` generation that admitted nothing is not handed to a renderer, so nothing runs per frame.
  The log names each refused effect with the reason its best technique failed for, then one line with the number of gap shaders, unchecked effects, translated effects and
  effect files read and the time the selection took. Nothing is translated or compiled by the translator after the load.
  With `all` it names the refused effects too. An effect that cannot be drawn on any surface is refused at the load. One that is
  refused later, because of what a single surface needs, gets one line at its first refusal, is counted as `late_refusals`, and
  that surface is treated like one of an effect refused at the load.
  When the translator itself cannot be used, the log says so once for each reason, with what may help:
  `EAWR shader translation: not available`. A rig viewer run that asked for translation fails on that line.

- **SAC-41:** When the translator cannot run, everything is as with `off`, also the texture filters of MT-10, and the log has one line
  that says why. The player gets no message, and a reason that was given already is not repeated. Each new mod setup looks again, so a
  package that was put back works without a new start of the game. The translator cannot run when the package is missing, damaged or of
  another version, which is checked at every start in which a mounted effect asks for something. The helper program matters only when a
  program is not stored yet. If it is then missing, Windows does not start it (a virus scanner, the rights of the file), it ends at its
  start or it does not get ready, the load drops what it has, stored results too, and is as with `off`. When everything is stored, no
  process is started and a missing helper changes nothing. When the helper is lost later, in the middle of a load, the effects done
  before stay translated, the one at work keeps our own shader and is not tried again (SHP-06), and the next one gets a new helper;
  after three failures in a row nothing new is translated in this load. An effect whose programs are all stored is still drawn from
  them, because that is a good result. The filters stay then. `all` on the command line is not turned off by a missing part and names
  each effect with its reason.
- **SAC-37:** The best technique the load admits need not be the effect's best one. When a better technique that the settings allow
  was refused, the log says so in one line for the effect: the best technique that passed, each better one (the first four by name)
  and the reason. The load report's Details hold the same as a warning under the refused technique's name, whether the translator or
  the renderer refused it, with `selected_technique` naming the best one that passed. A technique with more than one draw pass,
  without a fixed pair of programs or without programs at all is refused as `unsupported_technique`.
  A surface is drawn with the best admitted technique that suits it. When that is a lower one, for instance because the better one
  samples an image the surface does not have, the log names the technique that is drawn, the better one and the reason, once per
  effect and technique. Only the upload that draws the surface writes that line, never a question beforehand. When none suits, the surface is refused later (SAC-15). The shader probe lists the best admitted technique per
  effect and, apart from it, the techniques the surfaces are really drawn with.

- **SAC-38:** A piece of a model that hangs on one bone, such as a hull part, a turret or its barrel, can be placed in two ways: the
  engine poses its vertices with a skeleton and the world transform is the object's, or the vertices stay as they are and the
  world transform is object times bone. The original does the second, and an effect sees the difference when it reads a vertex or a
  direction in the space of its own mesh: a shield is bright on one side of its mesh and a tree bends by the height in its mesh
  (SAC-36). So the bone places every such piece, also under a translated effect. It lets equal pieces be drawn together too. Three
  pieces keep the skeleton: one whose program declares the bone table (SAC-27, SAC-35), one whose fog of war is read at the
  object's place, and one whose bone scales, mirrors or hides it. That last piece gets a skeleton from the first such pose and keeps it
  until its model is replaced.
  A part that hangs turned on a stretched object reaches further along a diagonal than along any one axis; the sphere that decides
  whether it can be seen, in a group or on its own, bounds that stretch (`space::stretched_radius`).

- **SAC-39:** A vertex program that puts the vertex exactly where the engine would leaves it to the engine. It has to show that the
  four parts of its position are the untouched position of the vertex, each taken through the row of the whole transform that
  belongs to it. Two steps count as well: first through the object's own transform into the world, then to the screen. Every
  effect of the original for meshes with bones does it that way, and their bones all hold the object's own transform (SAC-27).
  In map coordinates the two steps round to about a thousandth of a unit, enough for the outline of a hidden unit
  ([OS-R2](occlusion-silhouettes.md)) to show on the unit itself near the camera (legacy EAWR-13134). The solid material of such an effect writes neither a position nor a vertex. The engine can then draw its depth
  and its shadow with one plain material and many pieces at a time, as it does for our own effects, and depth, shadow and colour
  come from the same place. A see-through material of such an effect takes the engine's formula too, so that a glowing
  layer lies exactly on its hull. Any other program, above all one that moves its vertices, keeps its own position in every
  pass. A sky lies at the far end and a background planet in a band of depth behind the world (BP-75), so both need a position of
  their own. When their effect is solid and placed by the engine, that surface
  gets a second text, made while the map loads, and the log says so.

### What is kept between two starts

- **SAC-16:** One result is kept in the player's user data, outside the game, the launcher and the mod: the translated shaders in
  `translated-shaders/` (`shader-translation-cache.md`). The engine keeps a `shader_cache/` of its own beside it, which is never
  touched. Its key holds neither the game build nor the mod list or the mod order. No update
  and no cleanup of the launcher or the game removes it; the uninstaller does when the player asks it to remove the settings and
  saves too.
- **SAC-17:** What makes them again:

| Event | Shaders |
|---|---|
| Launcher or game update | kept |
| Translator package update | all again |
| Release with another format of a stored shader | all again, once |
| Release that changes our own checks (`stage_check_version`) | only the refused ones |
| Mod update, or one file changed | the changed effects |
| Steam writes a file again, content unchanged | kept (the key is the content) |
| Another mod order | kept, unless another file or include wins |
| Two mods taking turns | both kept |
| Other graphics card, driver, renderer or engine version | kept; whether they accept the shader is asked at every start |
| Damaged file | that entry |
| Full or read-only disk | translated at every start |
| Steam library moved | kept |

- **SAC-18:** With `off` nothing of this exists: no file is read for it, no folder, no store object. Nothing of it enters a content hash, a
  multiplayer handshake, a replay or a save: the shaders decide only what is drawn.

### What is not handed to the translator

Project policy. These effects stay as they are drawn with `off`:

- **SAC-22:** An effect that exists only as source (a mod's `.fx` without a compiled `.fxo` of that name anywhere in the chain) is
  refused unread, in `gaps` and in `all`; one log line counts these effects and names the first eight. No option, setting
  or file changes that: no part of the game or of the helper program (SHP-01) calls what reads an effect's source. Of the 14 mod chains whose models were counted, two have
  such an effect on a visible mesh, and one of the two effects has a hand adapter; the other stands on one test model that no
  object uses.
- **SAC-23:** An effect that ended an earlier start is refused and named in the log. A translated effect can end the game only in its
  trial at the graphics driver (SAC-42), so a marker file exists exactly during that trial, in
  `translated-shaders-attempts/` beside `translated-shaders/`; it goes when the trial returns, also with an error. A start that finds a marker without its process keeps a lasting
  record in its place. The game cannot tell who ended a start: one that the player ends in the middle of a trial counts too. The
  translator works in a process of its own. While it starts, waits or translates there is no marker, so a start that ends then, and a
  helper that never started, was skipped or ran over its time, say nothing about an effect.
- **SAC-26:** An effect that stops the helper program, also by its limit of memory, or gets an answer that is not valid is left undrawn,
  named in the log and recorded at once in the same place (SHP-06). One that runs over the time limit is left undrawn in this start only,
  because a computer that stands still looks the same. The game goes on with the next effect.
- **SAC-24:** The key is the hash of the effect file's content and of the translator package, with the version of our own translation
  rules. A changed effect, another package or a changed rule is therefore tried again. A refusal that is stored for a single program has
  a key of its own, with the version of our checks on a program ([shader-stage-translation.md](shader-stage-translation.md)). The mod,
  its name and its order play no part. For a source effect a change in an included file alone does not
  count as a change. The files are empty: no name and no text of a mod is written.
- **SAC-25:** The process that works on an effect holds its marker locked, and the operating system releases the lock when the process
  ends. A locked marker is a game window at work and never a failure; each window has markers of its own. A folder or file that is
  a link is not used. When the player's folder that holds them is itself a link, what is in it is used, but nothing is moved over
  (SAC-44) or emptied on request (SAC-43). When the folder cannot be written the translator works without this memory, and the log says so.
- **SAC-42:** Project design, not a rule of the original. Admission has two parts. The first makes the program and gives a private rigid
  and a private skinned surface to the engine, outside the picture. The engine then prepares the graphics driver's work on its own
  threads, and the load goes on with the next program. The second part draws the two surfaces of one program alone and waits for that
  picture. Only a program that drew counts as admitted, and a refusal still names its effect. Up to half as many programs as the
  processor has threads, at least 2 and at most 8, are between the two parts; the oldest is drawn first. A program that finds no room in
  the memory limit waits for them and is refused only when none of them is left. During that time one common marker stands in place of
  the markers of the effects (SAC-23), because a start that ends there cannot tell which program it was. A start that finds the common marker without its process tries the programs one at a time from then on, each under its
  effect's own marker, until the package or our rules change (SAC-24). The second part waits for the graphics driver without a time
  limit of ours; *Skip* works between two programs. The log line `EAWR shader first run` gives the time for translating, making and
  drawing.

- **SAC-43:** Project design. The start argument `--eawr-shaders-again` makes a start prepare everything anew: once, before its first work,
  it empties `translated-shaders/` and `translated-shaders-attempts/`. It deletes only files with the names our own files have, never through a link, and
  leaves the marker of a window at work. The launcher passes it on and the player's settings still apply; an extra window ignores it,
  because the folders are the first window's. The log says that it was done. There is no switch for it in the options.
- **SAC-44:** Project design. Versions up to 0.3.16-kit.7 named the two folders `shader-cache/` and `shader-attempts/`. Once, before the
  first work of a start, the stored shaders move to the new folder (STC-10), for at most a second; what is left moves at the next
  start. The old attempts are deleted and never counted, because those versions also marked an effect while the translator worked.
  Only real folders at that place are looked at, only files with the names of our own files are moved or deleted, and an old folder
  goes when nothing else is in it. While another window or an older version writes a shader or reads the attempts, that folder waits
  for the next start, and a marker that an older version holds stays. An older version started later makes its own folders again and translates once more; neither harms the other.

### Meshes with moving bones

- **SAC-27:** For a single influence the original hands the effect 24 transforms and one bone number per vertex, in the fourth part of the
  normal, and the vertex program looks the transform up. Our meshes are posed before the vertex program runs, with the bones and
  weights the model file gives. So before a skinned effect is translated, its vertex program is rewritten to read the first of
  the 24 always, and the arithmetic that made the place in the table is dropped. All 24 are filled with the object's own
  transform. The rest of the effect is untouched, and the stored result is keyed by the rewritten program. An effect is accepted
  only when it shows that it takes the bone its vertex names: the arithmetic of the program is run for every bone number with
  everything else unknown, and must give three times that number each time; every read of the table must go through exactly the
  result of that arithmetic. The single-bone path refuses two or more bones for a vertex, a bone at a fixed place, a bone number
  that is used for anything but the lookup, a lookup of anything else by a computed number, an instruction this step does not
  know, shader model 3. So is a program over a limit: 24 bones, 256 KiB for one program and 1 MiB for all of an effect, and
  8,192 calculated instructions; the largest effect found has 15 KB. The log line of the refused effect then says which. Checked
  on the skinned effects of the original and of 13 mod setups, 57 different files: all programs of model 1.1 are accepted. Two
  effects of mods, both of model 2.0, blend several bones by weight in their main programs and follow SAC-35. A mesh with moving
  bones whose effect has no bone transforms, or declares them and draws nothing from them, is still refused: how the original
  draws that pair is not known.
  The short skinned vertex format stores a texture coordinate in units of 1/4096. The hardware program divides by
  4096, so its vertex input supplies UV times 4096 even on a rigid mesh. Position and normal XYZ keep their usual units.
  This layout has no tangent frame, weights or second UV. Ordinary programs in the same file and the skinned layout
  with a tangent frame receive ordinary UV. An unknown declared vertex format refuses the effect once at load.
- **SAC-34:** A vertex program of model 1.1 has no instruction for "the part after the point"; compilers write the second part of
  the partial exponent (`expp`), which is that number by the public reference. The translator's library reads the instruction and
  has no output for it, so every effect with it was refused (`Nebula`, `Grass`, and anything that scrolls or waves this way).
  Before the translation it is replaced by `frc`, which gives the same number. Only this form is replaced: the second part alone,
  from one component. Any other use still refuses.

- **SAC-35** covers the four-weight vertex layouts `alD3dVertB4I4NU2U3U3` and `alD3dVertB4I4NU2C`.
  The hardware layout comes from `_ALAMO_VERTEX_TYPE` either on its own or as an annotation on `_ALAMO_STRING_GROUP`.
  Our rule requires every declaration to name the same known layout. A conflict, malformed value or unknown name
  stops translation with one `EAWR-SHADER-VERTEX-0001` diagnostic. The surface keeps our shader if one is available.
  The scanned files show no conflict or unknown grouped name, so the original's precedence is unverified.
  The renderer supplies
  all four model weights and bone indices to the skeleton before the material runs. The translator checks that the shader
  restores the order of the four normalized byte indices and rounds each to the first register of the corresponding transform.
  For each of its three rows the program must combine the same row of all four transforms, each with its own weight exactly
  once. Each row must feed a single four-component position dot immediately. The remaining program may use the resulting
  position, colours and texture coordinates. It may not read the rows again, the unposed position, indices, weights or
  directions. The renderer normalizes posed directions, so a dot with an original normal or tangent can differ.
  At binding, including deferred binding, a mesh must supply a palette and vertices with finite nonnegative weights
  summing to one within 0.000001 at each vertex. Otherwise the surface is refused. Only then can the material read
  the object's own transform for the already posed vertex. A single-index lookup on these layouts also refuses.
  On the Brute, 1,631 of 3,138 body vertices and 34 of 650 hand vertices use several influences at LOD2. The additive
  layer of the Vertigo has one nonzero weight at each of its 1,653 vertices, even though its effect combines four.
  The Brute's direction calculations remain outside this rule.

### Fog of war

- **SAC-28:** Project design: a translated program that does not read the original's fog of war inputs carries our own fog of war
  stage, so one program serves space and land. The stage multiplies the finished stored colour before the distance fog and
  leaves alpha alone (FOW-01, R-FOG-06). It is off until the surface is declared to darken. Which value it takes is the policy of our own shaders:
  objects that hide take the exact cell mask, map scenery the ground's soft edge and its colour out of sight (LC-87), and a tree
  that value at its own place for the whole object (FOW-06). A pass that multiplies what is behind it gets no stage, because what is
  behind it is dark already. A pass using all five portable material samplers for other textures keeps its fog-free
  form and stays usable in a scene without fog. A renderer with fog refuses that form.
- **SAC-29** A pass that samples the fog texture takes the same grid at the effect's own coordinates, without the extra
  multiplier (FOW-02, TME-05). The U and V rows map source world XY to the bound observer texture. If the cache refuses
  a grid and retains the previous texture, the rows keep its previous origin and extent as well. We provide white
  when the consumer is inactive and opaque alpha for the fog sample. The original's alpha is unverified.
  The cloud sampler reads the map's shared texture at the effect's coordinates, with the same moving rows as the ground
  (MCL-02, MCL-11, MCL-12). A missing layer gives white. The effect decides which part of its colour it darkens (MCL-08).
  Grass receives wind direction in source axes and speed from that scene (W-06). The viewer uses no per-vertex distance
  fade for batch or grass surfaces. Its fade coefficients are zero slope and unit offset, keeping full opacity (G-09).
  Other requirements, such as a second UV set or a
  reflection texture, still need their own providers.
- **SAC-30** A translated surface of the battle that reads the sun colour or the scene irradiance takes the same
  directional shadow factor as our own shaders, whether a fog of war is drawn or not. The phase in its file decides whether it
  takes shadows at all: what the original draws after the shadows of the units, such as everything see-through, takes none
  (FOW-04 in [land-fog-of-war-draw.md](land-fog-of-war-draw.md)). The name of the effect does not count. A pass that multiplies the background skips this step. Both settings use one prewarmed shader.
  When shadows are disabled it writes the finished colour as emission, so an absent light cannot black it out.
  The shadow map uses the posed mesh and the pass's own cutouts. Additional vertex motion such as wind does not
  deform the shadow silhouette.

### Places, passes and fading

- **SAC-31:** The background of a space map (sky, stars, nebulae, planets) is a scene of its own ([BP-75](battle-presentation.md)).
  A translated effect gets there what our own background shaders get: the sun and the ambient colour without the two fill lights
  (SKD-02 of [skydome-effect.md](skydome-effect.md); measured for the sky and for one planet, CEM-12H), no distance fog, a sky at the far
  end of the scene so that it covers nothing, and a planet of the background with a depth behind the whole world. A planet whose drawn pass is
  blended and writes depth is not translated (SAC-32 keeps the pass from changing later). Place, depth band and fog are uniforms of the one program
  that was prepared, so no program is made after publication (SAC-06), except for the solid surfaces of SAC-39; the report counts those that are (`late_compiles`). Our star spheres take no light
  at all; a translated one takes the sun and the ambient colour (legacy EAWR-12574). The sky of a land map is not translated: its
  vertices are made for our own dome program. A limit follows from that: when a mod changes what `Skydome.fx` calculates, its land
  sky keeps our look. The installed copies all calculate the same. The galaxy map draws without the translator.
- **SAC-32:** Whether an object is drawn solid or blended is chosen once, at its upload. An effect may calculate its blend switch, but
  only from literals, values of the effect or the material, and the light scale's alpha. An effect that reads anything else there (the
  time, the light scale's colour, the owner's colour) is refused at the load, for every kind of object. The light scale's alpha is
  the one value there that may change later. That is safe because only the object's fade changes it, both passes of the effect are
  prepared at the load, and the renderer gives the object the pass that its switch asks for (SAC-33). Of the installed effect files
  (the stock game and 13 mod setups), 69 calculate the switch, all from that alpha: 68 only ask whether it is below 1.
- **SAC-33:** A translated object fades the way its effect files say. The original hands the fade to the effects as the light
  scale's alpha: hulls switch their blending on below 1, see-through and glowing effects multiply their own output by it, and the
  shield and heat effects and four glowing effects of mods do not read it and keep their strength. A translated object gets its opacity
  (FW-18, cloak, retreat) there, and the engine's own transparency stays off for it, so nothing counts twice. When the switch turns
  over, this object alone takes a second material with the effect's other pass, until it turns back; owner's colour, light and damage
  reach both. A blended hull keeps its depth writes, so it cuts off the glows and lights behind it, and it stays a solid
  part: it is drawn before everything see-through.

  Which solid part is drawn first decides what shows through: a far part does only where it was drawn before the near one. The
  original gives no order to follow. It draws the solid parts of all objects shader by shader, and within one shader it sorts them by a
  number that depends on where the program happened to put their geometry and textures in memory. Neither the distance nor the object
  decides, and the same scene can look different after a restart. **Our order, a known difference:** a fading object is drawn as one
  thing. Of two objects the farther one comes completely first, measured at the place of its first part, so it shows through the nearer
  one. Inside an object the parts follow each other as they are put together: the surfaces of the hull in the order of the model file,
  then what hangs on it. A part that moves or stands far out changes nothing, and it makes no difference whether our own shader or a
  translated effect draws a part. Two objects that pass through each other are still drawn one after the other. This holds for every
  object that fades as a whole: ships and units (fog of war, cloak, nebula, retreat), the objects of the galaxy map (distance), and the
  models of a text crawl. It costs time only while something fades.

  At zero the whole object is hidden, also what does not read the alpha. The second material is made with the asset, from a program prepared at the load, and
  the engine prepares its pipelines for that mesh on a hidden copy, with a skeleton for a skinned mesh (`second_materials` and
  `second_meshes` in the report). A mesh that is loaded later, because the graphics memory is full, gets its copy when it arrives.
  Fog of war and shadows reach both materials. An object at full strength does no extra work for the fade in a frame. Its asset
  keeps the second material and its pipelines in memory. Our own shaders fade by the engine's transparency (FW-19), with the same depth writes and the same order, also on an object that has both. The planets of a space map never fade; those of the galaxy map fade by distance and follow the same order.
- **SAC-40:** A translated plant bends in the wind as its effect file says. The original gives an effect one bend value for each placed
  model (W-02 to W-04 of [vegetation-effects.md](vegetation-effects.md)), and the effect uses the height of a vertex in its own mesh.
  The renderer calculates that value for each object from the same wind, clock and model box as our own tree shader.
  A plant that is not placed by a land map has no wind, and a shadow never bends (T-09). `Grass.fx` also
  reads the middle of its clump as a second texture coordinate. The upload takes it from the bone weights of the model file, where the
  original finds it (G-03). The first
  texture coordinate of such a vertex is stored times 4096, like that of the packed skin, and the effect divides it again.
- **SAC-36:** A translated effect sees a rigid part as the original does: its vertices and directions in the space of their own mesh, and
  the world matrix with the part's bone in it. Effects use this space directly, a tree for the height that bends (SAC-40) and a
  shield for its bright side. The shared upload stores the vertices in the rest pose of the model. So every translated program first
  takes them back by the rest pose of their bone, and the world matrix gets the bone in its present pose, also where the program builds
  that matrix from the engine's model matrix. The bone places the part (SAC-38), so a shield that a hand turns keeps its bright side. The few parts that keep a skeleton
  come posed to the same step: they stand in the right place, but the space of their mesh is then that of the rest pose. The two
  differ only while an animation moves that bone. A part with several bones is posed before the effect sees it (SAC-27).

### What the player sees the first time

Project design (owner, 2026-12-24): a slow first start is fine when the player sees what happens and that it happens once.

- **SAC-19:** A start with `gaps` does this work in ordinary frames between the startup picture and the setup screen's load. The window
  keeps drawing and answering: the effect files are read on a worker thread, and an effect is prepared on a thread of its own while the
  helper program translates; only the renderer's admission runs on the main thread, in steps that share 8 ms of a frame; a single step can
  take longer. With any other setting there is no such frame.
- **SAC-20:** A panel on the startup picture shows a count and a bar, once the work has lasted half a second and the translator runs
  or has run. A start with everything stored shows nothing. When the folder cannot be written the panel says that this happens at
  every start.
- **SAC-21:** Only the panel's button skips; Escape does so only while the button has the focus. A skip starts the game without
  the translated surfaces, as with `off`. The shaders translated so far are stored and the next start goes on
  from there. Closing the window ends the work the same way.

A start straight into a map (a developer option) does the same work inside its own load, without the panel.

An extra game window (the launcher's second to eighth) has a user data folder of its own, but reads and writes the result in the
first window's: the launcher names that folder with `--eawr-shader-store`. A mod is therefore prepared once for all windows. Two
windows may work at once: the shader store has a lock for writers; a window that finds it
taken uses its own translation without storing it. Nothing of it is in the extra window's folder, so removing that folder
leaves it whole. An extra window that starts before the first has finished prepares what is still missing itself.

Where it applies: skirmish, multiplayer and campaign battles in space, land scenes with their build pads and
attached models, the main menu battle, a battle's own space backdrop, and the unit viewer. The setup screen settles it once; menu battles and campaign
battles that run on its content reuse the result. Where it does not apply: the galaxy map, planet pictures and loading screen
planets, the land sky dome, and the small interface models (compass, waypoints, script highlights).

In both `gaps` and `all`, a mesh with moving bones whose effect does not pose its vertices is refused (SAC-27). Such a surface
stays undrawn when we have no shader of our own for it. A gap unit that first arrives during a battle reads its textures
on the main thread at that moment. That cost has not been measured.
