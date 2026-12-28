-- EaWR staging probe (#351 banking, #81 deaths). One function, EaWR_Stage_Service(), that the
-- capture mod's --staging-probe calls on every service of a space battle, and
-- EaWR_Stage_Reset(), which it calls at each space battle's start and end. Lua 5.0 in FoC's
-- GameScoring state; every game call goes through pcall and its result is checked, so a
-- missing function or a refused call shows up as an ERR advisor line (held through the
-- following wait) instead of stopping the script, and the case it belonged to is abandoned:
-- a line never names a step whose call did not go through.
--
-- A still is one instant of a cycle the probe repeats, so each still has to say which
-- moment it shows. The probe therefore lowers the script's service rate to 0.1 s (retail
-- reads ServiceRate on every service) and posts a short advisor line every post_every
-- services. Game_Message posts as urgent, which replaces the line on screen at once, so
-- the line in a still is at most post_every services old. Times are game seconds since
-- the step the line names.
--
-- FoC's script state has no math library (docs/lua-numeric-profile.md), so the square root and
-- the angle below are computed here.
--
-- Scenarios (EaWR_Stage_Scenario):
--   bank     A Corellian corvette, then a Nebulon-B, for the local player at the local
--            Rebel station: a first leg, a stop, then turns ordered 90 degrees to the
--            ship's left from rest, each held 14 s and followed by a stop.
--            Line: "BK <ship> <leg> +<s> a<deg>", a = heading change since the order,
--            measured from the ship's motion (positive: counter-clockwise from above).
--   deaths   A Tartan, then an Acclamator, for the enemy player at the
--            local station, one at a time: the script takes the hull down to about 10 %
--            in small steps and the station's own weapons make the kill, because the
--            death clone is chosen by the killing damage type (Damage_Normal here) and a
--            script kill does not carry it. Line: "DT <ship> <state> +<s>".
--   fighters An X-wing squadron, then a TIE squadron, the same way; every craft is taken
--            down to about 10 %. Line: "FT <craft> k<kills> +<s since the last kill>".
--   wrecks   #1874: a Star Destroyer, then a Calamari cruiser, for the enemy player at the local
--            station. Each is taken down to about 10 % and finished by the station and by local
--            ships spawned beside it (a Damage_Normal kill, so the Damage_Normal death clone is
--            used), then its wreck is watched for wreck_after seconds with the camera left where
--            the kill happened. Stills land at scattered moments of the repeating cycle, so
--            each one's line dates it. Line: "WK <SD|MC> <state> +<s>", the seconds since the
--            kill once it happened.
--   victory  #453: after start_wait the enemy station takes a killing hit, so the local player
--            wins: the win message, then 7 s later the battle end dialog, which stays up.
--   defeat   The same with the local Rebel station: the lose message and the dialog.
--            Line: "VD <victory|defeat> +<s since the kill>".
--   abilities #559: a Corellian corvette (TURBO, flying a long leg), a Nebulon-B (DEFEND) and an
--            X-wing squadron (SPOILER_LOCK) for the local player, one at a time: the ability is
--            switched on by script (Activate_Ability), held, then switched off, and the ship is
--            watched for a while after. Line: "AB <ship> <on|off|run> +<s since the phase began>
--            v<speed in units per frame over the last half second>".
--   ability_icons #2279: owner/enemy visible-state captures for S-foils, power to weapons,
--            defend and stealth. The advisor tag identifies the side; capture with -NoFog.
--   turbo    #559: the corvette alone, on a shorter cycle. Its line also lists the speed sampled every
--            0.4 s since the switch ("AB CC off +5.4 v3.72 s7.4 6.9 6.2 ..."), so one still shows the
--            whole ramp of the speed after TURBO goes on or off.
--   reticle  #515: a Nebulon-B, then a Corellian corvette, for the local player, each moved
--            reticle_leg units off the local station, stopped and held reticle_hold seconds
--            with the camera on it, then the local station itself for as long. The route
--            parks the pointer at the screen centre, where the camera looks, so the held
--            subject is hovered and shows its hardpoint reticles.
--            Line: "RT <NB|CC|ST> <leg|hold> +<s>".
--   crawl    #11357: the stock movies Star_Wars_Intro and Star_Wars_Intro_Underworld in turn, for their text crawls.
--   pause    #532: the AI is not suspended. The local fleet goes to the enemy and is destroyed
--            there; later local launches are removed by script. Line: "PZ t<now> f<fleet alive>
--            k<last fleet loss> n<first enemy near the local station> m<three near> h<first
--            station damage>", game seconds (EaWR_Stage_Pause).
--   pause_wings  The same without the corvette: the X-wings alone, so the wipe comes earlier.
--   aiturn   #668: an Acclamator for the enemy AI with a local Nebulon-B dead astern, staged with the AI
--            suspended; then the AI resumes and the Acclamator is watched (EaWR_Stage_Ai_Turn). Line:
--            "AT c<cycle> +<s> a<heading change> d<moved> tt<s> tm<s> th<s>"; the AI log gets the timeline.
--   findmask #532: once, after the start wait, Find_Nearest from the local station over the
--            enemy's objects with single names and '|' lists (FH-20); one second later an
--            unknown name. Line: "FM s<service> <key>=<type>@<distance>|nil|E ... X=<result>",
--            also written with DebugMessage; a frozen s<service> after X means the unknown
--            name ended the script.
--   backdrop #3935: a Death_Star_II (In_Background in its type) for the local player at the map
--            centre, held; the camera is left at the start view for backdrop_free seconds, then
--            pointed at it, so the stills show how an In_Background live unit is drawn (position,
--            size) from the start view and from close. Line: "BD <phase> +<s> x<x> y<y> z<z>".
--   melee    #601: the melee benchmark's size S (Rebel 11 ships and 10 squadrons, Empire 11 and
--            10) placed in two lines across the map centre and set on each other, again and
--            again (EaWR_Stage_Melee). Line: "ML c<cycle> <wait|gather|settle|fight> +<s>
--            R<ships>/<squadrons> E<ships>/<squadrons> <T|F|G teleport, M moved> t<game s>".
-- A kill the station does not make within kill_timeout seconds is forced by script and
-- the line says "SK" from then on, so its stills can be set aside.

EaWR_Stage = {
	scenario = EaWR_Stage_Scenario or "bank",
	station = "Skirmish_Rebel_Star_Base_1",
	enemy_station = "Skirmish_Empire_Star_Base_1",
	killed_at = nil,     -- victory and defeat: when the station took its killing hit
	service_rate = 0.1,
	pi = 3.14159265358979,
	post_every = 2,
	camera_every = 5,
	start_wait = 6,      -- seconds before the first spawn (the battle settles)
	-- bank
	bank_ships = {{"Corellian_Corvette", "CC"}, {"Nebulon_B_Frigate", "NB"}},
	bank_turns = 3,      -- turns per ship
	leg0_time = 9,       -- the first leg, towards the map centre
	rest_time = 5,       -- from a stop to the next turn order
	turn_time = 14,      -- from a turn order to the stop
	turn_distance = 2500,
	leg0_distance = 3000,
	-- abilities
	ability_cases = {
		{"Corellian_Corvette", "TURBO", "CC", true},
		{"Nebulon_B_Frigate", "DEFEND", "NB", false},
		{"Rebel_X-Wing_Squadron", "SPOILER_LOCK", "XW", false},
	},
	ability_icon_cases = {
		{"Rebel_X-Wing_Squadron", "SPOILER_LOCK", "OWN-XW", false, false},
		{"Rebel_X-Wing_Squadron", "SPOILER_LOCK", "EN-XW", false, true},
		{"Victory_Destroyer_No_Fighters", "POWER_TO_WEAPONS", "OWN-PW", false, false},
		{"Victory_Destroyer_No_Fighters", "POWER_TO_WEAPONS", "EN-PW", false, true},
		{"Nebulon_B_Frigate", "DEFEND", "OWN-NB", false, false},
		{"Nebulon_B_Frigate", "DEFEND", "EN-NB", false, true},
		{"Vengeance_Frigate", "STEALTH", "OWN-ST", false, false},
		{"Vengeance_Frigate", "STEALTH", "EN-ST", false, true},
	},
	turbo_cases = {{"Corellian_Corvette", "TURBO", "CC", true}},
	turbo_lead = 3,
	turbo_hold = 5,
	turbo_after = 6,
	sample_every = 0.4,   -- seconds between the speeds listed in a turbo line
	sample_count = 9,
	samples = {},
	speed_samples = {},
	ability_states = {},
	samples_taken = 0,
	ability_lead = 4,     -- seconds flying (or standing) before the ability goes on
	ability_hold = 9,     -- seconds the ability stays on
	ability_after = 9,    -- seconds watched after it goes off
	ability_distance = 8000,
	-- deaths and fighters
	-- The corvette's retail death is on owner footage (#81), so the stills go to these two.
	death_ships = {{"Tartan_Patrol_Cruiser", "TT", 500}, {"Acclamator_Assault_Ship", "AC", 2000}},
	fighter_squadrons = {{"Rebel_X-Wing_Squadron", "X-Wing", "XW", 60},
	                     {"TIE_Fighter_Squadron", "TIE_Fighter", "TF", 50}},
	-- wrecks (#1874): {type, tag, hull health}; the helpers are local ships that finish the victim
	wreck_ships = {{"Star_Destroyer", "SD", 7500}, {"Calamari_Cruiser", "MC", 8500}},
	wreck_helpers = {"Nebulon_B_Frigate", "Nebulon_B_Frigate", "Corellian_Corvette"},
	wreck_kill_timeout = 90, -- seconds of fighting before a forced kill (the line says SK then)
	wreck_after = 80,    -- seconds a wreck is watched after the kill
	wreck_attack_every = 2, -- seconds between the helpers' attack orders on the living victim
	hull_floor = 0.1,    -- the script stops damaging at this hull fraction
	damage_step = 0.04,  -- of the unit's hull health per service
	damage_time = 8,     -- seconds of stepping at most
	kill_timeout = 20,   -- seconds after the damage before a forced kill
	after_death = 5,     -- seconds to watch a ship's death
	after_last_kill = 5, -- seconds to watch after a squadron's last kill
	squadron_time = 25,  -- seconds from the first kill before the rest is removed
	-- reticle (the station entry has no type: the local station is held where it stands)
	reticle_subjects = {{"Nebulon_B_Frigate", "NB"}, {"Corellian_Corvette", "CC"}, {nil, "ST"}},
	reticle_leg = 2500,  -- units off the station, towards the map centre
	reticle_leg_time = 12,
	reticle_hold = 300,  -- seconds each subject is held under the camera
	-- attack_flash: an own corvette (selected) and an enemy cruiser 1400 apart; the camera centres the enemy so
	-- a right click at the screen centre orders the attack. Both are invulnerable and hold fire until ordered.
	flash_own = "Corellian_Corvette",
	flash_enemy = "Tartan_Patrol_Cruiser",
	flash_hold = 900,
	-- backdrop (#3935)
	backdrop_type = "Death_Star_II",
	backdrop_at = {0, 0, 0}, -- open space at the map centre, clear of every station
	backdrop_free = 150, -- seconds the camera stays at the start view before it follows the unit
	-- pause (#532)
	pause_point = {2200, -2700}, -- where the fleet goes, about 2000 from the Empire station
	pause_near = 3000,   -- an enemy ship or craft this close to the local station counts as near
	-- melee (#601): apps/path_bench/melee.cpp's size S and layout; {type, count, squadron}
	melee_rebel = {{"Corellian_Corvette", 4}, {"Nebulon_B_Frigate", 4}, {"Calamari_Cruiser", 3},
	               {"Rebel_X-Wing_Squadron", 6, true}, {"Y-Wing_Squadron", 4, true}},
	melee_empire = {{"Tartan_Patrol_Cruiser", 6}, {"Acclamator_Assault_Ship", 5},
	                {"TIE_Fighter_Squadron", 4, true}, {"TIE_Interceptor_Squadron", 3, true},
	                {"TIE_Bomber_Squadron", 3, true}},
	melee_gap = 1400,
	melee_ship_spacing = 320,
	melee_rank_depth = 380,
	melee_squadron_spacing = 260,
	melee_squadron_depth = 240,
	melee_gather = 150,  -- seconds for moved units to reach their places
	melee_settle = 2,    -- seconds after a teleport
	melee_fight = 240,   -- seconds at most per fight
	-- crawl (#11357)
	crawl_wait = 45,      -- seconds before the first movie (the route checks the battle first)
	crawl_longest = 120,  -- seconds after which the next movie starts anyway
	-- aiturn (#668)
	aiturn_astern = 1000, -- the Nebulon-B stops this far behind the Acclamator (its attack distance is 1400)
	aiturn_watch = 60,    -- seconds the Acclamator is watched after the AI resumes
	aiturn_overshoot = 1500, -- its first leg ends this far past the midpoint, towards the local side
	-- state (EaWR_Stage_Reset sets it again for each battle)
	service = 0,
	started = nil,
	ai_suspended = false,
	next_index = 1,
	phase = "wait",
	phase_start = 0,
	wait_for = 6,        -- seconds this wait lasts (start_wait for the first)
	line = nil,
	err = nil,           -- the last ERR line, shown until the next spawn
	post_wait = 0,
	camera_wait = 0,
	history = {},
	victims = {},
	helpers = {},
}

-- Game seconds. The engine writes LastService, the game time of the script's previous
-- service, before it pumps the script, so this is that time plus one service. The rig
-- stills show GetCurrentTime advancing with it; it and the service count are fallbacks.
function EaWR_Stage_Now()
	if type(LastService) == "number" then
		return LastService + EaWR_Stage.service_rate
	end
	local ok, value = pcall(GetCurrentTime)
	if ok and type(value) == "number" and value > 0 then
		return value
	end
	return EaWR_Stage.service * EaWR_Stage.service_rate
end

-- The wait's line names both clocks and the service count, so a still shows which advance.
-- After a failed call it keeps the ERR line instead.
function EaWR_Stage_Wait_Line(prefix, age)
	if EaWR_Stage.err then
		EaWR_Stage.line = EaWR_Stage.err
		return
	end
	local ok, game = pcall(GetCurrentTime)
	local function short(value)
		return type(value) == "number" and string.format("%.1f", value) or tostring(value)
	end
	EaWR_Stage.line = prefix .. " wait +" .. string.format("%.1f", age) .. " L" ..
		short(LastService) .. " g" .. short(ok and game) .. " s" .. EaWR_Stage.service
end

function EaWR_Stage_Sqrt(value)
	if value <= 0 then
		return 0
	end
	local root = value > 1 and value / 2 or 1
	for i = 1, 40 do
		root = 0.5 * (root + value / root)
	end
	return root
end

-- atan on [-1, 1], within 1e-5 rad (a minimax polynomial).
function EaWR_Stage_Atan_Unit(z)
	local z2 = z * z
	return z * (0.9998660 + z2 * (-0.3302995 + z2 * (0.1801410 + z2 * (-0.0851330 + z2 * 0.0208351))))
end

function EaWR_Stage_Atan2(y, x)
	local pi = EaWR_Stage.pi
	local ax = x < 0 and -x or x
	local ay = y < 0 and -y or y
	if ax == 0 and ay == 0 then
		return 0
	end
	if ax >= ay then
		local angle = EaWR_Stage_Atan_Unit(y / x)
		if x < 0 then
			angle = angle + (y >= 0 and pi or -pi)
		end
		return angle
	end
	return (y >= 0 and pi / 2 or -pi / 2) - EaWR_Stage_Atan_Unit(x / y)
end

function EaWR_Stage_Valid(object)
	if not object then
		return false
	end
	local ok, valid = pcall(function() return object.Is_Valid() end)
	return ok and valid
end

function EaWR_Stage_Hull(object)
	local ok, hull = pcall(function() return object.Get_Hull() end)
	if ok and type(hull) == "number" then
		return hull
	end
	return nil
end

function EaWR_Stage_XY(object)
	local ok, x, y, z = pcall(function() return object.Get_Position().Get_XYZ() end)
	if ok and type(x) == "table" then
		x, y, z = x[1], x[2], x[3]
	end
	if ok and type(x) == "number" and type(y) == "number" then
		return x, y, (type(z) == "number") and z or 0
	end
	return nil
end

function EaWR_Stage_Seconds(since)
	local s = EaWR_Stage_Now() - since
	return string.format("%.1f", s)
end

function EaWR_Stage_Set_Phase(phase)
	EaWR_Stage.phase = phase
	EaWR_Stage.phase_start = EaWR_Stage_Now()
end

-- Posted at once, and held as the line until the next spawn.
function EaWR_Stage_Error(text)
	local d = EaWR_Stage
	d.err = "ERR " .. string.sub(tostring(text), 1, 60)
	d.line = d.err
	d.post_wait = d.post_every
	pcall(Game_Message, d.err)
end

-- A game call through pcall; an error or a false result is posted as "ERR <what> ..." and
-- the call reports false. Lua 5.0 varargs (arg), so the game function gets exactly the
-- arguments given.
function EaWR_Stage_Call(what, call, ...)
	local ok, result = pcall(call, unpack(arg))
	if not ok or result == false then
		EaWR_Stage_Error(what .. " " .. tostring(result))
		return false
	end
	return true
end

-- Removes the objects that are still valid; false (with an ERR line) when one could not be
-- despawned, in which case it is killed instead, as the debris probe does.
function EaWR_Stage_Dispose(objects)
	local disposed = true
	for i = 1, table.getn(objects) do
		local object = objects[i]
		local ok, valid = pcall(function() return object.Is_Valid() end)
		if not ok then
			EaWR_Stage_Error("valid " .. tostring(valid))
			disposed = false
		end
		if not ok or valid then
			if EaWR_Stage.scenario == "ability_icons" then
				EaWR_Stage_Call("cleanup-vulnerable", function() return object.Make_Invulnerable(false) end)
			end
			if not EaWR_Stage_Call("despawn", function() return object.Despawn() end) then
				disposed = false
				EaWR_Stage_Call("cleanup-kill", function() return object.Take_Damage(1000000) end)
			end
		end
	end
	return disposed
end

-- The objects the current case owns.
function EaWR_Stage_Owned()
	local d = EaWR_Stage
	local owned = {}
	if d.ship then
		table.insert(owned, d.ship)
	end
	for i = 1, table.getn(d.victims) do
		table.insert(owned, d.victims[i])
	end
	for i = 1, table.getn(d.helpers) do
		table.insert(owned, d.helpers[i])
	end
	return owned
end

-- Ends the current case after a failed call (which posted its ERR line; a reason posts
-- another): its objects go and the next spawn follows a short wait, the ERR line up meanwhile.
function EaWR_Stage_Abandon(reason)
	local d = EaWR_Stage
	if reason then
		EaWR_Stage_Error(reason)
	end
	EaWR_Stage_Dispose(EaWR_Stage_Owned())
	d.ship = nil
	d.victims = {}
	d.helpers = {}
	d.first_kill_time = nil
	EaWR_Stage_Set_Phase("wait")
	d.wait_for = 2
end

-- At each space battle's start and end: the objects of the case in progress go, and the
-- next battle starts from the first ship with the AI suspended again.
function EaWR_Stage_Reset()
	local d = EaWR_Stage
	ER = nil
	EaWR_Stage_Dispose(EaWR_Stage_Owned())
	d.service = 0
	d.started = nil
	d.queue_selected = nil
	d.ai_suspended = false
	d.next_index = 1
	d.phase = "wait"
	d.phase_start = 0
	d.wait_for = d.start_wait
	d.line = nil
	d.err = nil
	d.post_wait = 0
	d.camera_wait = 0
	d.history = {}
	d.timeline_sample = nil
	d.ability_states = {}
	d.speed_samples = {}
	d.samples = {}
	d.samples_taken = 0
	d.mask_answers = nil
	d.mask_unknown_answer = nil
	d.mask_unknown_requested = nil
	d.mask_unknown_hold = nil
	d.mask_debugger = nil
	d.at_sample = nil
	d.at_good_against = nil
	d.victims = {}
	d.helpers = {}
	d.icon_units = nil
	d.attack_at = nil
	d.ship = nil
	d.sr = nil
	d.subject = nil
	d.tag = nil
	d.turn = nil
	d.heading = nil
	d.turn_heading = nil
	d.enemy = nil
	d.entry = nil
	d.health = nil
	d.kills = nil
	d.last_kill = nil
	d.killed_at = nil
	d.forced = nil
	d.alive_count = nil
	d.first_kill_time = nil
	d.fleet = {}
	d.fleet_alive = nil
	d.near_time = nil
	d.near3_time = nil
	d.hit_time = nil
	d.station_hull = nil
	d.station_shield = nil
	d.wiped = nil
	d.wipe_hull = nil
	d.wipe_shield = nil
	d.after_near3 = nil
	d.after_hit = nil
	EaWR_Stage_Dispose(EaWR_Stage_Melee_Objects())
	d.melee_sides = nil
	d.melee_form = nil
	d.cycle = nil
end

function EaWR_Stage_Show()
	local d = EaWR_Stage
	d.post_wait = d.post_wait - 1
	if d.post_wait > 0 or not d.line then
		return
	end
	d.post_wait = d.post_every
	pcall(Game_Message, d.line)
end

-- False when the camera call failed; the caller abandons the case, since its stills would
-- not show the ship the line names.
function EaWR_Stage_Camera(object, force)
	local d = EaWR_Stage
	d.camera_wait = d.camera_wait - 1
	if (d.camera_wait > 0 and not force) or not EaWR_Stage_Valid(object) then
		return true
	end
	d.camera_wait = d.camera_every
	return EaWR_Stage_Call("camera", Point_Camera_At, object)
end

function EaWR_Stage_Spawn(type_name, player, position)
	local ok, result = pcall(function()
		local anchor = position or Find_First_Object(EaWR_Stage.station)
		if not anchor then
			error("no " .. EaWR_Stage.station)
		end
		local units = Spawn_Unit(Find_Object_Type(type_name), anchor, player)
		if not units or not units[1] then
			error("spawn " .. type_name .. " returned nothing")
		end
		return units
	end)
	if not ok then
		EaWR_Stage_Error(result)
		return nil
	end
	return result
end

function EaWR_Stage_Players()
	local ok, localp = pcall(Find_Player, "local")
	if not ok or not localp then
		return nil, nil
	end
	local enemy = nil
	local okE, empire = pcall(Find_Player, "Empire")
	local okR, rebel = pcall(Find_Player, "Rebel")
	if okE and empire and empire ~= localp then
		enemy = empire
	elseif okR and rebel and rebel ~= localp then
		enemy = rebel
	end
	return localp, enemy
end

-- The heading of the ship's motion over the last half second, as a unit vector.
function EaWR_Stage_Track(ship)
	local d = EaWR_Stage
	local x, y = EaWR_Stage_XY(ship)
	if not x then
		return
	end
	table.insert(d.history, {EaWR_Stage_Now(), x, y})
	if table.getn(d.history) > 12 then
		table.remove(d.history, 1)
	end
end

function EaWR_Stage_Heading()
	local h = EaWR_Stage.history
	local n = table.getn(h)
	if n < 6 then
		return nil
	end
	local dx = h[n][2] - h[n - 5][2]
	local dy = h[n][3] - h[n - 5][3]
	local length = EaWR_Stage_Sqrt(dx * dx + dy * dy)
	if length < 3 then
		return nil
	end
	return dx / length, dy / length
end

function EaWR_Stage_Move(ship, x, y, z)
	return EaWR_Stage_Call("move", function() return ship.Move_To(Create_Position(x, y, z)) end)
end

function EaWR_Stage_Stop(ship)
	return EaWR_Stage_Call("stop", function() return ship.Stop() end)
end

function EaWR_Stage_Bank()
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local age = now - d.phase_start
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line("BK", age)
		if age >= d.wait_for then
			EaWR_Stage_Set_Phase("spawn")
		end
		return
	end
	if d.phase == "spawn" then
		local entry = d.bank_ships[d.next_index]
		d.next_index = (d.next_index >= table.getn(d.bank_ships)) and 1 or d.next_index + 1
		local localp = EaWR_Stage_Players()
		local units = EaWR_Stage_Spawn(entry[1], localp)
		if not units then
			EaWR_Stage_Set_Phase("wait")
			return
		end
		d.ship = units[1]
		d.err = nil
		d.tag = entry[2]
		d.turn = 0
		d.history = {}
		if not EaWR_Stage_Camera(d.ship, true) then
			EaWR_Stage_Abandon()
			return
		end
		local x, y, z = EaWR_Stage_XY(d.ship)
		if not x then
			EaWR_Stage_Abandon("position " .. d.tag)
			return
		end
		-- Towards the map centre, or along +X when already near it.
		local length = EaWR_Stage_Sqrt(x * x + y * y)
		local ux, uy = 1, 0
		if length > 1500 then
			ux, uy = -x / length, -y / length
		end
		if not EaWR_Stage_Move(d.ship, x + ux * d.leg0_distance, y + uy * d.leg0_distance, z) then
			EaWR_Stage_Abandon()
			return
		end
		EaWR_Stage_Set_Phase("leg0")
		d.line = "BK " .. d.tag .. " leg0 +0.0"
		return
	end
	if not EaWR_Stage_Valid(d.ship) then
		d.line = "BK " .. tostring(d.tag) .. " lost"
		d.ship = nil
		EaWR_Stage_Set_Phase("wait")
		d.wait_for = 2
		return
	end
	EaWR_Stage_Track(d.ship)
	if not EaWR_Stage_Camera(d.ship) then
		EaWR_Stage_Abandon()
		return
	end
	local hx, hy = EaWR_Stage_Heading()
	if d.phase == "leg0" then
		if hx then
			d.heading = {hx, hy}
		end
		d.line = "BK " .. d.tag .. " leg0 +" .. string.format("%.1f", age)
		if age >= d.leg0_time then
			if not EaWR_Stage_Stop(d.ship) then
				EaWR_Stage_Abandon()
				return
			end
			EaWR_Stage_Set_Phase("rest")
		end
	elseif d.phase == "rest" then
		d.line = "BK " .. d.tag .. " rest" .. d.turn .. " +" .. string.format("%.1f", age)
		if age >= d.rest_time then
			if d.turn >= d.bank_turns then
				-- A failed despawn has posted its ERR line and killed the ship instead.
				EaWR_Stage_Dispose({d.ship})
				d.ship = nil
				EaWR_Stage_Set_Phase("wait")
				d.wait_for = 2
				return
			end
			local x, y, z = EaWR_Stage_XY(d.ship)
			local h = d.heading or {1, 0}
			if x then
				-- Left of the heading, counter-clockwise seen from above (+Z up).
				if not EaWR_Stage_Move(d.ship, x - h[2] * d.turn_distance, y + h[1] * d.turn_distance, z) then
					EaWR_Stage_Abandon()
					return
				end
				d.turn = d.turn + 1
				d.turn_heading = {h[1], h[2]}
				EaWR_Stage_Set_Phase("turn")
			end
		end
	elseif d.phase == "turn" then
		local angle = "?"
		if hx then
			d.heading = {hx, hy}
			local h0 = d.turn_heading
			local cross = h0[1] * hy - h0[2] * hx
			local dot = h0[1] * hx + h0[2] * hy
			angle = string.format("%+.0f", EaWR_Stage_Atan2(cross, dot) * 180 / EaWR_Stage.pi)
		end
		d.line = "BK " .. d.tag .. " t" .. d.turn .. " +" .. string.format("%.1f", age) .. " a" .. angle
		if age >= d.turn_time then
			if not EaWR_Stage_Stop(d.ship) then
				EaWR_Stage_Abandon()
				return
			end
			EaWR_Stage_Set_Phase("rest")
		end
	end
end

-- The ship's speed over the last half second, in units per frame (30 frames a second).
function EaWR_Stage_Speed()
	local h = EaWR_Stage.history
	local n = table.getn(h)
	if n < 6 then
		return 0
	end
	local dx = h[n][2] - h[n - 5][2]
	local dy = h[n][3] - h[n - 5][3]
	local dt = h[n][1] - h[n - 5][1]
	if dt <= 0 then
		return 0
	end
	return EaWR_Stage_Sqrt(dx * dx + dy * dy) / dt / 30
end

-- The speed over the last `count` services (0.1 s each), in units per frame.
function EaWR_Stage_Speed_Over(count)
	local h = EaWR_Stage.history
	local n = table.getn(h)
	if n <= count then
		return 0
	end
	local dx = h[n][2] - h[n - count][2]
	local dy = h[n][3] - h[n - count][3]
	local dt = h[n][1] - h[n - count][1]
	if dt <= 0 then
		return 0
	end
	return EaWR_Stage_Sqrt(dx * dx + dy * dy) / dt / 30
end

-- The turbo scenario's samples, one every sample_every seconds since the phase began, as text.
function EaWR_Stage_Samples(age)
	local d = EaWR_Stage
	while d.samples_taken < d.sample_count and (d.samples_taken + 1) * d.sample_every <= age do
		d.samples_taken = d.samples_taken + 1
		local speed = EaWR_Stage_Speed_Over(2)
		d.samples[d.samples_taken] = string.format("%.1f", speed)
		d.speed_samples[d.samples_taken] = speed
	end
	local text = ""
	for i = 1, table.getn(d.samples) do
		text = text .. (i > 1 and " " or "") .. d.samples[i]
	end
	return text
end

function EaWR_Stage_Ability(ship, ability, on)
	return EaWR_Stage_Call("ability " .. ability, function() return ship.Activate_Ability(ability, on) end)
end

function EaWR_Stage_Icon_Ability(on)
	local d = EaWR_Stage
	if d.scenario ~= "ability_icons" then return EaWR_Stage_Ability(d.ship, d.entry[2], on) end
	for i = 1, table.getn(d.icon_units) do
		if not EaWR_Stage_Ability(d.icon_units[i], d.entry[2], on) then return false end
	end
	return true
end

function EaWR_Stage_Abilities()
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local age = now - d.phase_start
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line("AB", age)
		if age >= d.wait_for then
			EaWR_Stage_Set_Phase("spawn")
		end
		return
	end
	if d.phase == "spawn" then
		local cases = (d.scenario == "turbo") and d.turbo_cases or
			((d.scenario == "ability_icons") and d.ability_icon_cases or d.ability_cases)
		local entry = cases[d.next_index]
		d.next_index = (d.next_index >= table.getn(cases)) and 1 or d.next_index + 1
		local localp, enemy = EaWR_Stage_Players()
		local position = (d.scenario == "ability_icons") and Create_Position(-2200, 1500, 0) or nil
		local units = EaWR_Stage_Spawn(entry[1], entry[5] and enemy or localp, position)
		if not units then
			EaWR_Stage_Set_Phase("wait")
			return
		end
		d.ship = units[1]
		d.err = nil
		d.entry = entry
		d.tag = entry[3]
		d.history = {}
		if d.scenario == "ability_icons" then
			-- Spawn_Unit can return a whole craft set. Keep it at one anchor and own
			-- every returned object, so later cases do not inherit orphaned craft/cards.
			d.helpers = {}
			d.icon_units = units
			for i = 2, table.getn(units) do table.insert(d.helpers, units[i]) end
			for i = 1, table.getn(units) do
				local object = units[i]
				if not EaWR_Stage_Call("invulnerable", function() return object.Make_Invulnerable(true) end) or
				   not EaWR_Stage_Call("prevent-fire", function() return object.Prevent_Opportunity_Fire(true) end) then
					EaWR_Stage_Abandon()
					return
				end
			end
		end
		if d.scenario == "ability_icons" then
			-- Public Lua selection request; captures, rather than its return value, establish
			-- whether the enemy can actually occupy the local selection/card panel.
			d.selection_ok = pcall(function() localp.Select_Object(d.ship) end)
		end
		if not EaWR_Stage_Camera(d.ship, true) then
			EaWR_Stage_Abandon()
			return
		end
		if entry[4] then
			local x, y, z = EaWR_Stage_XY(d.ship)
			if not x then
				EaWR_Stage_Abandon("position " .. d.tag)
				return
			end
			local length = EaWR_Stage_Sqrt(x * x + y * y)
			local ux, uy = 1, 0
			if length > 1500 then
				ux, uy = -x / length, -y / length
			end
			if not EaWR_Stage_Move(d.ship, x + ux * d.ability_distance, y + uy * d.ability_distance, z) then
				EaWR_Stage_Abandon()
				return
			end
		end
		EaWR_Stage_Set_Phase("run")
		d.line = "AB " .. d.tag .. " run +0.0 v0.00"
		return
	end
	if not EaWR_Stage_Valid(d.ship) then
		d.line = "AB " .. tostring(d.tag) .. " lost"
		d.ship = nil
		EaWR_Stage_Set_Phase("wait")
		d.wait_for = 2
		return
	end
	EaWR_Stage_Track(d.ship)
	if not EaWR_Stage_Camera(d.ship) then
		EaWR_Stage_Abandon()
		return
	end
	local turbo = d.scenario == "turbo"
	local speed = EaWR_Stage_Speed()
	d.line = "AB " .. d.tag .. " " .. d.phase .. " +" .. string.format("%.1f", age) ..
		" v" .. string.format("%.2f", speed)
	if turbo and (d.phase == "on" or d.phase == "off") then
		d.line = d.line .. " s" .. EaWR_Stage_Samples(age)
	end
	d.timeline_sample = {scenario = d.scenario, phase = d.phase, service = d.service,
	                     now = now, age = age, tag = d.tag, ability = d.entry[2],
	                     speed = speed, samples = d.speed_samples, samples_taken = d.samples_taken}
	d.ability_states[d.tag] = d.ability_states[d.tag] or {}
	d.ability_states[d.tag][d.phase] = d.timeline_sample
	local icons = d.scenario == "ability_icons"
	local lead = icons and 2 or (turbo and d.turbo_lead or d.ability_lead)
	-- Guarded native stills take tens of seconds: hold the sustained foil state long enough.
	local hold = icons and ((d.entry[2] == "SPOILER_LOCK") and 60 or 15) or (turbo and d.turbo_hold or d.ability_hold)
	local after = icons and 3 or (turbo and d.turbo_after or d.ability_after)
	if d.phase == "run" then
		if age >= lead then
			if not EaWR_Stage_Icon_Ability(true) then
				EaWR_Stage_Abandon()
				return
			end
			d.samples = {}
			d.speed_samples = {}
			d.samples_taken = 0
			EaWR_Stage_Set_Phase("on")
		end
	elseif d.phase == "on" then
		if age >= hold then
			if not EaWR_Stage_Icon_Ability(false) then
				EaWR_Stage_Abandon()
				return
			end
			d.samples = {}
			d.speed_samples = {}
			d.samples_taken = 0
			EaWR_Stage_Set_Phase("off")
		end
	elseif d.phase == "off" then
		if age >= after then
			EaWR_Stage_Dispose(icons and EaWR_Stage_Owned() or {d.ship})
			d.helpers = {}
			d.icon_units = nil
			d.ship = nil
			EaWR_Stage_Set_Phase("wait")
			d.wait_for = icons and 1 or 2
		end
	end
end

-- Takes each living victim down towards hull_floor in steps; true once none is above it,
-- nil (with an ERR line) when a damage call failed.
function EaWR_Stage_Damage(victims, health)
	local d = EaWR_Stage
	local done = true
	for i = 1, table.getn(victims) do
		local victim = victims[i]
		if EaWR_Stage_Valid(victim) then
			local hull = EaWR_Stage_Hull(victim)
			if hull and hull > d.hull_floor then
				done = false
				local step = health * d.damage_step
				-- Never the killing blow: the station's weapons make it.
				if hull - step / health < d.hull_floor * 0.5 then
					step = (hull - d.hull_floor * 0.75) * health
				end
				if step > 0 and not EaWR_Stage_Call("damage", function() return victim.Take_Damage(step) end) then
					return nil
				end
			end
		end
	end
	return done
end

function EaWR_Stage_Living(victims)
	local living = {}
	for i = 1, table.getn(victims) do
		if EaWR_Stage_Valid(victims[i]) then
			local hull = EaWR_Stage_Hull(victims[i])
			if hull == nil or hull > 0 then
				table.insert(living, victims[i])
			end
		end
	end
	return living
end

function EaWR_Stage_Craft(craft_type, owner)
	local found = {}
	local ok, all = pcall(Find_All_Objects_Of_Type, craft_type)
	if not ok or not all then
		return found
	end
	for i = 1, table.getn(all) do
		local craft = all[i]
		local okOwner, craft_owner = pcall(function() return craft.Get_Owner() end)
		if EaWR_Stage_Valid(craft) and okOwner and craft_owner == owner then
			table.insert(found, craft)
		end
	end
	return found
end

-- #532 (FH-20): what Find_Nearest answers for one name, a '|' list of names and an unknown name.
EaWR_Stage_Mask_Filters = {
	{"S", "Structure"}, {"C", "Capital"}, {"SC", "Structure | Capital"}, {"CS", "Capital | Structure"},
	{"SCt", "Structure|Capital"}, {"F", "Fighter"}, {"FBC", "Fighter | Bomber | Corvette"},
	{"FrC", "Frigate | Capital"}, {"Fr", "Frigate"},
}

function EaWR_Stage_Mask_Value(station, localp, filter)
	local ok, found = pcall(Find_Nearest, station, filter, localp, false)
	if not ok then
		return {kind = "error"}
	end
	if not EaWR_Stage_Valid(found) then
		return {kind = "nil"}
	end
	local okT, name = pcall(function() return found.Get_Type().Get_Name() end)
	local okD, distance = pcall(function() return station.Get_Distance(found) end)
	return {kind = "object", name = okT and tostring(name) or nil,
	        distance = okD and type(distance) == "number" and distance or nil}
end

function EaWR_Stage_Mask_Text(value)
	if value.kind == "error" then return "E" end
	if value.kind == "nil" then return "nil" end
	return (value.name or "?") .. "@" .. (value.distance and string.format("%d", value.distance) or "?")
end

function EaWR_Stage_Mask_Probe(station, localp, filter)
	return EaWR_Stage_Mask_Text(EaWR_Stage_Mask_Value(station, localp, filter))
end

function EaWR_Stage_Find_Mask()
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local localp = EaWR_Stage_Players()
	local ok, station = pcall(Find_First_Object, d.station)
	if not localp or not ok or not EaWR_Stage_Valid(station) then
		EaWR_Stage_Error("findmask: no player or station")
		return
	end
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line("FM", now - d.phase_start)
		if now - d.phase_start < d.wait_for then
			return
		end
		local parts = {}
		d.mask_answers = {}
		for i = 1, table.getn(EaWR_Stage_Mask_Filters) do
			local entry = EaWR_Stage_Mask_Filters[i]
			local value = EaWR_Stage_Mask_Value(station, localp, entry[2])
			d.mask_answers[entry[1]] = value
			table.insert(parts, entry[1] .. "=" .. EaWR_Stage_Mask_Text(value))
		end
		d.mask_result = table.concat(parts, " ")
		if not d.mask_debugger then pcall(DebugMessage, "EAWR FM " .. d.mask_result) end
		EaWR_Stage_Set_Phase("known")
	elseif d.phase == "known" and not d.mask_unknown_hold and now - d.phase_start >= 1 then
		d.mask_unknown_requested = true
		d.mask_unknown_answer = EaWR_Stage_Mask_Value(station, localp, "Eawr_Unknown_Name")
		d.mask_unknown = EaWR_Stage_Mask_Text(d.mask_unknown_answer)
		if not d.mask_debugger then pcall(DebugMessage, "EAWR FM X=" .. d.mask_unknown) end
		EaWR_Stage_Set_Phase("done")
	end
	if d.mask_debugger then
		-- The joined legacy label can exceed the debug build's output limit.
		-- Keep the full typed results and a short visual phase label instead.
		d.line = "FM s" .. d.service .. " " .. d.phase .. " X=" .. tostring(d.mask_unknown)
	else
		d.line = "FM s" .. d.service .. " " .. tostring(d.mask_result) .. " X=" .. tostring(d.mask_unknown)
	end
end

-- #532: the enemy ships and craft (not structures) within pause_near of the local station.
function EaWR_Stage_Near(enemy, station)
	local sx, sy = EaWR_Stage_XY(station)
	local ok, all = pcall(Find_All_Objects_Of_Type, enemy)
	if not sx or not ok or not all then
		return 0
	end
	local near = 0
	local limit = EaWR_Stage.pause_near * EaWR_Stage.pause_near
	for i = 1, table.getn(all) do
		local object = all[i]
		local okS, structure = pcall(function() return object.Is_Category("Structure") end)
		if EaWR_Stage_Valid(object) and not (okS and structure) then
			local x, y = EaWR_Stage_XY(object)
			if x and (x - sx) * (x - sx) + (y - sy) * (y - sy) <= limit then
				near = near + 1
			end
		end
	end
	return near
end

-- #532: the enemy AI runs. After start_wait the local X-wing squadrons and a spawned Corellian
-- corvette (the fleet) attack-move at the enemy station (else move to pause_point); every later local X-wing or
-- Y-wing (the station's launches and replacements) is destroyed by script as it appears, so
-- once the enemy has destroyed the fleet the local mobile force stays zero. The line keeps the
-- game seconds of the fleet's last loss (k), of the first enemy ship or craft within
-- pause_near of the local station (n), of the first time three are (m) and of the station's
-- first damage (h); after the wipe, the enemy ships and craft near now (c), the first time three
-- are near again (a) and the station's first damage since (d).
-- Line: "PZ t<now> f<fleet alive> k<s> n<s> m<s> h<s> c<n> a<s> d<s>".
function EaWR_Stage_Pause()
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local localp, enemy = EaWR_Stage_Players()
	local ok, station = pcall(Find_First_Object, d.station)
	if not localp or not enemy or not ok or not EaWR_Stage_Valid(station) then
		EaWR_Stage_Error("pause: no players or station")
		return
	end
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line("PZ", now - d.phase_start)
		if now - d.phase_start < d.wait_for then
			return
		end
		d.fleet = {}
		if d.scenario == "pause" then
			local corvette = EaWR_Stage_Spawn("Corellian_Corvette", localp)
			if corvette then
				table.insert(d.fleet, corvette[1])
			end
		end
		local ordered = EaWR_Stage_Craft("Rebel_X-Wing_Squadron", localp)
		for i = 1, table.getn(ordered) do
			table.insert(d.fleet, ordered[i])
		end
		local craft = EaWR_Stage_Craft("X-Wing", localp)
		for i = 1, table.getn(craft) do
			table.insert(d.fleet, craft[i])
		end
		local okE, enemy_station = pcall(Find_First_Object, d.enemy_station)
		for i = 1, table.getn(d.fleet) do
			local unit = d.fleet[i]
			local moved = false
			if okE and EaWR_Stage_Valid(enemy_station) then
				local okA, result = pcall(function() return unit.Attack_Move(enemy_station) end)
				moved = okA and result ~= false
			end
			if not moved then
				local target = d.pause_point
				pcall(function() return unit.Move_To(Create_Position(target[1], target[2], 0)) end)
			end
		end
		d.station_hull = EaWR_Stage_Hull(station)
		local okShield, shield = pcall(function() return station.Get_Shield() end)
		d.station_shield = okShield and type(shield) == "number" and shield or nil
		EaWR_Stage_Set_Phase("run")
		return
	end
	-- Later local launches leave at once; the fleet is what the enemy has to destroy.
	local launched = {"X-Wing", "Y-Wing"}
	for n = 1, table.getn(launched) do
		local craft = EaWR_Stage_Craft(launched[n], localp)
		for i = 1, table.getn(craft) do
			local unit = craft[i]
			local member = false
			for j = 1, table.getn(d.fleet) do
				member = member or d.fleet[j] == unit
			end
			if not member then
				pcall(function() return unit.Take_Damage(1000000) end)
			end
		end
	end
	local living = EaWR_Stage_Living(d.fleet)
	local alive = table.getn(living)
	if d.fleet_alive and alive < d.fleet_alive then
		d.last_kill = now
	end
	d.fleet_alive = alive
	if alive == 0 and not d.wiped then
		-- After the wipe: the station's health then, and the next arrival and damage.
		d.wiped = now
		d.wipe_hull = EaWR_Stage_Hull(station)
		local okW, shieldW = pcall(function() return station.Get_Shield() end)
		d.wipe_shield = okW and type(shieldW) == "number" and shieldW or nil
	end
	local near = EaWR_Stage_Near(enemy, station)
	if near >= 1 and not d.near_time then
		d.near_time = now
	end
	if near >= 3 and not d.near3_time then
		d.near3_time = now
	end
	local hull = EaWR_Stage_Hull(station)
	local okShield, shield = pcall(function() return station.Get_Shield() end)
	local damaged = (hull and d.station_hull and hull < d.station_hull - 0.001)
	if okShield and type(shield) == "number" and d.station_shield and shield < d.station_shield - 0.001 then
		damaged = true
	end
	if damaged and not d.hit_time then
		d.hit_time = now
	end
	if d.wiped then
		if near >= 3 and not d.after_near3 then
			d.after_near3 = now
		end
		local after = (hull and d.wipe_hull and hull < d.wipe_hull - 0.001)
		if okShield and type(shield) == "number" and d.wipe_shield and shield < d.wipe_shield - 0.001 then
			after = true
		end
		if after and not d.after_hit then
			d.after_hit = now
		end
	end
	local function at(value)
		return value and string.format("%.0f", value) or "-"
	end
	d.timeline_sample = {scenario = d.scenario, phase = d.phase, service = d.service, now = now,
	                     fleet_alive = alive, near = near, last_kill = d.last_kill,
	                     near_time = d.near_time, near3_time = d.near3_time, hit_time = d.hit_time,
	                     wiped = d.wiped, after_near3 = d.after_near3, after_hit = d.after_hit}
	d.line = "PZ t" .. at(now) .. " f" .. alive .. " k" .. at(d.last_kill) .. " n" .. at(d.near_time) ..
		" m" .. at(d.near3_time) .. " h" .. at(d.hit_time) .. " c" .. near .. " a" .. at(d.after_near3) ..
		" d" .. at(d.after_hit)
end

-- #668: an AI-owned Acclamator with a Rebel Nebulon-B dead astern, inside its attack distance.
-- With the AI suspended, the enemy's Acclamator flies from the enemy station to the midpoint
-- between the stations, overshoots it and flies back, so it rests there facing the enemy station; then a local Nebulon-B flies in
-- from the local side and stops aiturn_astern units behind it. The AI is then resumed (t0) and
-- the Acclamator watched for aiturn_watch seconds: its heading (from its hardpoint bones), how
-- far it moved, its attack target and the Nebulon-B's shield and hull. The first time its heading
-- is more than 10 degrees off (tt), it has moved 20 units (tm) and the Nebulon-B is damaged (th)
-- are kept, in seconds after t0. Every half second a line goes to the AI log (DebugMessage,
-- the debug build's AILog.txt): "EAWR AT c<cycle> t<s> a<deg> d<moved> tg<target> ao<orders>
-- sh<shield> hu<hull>"; the advisor shows "AT c<cycle> +<s> a<deg> d<moved> tt<s> tm<s> th<s>".
function EaWR_Stage_Spawn_At(type_name, anchor, player)
	local ok, result = pcall(function()
		local units = Spawn_Unit(Find_Object_Type(type_name), anchor, player)
		if not units or not units[1] then
			error("spawn " .. type_name .. " returned nothing")
		end
		return units[1]
	end)
	if not ok then
		EaWR_Stage_Error(result)
		return nil
	end
	return result
end

-- The Acclamator's heading in radians: from the middle of its aft hardpoint bones to the middle
-- of its forward ones (the model's long axis), or nil when a bone cannot be read.
function EaWR_Stage_Bone_Heading(ship)
	local function bone(name)
		local ok, x, y = pcall(function() return ship.Get_Bone_Position(name).Get_XYZ() end)
		if ok and type(x) == "table" then
			x, y = x[1], x[2]
		end
		if ok and type(x) == "number" and type(y) == "number" then
			return x, y
		end
		return nil
	end
	local flx, fly = bone("HP_F-L_Bone")
	local frx, fry = bone("HP_F-R_Bone")
	local blx, bly = bone("HP_B-L_Bone")
	local brx, bry = bone("HP_B-R_Bone")
	if not flx or not frx or not blx or not brx then
		return nil
	end
	local dx = (flx + frx - blx - brx) / 2
	local dy = (fly + fry - bly - bry) / 2
	if dx * dx + dy * dy < 1 then
		return nil
	end
	return EaWR_Stage_Atan2(dy, dx)
end

function EaWR_Stage_Degrees(radians)
	local pi = EaWR_Stage.pi
	while radians >= pi do
		radians = radians - 2 * pi
	end
	while radians < -pi do
		radians = radians + 2 * pi
	end
	return radians * 180 / pi
end

-- #668: whether the local player's first object of each type answers Is_Good_Against(ship)
-- ("-" when there is none, "E" on an error), the ship's hull and shield, and the type of the
-- deadly enemy the AI's FindDeadlyEnemy names for the ship when this script state has it.
EaWR_Stage_Good_Against_Types = {
	{"NB", "Nebulon_B_Frigate"}, {"YC", "Y_Wing_Squadron_Container"}, {"YS", "Y-Wing_Squadron"}, {"YW", "Y-Wing"},
	{"XS", "Rebel_X-Wing_Squadron"}, {"XW", "X-Wing"}, {"CC", "Corellian_Corvette"},
}

function EaWR_Stage_Good_Against(ship, localp)
	local parts = {}
	local state = {queries = {}}
	for i = 1, table.getn(EaWR_Stage_Good_Against_Types) do
		local entry = EaWR_Stage_Good_Against_Types[i]
		local answer = "-"
		local record = {kind = "missing"}
		local ok, all = pcall(Find_All_Objects_Of_Type, entry[2])
		if ok and all then
			for j = 1, table.getn(all) do
				local object = all[j]
				local okOwner, owner = pcall(function() return object.Get_Owner() end)
				if answer == "-" and EaWR_Stage_Valid(object) and okOwner and owner == localp then
					local okG, good = pcall(function() return object.Is_Good_Against(ship) end)
					answer = okG and tostring(good) or "E"
					record.kind = okG and "result" or "error"
					if okG then record.value = good end
				end
			end
		elseif not ok then
			answer = "E"
			record.kind = "error"
		end
		state.queries[entry[1]] = record
		table.insert(parts, entry[1] .. "=" .. answer)
	end
	local okH, hull = pcall(function() return ship.Get_Hull() end)
	local okS, shield = pcall(function() return ship.Get_Shield() end)
	state.hull, state.shield = okH and hull or nil, okS and shield or nil
	state.hull_error, state.shield_error = not okH, not okS
	table.insert(parts, "hu" .. (okH and string.format("%.3f", hull) or "E"))
	table.insert(parts, "sh" .. (okS and string.format("%.3f", shield) or "E"))
	local deadly = "E"
	local okD, enemy = pcall(FindDeadlyEnemy, ship)
	state.deadly = {kind = okD and "nil" or "error"}
	if okD then
		deadly = "nil"
		if enemy then
			local okN, name = pcall(function() return enemy.Get_Type().Get_Name() end)
			deadly = okN and tostring(name) or "?"
			state.deadly = {kind = okN and "object" or "error", name = okN and tostring(name) or nil}
		end
	end
	table.insert(parts, "DE=" .. deadly)
	return table.concat(parts, " "), state
end

function EaWR_Stage_Arrived(ship, x, y)
	local sx, sy = EaWR_Stage_XY(ship)
	if not sx then
		return false
	end
	local dx, dy = sx - x, sy - y
	return dx * dx + dy * dy < 60 * 60
end

function EaWR_Stage_Ai_Turn()
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local age = now - d.phase_start
	local localp, enemy = EaWR_Stage_Players()
	local okL, station = pcall(Find_First_Object, d.station)
	local okE, enemy_station = pcall(Find_First_Object, d.enemy_station)
	if not localp or not enemy then
		EaWR_Stage_Error("aiturn: no players")
		return
	end
	if not okL or not EaWR_Stage_Valid(station) then
		EaWR_Stage_Error("aiturn: no local station")
		return
	end
	if not okE or not EaWR_Stage_Valid(enemy_station) then
		EaWR_Stage_Error("aiturn: no enemy station")
		return
	end
	local cycle = d.next_index
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line("AT", age)
		if age < d.wait_for then
			return
		end
		local lx, ly = EaWR_Stage_XY(station)
		local ex, ey = EaWR_Stage_XY(enemy_station)
		if not lx or not ex then
			EaWR_Stage_Error("aiturn: station positions")
			return
		end
		local ux, uy = lx - ex, ly - ey
		local length = EaWR_Stage_Sqrt(ux * ux + uy * uy)
		ux, uy = ux / length, uy / length
		d.at_point = {(lx + ex) / 2, (ly + ey) / 2}
		d.at_astern = {d.at_point[1] + ux * d.aiturn_astern, d.at_point[2] + uy * d.aiturn_astern}
		-- The first leg overshoots the midpoint towards the local side; the second flies back to
		-- it, so the Acclamator ends at rest facing the enemy station, the local side astern.
		d.at_beyond = {d.at_point[1] + ux * d.aiturn_overshoot, d.at_point[2] + uy * d.aiturn_overshoot}
		d.ship = EaWR_Stage_Spawn_At("Acclamator_Assault_Ship", enemy_station, enemy)
		if not d.ship or not EaWR_Stage_Move(d.ship, d.at_beyond[1], d.at_beyond[2], 0) then
			EaWR_Stage_Abandon()
			return
		end
		EaWR_Stage_Set_Phase("leg")
	elseif d.phase == "leg" then
		d.line = "AT c" .. cycle .. " leg +" .. string.format("%.1f", age)
		EaWR_Stage_Camera(d.ship)
		if EaWR_Stage_Arrived(d.ship, d.at_beyond[1], d.at_beyond[2]) and age > 5 or age > 200 then
			if not EaWR_Stage_Move(d.ship, d.at_point[1], d.at_point[2], 0) then
				EaWR_Stage_Abandon()
				return
			end
			EaWR_Stage_Set_Phase("back")
		end
	elseif d.phase == "back" then
		local x, y = EaWR_Stage_XY(d.ship)
		d.line = "AT c" .. cycle .. " back +" .. string.format("%.1f", age)
		EaWR_Stage_Camera(d.ship)
		-- At rest on the midpoint: two services a second apart at the same spot.
		local settled = false
		if x and d.at_last and EaWR_Stage_Arrived(d.ship, d.at_point[1], d.at_point[2]) then
			local dx, dy = x - d.at_last[1], y - d.at_last[2]
			settled = dx * dx + dy * dy < 1
		end
		if d.service - (d.at_last_service or 0) >= 10 then
			d.at_last = x and {x, y} or nil
			d.at_last_service = d.service
		end
		if (settled and age > 5) or age > 120 then
			local victim = EaWR_Stage_Spawn_At("Nebulon_B_Frigate", station, localp)
			if not victim or not EaWR_Stage_Move(victim, d.at_astern[1], d.at_astern[2], 0) then
				if victim then
					table.insert(d.victims, victim)
				end
				EaWR_Stage_Abandon()
				return
			end
			table.insert(d.victims, victim)
			EaWR_Stage_Set_Phase("approach")
		end
	elseif d.phase == "approach" then
		local victim = d.victims[1]
		d.line = "AT c" .. cycle .. " approach +" .. string.format("%.1f", age)
		EaWR_Stage_Camera(d.ship)
		if not EaWR_Stage_Valid(d.ship) or not EaWR_Stage_Valid(victim) then
			EaWR_Stage_Abandon("aiturn: lost a ship")
			return
		end
		if EaWR_Stage_Arrived(victim, d.at_astern[1], d.at_astern[2]) and age > 5 or age > 150 then
			if not EaWR_Stage_Call("resume-ai", Suspend_AI, 0) then
				EaWR_Stage_Abandon()
				return
			end
			d.at_h0 = EaWR_Stage_Bone_Heading(d.ship)
			d.at_x0, d.at_y0 = EaWR_Stage_XY(d.ship)
			d.at_shield0 = nil
			local okS, shield = pcall(function() return victim.Get_Shield() end)
			d.at_shield0 = okS and type(shield) == "number" and shield or nil
			d.at_hull0 = EaWR_Stage_Hull(victim)
			d.at_tt, d.at_tm, d.at_th = nil, nil, nil
			d.at_log = 0
			local target0 = "nil"
			local okT0, t0 = pcall(function() return d.ship.Get_Attack_Target() end)
			if okT0 and t0 then
				local okN0, name0 = pcall(function() return t0.Get_Type().Get_Name() end)
				target0 = okN0 and tostring(name0) or "?"
			end
			local okO0, orders0 = pcall(function() return d.ship.Has_Active_Orders() end)
			d.at_sample = {cycle = cycle, age = 0, heading0 = d.at_h0, x = d.at_x0, y = d.at_y0,
			               target = target0, orders = okO0 and orders0}
			pcall(DebugMessage, "EAWR AT c" .. cycle .. " t0 now " .. string.format("%.1f", now) ..
				" h0 " .. string.format("%.1f", d.at_h0 and EaWR_Stage_Degrees(d.at_h0) or 999) ..
				" tg" .. target0 .. " ao" .. tostring(okO0 and orders0) ..
				" x" .. string.format("%.0f", d.at_x0 or 0) .. " y" .. string.format("%.0f", d.at_y0 or 0))
			EaWR_Stage_Set_Phase("watch")
		end
	elseif d.phase == "watch" then
		local victim = d.victims[1]
		EaWR_Stage_Camera(d.ship)
		local h = EaWR_Stage_Valid(d.ship) and EaWR_Stage_Bone_Heading(d.ship) or nil
		local a = (h and d.at_h0) and EaWR_Stage_Degrees(h - d.at_h0) or nil
		local x, y = nil, nil
		if EaWR_Stage_Valid(d.ship) then
			x, y = EaWR_Stage_XY(d.ship)
		end
		local moved = (x and d.at_x0) and EaWR_Stage_Sqrt((x - d.at_x0) * (x - d.at_x0) + (y - d.at_y0) * (y - d.at_y0)) or nil
		local shield, hull = nil, nil
		if EaWR_Stage_Valid(victim) then
			local okS, value = pcall(function() return victim.Get_Shield() end)
			shield = okS and type(value) == "number" and value or nil
			hull = EaWR_Stage_Hull(victim)
		end
		if a and (a > 10 or a < -10) and not d.at_tt then
			d.at_tt = age
		end
		if moved and moved > 20 and not d.at_tm then
			d.at_tm = age
		end
		local damaged = (shield and d.at_shield0 and shield < d.at_shield0 - 0.0001) or
			(hull and d.at_hull0 and hull < d.at_hull0 - 0.0001) or (not EaWR_Stage_Valid(victim))
		if damaged and not d.at_th then
			d.at_th = age
		end
		local function at(value)
			return value and string.format("%.1f", value) or "-"
		end
		d.line = "AT c" .. cycle .. " +" .. at(age) .. " a" .. at(a) .. " d" .. at(moved) .. " tt" .. at(d.at_tt) ..
			" tm" .. at(d.at_tm) .. " th" .. at(d.at_th)
		d.at_log = d.at_log - 1
		if d.at_log <= 0 then
			d.at_log = 5
			local target = "nil"
			local okT, t = pcall(function() return d.ship.Get_Attack_Target() end)
			if okT and t then
				local okN, name = pcall(function() return t.Get_Type().Get_Name() end)
				target = okN and tostring(name) or "?"
			end
			local okO, orders = pcall(function() return d.ship.Has_Active_Orders() end)
			-- Preserve the same half-second observations as raw values for debugger reads.
			d.at_sample = {cycle = cycle, age = age, angle = a, moved = moved,
			               target = target, orders = okO and orders, shield = shield, hull = hull,
			               x = x, y = y, tt = d.at_tt, tm = d.at_tm, th = d.at_th}
			pcall(DebugMessage, "EAWR AT c" .. cycle .. " t" .. at(age) .. " a" .. at(a) .. " d" .. at(moved) ..
				" tg" .. target .. " ao" .. tostring(okO and orders) .. " sh" .. at(shield) .. " hu" .. at(hull) ..
				" x" .. at(x) .. " y" .. at(y) ..
				" tt" .. at(d.at_tt) .. " tm" .. at(d.at_tm) .. " th" .. at(d.at_th))
			d.at_ga = (d.at_ga or 0) - 1
			if d.at_ga <= 0 then
				d.at_ga = 4
				local text, state = EaWR_Stage_Good_Against(d.ship, localp)
				d.at_good_against = state
				pcall(DebugMessage, "EAWR GA c" .. cycle .. " t" .. at(age) .. " " .. text)
			end
		end
		if age >= d.aiturn_watch then
			pcall(DebugMessage, "EAWR AT c" .. cycle .. " end tt" .. at(d.at_tt) .. " tm" .. at(d.at_tm) .. " th" .. at(d.at_th))
			EaWR_Stage_Call("suspend-ai", Suspend_AI, 1)
			EaWR_Stage_Dispose(EaWR_Stage_Owned())
			d.ship = nil
			d.victims = {}
			d.at_last = nil
			d.at_last_service = nil
			d.next_index = d.next_index + 1
			EaWR_Stage_Set_Phase("wait")
			d.wait_for = 3
		end
	end
end

function EaWR_Stage_Deaths(fighters)
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local age = now - d.phase_start
	local wrecks = d.scenario == "wrecks"
	local list = fighters and d.fighter_squadrons or (wrecks and d.wreck_ships or d.death_ships)
	local prefix = fighters and "FT " or (wrecks and "WK " or "DT ")
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line(string.sub(prefix, 1, 2), age)
		if age >= d.wait_for then
			EaWR_Stage_Set_Phase("spawn")
		end
		return
	end
	if d.phase == "spawn" then
		local entry = list[d.next_index]
		d.next_index = (d.next_index >= table.getn(list)) and 1 or d.next_index + 1
		local _, enemy = EaWR_Stage_Players()
		if not enemy then
			EaWR_Stage_Error("no enemy player")
			EaWR_Stage_Set_Phase("wait")
			return
		end
		local units = EaWR_Stage_Spawn(entry[1], enemy)
		if not units then
			EaWR_Stage_Set_Phase("wait")
			return
		end
		d.err = nil
		d.enemy = enemy
		d.entry = entry
		if wrecks then
			-- Local ships beside the victim finish it with their own weapons.
			local localp = EaWR_Stage_Players()
			d.helpers = {}
			for i = 1, table.getn(d.wreck_helpers) do
				local helper = EaWR_Stage_Spawn(d.wreck_helpers[i], localp)
				if not helper then
					EaWR_Stage_Abandon()
					return
				end
				table.insert(d.helpers, helper[1])
			end
		end
		d.tag = fighters and entry[3] or entry[2]
		d.health = fighters and entry[4] or entry[3]
		d.victims = fighters and {} or {units[1]}
		d.kills = 0
		d.last_kill = nil
		d.forced = ""
		d.alive_count = table.getn(d.victims)
		EaWR_Stage_Set_Phase("damage")
		d.line = prefix .. d.tag .. " spawn"
		return
	end
	if fighters and table.getn(d.victims) == 0 then
		-- The squadron's craft exist from the service after the spawn.
		d.victims = EaWR_Stage_Craft(d.entry[2], d.enemy)
		d.alive_count = table.getn(d.victims)
		if d.alive_count == 0 then
			if age > 3 then
				EaWR_Stage_Error("no " .. d.entry[2] .. " craft")
				EaWR_Stage_Set_Phase("wait")
			end
			return
		end
	end
	local living = EaWR_Stage_Living(d.victims)
	local alive = table.getn(living)
	if alive < d.alive_count then
		d.kills = d.kills + (d.alive_count - alive)
		d.last_kill = now
		d.alive_count = alive
	end
	if living[1] and (fighters or d.kills == 0) and not EaWR_Stage_Camera(living[1]) then
		EaWR_Stage_Abandon()
		return
	end
	if wrecks and living[1] and (not d.attack_at or now - d.attack_at >= d.wreck_attack_every) then
		-- The AI is suspended, so the helpers fire only on an order; it is repeated in case a target is lost.
		d.attack_at = now
		for i = 1, table.getn(d.helpers) do
			local helper, victim = d.helpers[i], living[1]
			if EaWR_Stage_Valid(helper) and not EaWR_Stage_Call("attack", function() return helper.Attack_Target(victim) end) then
				EaWR_Stage_Abandon()
				return
			end
		end
	end
	local state
	if d.last_kill then
		state = (fighters and ("k" .. d.kills) or "dead") .. " +" .. EaWR_Stage_Seconds(d.last_kill)
	else
		state = d.phase .. " +" .. string.format("%.1f", age)
		if living[1] then
			local hull = EaWR_Stage_Hull(living[1])
			if hull then
				state = state .. " h" .. string.format("%.0f", hull * 100)
			end
		end
	end
	d.line = prefix .. d.tag .. d.forced .. " " .. state
	if d.phase == "damage" then
		local done = EaWR_Stage_Damage(living, d.health)
		if done == nil then
			EaWR_Stage_Abandon()
			return
		end
		if done or age >= d.damage_time then
			EaWR_Stage_Set_Phase("kill")
		end
	elseif d.phase == "kill" then
		local finished
		if fighters then
			finished = alive == 0 and d.last_kill and now - d.last_kill >= d.after_last_kill
			finished = finished or (d.first_kill_time and now - d.first_kill_time >= d.squadron_time)
		else
			finished = d.last_kill and now - d.last_kill >= (wrecks and d.wreck_after or d.after_death)
		end
		if d.last_kill and not d.first_kill_time then
			d.first_kill_time = d.last_kill
		end
		local kill_timeout = wrecks and d.wreck_kill_timeout or d.kill_timeout
		if not d.last_kill and age >= kill_timeout then
			-- The line says SK only once the forced kill went through; a refused one ends the case.
			for i = 1, alive do
				local victim = living[i]
				if not EaWR_Stage_Call("kill", function() return victim.Take_Damage(1000000) end) then
					EaWR_Stage_Abandon()
					return
				end
			end
			d.forced = " SK"
		end
		-- Never stuck on one victim: the next spawn follows in any case.
		finished = finished or age >= kill_timeout + (wrecks and d.wreck_after + 10 or d.squadron_time)
		if finished then
			-- A failed despawn has posted its ERR line and killed the craft instead.
			EaWR_Stage_Dispose(living)
			EaWR_Stage_Dispose(d.helpers)
			d.helpers = {}
			d.first_kill_time = nil
			d.victims = {}
			EaWR_Stage_Set_Phase("wait")
			d.wait_for = 1
		end
	end
end

-- #453: one killing hit on a station decides the battle (space-victory VT-02); nothing else is
-- staged, so the stills show the message and then the battle end dialog.
function EaWR_Stage_Outcome(win)
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local age = now - d.phase_start
	local tag = "VD " .. (win and "victory" or "defeat")
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line(tag, age)
		if age >= d.wait_for then
			EaWR_Stage_Set_Phase("kill")
		end
		return
	end
	if d.phase == "kill" then
		local name = win and d.enemy_station or d.station
		local ok, station = pcall(Find_First_Object, name)
		if not ok or not EaWR_Stage_Valid(station) then
			EaWR_Stage_Error("no " .. name)
		else
			EaWR_Stage_Camera(station, true)
			if EaWR_Stage_Call("kill", function() return station.Take_Damage(100000000) end) then
				d.killed_at = now
			end
		end
		EaWR_Stage_Set_Phase("done")
		return
	end
	if d.err then
		d.line = d.err
	else
		d.line = tag .. (d.killed_at and (" +" .. EaWR_Stage_Seconds(d.killed_at)) or " not killed")
	end
end

-- #515: one subject at a time under the camera, still, so the parked pointer hovers it.
function EaWR_Stage_Reticle()
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local age = now - d.phase_start
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line("RT", age)
		if age >= d.wait_for then
			EaWR_Stage_Set_Phase("spawn")
		end
		return
	end
	if d.phase == "spawn" then
		local entry = d.reticle_subjects[d.next_index]
		d.next_index = (d.next_index >= table.getn(d.reticle_subjects)) and 1 or d.next_index + 1
		d.tag = entry[2]
		d.err = nil
		if not entry[1] then
			local ok, station = pcall(Find_First_Object, d.station)
			if not ok or not EaWR_Stage_Valid(station) then
				EaWR_Stage_Error("no " .. d.station)
				EaWR_Stage_Set_Phase("wait")
				d.wait_for = 2
				return
			end
			d.subject = station
			if not EaWR_Stage_Camera(station, true) then
				d.subject = nil
				EaWR_Stage_Abandon()
				return
			end
			EaWR_Stage_Set_Phase("hold")
			d.line = "RT " .. d.tag .. " hold +0.0"
			return
		end
		local localp = EaWR_Stage_Players()
		local units = EaWR_Stage_Spawn(entry[1], localp)
		if not units then
			EaWR_Stage_Set_Phase("wait")
			d.wait_for = 2
			return
		end
		d.ship = units[1]
		d.subject = d.ship
		if not EaWR_Stage_Camera(d.ship, true) then
			d.subject = nil
			EaWR_Stage_Abandon()
			return
		end
		local x, y, z = EaWR_Stage_XY(d.ship)
		if not x then
			d.subject = nil
			EaWR_Stage_Abandon("position " .. d.tag)
			return
		end
		-- Towards the map centre, or along +X when already near it.
		local length = EaWR_Stage_Sqrt(x * x + y * y)
		local ux, uy = 1, 0
		if length > 1500 then
			ux, uy = -x / length, -y / length
		end
		if not EaWR_Stage_Move(d.ship, x + ux * d.reticle_leg, y + uy * d.reticle_leg, z) then
			d.subject = nil
			EaWR_Stage_Abandon()
			return
		end
		EaWR_Stage_Set_Phase("leg")
		d.line = "RT " .. d.tag .. " leg +0.0"
		return
	end
	if not EaWR_Stage_Valid(d.subject) then
		d.line = "RT " .. tostring(d.tag) .. " lost"
		d.ship = nil
		d.subject = nil
		EaWR_Stage_Set_Phase("wait")
		d.wait_for = 2
		return
	end
	if not EaWR_Stage_Camera(d.subject) then
		d.subject = nil
		EaWR_Stage_Abandon()
		return
	end
	d.line = "RT " .. d.tag .. " " .. d.phase .. " +" .. string.format("%.1f", age)
	if d.phase == "leg" then
		if age >= d.reticle_leg_time then
			if not EaWR_Stage_Stop(d.ship) then
				d.subject = nil
				EaWR_Stage_Abandon()
				return
			end
			EaWR_Stage_Set_Phase("hold")
		end
	elseif d.phase == "hold" and age >= d.reticle_hold then
		-- The station stays; a spawned ship goes (a failed despawn kills it instead).
		if d.ship then
			EaWR_Stage_Dispose({d.ship})
		end
		d.ship = nil
		d.subject = nil
		EaWR_Stage_Set_Phase("wait")
		d.wait_for = 2
	end
end

function EaWR_Stage_Attack_Flash()
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local age = now - d.phase_start
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line("AF", age)
		if age >= d.wait_for then
			EaWR_Stage_Set_Phase("spawn")
		end
		return
	end
	if d.phase == "spawn" then
		local localp, enemy = EaWR_Stage_Players()
		if not localp or not enemy then
			EaWR_Stage_Error("no players")
			EaWR_Stage_Set_Phase("wait")
			d.wait_for = 2
			return
		end
		local own = EaWR_Stage_Spawn(d.flash_own, localp, Create_Position(-700, 0, 0))
		local foe = EaWR_Stage_Spawn(d.flash_enemy, enemy, Create_Position(700, 0, 0))
		if not own or not foe then
			EaWR_Stage_Set_Phase("wait")
			d.wait_for = 2
			return
		end
		d.ship = own[1]
		d.subject = foe[1]
		d.helpers = {foe[1]}
		for i = 1, table.getn(own) do
			EaWR_Stage_Call("invulnerable", function() return own[i].Make_Invulnerable(true) end)
		end
		EaWR_Stage_Call("invulnerable", function() return foe[1].Make_Invulnerable(true) end)
		EaWR_Stage_Call("prevent-fire", function() return foe[1].Prevent_Opportunity_Fire(true) end)
		EaWR_Stage_Call("select", function() return localp.Select_Object(d.ship) end)
		EaWR_Stage_Call("camera", Point_Camera_At, d.subject)
		d.tag = "AF"
		EaWR_Stage_Set_Phase("hold")
		d.line = "AF hold +0.0"
		return
	end
	d.line = "AF " .. d.phase .. " +" .. string.format("%.1f", age)
	-- The route's refocus step can scroll the camera: keep the enemy at the screen centre.
	if d.phase == "hold" and EaWR_Stage_Valid(d.subject) then
		EaWR_Stage_Call("camera", Point_Camera_At, d.subject)
	end
	if d.phase == "hold" and age >= d.flash_hold then
		EaWR_Stage_Dispose({d.ship, d.subject})
		d.ship = nil
		d.subject = nil
		d.helpers = {}
		EaWR_Stage_Set_Phase("wait")
		d.wait_for = 2
	end
end

-- #3935 backdrop: one In_Background unit held while the stills run.
function EaWR_Stage_Backdrop()
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local age = now - d.phase_start
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line("BD", age)
		if age >= d.wait_for then
			local units = EaWR_Stage_Spawn(d.backdrop_type, (EaWR_Stage_Players()),
				Create_Position(d.backdrop_at[1], d.backdrop_at[2], d.backdrop_at[3]))
			if not units then
				d.wait_for = 2
				EaWR_Stage_Set_Phase("wait")
				return
			end
			d.ship = units[1]
			EaWR_Stage_Call("invulnerable", function() return d.ship.Make_Invulnerable(true) end)
			EaWR_Stage_Set_Phase("free")
		end
		return
	end
	if not EaWR_Stage_Valid(d.ship) then
		d.line = "BD lost"
		d.ship = nil
		EaWR_Stage_Set_Phase("wait")
		d.wait_for = 2
		return
	end
	if d.phase == "free" and age >= d.backdrop_free then
		EaWR_Stage_Set_Phase("follow")
	end
	if d.phase == "follow" then
		EaWR_Stage_Camera(d.ship)
	end
	local x, y, z = EaWR_Stage_XY(d.ship)
	d.line = "BD " .. d.phase .. " +" .. string.format("%.0f", age) .. " x" .. string.format("%.0f", x or 0) ..
		" y" .. string.format("%.0f", y or 0) .. " z" .. string.format("%.0f", z or 0)
end

-- #601 melee: the melee benchmark's size S (apps/path_bench/melee.cpp) staged in the retail game.
-- Each side's ships and squadrons spawn at its own station, go to their places in two lines
-- front_gap apart across the map centre (a teleport when the engine takes one, else a move and
-- a gather wait), then every ship attacks the enemy ship at its own place in the order and every
-- squadron attack-moves onto the enemy line's centre. A cycle ends when a side has nothing left
-- or after melee_fight seconds; what is left goes and the next cycle starts.
function EaWR_Stage_Melee_Places(entries, direction)
	local d = EaWR_Stage
	local places = {}
	local column, rank = 0, 0
	local first = true
	for e = 1, table.getn(entries) do
		local entry = entries[e]
		local squadron = entry[3]
		if squadron and first then
			column, rank = 0, 0
			first = false
		end
		for copy = 1, entry[2] do
			local x
			local y
			if squadron then
				x = direction * (d.melee_gap / 2 + rank * d.melee_squadron_depth)
				y = (2 * column - 7) * d.melee_squadron_spacing / 2
			else
				x = direction * (d.melee_gap / 2 + 250 + rank * d.melee_rank_depth)
				y = (2 * column - 7) * d.melee_ship_spacing / 2
			end
			table.insert(places, {entry[1], x, y, squadron})
			column = column + 1
			if column == 8 then
				column = 0
				rank = rank + 1
			end
		end
	end
	return places
end

-- Puts the unit at the place: a teleport if one of the engine's forms takes it, else a move.
-- Returns the form that worked ("T", "F", "G") or "M" for a move, nil when nothing did.
function EaWR_Stage_Melee_Place(unit, x, y)
	local position = Create_Position(x, y, 0)
	local forms = {
		{"T", function() return unit.Teleport(position) end},
		{"F", function() return unit.Teleport_And_Face(position) end},
		{"G", function() return Teleport(unit, position) end},
	}
	for i = 1, table.getn(forms) do
		local ok, result = pcall(forms[i][2])
		if ok and result ~= false then
			local px, py = EaWR_Stage_XY(unit)
			if px and (px - x) * (px - x) + (py - y) * (py - y) < 250000 then
				return forms[i][1]
			end
		end
	end
	local ok, result = pcall(function() return unit.Move_To(position) end)
	if ok and result ~= false then
		return "M"
	end
	return nil
end

function EaWR_Stage_Melee_Count(side)
	local ships, squadrons = 0, 0
	for i = 1, table.getn(side) do
		local unit = side[i]
		if EaWR_Stage_Valid(unit.object) then
			local hull = EaWR_Stage_Hull(unit.object)
			if hull == nil or hull > 0 then
				if unit.squadron then
					squadrons = squadrons + 1
				else
					ships = ships + 1
				end
			end
		end
	end
	return ships, squadrons
end

function EaWR_Stage_Melee_Line(now)
	local d = EaWR_Stage
	local rs, rq = EaWR_Stage_Melee_Count(d.melee_sides[1])
	local es, eq = EaWR_Stage_Melee_Count(d.melee_sides[2])
	d.timeline_sample = {scenario = d.scenario, phase = d.phase, service = d.service, now = now,
	                     age = now - d.phase_start, cycle = d.cycle, form = d.melee_form,
	                     rebel_ships = rs, rebel_squadrons = rq, empire_ships = es, empire_squadrons = eq}
	d.line = "ML c" .. d.cycle .. " " .. d.phase .. " +" .. EaWR_Stage_Seconds(d.phase_start) .. " R" .. rs .. "/" ..
		rq .. " E" .. es .. "/" .. eq .. " " .. tostring(d.melee_form) .. " t" .. string.format("%.0f", now)
	return rs + rq, es + eq
end

function EaWR_Stage_Melee_Objects()
	local d = EaWR_Stage
	local objects = {}
	for s = 1, table.getn(d.melee_sides or {}) do
		local side = d.melee_sides[s]
		for i = 1, table.getn(side) do
			table.insert(objects, side[i].object)
		end
	end
	return objects
end

function EaWR_Stage_Melee_Camera()
	local d = EaWR_Stage
	d.camera_wait = d.camera_wait - 1
	if d.camera_wait > 0 then
		return
	end
	d.camera_wait = d.camera_every
	-- The first living ship of either side, nearest the centre by placement order.
	for s = 1, 2 do
		local side = d.melee_sides[s]
		for i = 1, table.getn(side) do
			if not side[i].squadron and EaWR_Stage_Valid(side[i].object) then
				pcall(Point_Camera_At, side[i].object)
				return
			end
		end
	end
end

function EaWR_Stage_Melee()
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line("ML", now - d.phase_start)
		if now - d.phase_start < d.wait_for then
			return
		end
		local localp, enemy = EaWR_Stage_Players()
		if not localp or not enemy then
			EaWR_Stage_Error("melee: no players")
			return
		end
		d.err = nil
		d.cycle = (d.cycle or 0) + 1
		d.melee_sides = {{}, {}}
		d.melee_form = nil
		local owners = {localp, enemy}
		local rosters = {d.melee_rebel, d.melee_empire}
		local anchors = {d.station, d.enemy_station}
		for s = 1, 2 do
			local places = EaWR_Stage_Melee_Places(rosters[s], s == 1 and -1 or 1)
			local okA, anchor = pcall(Find_First_Object, anchors[s])
			for i = 1, table.getn(places) do
				local place = places[i]
				local ok, units = pcall(function()
					return Spawn_Unit(Find_Object_Type(place[1]), okA and anchor or Find_First_Object(d.station), owners[s])
				end)
				if ok and units and units[1] then
					local form = EaWR_Stage_Melee_Place(units[1], place[2], place[3])
					if form and (d.melee_form == nil or form ~= "M") then
						d.melee_form = form
					end
					table.insert(d.melee_sides[s], {object = units[1], squadron = place[4], x = place[2], y = place[3]})
				else
					EaWR_Stage_Error("spawn " .. place[1] .. " " .. tostring(units))
				end
			end
		end
		EaWR_Stage_Set_Phase(d.melee_form == "M" and "gather" or "settle")
		return
	end
	EaWR_Stage_Melee_Camera()
	local rebels, empire = EaWR_Stage_Melee_Line(now)
	local age = now - d.phase_start
	if d.phase == "gather" or d.phase == "settle" then
		if age < (d.phase == "gather" and d.melee_gather or d.melee_settle) then
			return
		end
		-- Ship i attacks the enemy ship at the same place in the order (scaled to the enemy's
		-- count); every squadron attack-moves onto the enemy ships' centre.
		for s = 1, 2 do
			local side = d.melee_sides[s]
			local enemies = {}
			local centre_x = 0
			for i = 1, table.getn(d.melee_sides[3 - s]) do
				local unit = d.melee_sides[3 - s][i]
				if not unit.squadron then
					table.insert(enemies, unit)
					centre_x = centre_x + unit.x
				end
			end
			local count = table.getn(enemies)
			if count > 0 then
				centre_x = centre_x / count
			end
			local ships = 0
			for i = 1, table.getn(side) do
				if not side[i].squadron then
					ships = ships + 1
				end
			end
			local ship = 0
			for i = 1, table.getn(side) do
				local unit = side[i]
				if unit.squadron or count == 0 then
					pcall(function() return unit.object.Attack_Move(Create_Position(centre_x, 0, 0)) end)
				else
					-- enemies[floor(ship * count / ships) + 1] without a math library.
					local index = 1
					while index < count and index * ships <= ship * count do
						index = index + 1
					end
					local target = enemies[index].object
					local ok, result = pcall(function() return unit.object.Attack_Target(target) end)
					if not ok or result == false then
						pcall(function() return unit.object.Attack_Move(target) end)
					end
					ship = ship + 1
				end
			end
		end
		EaWR_Stage_Set_Phase("fight")
		return
	end
	if d.phase == "fight" and (rebels == 0 or empire == 0 or age >= d.melee_fight) then
		EaWR_Stage_Dispose(EaWR_Stage_Melee_Objects())
		d.melee_sides = {{}, {}}
		EaWR_Stage_Set_Phase("wait")
		d.wait_for = 3
	end
end

-- A stationary authored generator model for the attached-particle eye check (BP-67).
-- The local player owns the subject so the normal capture lobby can stay Rebel versus Empire.
function EaWR_Stage_Shield_Generator()
	local d = EaWR_Stage
	if d.err then return end
	if EaWR_Stage_Now() - d.phase_start < d.start_wait then return end
	if not EaWR_Stage_Valid(d.ship) then
		local units = Spawn_Unit(Find_Object_Type("Underworld_Star_Base_1"),
			Create_Position(-2200, 1500, 0), Find_Player("local"))
		if not units or not EaWR_Stage_Valid(units[1]) then error("generator spawn failed") end
		d.ship = units[1]
		if d.ship.Prevent_Opportunity_Fire(true) == false then error("generator fire suppression refused") end
	end
	EaWR_Stage_Camera(d.ship, false)
	d.line = "FX shieldgen intact " .. EaWR_Stage_Seconds(d.phase_start)
end

-- The owner's upward MC80-versus-Acclamator shot geometry, held for repeated captures.
function EaWR_Stage_Bolts()
	local d = EaWR_Stage
	if d.err or EaWR_Stage_Now() - d.phase_start < d.start_wait then return end
	local localp, enemy = EaWR_Stage_Players()
	if not localp or not enemy then error("bolt players unavailable") end
	if not EaWR_Stage_Valid(d.ship) then
		local units = Spawn_Unit(Find_Object_Type("Calamari_Cruiser"), Create_Position(-2200, 1500, 0), localp)
		if not units or not EaWR_Stage_Valid(units[1]) then error("bolt shooter spawn failed") end
		d.ship = units[1]
	end
	if not EaWR_Stage_Valid(d.victims[1]) then
		local units = Spawn_Unit(Find_Object_Type("Acclamator_Assault_Ship"), Create_Position(-2200, 2300, 0), enemy)
		if not units or not EaWR_Stage_Valid(units[1]) then error("bolt target spawn failed") end
		d.victims = {units[1]}
		if d.victims[1].Prevent_Opportunity_Fire(true) == false then error("bolt target fire suppression refused") end
		if d.ship.Attack_Target(d.victims[1]) == false then error("bolt attack refused") end
	end
	EaWR_Stage_Camera(d.ship, false)
	d.line = "FX bolts north " .. EaWR_Stage_Seconds(d.phase_start)
end

-- Overseer shield regeneration: a probe ship with the Overseer's numbers (EAWR_SHIELDREGEN_PROBE, built into the
-- session mod: 6000 shield, refresh 1500, a 2.0 s recharge interval, a big energy pool) takes a burst of hits and
-- is then left alone. Every service (1/30 s) the line gives the shield and hull fractions and the seconds since the
-- last hit, so a recording of the battle shows the delay to the first regeneration, the tick interval and the tick
-- size. Cases alternate: a burst that leaves shield (3000 of 6000) and one that depletes it.
-- Line: "SR c<case> <wait|burst|rest> +<s since the last hit> S<shield fraction> H<hull fraction> t<game s>".
function EaWR_Stage_Shield_Regen()
	local d = EaWR_Stage
	d.service_rate = 1 / 30
	d.post_every = 1
	if d.err then return end
	if EaWR_Stage_Now() - d.phase_start < d.start_wait then return end
	local localp = Find_Player("local")
	if not EaWR_Stage_Valid(d.ship) then
		local units = Spawn_Unit(Find_Object_Type("EAWR_SHIELDREGEN_PROBE"), Create_Position(-2200, 1500, 0), localp)
		if not units or not EaWR_Stage_Valid(units[1]) then error("probe ship spawn failed") end
		d.ship = units[1]
		d.sr = {case = 0, hits = 0, last_hit = nil, next_hit = nil, phase = "wait", phase_at = EaWR_Stage_Now()}
		if d.ship.Prevent_Opportunity_Fire(true) == false then error("probe fire suppression refused") end
		EaWR_Stage_Camera(d.ship, true)
	end
	local s = d.sr
	local now = EaWR_Stage_Now()
	EaWR_Stage_Camera(d.ship, false)
	local hit_amounts = {600, 600, 600, 600, 600, 1500, 1500, 1500, 1500, 1500}
	local hit_count = 5
	if s.phase == "wait" and now - s.phase_at >= 3 then
		s.case = s.case + 1
		s.depleting = not s.depleting
		s.hits = 0
		s.phase = "burst"
		s.phase_at = now
	end
	if s.phase == "burst" and (not s.next_hit or now >= s.next_hit) then
		local amount = hit_amounts[s.hits + 1 + (s.depleting and 5 or 0)]
		if not EaWR_Stage_Call("hit", function() return d.ship.Take_Damage(amount) end) then return end
		s.hits = s.hits + 1
		s.last_hit = now
		s.next_hit = now + 0.1
		if s.hits >= hit_count then
			s.phase = "rest"
			s.phase_at = now
		end
	end
	if s.phase == "rest" and now - s.phase_at >= 14 then
		s.phase = "wait"
		s.phase_at = now
		s.next_hit = nil
	end
	local shield = 0
	local ok, value = pcall(function() return d.ship.Get_Shield() end)
	if ok and type(value) == "number" then shield = value end
	local hull = EaWR_Stage_Hull(d.ship) or 0
	local since = s.last_hit and (now - s.last_hit) or 0
	d.line = string.format("SR c%d %s +%.2f S%.4f H%.4f t%.2f", s.case, s.phase, since, shield, hull, now)
end

-- Shield regeneration under real weapon fire, with the mod chain's real Overseer type. Enemy shooters attack it in
-- windows (sustained, short bursts with gaps, stop); a fresh ship for every weapon set, held at full health by
-- Set_Cannot_Be_Killed, with its own fire suppressed. Every service gives a line "SF <set> <step> <fire|quiet>
-- +<s in the step> S<shield fraction> H<hull fraction> n<shooters alive> t<game s>".
-- Sets: turbolaser (Victory_Destroyer), laser (TIE_Fighter_Squadron), torpedo (TIE_Bomber_Squadron),
-- ion (Y-Wing_Squadron), heavy (three Victory_Destroyer: empties the shield and keeps firing into the wait).
function EaWR_Stage_Shield_Fire_Sets()
	return {
		{"turbo", "Victory_Destroyer", 1},
		{"laser", "TIE_Fighter_Squadron", 3},
		{"torpedo", "TIE_Bomber_Squadron", 3},
		{"ion", "Y-Wing_Squadron", 3},
		{"heavy", "Victory_Destroyer", 3},
	}
end

function EaWR_Stage_Shield_Fire_Shooting(on)
	local d = EaWR_Stage
	for i = 1, table.getn(d.victims) do
		local shooter = d.victims[i]
		if EaWR_Stage_Valid(shooter) then
			if on then
				pcall(function() shooter.Prevent_Opportunity_Fire(false) end)
				pcall(function() shooter.Attack_Target(d.ship) end)
			else
				pcall(function() shooter.Prevent_Opportunity_Fire(true) end)
				pcall(function() shooter.Stop() end)
			end
		end
	end
end

function EaWR_Stage_Shield_Fire()
	local d = EaWR_Stage
	d.service_rate = 1 / 30
	d.post_every = 1
	if d.err then return end
	if EaWR_Stage_Now() - d.phase_start < d.start_wait then return end
	local localp, enemy = EaWR_Stage_Players()
	if not localp or not enemy then error("shield fire players unavailable") end
	-- {length in seconds, firing}
	local plan = {{6, false}, {20, true}, {10, false}, {2, true}, {1, false}, {2, true}, {3, false},
		{2, true}, {6, false}, {2, true}, {12, false}}
	local sets = EaWR_Stage_Shield_Fire_Sets()
	local s = d.sr
	if not s then
		s = {set = 1, step = 0, step_at = EaWR_Stage_Now(), step_end = EaWR_Stage_Now()}
		d.sr = s
	end
	local now = EaWR_Stage_Now()
	if s.set > table.getn(sets) then
		d.line = "SF done t" .. string.format("%.2f", now)
		return
	end
	local set = sets[s.set]
	if s.step == 0 then
		local units = Spawn_Unit(Find_Object_Type("Commerce_Guild_Light_Cruiser_CIS"), Create_Position(-2200, 1500, 0), localp)
		if not units or not EaWR_Stage_Valid(units[1]) then error("overseer spawn failed") end
		d.ship = units[1]
		if d.ship.Prevent_Opportunity_Fire(true) == false then error("overseer fire suppression refused") end
		pcall(function() d.ship.Set_Cannot_Be_Killed(true) end)
		d.victims = {}
		for i = 1, set[3] do
			local shooters = Spawn_Unit(Find_Object_Type(set[2]), Create_Position(-2200 + 250 * (i - 2), 2900, 0), enemy)
			if not shooters or not EaWR_Stage_Valid(shooters[1]) then error("shooter spawn failed " .. set[2]) end
			table.insert(d.victims, shooters[1])
		end
		EaWR_Stage_Shield_Fire_Shooting(false)
		EaWR_Stage_Camera(d.ship, true)
		s.step = 1
		s.step_at = now
		s.step_end = now + plan[1][1]
	elseif now >= s.step_end then
		s.step = s.step + 1
		if s.step > table.getn(plan) then
			EaWR_Stage_Dispose(d.victims)
			EaWR_Stage_Dispose({d.ship})
			d.victims = {}
			d.ship = nil
			s.set = s.set + 1
			s.step = 0
			return
		end
		s.step_at = now
		s.step_end = now + plan[s.step][1]
		EaWR_Stage_Shield_Fire_Shooting(plan[s.step][2])
	elseif plan[s.step][2] then
		-- Keep the attack order alive: a fighter run ends and needs ordering again.
		s.reorder = (s.reorder or 0) + 1
		if s.reorder >= 45 then
			s.reorder = 0
			EaWR_Stage_Shield_Fire_Shooting(true)
		end
	end
	if s.step == 0 then return end
	EaWR_Stage_Camera(d.ship, false)
	local shield = -1
	local ok, value = pcall(function() return d.ship.Get_Shield() end)
	if ok and type(value) == "number" then shield = value end
	local hull = EaWR_Stage_Hull(d.ship) or -1
	local alive = 0
	for i = 1, table.getn(d.victims) do
		if EaWR_Stage_Valid(d.victims[i]) then alive = alive + 1 end
	end
	d.line = string.format("SF %s %d %s +%.2f S%.4f H%.4f n%d t%.2f", set[1], s.step,
		plan[s.step][2] and "fire" or "quiet", now - s.step_at, shield, hull, alive, now)
end

function EaWR_Stage_Service()
	local d = EaWR_Stage
	d.service = d.service + 1
	-- Retail reads the scoring script's ServiceRate on every service.
	ServiceRate = d.service_rate
	if not d.started then
		d.started = true
		d.line = "STG " .. tostring(d.scenario) .. " start"
		d.phase_start = EaWR_Stage_Now()
	end
	if not d.ai_suspended and d.scenario ~= "pause" and d.scenario ~= "pause_wings" and d.scenario ~= "reinforce_observe" then
		-- The AI player keeps its fleet home, so no fight crosses the staging; nothing is
		-- staged until that call goes through.
		if not EaWR_Stage_Call("suspend-ai", Suspend_AI, 1) then
			pcall(EaWR_Stage_Show)
			return
		end
		d.ai_suspended = true
	end
	-- An error in the staging itself shows as its line and never ends the scoring script.
	local ok, message = pcall(EaWR_Stage_Step)
	if not ok then
		EaWR_Stage_Error("step " .. tostring(message))
	end
	pcall(EaWR_Stage_Show)
end

-- #9412: the hero tray's automatic-ability highlight. Two rebel heroes whose automatic abilities are on are
-- spawned for the local player at the local station; the tray's highlight ring then animates by itself. The
-- line names the game seconds since the spawn, so every still dates the ring's phase.
-- Line: "HR t<s since the spawn>".
function EaWR_Stage_Hero_Ring()
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local localp = Find_Player("local")
	if not d.ring_staged then
		local first = EaWR_Stage_Spawn("Home_One", localp)
		local second = EaWR_Stage_Spawn("Millennium_Falcon", localp)
		if first and second then
			d.ring_staged = true
			d.ring_start = now
		end
		return
	end
	d.line = "HR t" .. tostring(now - d.ring_start)
end

-- marker (#3824 default-ON checklist): does the original draw an Is_Marker object in a space battle? Spawn_Unit of a marker
-- type may be refused, so the scenario also looks for markers the map itself placed (by their catalog names) and holds the
-- camera on the first it finds, with a Nebulon-B control spawned beside it. Line: "MK <found|none> <name index> t<types
-- resolved> s<spawned markers>".
EaWR_Stage_Marker_Names = {"Player_0_Position_Marker", "Player_1_Position_Marker", "Player_0_Spawn_Point_Marker",
	"Team_00_Base_Position_Marker", "Marker_Generic_Red", "Marker_Generic_White", "Generic_Marker_Space",
	"Initial_Camera_Position", "Death_Star_Position"}

function EaWR_Stage_Marker()
	local d = EaWR_Stage
	local now = EaWR_Stage_Now()
	local age = now - d.phase_start
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line("MK", age)
		if age >= d.wait_for then
			EaWR_Stage_Set_Phase("spawn")
		end
		return
	end
	if d.phase == "spawn" then
		local localp = EaWR_Stage_Players()
		local types, spawned, found, index = 0, 0, nil, 0
		for i = 1, table.getn(EaWR_Stage_Marker_Names) do
			local name = EaWR_Stage_Marker_Names[i]
			local okT, t = pcall(Find_Object_Type, name)
			if okT and t then
				types = types + 1
			end
			local okF, object = pcall(Find_First_Object, name)
			if okF and EaWR_Stage_Valid(object) and not found then
				found, index = object, i
			end
		end
		-- A marker type spawned at a free spot, if the engine allows it.
		local okS, units = pcall(Spawn_Unit, Find_Object_Type("Marker_Generic_Red"), Create_Position(-2200, 1500, 0), localp)
		if okS and units and units[1] then
			spawned = 1
			if not found then
				found, index = units[1], 99
			end
		end
		local control = EaWR_Stage_Spawn("Nebulon_B_Frigate", localp, found or Create_Position(-2100, 1700, 0))
		d.ship = control and control[1]
		d.marker_subject = found
		d.marker_line = "MK " .. (found and "found" or "none") .. " " .. index .. " t" .. types .. " s" .. spawned .. " c" .. (d.ship and "1" or "0")
		EaWR_Stage_Set_Phase("hold")
		return
	end
	local subject = d.marker_subject
	if not EaWR_Stage_Valid(subject) then
		subject = d.ship
	end
	if EaWR_Stage_Valid(subject) then
		EaWR_Stage_Camera(subject)
	end
	d.line = d.marker_line
end

-- #11357: full-screen movies with a 3D text crawl. The stock story scripts play them with the same call in a space
-- battle. The two movies run one after the other again and again, so one recording of a whole round holds both.
-- Line: "TC <movie number> +<s since its start>", drawn under the movie and seen only between two of them.
EaWR_Stage_Crawl_Movies = {"Star_Wars_Intro", "Star_Wars_Intro_Underworld"}

function EaWR_Stage_Crawl()
	local d = EaWR_Stage
	local age = EaWR_Stage_Now() - d.phase_start
	if d.phase == "wait" then
		EaWR_Stage_Wait_Line("TC", age)
		if age < d.crawl_wait then
			return
		end
		d.crawl_index = 0
	else
		d.line = "TC " .. d.crawl_index .. " +" .. string.format("%.1f", age)
		local ok, finished = pcall(function() return d.crawl_movie.IsFinished() end)
		if not (ok and finished) and age < d.crawl_longest then
			return
		end
	end
	d.crawl_index = d.crawl_index + 1
	if d.crawl_index > table.getn(EaWR_Stage_Crawl_Movies) then
		d.crawl_index = 1
	end
	d.crawl_movie = Play_Bink_Movie(EaWR_Stage_Crawl_Movies[d.crawl_index])
	EaWR_Stage_Set_Phase("movie")
end

function EaWR_Stage_Step()
	local d = EaWR_Stage
	-- UFS-37: hold only. The debugger supplies the observation and release;
	-- no fleet/economy/position/fire/camera mutation is part of this profile.
	if d.scenario == "allocation_observe" then
		return
	end
	if d.scenario == "queue_clock" then
		-- Capture-only slow builds are generated on the host. Select once so
		-- subsequent guarded menu clicks and queue captures retain their subject.
		if not d.queue_selected then
			local player = Find_Player("local")
			local all = Find_All_Objects_Of_Type(player)
			for i = 1, table.getn(all) do
				local object = all[i]
				if EaWR_Stage_Valid(object) and string.find(string.upper(object.Get_Type().Get_Name()), "STAR_BASE", 1, true) then
					if player.Select_Object(object) == false then error("queue station selection refused") end
					d.queue_selected = true
					d.line = "QUEUE " .. player.Get_Faction_Name() .. " staged build 600s"
					break
				end
			end
		end
	elseif d.scenario == "repair_range" then
		if not d.repair_staged then
			local localp = Find_Player("local")
			local units = EaWR_Stage_Spawn("Rebel_Defense_Satellite_Repair", localp, Create_Position(-2200, 1500, 0))
			if units and units[1] then
				d.ship = units[1]
				local selected = pcall(function() return localp.Select_Object(d.ship) end)
				if selected and EaWR_Stage_Camera(d.ship, true) then
					d.repair_staged = true
					d.line = "REPAIR RANGE selected"
				end
			end
		end
	elseif d.scenario == "bank" then
		EaWR_Stage_Bank()
	elseif d.scenario == "deaths" then
		EaWR_Stage_Deaths(false)
	elseif d.scenario == "fighters" then
		EaWR_Stage_Deaths(true)
	elseif d.scenario == "wrecks" then
		EaWR_Stage_Deaths(false)
	elseif d.scenario == "abilities" or d.scenario == "ability_icons" or d.scenario == "turbo" then
		EaWR_Stage_Abilities()
	elseif d.scenario == "pause" or d.scenario == "pause_wings" then
		EaWR_Stage_Pause()
	elseif d.scenario == "victory" or d.scenario == "defeat" then
		EaWR_Stage_Outcome(d.scenario == "victory")
	elseif d.scenario == "hero_ring" then
		EaWR_Stage_Hero_Ring()
	elseif d.scenario == "reticle" then
		EaWR_Stage_Reticle()
	elseif d.scenario == "marker" then
		EaWR_Stage_Marker()
	elseif d.scenario == "attack_flash" then
		EaWR_Stage_Attack_Flash()
	elseif d.scenario == "findmask" then
		EaWR_Stage_Find_Mask()
	elseif d.scenario == "melee" then
		EaWR_Stage_Melee()
	elseif d.scenario == "seismic" then
		EaWR_Stage_Seismic()
	elseif d.scenario == "backdrop" then
		EaWR_Stage_Backdrop()
	elseif d.scenario == "bolts" then
		EaWR_Stage_Bolts()
	elseif d.scenario == "shieldfire" then
		EaWR_Stage_Shield_Fire()
	elseif d.scenario == "shieldregen" then
		EaWR_Stage_Shield_Regen()
	elseif d.scenario == "shieldgen" then
		EaWR_Stage_Shield_Generator()
	elseif d.scenario == "crawl" then
		EaWR_Stage_Crawl()
	elseif d.scenario == "aiturn" then
		EaWR_Stage_Ai_Turn()
	elseif d.scenario == "reinforce_observe" then
		EaWR_Reinforce_Service()
	elseif d.scenario == "blast_cap" then
		EaWR_Cap_Service()
	else
		EaWR_Stage_Error("unknown scenario " .. tostring(d.scenario))
	end
end

-- Observe autonomous AI additions after an explicitly recorded resume. These are
-- object-creation observations; a capture must establish which show hyperspace arrival.
function EaWR_Reinforce_Inventory(player)
	local all = Find_All_Objects_Of_Type(player)
	local records = {}
	for i = 1, table.getn(all) do
		local object = all[i]
		local mobile = EaWR_Stage_Valid(object) and (object.Is_Category("Fighter") or object.Is_Category("Bomber") or
			object.Is_Category("Transport") or object.Is_Category("Corvette") or object.Is_Category("Frigate") or object.Is_Category("Capital"))
		if mobile and not object.Is_Category("Structure") then
			local x, y, z = EaWR_Stage_XY(object)
			local name = object.Get_Type().Get_Name()
			-- Space starbases have the Capital category. Their upgrades are not
			-- mobile fleet additions; the probe excludes the stock starbase names.
			if not string.find(string.upper(name), "STAR_BASE", 1, true) then
				local id = tostring(object)
				if ER and ER.objects then ER.objects[id] = object end
				table.insert(records, {id = id, name = name, x = x, y = y, z = z, mobile = true})
			end
		end
	end
	return records
end

function EaWR_Reinforce_Credits(player)
	local ok, value = pcall(function() return player.Get_Credits() end)
	if ok and type(value) == "number" then return {available = true, value = value, time = GetCurrentTime()} end
	return {available = false, reason = "credit lookup unavailable"}
end

function EaWR_Reinforce_Start()
	EaWR_Stage_Reset()
	local d = EaWR_Stage
	d.scenario = "reinforce_observe"
	d.ai_suspended = true
	d.service_rate = 1 / 30
	local player, enemy = EaWR_Stage_Players()
	local station = Find_First_Object(d.enemy_station)
	assert(enemy and EaWR_Stage_Valid(station), "reinforcement subject missing")
	ER = nil
	local baseline = EaWR_Reinforce_Inventory(enemy)
	ER = {difficulty = enemy.Get_Difficulty(), baseline = baseline, additions = {},
		seen = {}, enemy = enemy, previous = GetCurrentTime(), origin = GetCurrentTime(),
		service = 0, error = nil, dropped = 0, objects = {}, snapshots = {}, start_mode = "battle_start", complete = false}
	ER.initial_credits = EaWR_Reinforce_Credits(enemy)
	for i = 1, table.getn(baseline) do
		ER.seen[baseline[i].id] = true
	end
	Point_Camera_At(station)
	Suspend_AI(0)
	d.phase = "observe"
end

function EaWR_Reinforce_Service()
	if not ER then EaWR_Reinforce_Start(); return end
	if ER.error then return end
	local ok, message = pcall(EaWR_Reinforce_Sample)
	if not ok then ER.error = tostring(message) end
end

function EaWR_Reinforce_Sample()
	if ER.complete then return end
	local now = GetCurrentTime()
	local all = EaWR_Reinforce_Inventory(ER.enemy)
	ER.service = ER.service + 1
	for i = 1, table.getn(all) do
		local record = all[i]
		if not ER.seen[record.id] then
			ER.seen[record.id] = true
			record.previous = ER.previous
			record.now = now
			record.service = ER.service
			if table.getn(ER.additions) < 100 then
				table.insert(ER.additions, record)
			else
				ER.dropped = ER.dropped + 1
			end
			if not ER.first then ER.first = now; ER.first_credits = EaWR_Reinforce_Credits(ER.enemy) end
		end
	end
	ER.previous = now
	ER.now = now
	local offsets = {0, 1, 3, 5}
	local next_index = table.getn(ER.snapshots) + 1
	if ER.first and next_index <= table.getn(offsets) and now >= ER.first + offsets[next_index] then
		local snapshot = {offset = offsets[next_index], now = now, units = {}}
		for i = 1, table.getn(ER.additions) do
			local entry = ER.additions[i]
			local object = ER.objects[entry.id]
			local valid = EaWR_Stage_Valid(object)
			local x, y, z = EaWR_Stage_XY(object)
			table.insert(snapshot.units, {id = entry.id, name = entry.name, valid = valid,
				x = x, y = y, z = z, hull = valid and object.Get_Hull() or nil,
				shield = valid and object.Get_Shield() or nil})
		end
		table.insert(ER.snapshots, snapshot)
	end
	EaWR_Stage.line = "RF s" .. ER.service .. " n" .. table.getn(ER.additions)
	-- Seal the recorded window before the debugger reads its fields. A native
	-- suspension can still service commands between expression evaluations.
	if ER.first and table.getn(ER.snapshots) == 4 and now >= ER.first + 6 then ER.complete = true end
end

-- Private single-shot cap-order payload. All generated types are probes, not stock.
function EaWR_Cap_Dispose()
	if not CP then return end
	for i = 1, table.getn(CP.objects) do
		local object = CP.objects[i]
		if EaWR_Stage_Valid(object) then object.Despawn() end
	end
end

function EaWR_Cap_Spawn(name, owner, x, y)
	local units = Spawn_Unit(Find_Object_Type(name), Create_Position(x, y, 0), owner)
	assert(units and units[1] and EaWR_Stage_Valid(units[1]), "private probe spawn failed")
	local object = units[1]
	table.insert(CP.objects, object)
	local form = EaWR_Stage_Melee_Place(object, x, y)
	local px, py = EaWR_Stage_XY(object)
	assert(form ~= "M" and px and (px-x)*(px-x)+(py-y)*(py-y) < 0.0001, "probe position refused")
	return object
end

function EaWR_Cap_Clear_Fleet(owner)
	local all = Find_All_Objects_Of_Type(owner)
	for i = 1, table.getn(all) do
		local object = all[i]
		local mobile = EaWR_Stage_Valid(object) and (object.Is_Category("Fighter") or object.Is_Category("Bomber") or
			object.Is_Category("Transport") or object.Is_Category("Corvette") or object.Is_Category("Frigate") or object.Is_Category("Capital"))
		if mobile and not object.Is_Category("Structure") and not string.find(string.upper(object.Get_Type().Get_Name()), "STAR_BASE", 1, true) then
			object.Despawn()
		end
	end
end

function EaWR_Cap_Start(cap, reversed, shifted)
	EaWR_Stage_Reset()
	EaWR_Cap_Dispose()
	local d = EaWR_Stage
	d.scenario = "blast_cap"
	d.ai_suspended = true
	d.service_rate = 1 / 30
	Suspend_AI(0)
	local player, enemy = EaWR_Stage_Players()
	-- Only our owned probe battle: clear stock mobile fleets before each case
	-- while retaining stations. Native AI services stay enabled for the shooter.
	EaWR_Cap_Clear_Fleet(player)
	EaWR_Cap_Clear_Fleet(enemy)
	local ok, other = pcall(Find_Player, "Underworld")
	if not ok or not other or tostring(other) == tostring(player) then other = enemy end
	CP = {cap = cap, reversed = reversed, shifted = shifted, objects = {}, victims = {},
		owners = {}, history = {}, projectile_ids = {}, projectile_total = 0, started = GetCurrentTime(),
		status = "launch", error = nil, dropped = 0, samples = 0, two_owners = tostring(other) ~= tostring(enemy)}
	local order = reversed and {3,2,1,0} or {0,1,2,3}
	local positions = shifted and {0,100,600,300} or {0,600,300,100}
	for i = 1, table.getn(order) do
		local index = order[i]
		local owner = index == 2 and other or enemy
		local object = EaWR_Cap_Spawn("EAWR_BLAST_VICTIM" .. index, owner, positions[index+1], 0)
		CP.victims[index+1] = object
		CP.owners[index+1] = object.Get_Owner().Get_Faction_Name()
	end
	CP.shooter = EaWR_Cap_Spawn("EAWR_BLAST_SHOOTER" .. cap, player, -1500, 0)
	Point_Camera_At(CP.victims[1])
	EaWR_Cap_Snapshot(0, {})
	local result = CP.shooter.Attack_Target(CP.victims[1])
	assert(result ~= false, "probe attack refused")
end

function EaWR_Cap_Snapshot(count, projectiles)
	local record = {now = GetCurrentTime(), projectile_count = count, projectiles = projectiles, victims = {}}
	assert(EaWR_Stage_Valid(CP.shooter), "probe shooter disappeared")
	local sx, sy, sz = EaWR_Stage_XY(CP.shooter)
	local ok, projectile_name = pcall(function() return CP.shooter.Get_Current_Projectile_Type().Get_Name() end)
	local target = CP.shooter.Get_Attack_Target()
	record.shooter = {id = tostring(CP.shooter), name = CP.shooter.Get_Type().Get_Name(),
		x = sx, y = sy, z = sz, hull = CP.shooter.Get_Hull(), orders = CP.shooter.Has_Active_Orders(),
		projectile_lookup_ok = ok, projectile_name = tostring(projectile_name),
		target = EaWR_Stage_Valid(target) and target.Get_Type().Get_Name() or nil}
	for i = 1, table.getn(CP.victims) do
		local object = CP.victims[i]
		assert(EaWR_Stage_Valid(object), "probe victim disappeared")
		local x, y, z = EaWR_Stage_XY(object)
		table.insert(record.victims, {name = object.Get_Type().Get_Name(), id = tostring(object),
			hull = object.Get_Hull(), shield = object.Get_Shield(), x = x, y = y, z = z})
	end
	if table.getn(CP.history) < 100 then table.insert(CP.history, record) else CP.dropped = CP.dropped + 1 end
	CP.latest = record
end

function EaWR_Cap_Service()
	if not CP or CP.error or CP.status == "done" or CP.status == "unavailable" then return end
	local ok, message = pcall(EaWR_Cap_Sample)
	if not ok then CP.error = tostring(message); CP.status = "error" end
end

function EaWR_Cap_Sample()
	local now = GetCurrentTime()
	local projectiles = Find_All_Objects_Of_Type("EAWR_BLAST_CAP" .. CP.cap)
	local records = {}
	for i = 1, table.getn(projectiles) do
		local object = projectiles[i]
		if EaWR_Stage_Valid(object) then
			local id = tostring(object)
			if not CP.projectile_ids[id] then
				CP.projectile_ids[id] = true
				CP.projectile_total = CP.projectile_total + 1
			end
			local x, y, z = EaWR_Stage_XY(object)
			table.insert(records, {id = id, x = x, y = y, z = z})
		end
	end
	local count = table.getn(records)
	local changed = count ~= CP.latest.projectile_count
	for i = 1, table.getn(CP.victims) do
		changed = changed or CP.victims[i].Get_Hull() ~= CP.latest.victims[i].hull
		changed = changed or CP.victims[i].Get_Shield() ~= CP.latest.victims[i].shield
	end
	if changed then EaWR_Cap_Snapshot(count, records) end
	CP.samples = CP.samples + 1
	CP.now = now
	if count > 0 then CP.last_projectile_time = now; CP.last_projectiles = records end
	if CP.projectile_total > 1 then error("private probe emitted multiple projectiles") end
	if CP.last_projectile_time and count == 0 then
		if not CP.ended then CP.ended = now end
		if now >= CP.ended + 2 then EaWR_Cap_Snapshot(count, records); CP.status = "done" end
	end
	if now >= CP.started + 60 and CP.status ~= "done" then EaWR_Cap_Snapshot(count, records); CP.status = "unavailable" end
	EaWR_Stage.line = "BC cap" .. CP.cap .. " " .. CP.status
end

-- Visual-only probe: fresh Slave I each cycle avoids waiting for recharge.
-- The fixed drop camera and a departing source expose the charge for pixel measurements.
function EaWR_Stage_Seismic()
	local d = EaWR_Stage
	local age = EaWR_Stage_Now() - d.phase_start
	if d.phase == "wait" then
		if age < d.wait_for then return end
		d.ship = EaWR_Stage_Spawn_At("Slave_I", Create_Position(-2200, 1500, 0), Find_Player("local"))
		if not d.ship then return end
		if not EaWR_Stage_Stop(d.ship) then EaWR_Stage_Abandon() return end
		if not EaWR_Stage_Camera(d.ship, true) then EaWR_Stage_Abandon() return end
		EaWR_Stage_Set_Phase("armed_wait")
	elseif d.phase == "armed_wait" then
		if age < 2 then return end
		if not EaWR_Stage_Call("seismic ability", function() return d.ship.Activate_Ability("HARMONIC_BOMB", true) end) then
			EaWR_Stage_Abandon() return
		end
		-- Keep the camera at the drop; the ship leaves its own bomb unobstructed.
		if not EaWR_Stage_Move(d.ship, -1800, 1500, 0) then EaWR_Stage_Abandon() return end
		EaWR_Stage_Set_Phase("drop")
	elseif d.phase == "drop" and age >= 5 then
		EaWR_Stage_Dispose({d.ship})
		d.ship = nil
		d.wait_for = 1
		EaWR_Stage_Set_Phase("wait")
	end
	d.line = "SEISMIC " .. d.phase .. " +" .. string.format("%.1f", age)
end
