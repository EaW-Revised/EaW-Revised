# Live story engine (galactic campaigns)

The rules are in [the story walk](behaviour/walks/gc-story.md) (WST-*) and the session walk (WGS-07, WGS-140). This note
records what the engine runs today and the decisions it makes while rules are open.

## What runs

- **Loading (WGS-07, WST-01..08).** A campaign start loads, for each active player, the plot named by the campaign
  (`Rebel_Story_Name`, `Empire_Story_Name`, `Underworld_Story_Name`, routed by the GameConstants side names) in that order.
  The plot's sub-plots keep their active/suspended state, the preceding `Lua_Script` and the owning player. A missing plot
  or sub-plot file, an unknown event type or a repeated event name is reported in the loader's notes and never fails the start.
- **Evaluation (WST-10..28).** Events with prerequisites, perpetual events, branches (`RESET_BRANCH` to three levels,
  `DISABLE_BRANCH`, `DISABLE_STORY_EVENT`, `RESET_EVENT`), the flag table (`SET_FLAG`, `INCREMENT_FLAG`) and
  `STORY_ELEMENT` run inside the engine. `STORY_TRIGGER`, `STORY_ELAPSED` (WST-12 unpaused time), `STORY_FLAG` (WST-27) and
  `STORY_TECH_LEVEL` (WST-33; the assigned level of the owning player, including the levels set up before the first service)
  are evaluated. The story is serviced once per galaxy step after the hosted AI work, before the frame timer advances.
- **Rewards (part 2, WST-40/41/64).** The engine queues every non-graph reward; the session applies the queue once per galaxy
  step, after the story service and inside the tick executor (never from inside a notice, the world is mid-service then). A
  reward can notify the engine again (a tech change), so the queue is drained until empty (64 rounds per step at most). Each
  record on `GameTick::story_triggers` carries its `outcome`: `applied`, `applied by the engine`, or `refused: <reason>`; a
  refusal is also published once per reward type and reason as an `EAWR-STORY-0001` diagnostic. The applied rewards are
  `src/campaign/story_rewards_live.cpp`:
  - `SPAWN_HERO`, `UNIQUE_UNIT` (type, planet, count, default 1): units created for the owning player through the due-hero
    placement path (`place_due_hero`, the original-type builder of the hero returns).
    The first instance of the named planet is the anchor. If that planet is absent, the anchor is the first planet the
    player holds in ascending planet ID order (WST-U15, **interim**, order unverified). An event that names no planet
    is refused because a plot trigger carries no object.
    The unit goes to the anchor if the player keeps it, otherwise to the nearest planet the player keeps. The player
    must own the planet now and also be its target owner when a control record exists. If no planet qualifies, the
    reward is refused.
    The station owner occupies the orbit regardless of fleets. Without a station, the first fleet in orbit order decides
    (fleets that skip combat count only if all fleets skip combat). If another player occupies the chosen orbit, the unit
    moves to the planet nearest the original anchor that the player keeps and whose orbit is empty or occupied by that
    player. If none qualifies, the unit stays at the contested planet. Both searches use squared distance and break ties
    in favor of the planet created last.
    Heroes of an AI owner reach its free store, and the human's 1.5 s flash is presentation: both are seams.
  - `BUILDABLE_UNIT` (unlock type, lock type): the unlock removes the build lock and lists the type as unlocked, then the lock is
    listed; an absent or unresolved type skips its half. Then, for the faction named by `Good_Side_Name` only, the post-check:
    when no affiliated, initially locked, slicer-unlockable type at or below the current level is left off the unlocked list,
    the level goes up by one (unlocks run). The "at or below" boundary follows the walk text; the level-assignment unlock pass
    uses a strict boundary (WGEP-147). `LOCK_UNIT` lists the lock only.
  - `SET_TECH_LEVEL` (faction, level): the maximum rises first when needed, then the level is set with its notices (the story
    sees the new level, so tech events follow in the same step). `SET_MAX_TECH_LEVEL` sets the maximum alone and is refused
    below the current level (unverified). The faction names the first active player of that faction.
  - Supported tech level, a project decision (legacy EAWR-10793): 5, or the highest level the agreed setup gives any player where that is
    more. Either tech reward and the console `tech` cheat are declined past it, never ending the session. A script's
    `Set_Tech_Level` is held at the player's maximum instead (legacy EAWR-13530). The original only asserts 0..5 (debug build) and
    clamps a level to the player's maximum. The cheat leaves a lower maximum as it is and clamps to it (WGEP-42); only the story reward raises it.
  - `CREDITS` (amount): a windfall with multiplier one. The amount is read as a float, so a fraction is paid (LSA-48).
  - `GIVE_BLACK_MARKET` (item name, WGEP-139): the first registered black-market item of that name joins the owning player's
    unlock list, deduplicated. It debits nothing, queues no production, despawns no buyer and sends no purchase feedback; the
    next market preparation shows the item as owned. An unregistered name, an unknown player or an open native barrier declines.
  - `PLANET_FACTION` (planet, faction; both required, WST-42) does nothing if the owner already belongs to that faction.
    Otherwise the named planet's structures and starbase are cleared, its previous
    owner's forces are sent away (the destroy-for-non-local-owner half is unverified, WST-U19), its political modifiers are
    removed and it goes to the faction's active player at full control. Planet and faction are read from the plot, so any
    planet the galaxy has takes part (the Remake corner "Dummy" planets are ordinary planets to this reward). An unknown
    planet, a faction with no active player or an empty planet parameter is refused with its reason.
  - `REVEAL_PLANET` (planet, flag; WGUI-130): sets or clears the local player's discovery of the planet (a reveal refreshes
    that record's intelligence) and records the same value as the planet's story reveal override, which the AI's planet
    usability reads (WGA-127). `SET_PLANET_RESTRICTED` (planet, on/off; WST-42): sets the planet's access restriction, kept
    until the reward runs again. Only the AI reads it so far; fleets are not bounced yet (WGM-31). Its third parameter
    (restrict all abilities) is not applied and is noted.
  - `REVEAL_ALL_PLANETS` (no parameter; WST-42): `REVEAL_PLANET` with flag 1 for every planet. Both rewards discover for the
    solo player, or in multiplayer for every human seat's player. The original marks the local player's map (debug build);
    that every machine runs every faction's plot, so that each human gets the reveal, is inferred and not read.
  - `DISABLE_BUILDABLE` / `ENABLE_BUILDABLE` (type; WST-40): the type joins or leaves the plot owner's disabled list, which
    is saved and apart from the lock lists. A disabled type stays in the build menu greyed, a new order of it (human or AI) is
    refused, and entries already queued run on. In the original only the command bar and the AI plans' production weighting
    read that list (debug build).
  - `ENABLE_INVASION` (planet, on/off, default on; WST-42): while invasion of a planet is disabled, a human's landing order on it is
    refused without a message unless the planet is that player's or an ally's. Landings of the AI, of scripts and rewards, and
    those on a fleet's arrival aren't asked.
  - `INVADE_PLANET` (planet, company type; WST-43): the first allied transport in the planet's orbit that represents the
    company and carries a combat passenger gets the local player's invasion order. An armed `STORY_DEPLOY` mission takes it
    over (WST-118); otherwise the transport joins the invasion queue and the next step fights or lands it. Nothing happens at
    an allied planet or without such a transport; the invasion autosave is not hosted.
  Every applied reward is a journaled native effect (kind 12 for tech, 19 for locks, 20 for spawns, credits, planet gifts,
  planet reveal, restriction or invasion switch, and invasions), so a recording
  reconstructs it without the engine; a step that replays the journal applies nothing itself.
- **Setup binds the plots' units.** A unit type a plot creates (`SPAWN_HERO`, `UNIQUE_UNIT`) joins the creation inputs of the live
  setup with what it needs (company members, transport, additional creation), so any plot can place it later
  (`prepare_live_starting_forces`, from `story_unit_names`). A type with an unbound dependency stays out and its reward is
  declined by name. A type that only a plot creates may carry a political-protection source (Tarkin does): it is placed, but the
  protection lifecycle (legacy EAWR-2359) is not implemented, so the ability does not act yet; a type a campaign *starts with* keeps the
  setup refusal. Binding a unit with the slicer ability (the Rebel droids) turns the theft list on: a slicer-unlockable type
  without an authored `Slice_Cost_Credits` (some Underworld star bases) has no theft price and stays out of the list (unverified).
- **`DESTROY_OBJECT` (WST-40).** (type) kills the first live object of the type (lowest identity) with what it carries, as the
  original's damage kill does: it counts as a loss with no attacker, a named hero is scheduled to respawn (WGM-78..80) and a
  leader's death is checked for victory, and the plots get `STORY_DEFEAT_HERO` and `STORY_TACTICAL_DESTROY` but no
  `STORY_DESTROY`, which only battle losses send (WST-34). A transport left empty is removed without a death.
- **`SABOTAGE_STRUCTURE` (WST-42, WGCH-30).** (planet, structure) sabotages the first such ground special structure on the
  planet (debug build: only that list is searched): it is removed, `STORY_GALACTIC_SABOTAGE` is sent and the planet's
  sabotage history counts it, which raises the next player's price. Nobody pays. The sabotage voice line, which the live
  ability plays for the acting player, is not played here. Both rewards are journaled (story journal op 18).
- **`REMOVE_UNIT`.** The first live object of the type (lowest identity; every one with parameter 2) is despawned with what it
  carries, and a transport or team left empty goes with it (WST-40, WST-119). Cancelling a scheduled respawn of the type is not
  wired: with no live object the reward is declined by name.
- **Campaign victory (WST-45).** A galactic plot's `VICTORY` and `ENABLE_VICTORY` act on the campaign's victory monitor (WGS-172..174):
  a hold adds or removes one wait, a forced victory clears every wait and ends the campaign for the named faction after 7 seconds, or
  1 with suppressed text. The plots hear the winner's `STORY_VICTORY`. A replay applies the reward at the same place in the story
  pass, so it needs no journal entry. An empty parameter or an unknown faction is declined.
- **Ability locks (WST-41).** `NEW_POWER_FOR_ALL` and `REMOVE_POWER_FROM_ALL` (type, ability) unlock or lock that named
  ability for the plot's owner. The engine keeps the list in its saved state, and each battle takes it when it is created.
  A battle's own plot changes the running battle from the tick it fires, live units included.
  Seams: galaxy-map abilities (income bonus, stealth, slicer) and a type's command-bonus and retreat-prevention abilities are
  not affected yet. A battle plot's locks return to the campaign's list with its flags when the battle ends (the original keeps
  the list on the player; no reset between modes was found in the debug build, inferred).
- **Retreat (WST-43).** `DISABLE_RETREAT` (faction, flag) from a galactic plot keeps that faction's player on a saved list;
  the battle takes the list when it is created and refuses that player's retreat (the in-battle countdown; the pending-battle
  prompt is not asked, as in the original's retreat coordinators). Every campaign battle that loads, in space or on land, first
  empties the list, as the original does; then the plots hear the battle start (`STORY_SPACE_TACTICAL`), and a block they set on
  that holds in it. A battle's own plot changes only that battle; the original's list keeps the change until the next battle
  loads, but nothing outside a battle reads it.
- **Reinforcement and fog switches (WST-42, WST-43).** `DISABLE_REINFORCEMENTS` (flag, optional faction) and `ENABLE_FOW` (flag)
  from a galactic or a battle plot stay in the saved story state until a plot changes them, as in the original. Every battle
  created meanwhile starts with its players' blocks, and a space battle with the fog switch as it stands; a land battle that
  loads turns the fog on again, and so does a player's load from the menu: the original keeps the fog switch out of its save. A
  load by a running game that has the fog off keeps it off. A battle's own plot also changes its running battle, and hands both back when the battle ends.
  Seam: the fog switch does not change what the galaxy map itself shows.
- **Story pause (WST-49).** `PAUSE_GALACTIC` adds one level to the galaxy's pause counter and `UNPAUSE_GALACTIC` removes one, as
  the original counts them. An unpause never takes a pending battle's or an open battle summary's level. A plot's levels
  alone leave the pause button dim and the Game Paused banner hidden (HCB-73). A separate player pause still shows both.
  The viewer tracks plot levels during play. After loading, it treats an unattributed pause as the player's.
  The original ignores a pause press during a plot hold. Here the play control still acts on the stopped clock and can
  release a plot pause. This keeps a way to resume in multiplayer, where a plot waiting for a movie receives no movie end.
- **Camera (WST-76, WST-142).** `POSITION_CAMERA` (object, x,y,z offset), `SELECT_PLANET` (planet), `ZOOM_OUT` and `ZOOM_IN`
  are local screen requests, never saved or hashed, for the plot owner's seat, or the local screen when no human holds that seat.
  The viewer moves the galaxy camera (only x and y of the offset), selects the planet through the ordinary selection, zooms out,
  or zooms in on the selected planet. An empty `POSITION_CAMERA` object uses the event's `Reward_Position` (the origin without
  one). Not handled: objects that are no planet, `SCROLL_CAMERA`.
- **Fleet combining (WST-142).** `ENABLE_FLEET_COMBINE` is a request to the plot owner's HUD, like `LOCK_CONTROLS`: while it is
  off, the HUD refuses the owner's fleet merges, its ground forces' lift-off into their planet's orbit and its landings on
  planets it owns.
- **Planet-selection lock (WST-147).** `LOCK_PLANET_SELECTION` is a request to the plot owner's HUD: while it holds, the
  viewer's selection lock keeps the human from selecting planets (map, radar, summaries, hero buttons, next/previous own
  planet), while drags, landings and ability drops go on.
- **Tutorial player (WST-146).** `TUTORIAL_PLAYER` marks a galaxy player (saved, journaled): its galactic and battle
  queue items take 5 s, and the local tutorial player gets no auto-resolve choice, no sandbox objectives and no time
  buttons.
- **Forced ability slot (WST-145).** `SHOW_SPECIAL_SLOT` is a request to the plot owner's HUD: the planet's display shows
  the named ability slot at rest and during any drag until a plot clears it.
- **Forced respawn (WST-143).** `FORCE_RESPAWN` makes every queued return of the hero type due now; the campaign's return
  service brings the hero back at its next pass. It changes the return queue in a replay too.
- **Not applied, declined by name.** `SET_HEALTH`,
  `CHANGE_OWNER`, `STATISTIC_CHANGE`, the
  victory movie, other camera, dialog and sound rewards, `ENABLE_GALACTIC_REVEAL`, `SET_PLANET_VISIBILITY_LEVEL` and every other type outside the list above: the record is published
  with `refused: this reward type has no live owner yet`.
- **Waiting rewards.** A step without a story service (a battle holds the galaxy, or returns) leaves the rewards and script calls of
  its triggers to the next service. A save taken then keeps them, with their order (`story::Waiting`), as a tail of the campaign owner
  blob that is absent when nothing waits; the digest does not cover it.
- **State.** The triggered state, the clocks and the flag table are saved in the campaign owner blob and are part of the session
  digest (see [checkpoint format](checkpoint-format.md)). Sessions without plots hash as before.

## Event order (WST-99..101)

Every ordered walk follows the original's table order (WST-99..101, settling WST-U01): events of one type inside a sub-plot,
the inactivity and flag polls, dependants of an event, members of a branch, and the sub-plots of a story (one table for every
player's sub-plots, keyed by file name as written). `src/sim/galactic/story_order.cpp` computes the walk from the names; the
engine keeps its definitions and saved state in document order and visits them in walk order, so the checkpoint layout does not
change. `story::event_order` in `include/eawr/sim/galactic/story_engine.hpp` names the rule; `EventOrder::document` is the
earlier interim order.

## Story speech (WST-108..111)

The original plays speech on its real-time loop and tells the story when a line ends; a lockstep game needs that moment
to be an agreed tick. So the story keeps its own lines and the presentation reports their end as an order.

- **Queue.** `Engine::queue_speech` appends a line (an id, the owner whose reward queued it, the name as the speech table
  writes it) when the speech table holds the name; `kill_speech` takes every line and counts the kill; `finish_speech` takes
  the front line when it has the reported id. The table comes from `Data/XML/SpeechEvents.xml`
  (`campaign::load_speech_event_names`), loaded when a campaign installs plots. The queue (`State::speech`) is an ordinary
  field of the saved story state and of its digest (campaign owner format 8, digest domain `eawr-story-engine-v2`).
- **Rewards.** The session applies `SPEECH` and `MULTIMEDIA` before the replay check, because the queue is story state.
  A named speech kills first: each killed line sends `STORY_SPEECH_DONE` and the rewards it triggers are applied at once
  (a nested drain, at most eight kills deep), and only then is the new line queued. `MULTIMEDIA` sends its screen text as
  the `SCREEN_TEXT` request (not in a replay). An unknown speech name and the command-bar movie (parameter 9, no presenter
  yet) are reported once as story notes.
- **Completion.** `StorySpeechDone{line}` (session opcode 64) comes from a human seat's presentation. At its tick
  the line leaves the queue if it is still the front one; its `STORY_SPEECH_DONE` goes to every plot (the string evaluator
  of `STORY_CLICK_GUI`), and the owner's HUD drops the `TEXT_SPEECH_<name>` text. Anything else is stale and changes nothing.
- **Presentation.** `LiveGameSession::story_speech()` publishes the queue after each step. The viewer's galactic audio queues
  new lines in its speech FIFO with their ids, stops all speech when the kill count changes, and reports each story line that
  finishes, cannot start or has no speech event; a viewer without audio reports each line at once, except while paused.
  The headless tool reports the front line at each sample boundary.

## Full-screen movies (WST-39, WST-73)

`START_MOVIE` works like a speech line. The session stores the reward's trigger number in the story state (`Engine::start_movie`,
`State::movie`), asks the presentation for the movie, and the end comes back as `StoryMovieDone{movie}` (session opcode 71): at its
tick `STORY_MOVIE_DONE` goes to every plot if the story still waits for that movie. The request says whether the movie holds the
galaxy; one that the triggers of a movie's end started does not. `LiveGameSession` does the holding and, for a host that plays no
movies, reports the end itself for the next step. A game without a human seat ends its movies in `GameSession`.

## Story missions (WST-45, WST-50, WST-51, WST-55, WST-115, WST-116)

- **Mission plots.** A campaign start loads every story mission its plots link to (`LINK_TACTICAL` parameter 7) and every
  corruption mission's tactical plot (`campaign::load_story_missions`), by upper-cased file name, and hands them to the
  session (`GameSession::set_story_missions`). The session keeps the configuration the galactic plots were installed with,
  so a mission's engine uses the same faction, planet and speech tables.
- **Land missions are played as won (WST-116, deviation).** A `LINK_TACTICAL` whose layer is not `SPACE`, and a human's land
  corruption mission on the timed route (the world's ability story hook reports it), runs the mission's plot in a short-lived
  engine: the flag table is copied in; the winning side is the story owner's side of the mission (the defender, parameter 5,
  when the plot owner's faction defends, otherwise the attacker, parameter 3); every event whose reward is `VICTORY` for
  that side is forced (`Engine::force_trigger`), `STORY_VICTORY` for that side is sent, and the flags come back to the galactic engine
  (`Engine::set_flag`). The skipped battle-end screen closes at the next story service (WST-114). Only story state changes,
  so a replay does the same.
- **Space story battles (WST-50).** A `LINK_TACTICAL` to `SPACE` asks for one story battle (the original's single pending
  battle: a second request while one is pending is refused). The next step's conflict tail builds it through the space
  entry and queues it where every other admission is queued, so a replay queues the recorded battle on the same tick. With
  persistence on (parameter 8) the attacker's fleet at the planet enters as it would on arrival, and a side without a human
  brings only what the mission map places; the map, the plot and the remaining options come from the reward (the options
  ride the conflict's `linked_mission_options`). The battle is forced tactical, and it takes the place of an ordinary battle
  at its planet that nothing has entered yet. A solo story campaign prepares the maps of its space story battles with the
  campaign, beside the space corruption missions' maps.
- **The battle side (WST-45, WST-55).** A battle with a mission plot (a story battle or a corruption mission) in a solo game
  carries a story (the battle setup's `story` marker, replay tag 23). When its child is made the session builds the
  mission's plot for the local player with a copy of the flag table, and the child's script engine runs it each battle tick
  (`StoryBattleRuntime`): the plot's first service is on the battle's first tick (WST-11), whose script service starts
  its Lua script (`Base_Definitions`, then `main`); the trigger calls of that tick (its service's, then those of its
  `Story_Event` notices) and an Escape wait for the second tick and follow the script's first pump there, which is tested
  and stamped at mode time 0 like the original's first pump,
  `Story_Event` and the plot API reach the plot in the scripts' command order, the triggered events call the script's
  `Story_Event_Trigger`, and the decided battle sends `STORY_VICTORY` for the winner's faction. The script itself is paced
  like any engine-serviced script (L-29, WST-54): its threads run only on a pump, which comes when it has a numeric
  `ServiceRate` (0.2 s in the story library) and either no numeric `LastService` (its first service) or the battle's
  elapsed seconds minus `LastService` strictly greater than the rate. Its `Story_Event_Trigger` and `Story_Handle_Esc`
  calls still arrive in every tick. In one battle tick the calls the battle's events asked for since the last service and
  Escape come first, then the pump, then the plot's own service and the calls it asks for.
  - The original checks the elapsed events before the pump (WST-11), but an elapsed clock there starts at the event's
    first check (WST-12), one service after ours, which starts when the event becomes active. So a trigger they fire
    reaches the same pump in both. The mission's Begin event (`STORY_ELAPSED` 0) fires on the battle's first tick, as in the
    original's mode frame 1; its call arrives after the first pump has entered the state machine's first state, and the
    Begin state starts with the next pump, on frame 6 as in the original.
  - Retail, M09 Carida: the Begin state's spawns appear at frames 6 and 7, after the Empire AI's first sweep proposals at
    frames 0 to 5.
  - Our elapsed clock starting at activation is a known difference for the galactic plots too (one service early);
    changing it changes the saved event state.

  Of the plot's rewards, `VICTORY`, `ENABLE_VICTORY` and `DISABLE_RETREAT` become story commands on the battle world (the victory waits of WGS-18/32
  and the story-forced victory of WGS-130, and the tutorial's retreat refusal), the text, speech and objective rewards go to
  the battle presentation (`verb_story_presentation`; `ENABLE_OBJECTIVE_DISPLAY` too). An ordinary battle runs the battle objectives
  plot the same way without being a story battle (WGT-31). The speech lines join the battle's own speech queue, which the
  battle's audio plays and reports line by line (`StoryBattleSpeechDone`, WST-121); Escape during the battle's story
  cinematic reaches the script's `Story_Handle_Esc` (`StoryEscape`, WST-122). The plot's state is saved with the child's
  script engine.
- **Players and map objects (WST-120).** A story battle has every campaign player in it, each playable faction's player
  with its own relations, and keeps the mission map's objects of every faction with a player, so a mission script finds the
  Rebel fleet of the Underworld's Kuat mission. The missions' Lua calls that change the battle (`Stop`, `Hyperspace_Away`,
  `Force_Ability_Recharge`, `Make_Ally` / `Make_Enemy`) are the tactical rules TL-21..24, and `Reinforce_Unit` (TL-20) is
  hosted in a story battle; `Make_Ally` and `Make_Enemy` keep the stance as a team change of the story battle.
- **Story battles in the viewer.** A campaign battle's feed carries the battle scripts' letterbox, story camera and fade,
  control lock and presentation calls as a skirmish battle's does, so a story mission's cinematic plays. The text and
  objective rewards become the same objective and screen-text events the galactic HUD reads (objectives numbered by a
  battle-local objective list), drawn by a battle overlay (`BattleStoryText`, the same objective panel as the galactic one, WGP-209..212).
- **What the battle host gives story scripts.** The map's hint objects (BHR-01, battle-hint-radar-lua.md), where
  `Teleport_And_Face` to a marker goes to its point and takes its facing; the
  passengers the battle's transports carry (a hero company's member such as Tyber Zann), whose parent object is their
  transport; script creations of units for a player without an economy account (a neutral or background player), issued in
  the name the object's own orders use (SSU-08); the object types the story's script names, which join that battle's unit tables; and,
  as the original's `Find_Object_Type` searches the whole type table, every declared space-creatable type, which a solo
  campaign loads after everything else and each story battle adds as lookup-only types, so a name the script or a mod
  builds at run time is found. The list is our cut of the table, not a retail rule (`campaign::story_lookup_candidates`):
  squadrons, and types with a space model and a body (a positive tactical health or speed); markers, projectiles,
  particles and ground-only types stay not found. The campaign's maps share one set of tables, so a type a campaign map
  places is loaded for the lookups only when the tables hold it as a unit anyway (a damageable prop, say); then a story
  battle on another map finds it, and its own map keeps it as its placed object. A story battle's replay loads the same list.
  `FogOfWar.Reveal` and its `Undo_Reveal` hold and release a circle of fog cells for the player (V-25, space-visibility.md);
  `Select_Object` is checked and noted but has no effect yet; `Enable_As_Actor` finds a computer side's battle AI always
  kept, notes that it creates none for another player with an AI player type, and refuses a player without a type (TL-27,
  foc-tactical-ai.md); `Cancel_Fast_Forward` and
  `Mark_Parent_Mode_Object_For_Death` have nothing to act on in a battle.
- **The end of a story battle (WST-51, WST-62, WST-114).** The plot's flags come back to the one flag table; a mission the
  local player did not win sends `STORY_MISSION_LOST` with the plot's name to the galactic plots; a linked battle, whose
  battle-end screen is skipped, closes it at the next story service, after that service's flag poll.

## Seams

- **Land and tactical events and rewards** (`STORY_LAND_TACTICAL`, `STORY_LAND_ON`, `STORY_DEPLOY`,
  `LINK_TACTICAL`, `SET_TACTICAL_MAP` and the other tactical kinds) are parsed and refused with "not available until land
  battles": they are listed in `Engine::unavailable()`, never fire, and a triggered `LINK_TACTICAL` carries the refusal.
- **A faction's force is gone (WST-39).** `STORY_CHECK_DESTROYED` runs in a battle's own plot only: after each story service
  the battle answers `Engine::service_destroyed`, which asks for every active event whether the named faction has anything
  left that counts (`VictoryRules::story_counted_types`). The event keeps no state of its own. A space battle has no base
  structures and no indigenous spawners, so those two kinds fire at the first service; land battles do not run their plots
  yet. In a galactic plot the event stays listed in `Engine::unavailable()`.
- **Counting evaluators (batch 1).** `STORY_WIN_BATTLES`, `STORY_LOSE_BATTLES`, `STORY_CONQUER`, `STORY_CONQUER_COUNT`,
  `STORY_DESTROY` and `STORY_DESTROY_BASE` run from the typed notices (WST-32/34/35). Their running counts are sparse
  `State::counters` rows, kept only until the event fires or resets; they are an ordinary field of the saved story state and
  its digest (campaign owner format 8). The owner filters are
  relative to the sub-plot's owner through `Config::relations`. Open points are WST-U16. One seam remains: the fleet-content filter of the battle events needs per-side ship classes the session does not supply, so an event that
  lists classes is refused with one diagnostic and never matches.
- **Galactic destroy notices (WST-34).** A battle loss reaches the plots as `STORY_DESTROY` (type and original type, at its
  planet) and, for a named or generic hero or a type that is selectable in the galaxy, then as `STORY_TACTICAL_DESTROY`
  (type and original type, no planet). Respawn chains of mods start on the second. A story battle's own plot
  (`Config::tactical_plot`) does not run it yet. What is not announced is listed under WST-34 in the walk.
- **Arrival evaluators (batch 2, part A).** `STORY_ENTER` and `STORY_FLEET_BOUNCED` run from the orbit link and bounce
  notices (`GalacticSession::set_fleet_story_handler`). The galaxy collects them in its serial commits, so the order is the same on
  every worker count, and hands them over at the end of the movement service, before a construction notice and at the end of the
  step (`deliver_orbit_links`). A fleet's
  contents are the types the members represent plus everything inside the members (WST-117). A bounce is announced when the movement access table
  (WGM-20/31) refuses the final destination; the story's own planet-entry restriction (WST-52) is not wired into that table yet,
  so a story-restricted planet does not bounce a fleet. An event that lists an orbit-type list (parameter 4) or
  the raid flag (parameter 7) needs data the session does not supply: it is refused with one diagnostic and never matches.
  Every orbit link is announced (WST-31): arrivals, planets passed on a path, rechecks and relinks, and creations. The links of
  the starting forces are derived from the setup and told before the first story service.
- **Links raised by a reward (WST-20, WST-31).** The original runs a reward inside its event; ours applies the queued rewards
  later, when the event has already woken its dependants and armed itself again. So a unit reward keeps the links it raises
  (`keep_reward_links`, under the trigger's sequence number), and the session tells them while that reward runs
  (`Engine::begin_reward` / `end_reward`): an event that came alive after the trigger does not hear them, and what they trigger
  runs before the next reward. The story journal records which links belong to a reward (operation 19), because a replay repeats
  the world effects of a step's rewards before the story runs.
  Each queued reward and each wake has a place in the original's order (the enclosing reward's place and a number), so a reward
  that waits past the depth limit still tells its notices as if it ran inside its event.
- **Other notices raised by a reward (WST-20).** The same holds for every notice a reward raises while it runs: a tech level, an
  owner change, a killed object, a sabotaged structure, a killed speech line. `Engine` tests it in one place (`eligible`), so a
  new notice needs nothing of its own. Such a reward is followed in the journal by operation 20, which says how many entries
  before it are the reward's; a replay holds the notices of those entries until the story reaches the reward, and its first story
  service tells the tech levels from before them. `INVADE_PLANET` is
  the exception (`reward_tells_at_once`): the original only queues that order, so the events its own event wakes hear the landing.
  Whether a plot takes that landing over depends on what the step's earlier rewards woke, and a replay queues the invasion before its
  story has reached them. So operation 7 records the answer, and operation 20 holds the landing for its reward like any other notice.
- **Destroyed planets (WST-31).** `STORY_PLANET_DESTROYED` runs from the notice a planet's ruin sends (WGCH-140: the ability, and a
  battle result that carries the planet's destruction), once per planet and to every side's plots, before the ruin's cleanup. Only
  the planet list (parameter 1, empty for any) is tested; the other `STORY_ENTER` parameters describe a fleet, there is none, and
  they are not read.
- **Landings (WST-118).** Every landing order (`LandFleet`, the units `LandUnits` names) asks the plots before anything
  lands (`GalacticSession::set_landing_story_handler`, `Engine::landing_blocked`): an armed `STORY_DEPLOY` or `STORY_LAND_ON`
  whose reward is `LINK_TACTICAL` takes the landing over, and then nothing lands and no invasion starts. The transports are
  reported as landed (`STORY_LAND_ON`, `STORY_DEPLOY` per hero), so the event fires and its `LINK_TACTICAL` starts the
  mission; a land mission is played as won (WST-116). A landing on a planet such an event names, without the hero it
  waits for, raises `STORY_INVASION_BOUNCED` and lands nothing. Generic heroes are not counted for `STORY_DEPLOY` (WST-U12).
- **Hero defeats (batch 3, part 2).** `STORY_DEFEAT_HERO` rides the battle loss notice of batch 2 part B: when the lost object's
  original type is a named hero (the same hero set as `STORY_MOVE`), the campaign layer sends a hero-defeat notice after the
  `STORY_DESTROY` ones, so the same loss also counts as a destroy. The type list (parameter 1) counts down from its entry of
  the count list (parameter 2, a short list leaves the rest at one); the owner filter (parameter 3) is relative to the plot's
  owner and applied to the defeated hero's owner; there is no planet list. Only battle results announce; a hero removed by an
  ability, a planet ruin or a script (the saved hero-return queue path) does not, and capture is not a defeat
  (`STORY_CAPTURE_HERO` has no notice): WST-U18.
- **Hero moves (batch 3, part 1).** `STORY_MOVE` rides the same arrival: after the arrival's `STORY_ENTER` notice the campaign
  layer sends one move notice per hero in the fleet or its transports, in ascending type id, so the order stays worker-count
  independent. A hero is a type with `Is_Named_Hero` (the set is built from the plan's type bindings and rebuilt on load, never saved);
  a generic hero (`Is_Generic_Hero`) is not counted yet because the galactic type table does not carry that flag and adding
  it would move the content identity (WST-U12). The hero list (parameter 1) and the planet list (parameter 2) must both match, and an
  event that leaves either list empty never fires (WST-31); there is no owner filter, so an enemy hero's move fires the
  event too. Two instances of one hero type in a fleet send one notice (the contents are a sorted unique set of original types: per type versus per unit is unverified, WST-U12); heroes are matched by authored type
  name. `STORY_DEPLOY` shares the evaluator.
- **Hero actions that land (WGCH-134).** A successful spy, credit siphon, corruption removal or neutralization reports the hero's
  landing to every plot, whoever acts: `STORY_LAND_ON` without a fleet, so the event's owner filter and required types are not
  read, then `STORY_DEPLOY` with the hero's type (`GameSession::Impl::story_hero_landed`). Planting corruption on the direct
  route does the same. A corruption choice that is a battle mission in the original reports no landing, also when ours plays it
  on the timed route. Sabotage and hacking report it for a computer player only; a human's paid menu route does not, as in the
  original. Computer players only open those two menus in this build and never carry them out, so a campaign does not reach
  these two landings yet.
- **Construction and loss evaluators (batch 2, part B).** `STORY_CONSTRUCT` and `STORY_CONSTRUCT_LEVEL` run from the
  production service: a completed build other than a technology is collected during the ordered commit and handed over after
  it, sorted by (planet, build, kind) (`set_construct_story_handler`); a starbase also sends its base level. A script's
  `Spawn_Unit` is told as its commit applies it, and so are a returning hero and the units of the AI's magic plans. A unit reward keeps the constructions of its units in the same list as their
  orbit links, each after its unit's link, and tells them while it runs (as under "Links raised by a reward"). An additional
  creation links and is told after the construction it follows. The starting forces are told before the first story service with
  their links (`starting_creation_notices`): the campaign plan's records are walked again in the order they were placed, so a base
  that a later record replaced and a structure that a base cleared are told too. A type becomes what the creation dispatcher
  makes of it (CGS-09), so a base clears neither a ground structure that also has the orbital behaviour nor a structure that a
  squadron holds. The planet is still neutral then; the multiplayer
  campaign heroes follow at planets that have their owners (WGS-14). Whether a hero was created is decided again at its own turn;
  all that a created hero's record made is told, also what a later hero cleared. When the object budget cut the start off, the
  walk ends at the first record that was left out (`first_omitted_start_record` in the setup), so bases and structures listed
  after the cut are not told. Nothing else of this is saved: a load or a replay walks the same plan. `STORY_DESTROY`
  runs from the battle-loss commit (tactical return and auto-resolve): each lost object is announced after the commit in
  ascending object id, once for its type and once more for the original type when they differ
  (`set_loss_story_handler`). The world hooks are installed only when a loaded plot holds one of these events, so other games
  pay nothing and publish no notice. Seams: a `STORY_CONSTRUCT_LEVEL` that names a ground base is listed the same way (only a starbase completion sends a level); tactical build-pad construction is not announced (M4); losses outside a battle result
  (abilities, planet ruins, script despawns) are not announced: WST-U18.
- **Lost starbases and credits (WST-33/34).** The story service compares the galaxy with what it was when the step began
  (`GameSession::Impl::story_step_changes`), so every cause counts and nothing is saved for it; games whose plots hold neither
  event compare nothing. A starbase whose level fell from positive to zero raises `STORY_DESTROY_BASE` for every plot with the
  owner it had; an event that names a ground base is listed as "cannot fire". A player whose balance changed, or took an
  addition the credit cap swallowed (WGEP-126), raises `STORY_ACCUMULATE` for that player's plots with the whole balance
  without its fraction, compared like a flag (WST-27). Each reward that changed the world is compared again before it ends, so its
  payment or lost starbase is told inside the reward (WST-20). The events armed then hear it. Those its own event wakes do not.
  A planet transfer reports the old owner's starbase loss before `STORY_CONQUER` and `STORY_CONQUER_COUNT` (WST-32/42,
  WGEP-53). Control checks whether the starting owner's station is still there. A replacement belonging to the new owner
  does not hide the loss. Consuming the starting station once also prevents a second transfer in the step from repeating it.
  Older recordings and saves list the transferred planet among the losses in round zero of that step's `story_changes`
  entry. Before control runs, replay leaves those planets to that entry alone. Their plots hear the loss once after the
  ownership notices, including listeners armed by conquest. Other transfers keep the early notice. This works with or
  without recorded writers and uses the existing save format.
  A direct reward runs after the control service, so its ownership notices wait for its own comparison. The reward notice entry identifies those
  transfers on replay. A first capture through either planet reward pays after the count. Its credit entry inside the notice
  group distinguishes the payment from a later reward. The confirmed call order in the original is loss, departure of
  forces, ownership change, conquest, count, bonus and balance. It finishes each planet before the next script call.
  The ordered script commit follows that order for each planet. Count listeners see the new owner and the cap
  for that planet before its payment. Later gifts and cash grants are still pending. A listener can arm an event
  for the next planet. Its queued rewards run at the ordinary story service after the script, so the remaining
  calls keep their order. Two single-planet rewards triggered together each finish before the next reward runs.
  Playback uses the [recorded departure and site order](galactic-replay-format.md) and the account at each notice.
  Older site-first batches retain their end-of-batch notices and payments. Unmarked transfers remain silent.
  The comparisons use native effect kind 27 to repeat the notices at the same moment, including in the
  recording's last step. A credit-cap cut after a planet loss sends no notice (WGEP-126). Starting credits are silent, and
  several changes in one reward or in the rest of the step report only the final balance for that group (WST-U18).
- **Corruption, black market and sabotage (WST-111..113).** `STORY_CORRUPTION_CHANGED` and the corruption missions'
  complete and failed events are evaluated from the corruption owner's notices. `STORY_GENERIC`, `STORY_BUY_BLACK_MARKET` and
  `STORY_GALACTIC_SABOTAGE` use the click evaluator; the world's ability story hook (`set_ability_story_handler`, installed
  only when a plot holds one of them, `STORY_LAND_ON` or `STORY_DEPLOY`) tells a human player's black-market and sabotage menus opening, a human player's
  purchase (named through `set_story_market_items`), a structure sabotaged by a human or a story reward and any player's hero neutralization
  (WGCH-134, in the step that removes the hunter: `STORY_LAND_ON` without a fleet, `STORY_DEPLOY` with the hunter's type, then
  `hero_neutralized`). `battle_end_closed` (WST-114) has no
  emitter until story missions have their battle-end screen.
- **Space battle plots (WST-35).** In a single-player campaign (WST-50), a space battle that is fought tactically raises `STORY_SPACE_TACTICAL` with its planet;
  each matching event's plot file (parameter 1) loads into the battle's story for the event's owner, and is dropped when the
  battle ends. An auto-resolved battle starts no tactical mode and raises nothing (the original raises it from the space
  mode's start, debug build). `STORY_LAND_TACTICAL` is still not evaluated.
- **Planet selection (WST-38).** A human seat selecting a planet raises `STORY_SELECT_PLANET` (the viewer sends it on the GUI
  click command, only when a loaded plot has such an event). The original names no player, so every plot hears it; with
  several human seats only the selecting seat's plots do. A `SELECT_PLANET` reward selects through the same command bar call
  in the original (debug build), so it raises the event too: the galaxy raises it once for every plot while running the reward,
  and the viewer's scripted selection sends no click.
- **Later evaluators.** The galactic event types of WST-31..39 not named above (retreat and victory, zoom) are
  listed in `Engine::unavailable()` as "no evaluator yet".
- **Lua.** `Lua_Script` names are stored with their sub-plot; the `Story_Event_Trigger` callback of WST-20 step 3 and the
  story Lua service of WST-54 belong to the Lua story host.
- **Graph rewards (WST-102..106).** `SET_FLAG`, `INCREMENT_FLAG`, `DISABLE_STORY_EVENT` and `DISABLE_BRANCH` without their
  second parameter, and `TRIGGER_EVENT` or `RESET_BRANCH` without their first, do nothing (one diagnostic each); numbers read
  like `atoi`. `TRIGGER_EVENT` fires the event in every sub-plot that holds it, in walk order. `RESET_EVENT` also resets the
  events of `Reward_Param_List`. Branch names match exactly, case included. A prerequisite group whose names all failed to
  resolve counts as met when a branch reset checks the event. A reset event without prerequisites stays active.
- **Deviation (WST-107).** A sub-plot activated by `STORY_ELEMENT` or Lua `Activate` restarts the clocks of its waiting elapsed
  events; the original touches no clock, which is the same for an event that had not started and differs for one that started
  while its sub-plot was suspended (not reached by stock data).
- **Not implemented, to confirm against the debug build.**
  - WST-13 queueing: while a tactical child is active, notices go straight into the parent's engine instead of being queued
    for the next eligible service.
  - `RESET_EVENT` uses the sub-plot reset semantics of WST-26 (a reset event with prerequisites goes inactive and is not
    re-checked); the single-event rule is unverified.
  - One plot per side: the first active player bound to a side's name loads that side's plot. A mod with several human
    players on one side, or extra faction plot pairs (WGS-07), is not covered.
- **Recursion.** A `TRIGGER_EVENT` or prerequisite cycle in mod data stops at 128 nested triggers with a reported refusal
  (`Engine::diagnostics()`); tactical events named by `TRIGGER_EVENT` or a branch reset are refused the same way.
- **Reports.** The loader's notes, the engine's refusals and a count of events and rewards that do not run are published once
  as `EAWR-STORY-0001` diagnostics of the first step. Each event the engine never fires on its own also leaves one load
  note, `EAWR-LOAD-1500`, with the plot file, event name and event type (legacy EAWR-10174), so the game log names it.
