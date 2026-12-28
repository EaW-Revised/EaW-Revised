"""Damage stages of finished land buildings and the destroyed model on an emptied pad (WBS-01..07, #9370)."""
import json
import math
import os
from pathlib import Path
import tempfile
import zlib

# Per run: the building, and (tick, share of its health one scripted hit takes, the alternate that leaves) per hit; None
# destroys it. A base building repairs itself, so the hits land well inside a stage and the pictures follow soon after.
STAGES = {"command": ("Imperial_Command_Center", ((25, 0.45, 1), (100, 0.45, 2))),
          "barracks": ("E_Ground_Barracks", ((25, 0.45, 1), (100, 0.45, 2))),
          "barracks-destroyed": ("E_Ground_Barracks", ((25, None, 3),)),
          "factory-destroyed": ("E_Ground_Heavy_Vehicle_Factory", ((25, None, 3),))}
BEFORE, SETTLE = 20, 60
TAGS = ("Tactical_Health", "Land_Damage_Thresholds", "Land_Damage_Alternates", "Land_Damage_SFX")


def changed_share(before, after, box):
    """The share of pixels in `box` whose brightest channel moved by more than 24 of 255."""
    from PIL import Image, ImageChops

    with Image.open(before) as one, Image.open(after) as two:
        gain = ImageChops.difference(one.convert("RGB").crop(box), two.convert("RGB").crop(box))
    red, green, blue = gain.split()
    peak = ImageChops.lighter(ImageChops.lighter(red, green), blue)
    histogram = peak.histogram()
    return sum(histogram[25:]) / sum(histogram)


COMMON = ("--eawr-skirmish-players", "1,2", "--eawr-skirmish-slot", "1:Empire:0:human",
          "--eawr-skirmish-slot", "2:Rebel:1:human", "--eawr-skirmish-fleet", "1:none",
          "--eawr-skirmish-fleet", "2:none", "--eawr-live-player", "1", "--eawr-live-step", "1",
          "--eawr-hud", "tactical", "--eawr-audio", "on", "--eawr-map-effects", "on",
          "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-shadows", "on")
SETUP = dict(session=("--eawr-live-session", "skirmish"), camera=None,
             map_name="data/art/maps/_mp_land_naboo.ted", engine_args=("--render-thread", "separate"))


def assert_turret_damage_stages(test, catalog, value):
    """A turret authors its damage stages as effects alone (WBS-03): it burns, with one sound per stage."""
    directory = Path(tempfile.mkdtemp(prefix="eawr-turret-stages-"))
    test.retain_process_logs = True

    def run(name, ticks, *extra):
        code, report = test._run(directory, name, (*COMMON, "--eawr-live-ticks", str(ticks), *extra), **SETUP)
        test.assertEqual(code, 0, report.get("failure"))
        return report

    pickable = run("listing", 30)["battle_input"]["pickable"]
    pad = next(row for row in pickable if row["own"] and row["type"] == "Empire_Build_Pad")
    select = ("--eawr-map-target", f"{pad['position'][0]},{pad['position'][1]}",
              "--eawr-live-input", f"5:click:unit={pad['entity']}")
    wanted = zlib.crc32(b"UC_EMPIRE_BUILDABLE_ANTI_INFANTRY_TURRET")
    buttons = run("palette", 30, *select)["battle_input"]["production"]["buttons"]
    card = next(row["slot"] for row in buttons if row["type"] == wanted)
    build = (*select, "--eawr-live-input", f"12:click:card={card}", "--eawr-live-late-orders", "on")
    kept = run("kept", 740, *build)
    turret = next(row["constructed"] for row in kept["live_session"]["pads"] if row["entity"] == pad["entity"])
    test.assertGreater(turret, 0)
    health = float(value(catalog.resolve("Empire_Anti_Infantry_Turret"), "Tactical_Health"))
    hit = run("hit", 860, *build, "--eawr-live-order", f"745:damage:{turret}@{round(health * 0.45)}",
              "--eawr-live-order", f"800:damage:{turret}@{round(health * 0.35)}", "--eawr-live-capture-ticks", "744,798,858")
    emitters = hit["unit_emitters"]
    row = {"started": sorted({(start["tick"], start["proxy"]) for start in emitters["start_log"] if start["unit"] == turret}),
           "emitting": emitters["emitting_by_unit"].get(str(turret), {}), "rejected": hit["live_session"]["rejected"],
           "sounds": hit["battle_audio"]["results"].get("damage_stage", {})}
    (directory / "turret.json").write_text(json.dumps(row, indent=1), encoding="utf-8")
    test.assertEqual(row["rejected"], [])
    for stage in (1, 2):
        test.assertTrue([proxy for _, proxy in row["started"] if proxy.upper().endswith(f"_ALT{stage}")],
                        f"WBS-05: the turret's stage {stage} effects started: {row}")
    test.assertTrue(row["emitting"], f"WBS-05: the damaged turret burns or smokes: {row}")
    test.assertEqual(sum(row["sounds"].values()), 2, f"WBS-06: one sound per stage: {row}")


def assert_base_slot_rebuild(test, catalog, value):
    """WBP-28: the slot of a destroyed base building stays with its owner, who builds on it again after the cooldown."""
    # Kept in the retained temporary directory: these pictures are compared with the original's.
    directory = Path(tempfile.mkdtemp(prefix="eawr-slot-rebuild-"))
    test.retain_process_logs = True

    def run(name, ticks, *extra):
        code, report = test._run(directory, name, (*COMMON, "--eawr-live-reveal", "on", "--eawr-live-late-orders", "on",
                                                   "--eawr-live-ticks", str(ticks), *extra), **SETUP)
        test.assertEqual(code, 0, report.get("failure"))
        return report

    listing = run("listing", 30)
    barracks = next(row for row in listing["battle_input"]["pickable"] if row["own"] and row["type"] == "E_Ground_Barracks")
    slot = next(row["entity"] for row in listing["live_session"]["pads"] if row["constructed"] == barracks["entity"])
    # Each slot authors its own cooldown, in seconds of 30 frames.
    cooldown = round(float(value(catalog.resolve("E_Ground_Barracks_Build_Pad"), "Minimum_Time_Before_Pad_Can_Build_Again")) * 30)
    open_at = 25 + cooldown + 30
    lose = ("--eawr-map-target", f"{barracks['position'][0]},{barracks['position'][1]}",
            "--eawr-live-order", f"25:damage:{barracks['entity']}@1000000", "--eawr-live-input", f"40:click:unit={slot}")
    palette = run("palette", 60, *lose)
    pad = next(row for row in palette["live_session"]["pads"] if row["entity"] == slot)
    test.assertEqual((pad["owner"], pad["constructed"]), (1, 0), f"WBP-28: the emptied slot stays with its owner: {pad}")
    wanted = zlib.crc32(b"UC_E_GROUND_BARRACKS")
    buttons = palette["battle_input"]["production"]["buttons"]
    offer = next((row for row in buttons if row["type"] == wanted), None)
    test.assertIsNotNone(offer, f"the slot offers the Barracks again: {buttons}")
    test.assertFalse(offer["enabled"], f"WBP-28: not before the cooldown of {cooldown} frames ends: {offer}")
    end = open_at + 960
    rebuilt = run("rebuild", end, *lose, "--eawr-live-input", f"{open_at}:click:card={offer['slot']}",
                  "--eawr-live-capture-ticks", ",".join(map(str, (20, open_at - 5, *range(open_at + 30, end, 60)))))
    pad = next(row for row in rebuilt["live_session"]["pads"] if row["entity"] == slot)
    test.assertEqual(rebuilt["live_session"]["rejected"], [])
    test.assertTrue(rebuilt["live_session"]["headless_hashes_equal"])
    test.assertEqual(pad["owner"], 1)
    test.assertGreater(pad["constructed"], 0, f"WBP-18: the Barracks is finished again: {pad}")
    started = {row["proxy"] for row in rebuilt["unit_emitters"]["start_log"] if row["unit"] == pad["constructed"]}
    test.assertTrue([proxy for proxy in started if proxy.upper().endswith("_ALT0")],
                    f"WBS-05: the rebuilt Barracks has its lights: {started}")


def assert_land_fog_memory(test, catalog, value):
    """FW-25/26: a slot known from the start, and one that was seen and left, stand in the fog as a copy of their stage."""
    # Kept in the retained temporary directory: these pictures are compared with the original's.
    directory = Path(tempfile.mkdtemp(prefix="eawr-land-fog-memory-"))
    test.retain_process_logs = True

    def run(name, ticks, *extra):
        code, report = test._run(directory, name, (*COMMON, "--eawr-live-ticks", str(ticks), *extra), **SETUP)
        test.assertEqual(code, 0, report.get("failure"))
        test.assertEqual(report["live_session"]["slots_grown"], 0, "every object of the start is bound, none is drawn twice")
        return report

    def flag(name, tag):
        return (value(catalog.resolve(name), tag) or "no").strip().lower() in ("yes", "true", "1")

    seen = run("listing", 30, "--eawr-live-reveal", "on")
    types = {row["entity"]: row["type"] for row in seen["battle_input"]["pickable"] if row["type"]}
    slot = next(row for row in seen["battle_input"]["pickable"] if row["type"] == "N_Small_Ground_Base_Shield_Build_Pad")
    test.assertTrue(flag(slot["type"], "Initial_State_Visible_Under_FOW"), "the premise: the slot is known from the start")
    target = ("--eawr-map-target", f"{slot['position'][0]},{slot['position'][1]}", "--eawr-live-capture-ticks", "20,40")
    in_view = run("in-view", 45, "--eawr-live-reveal", "on", *target)
    fogged = run("fogged", 45, "--eawr-live-reveal", "off", *target)
    unit = str(slot["entity"])
    test.assertTrue(in_view["unit_emitters"]["emitting_by_unit"].get(unit), "WBS-05: the slot burns while it is in view")
    test.assertFalse(fogged["unit_emitters"]["emitting_by_unit"].get(unit), "FW-26: its copy in the fog has no effects")
    log = [row for row in fogged["live_session"]["fog_ghost_log"] if row["entity"] == slot["entity"]]
    test.assertTrue(log, "the slot has a fog memory")
    test.assertEqual((log[-1]["visible"], log[-1]["ghost"], log[-1]["stage"]), (False, True, 3),
                     f"WBS-04: the known empty slot stands in the fog as its destroyed model: {log}")
    test.assertGreater(log[-1]["pieces"], 0, log)
    # FW-30: the copy of every point the battle can capture has the neutral faction's colour, and no other copy has.
    import xml.etree.ElementTree as ET
    from tools.inventory.corpus import Corpus
    corpus = Corpus(Path(os.environ["EAWR_EAW_GAME_ROOT"]))
    factions = ET.fromstring(corpus.read_effective("foc", "data/xml/factions.xml").data)
    neutral = [int(part) / 255 for part in factions.find("./Faction[@Name='Neutral']/Color").text.split(",")[:3]]

    points = {row["entity"] for row in seen["land_live"]["pad_trace"] if row["tick"] == 0 and row["captures"]}

    def assert_colour(row):
        if row["entity"] not in points:
            test.assertIsNone(row["neutral_colour"], f"FW-30: another object's copy keeps its colour: {row}")
            return
        test.assertIsNotNone(row["neutral_colour"], f"FW-30: the copy of a capture point is neutral: {row}")
        for shown, authored in zip(row["neutral_colour"], neutral, strict=True):
            test.assertAlmostEqual(shown, authored, places=4, msg=f"FW-30: {row}")

    copies = {row["entity"]: row for row in fogged["live_session"]["fog_ghost_log"] if row["ghost"]}
    test.assertTrue(points & set(copies), f"the premise: a capture point stands in the fog as a copy: {copies}")
    for row in copies.values():
        assert_colour(row)
    test.assertEqual(fogged["populate"]["session_owned"], in_view["populate"]["session_owned"])

    # A squad walks to an object on its own ground level, the nearest it can reach. It turns back as soon as it sees it,
    # before it could capture it.
    squad = next(row for row in seen["battle_input"]["pickable"] if row["own"] and not row["type"])
    home = squad["position"]
    hidden = {row["entity"] for row in fogged["live_session"]["fog_ghost_log"] if not row["visible"]}
    goals = sorted((math.dist(row["position"][:2], home[:2]), row["entity"], row) for row in seen["battle_input"]["pickable"]
                   if row["type"] and row["entity"] in hidden and abs(row["position"][2] - home[2]) < 20)[:2]
    test.assertTrue(goals, f"the premise: a remembered object out of sight: {sorted(set(types.values()))}")
    point = lambda position: ",".join(str(part) for part in position)

    def walk(name, goal, ticks, *extra):
        report = run(name, ticks, "--eawr-live-reveal", "off", "--eawr-map-target", point(goal["position"][:2]),
                     "--eawr-live-order", f"5:move:{squad['entity']}@{point(goal['position'])}", *extra)
        test.assertEqual(report["live_session"]["rejected"], [])
        return [row for row in report["live_session"]["fog_ghost_log"] if row["entity"] == goal["entity"]]

    tried = {}
    for distance, entity, goal in goals:
        out = tried[f"{goal['type']} {entity}"] = walk(f"out-{entity}", goal, round(distance * 1.5))
        first = next((row["tick"] for row in out if row["visible"]), None)
        if first is not None:
            break
    test.assertIsNotNone(first, f"the premise: the squad gets one of the objects in sight: {tried}")
    # The fog closes only after its regrow time; 260 ticks more take the squad out of range.
    constants = ET.fromstring(corpus.read_effective("foc", "data/xml/gameconstants.xml").data)
    end = first + 20 + 260 + round(float(constants.findtext("LandFOWRegrowTime").strip().rstrip("fF")) * 30)
    log = walk("left", goal, end, "--eawr-live-order", f"{first + 20}:move:{squad['entity']}@{point(home)}",
               "--eawr-live-capture-ticks", f"20,{first + 15},{end - 5}")
    states = [(row["visible"], row["ghost"]) for row in log]
    known = flag(goal["type"], "Initial_State_Visible_Under_FOW")
    test.assertEqual((states[0], states[-1]), ((False, known), (False, True)), f"{goal['type']}: {log}")
    test.assertIn((True, False), states, f"{goal['type']} was in view: {log}")
    test.assertGreater(log[-1]["pieces"], 0, log)
    assert_colour(log[-1])


def assert_building_damage_stages(test, catalog, value):
    # Kept in the retained temporary directory: these pictures are compared with the original's.
    directory = Path(tempfile.mkdtemp(prefix="eawr-building-stages-"))
    test.retain_process_logs = True
    common, setup = (*COMMON, "--eawr-live-reveal", "on"), SETUP
    code, listing = test._run(directory, "listing", (*common, "--eawr-live-ticks", "30"), **setup)
    test.assertEqual(code, 0, listing.get("failure"))
    own = {row["type"].lower(): row for row in listing["battle_input"]["pickable"] if row["own"] and row["type"]}

    # Every picture is taken before the first check, so a failing build still leaves the whole set.
    rows = {}
    for label, (name, hits) in STAGES.items():
        authored = {tag: value(catalog.resolve(name), tag) for tag in TAGS}
        building = own.get(name.lower())
        rows[label] = row = {"authored": authored, "building": building}
        if building is None:
            continue
        health = float(authored["Tactical_Health"])
        orders = [argument for tick, share, _ in hits for argument in ("--eawr-live-order",
            f"{tick}:damage:{building['entity']}@{1000000 if share is None else round(health * share)}")]
        shots = [BEFORE, *(tick + SETTLE for tick, _, _ in hits)]
        x, y = building["position"][:2]
        code, report = test._run(directory, label, (*common, "--eawr-live-ticks", str(shots[-1]), *orders,
            "--eawr-map-target", f"{x},{y}", "--eawr-live-capture-ticks", ",".join(map(str, shots))), **setup)
        row.update(code=code, failure=report.get("failure"), orders=orders)
        if code:
            continue
        emitters = report["unit_emitters"]
        row["emitting"] = emitters["emitting_by_unit"].get(str(building["entity"]), {})
        # An emptied pad is another entity than the building that stood on it. Other empty slots of the map burn from the
        # start, so only the units at this building's spot count.
        spot = {str(unit["entity"]) for unit in report["battle_input"]["pickable"]
                if math.dist(unit["position"][:2], (x, y)) < 1 and unit["entity"] != building["entity"]}
        row["rubble"] = sorted({proxy for unit in spot for proxy in emitters["emitting_by_unit"].get(unit, {})})
        row["not_admitted"] = emitters["not_admitted"]
        row["started"] = sorted({start["proxy"] for start in emitters["start_log"] if start["unit"] == building["entity"]})
        row["start_log_full"] = emitters["start_log_full"]
        row["sounds"] = report["battle_audio"]["results"].get("damage_stage", {})
        row["rejected"] = report["live_session"]["rejected"]
        row["hashes_equal"] = report["live_session"]["headless_hashes_equal"]
        # The building fills the middle of the picture; the HUD and the map edge stay outside.
        row["changed"] = [changed_share(directory / f"{label}_t{one:04d}.png", directory / f"{label}_t{two:04d}.png",
                                        (440, 160, 840, 460)) for one, two in zip(shots, shots[1:])]
    (directory / "stages.json").write_text(json.dumps(rows, indent=1), encoding="utf-8")
    print("building stages:", json.dumps(rows))

    for label, (name, hits) in STAGES.items():
        with test.subTest(run=label):
            row = rows[label]
            test.assertIsNotNone(row["building"], f"{name} is a start structure: {sorted(own)}")
            test.assertEqual(row["code"], 0, row["failure"])
            test.assertEqual(row["rejected"], [])
            test.assertTrue(row["hashes_equal"])
            alternate = hits[-1][2]
            if alternate == 3:
                test.assertGreater(row["changed"][0], 0.25, f"WBS-04: the pad shows the destroyed model: {row}")
                if label == "barracks-destroyed":
                    test.assertTrue([proxy for proxy in row["rubble"] if proxy.upper().endswith("_ALT3")],
                                    f"WBS-05: the Barracks' rubble keeps burning: {row}")
                continue
            test.assertEqual(row["rubble"], [], f"WBP-35: the pad under a standing building runs no effect: {row}")
            for stage in (0, *(stage for _, _, stage in hits)):
                test.assertTrue([proxy for proxy in row["started"] if proxy.upper().endswith(f"_ALT{stage}")],
                                f"WBS-05: the effects of alternate {stage} started, the lights of a whole building too: {row}")
            untagged = [proxy for proxy in row["started"] if "_ALT" not in proxy.upper()]
            test.assertEqual(untagged, [], f"WBS-05: only damage-stage effects run on a finished building: {row}")
            test.assertTrue([proxy for proxy in row["emitting"] if proxy.upper().endswith(f"_ALT{alternate}")],
                            f"WBS-05: the effects of alternate {alternate} run: {row}")
            test.assertGreaterEqual(sum(row["sounds"].values()), len(hits), f"WBS-06: each new stage asks for its sound: {row}")
