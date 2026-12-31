#!/usr/bin/env python3
"""Exercise the sim_headless tick-zero contract of the pinned FoC skirmish (P2-04, #67).

Without the game, the committed m2-start replay is decoded here from its header and setup
tables alone (docs/replay-format.md, replay v3/v5: squadrons and optional GSPN/GARR), and its tick-zero state hash is recomputed
with the frozen EAWRTST encoding. That independent hash must equal the pinned value and the
census sim_headless writes from the replay, with 1, 2 and 4 workers. With
EAWR_EAW_GAME_ROOT set, `sim_headless --skirmish m2` must also rebuild the same replay bytes
plus the fitted fog extension, and its census must agree with the replay census. MTID recordings
require that installation for playback; legacy recordings still play without it.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile

FIXTURE = "m2-start.eawr-replay"
FIXTURE_SHA256 = "6166cf073c8a650ac407c053fc39a495bc81e4144427a3aabb78d456048f8c73"
TICK_ZERO_STATE = "a25114ec0d1ea1ed777978676f3006c407bb4516286653a29861f04ec99c111a"
CONTENT_IDENTITY = "876748a0ff3e4d16af4188fb7a21d5a91ffab9e25cd4a338c552fcacb5d5ec24"
FINAL_TICKS = 30


def crc32_upper(name: str) -> int:
    """The TED object-type CRC: CRC-32 of the ASCII-upper-cased name."""
    crc = 0xFFFFFFFF
    for byte in name.upper().encode("ascii"):
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0xEDB88320 if crc & 1 else 0)
    return crc ^ 0xFFFFFFFF


def decode_setup(data: bytes) -> dict:
    """Decode setup independently, including FL-13/14's optional garrison headers."""
    if len(data) < 104 or data[:8] != b"EAWRPLY\x00":
        raise ValueError("not a replay")
    (version, header_size, rules, math_version, bits, numerator, denominator, seed, final_ticks,
     players, reserved, units, commands) = struct.unpack_from("<HHIIIIIQQIIQQ", data, 8)
    identity = data[72:104]
    squadrons = reserved
    if (rules, math_version, bits, numerator, denominator) != (1, 1, 24, 1, 30) or squadrons == 0:
        raise ValueError("unexpected replay setup header")
    disabled_garrisons = []
    free_garrisons = []
    beacon_rules = []
    match_identity = False
    if version == 3 and header_size == 104:
        pass
    elif version == 5 and 108 <= header_size <= len(data):
        count = struct.unpack_from("<I", data, 104)[0]
        offset = 108
        previous_tag = 0
        for _ in range(count):
            if offset + 4 > header_size:
                raise ValueError("truncated replay header extension")
            tag, length = struct.unpack_from("<HH", data, offset)
            offset += 4
            # New M2 recordings add fitted fog to the frozen setup.
            if tag <= previous_tag or tag not in (2, 3, 5, 7, 9, 29) or length == 0 or offset + length > header_size:
                raise ValueError("unexpected garrison header extension")
            if tag == 3:
                if length % 8:
                    raise ValueError("invalid GSPN length")
                disabled_garrisons = list(struct.unpack_from(f"<{length // 8}Q", data, offset))
                if disabled_garrisons[0] == 0 or any(a >= b for a, b in zip(disabled_garrisons, disabled_garrisons[1:])):
                    raise ValueError("garrison IDs must be nonzero and strictly increasing")
            elif tag == 5:
                end = offset + length
                cursor = offset
                def read(fmt):
                    nonlocal cursor
                    size = struct.calcsize(fmt)
                    if cursor + size > end:
                        raise ValueError("truncated GARR binding")
                    row = struct.unpack_from(fmt, data, cursor)
                    cursor += size
                    return row
                garrison_version, player_count = read("<II")
                if garrison_version != 1 or not 1 <= player_count <= 64:
                    raise ValueError("invalid GARR header")
                previous_player = 0
                for _ in range(player_count):
                    player, delay, templates_count, registered_count = read("<IIII")
                    if player <= previous_player or not 1 <= templates_count <= 1024 or registered_count > (end - cursor) // 8:
                        raise ValueError("invalid GARR counts or player order")
                    templates = list(read(f"<{templates_count}Q"))
                    registered = list(read(f"<{registered_count}Q"))
                    if not all(templates) or any(id == 0 for id in registered) or any(a >= b for a, b in zip(registered, registered[1:])):
                        raise ValueError("invalid GARR template or registered IDs")
                    free_garrisons.append((player, delay, templates, registered))
                    previous_player = player
                if cursor != end:
                    raise ValueError("trailing GARR bytes")
            elif tag == 9:
                if length < 8:
                    raise ValueError("truncated BeaconRules header")
                beacon_version, rows = struct.unpack_from("<II", data, offset)
                if beacon_version != 1 or not 1 <= rows <= 64 or length != 8 + 16 * rows:
                    raise ValueError("invalid BeaconRules header")
                beacon_rules = [struct.unpack_from("<IIQ", data, offset + 8 + 16 * index)
                                for index in range(rows)]
                if (any(player == 0 or not 1 <= lifetime <= 1_000_000 or kind == 0
                        for player, lifetime, kind in beacon_rules)
                        or any(left[0] >= right[0] for left, right in zip(beacon_rules, beacon_rules[1:]))):
                    raise ValueError("invalid BeaconRules row or player order")
            elif tag == 29:
                if length != 4 or struct.unpack_from("<I", data, offset)[0] != 1:
                    raise ValueError("invalid fitted fog header")
            elif tag == 2:
                # Opaque recording metadata; the C++ decoder validates its full body.
                pass
            else:
                body = data[offset:offset + length]
                prefix = b"eawr-match-identity"
                if len(body) < len(prefix) + 8 + 32 or not body.startswith(prefix):
                    raise ValueError("invalid MTID header")
                identity_version, domains = struct.unpack_from("<II", body, len(prefix))
                if identity_version != 1 or not 1 <= domains <= 64 or hashlib.sha256(body[:-32]).digest() != body[-32:]:
                    raise ValueError("invalid MTID version, domain count or digest")
                match_identity = True
            previous_tag = tag
            offset += length
        if count == 0 or offset != header_size:
            raise ValueError("malformed replay header extension size")
    else:
        raise ValueError("unexpected replay setup version or header size")
    offset = header_size
    player_rows = []
    for _ in range(players):
        player_rows.append(struct.unpack_from("<IIQII", data, offset))
        offset += 24
    unit_rows = []
    for _ in range(units):
        unit_rows.append(struct.unpack_from("<QQII3q4q", data, offset))
        offset += 80
    if not set(disabled_garrisons).issubset({row[0] for row in unit_rows}):
        raise ValueError("garrison extension references an absent unit")
    squadron_rows = []
    for _ in range(squadrons):
        container, count, zero = struct.unpack_from("<QII", data, offset)
        if zero != 0 or count == 0:
            raise ValueError("malformed squadron row")
        offset += 16
        squadron_rows.append((container, list(struct.unpack_from(f"<{count}Q", data, offset))))
        offset += 8 * count
    commandable = {row[0] for row in player_rows if row[3] & 1}
    if any(player not in commandable for player, _, _ in beacon_rules):
        raise ValueError("BeaconRules references a noncommandable player")
    owners = {row[0]: row[2] for row in unit_rows}
    containers = {row[0] for row in squadron_rows}
    for player, _, _, registered in free_garrisons:
        if player not in commandable or any(owners.get(id) != player or id in containers for id in registered):
            raise ValueError("GARR binding has an invalid player or initial object")
    if commands != 0 or len(data) != offset:
        raise ValueError("the replay holds more than its header and setup")
    return {"seed": seed, "final_ticks": final_ticks, "identity": identity, "players": player_rows,
            "units": unit_rows, "squadrons": squadron_rows, "disabled_garrisons": disabled_garrisons,
            "free_garrisons": free_garrisons, "match_identity": match_identity,
            "beacon_rules": beacon_rules}


def tick_zero_state(setup: dict) -> str:
    """EAWRTST at completed tick 0: the setup, next ID max+1, random state = seed, no orders."""
    data = b"EAWRTST\x00" + struct.pack("<IIIIII", 1, 1, 1, 24, 1, 30)
    # BeaconRules authorize future commands; BECN state exists only after placement.
    next_id = max((row[0] for row in setup["units"]), default=0) + 1
    data += struct.pack("<QQQ", 0, next_id, setup["seed"]) + setup["identity"]
    data += struct.pack("<Q", len(setup["players"]))
    data += b"".join(struct.pack("<IIQII", *row) for row in setup["players"])
    data += struct.pack("<Q", len(setup["units"]))
    for row in sorted(setup["units"]):
        data += struct.pack("<QQII3q4q", *row) + struct.pack("<QII3qQ", 0, 0, 0, 0, 0, 0, 0)
    # FL-13: the sparse GSPN state block follows units and precedes squadron state.
    if setup.get("disabled_garrisons"):
        ids = setup["disabled_garrisons"]
        data += b"GSPN" + struct.pack("<IIQ", 1, 0, len(ids)) + struct.pack(f"<{len(ids)}Q", *ids)
    if setup.get("free_garrisons"):
        data += b"GARR" + struct.pack("<IIQ", 1, 0, len(setup["free_garrisons"]))
        for player, delay, templates, registered in setup["free_garrisons"]:
            data += struct.pack("<IIQ", player, delay, len(templates)) + struct.pack(f"<{len(templates)}Q", *templates)
            data += struct.pack("<Q", len(registered)) + struct.pack(f"<{len(registered)}Q", *registered)
            # At tick zero no refill timer or pending templates exist.
            data += struct.pack("<IIQQ", 0, 0, 0, 0)
    # Live squadrons (#271): SQDN, the count, and per container its craft.
    if setup["squadrons"]:
        data += b"SQDN" + struct.pack("<Q", len(setup["squadrons"]))
        for container, members in sorted(setup["squadrons"]):
            data += struct.pack("<QQ", container, len(members)) + struct.pack(f"<{len(members)}Q", *members)
    return hashlib.sha256(data).hexdigest()


def run(program: str, *arguments: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([program, *arguments], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


def sim_fields(census: dict) -> dict:
    """What a census from the replay alone can list. The snapshot digest is left out: its
    visibility needs the sensor table, which is content (#68), not replay data."""
    player_keys = ("player_id", "team", "faction_id", "commandable")
    unit_keys = ("entity_id", "type_id", "owner", "position_raw", "rotation_raw")
    return {
        "tactical_rules_version": census["tactical_rules_version"],
        "seed": census["seed"],
        "content_identity": census["content_identity"],
        "tick_zero": {"next_entity_id": census["tick_zero"]["next_entity_id"]},
        "players": [{key: row[key] for key in player_keys} for row in census["players"]],
        "units": [{key: row[key] for key in unit_keys} for row in census["units"]],
    }


def check_fixture(fixtures: pathlib.Path) -> list[str]:
    errors = []
    data = (fixtures / FIXTURE).read_bytes()
    if hashlib.sha256(data).hexdigest() != FIXTURE_SHA256:
        errors.append(f"{FIXTURE} bytes changed")
    setup = decode_setup(data)
    if setup["final_ticks"] != FINAL_TICKS or setup["identity"].hex() != CONTENT_IDENTITY:
        errors.append("fixture ticks or content identity changed")
    if tick_zero_state(setup) != TICK_ZERO_STATE:
        errors.append(f"independent tick-zero hash {tick_zero_state(setup)} != {TICK_ZERO_STATE}")
    # The pinned fixture facts the header carries (plan/phase-2/m2-skirmish.md).
    players = {row[0]: row for row in setup["players"]}
    if players.get(1, (0, 0, 0, 0))[1:4] != (0, crc32_upper("Rebel"), 1) or \
            players.get(2, (0, 0, 0, 0))[1:4] != (1, crc32_upper("Empire"), 1):
        errors.append("SK-10: slot 1 Rebel team 0 and slot 2 Empire team 1, both commandable")
    types = [(row[0], row[1], row[2]) for row in setup["units"]]
    expected = [(1, "Skirmish_Rebel_Star_Base_1", 1), (2, "Rebel_X-Wing_Squadron", 1), (3, "Rebel_X-Wing_Squadron", 1),
                (4, "Y-Wing_Squadron", 1), (5, "Corellian_Corvette", 1), (6, "Nebulon_B_Frigate", 1),
                (7, "Calamari_Cruiser", 1), (8, "Skirmish_Empire_Star_Base_1", 2), (9, "TIE_Interceptor_Squadron", 2),
                (10, "TIE_Interceptor_Squadron", 2), (11, "Tartan_Patrol_Cruiser", 2), (12, "Acclamator_Assault_Ship", 2)]
    if types[:12] != [(entity, crc32_upper(name), owner) for entity, name, owner in expected]:
        errors.append("SK-24: tick-zero lobby units, their order and owners")
    # #272: after the slots, Pirates, Neutral, Hostile, Sarlacc and Hutts players (IDs 3 to 7);
    # the 15 Neutral structures go to player 4 and the 8 Hutts containers to player 7.
    if [row[0] for row in setup["players"]] != [1, 2, 3, 4, 5, 6, 7] or \
            [row[2] for row in setup["players"][2:]] != [crc32_upper(name) for name in
                                                         ("Pirates", "Neutral", "Hostile", "Sarlacc", "Hutts")]:
        errors.append("#272: the retail skirmish players of the non-playable factions")
    owners = [row[2] for row in setup["units"][12:35]]
    if len(owners) != 23 or owners.count(4) != 15 or owners.count(7) != 8:
        errors.append("SK-04, #272: 23 map objects, 15 Neutral and 8 Hutts")
    # #75: the five squadron companies (2, 3, 4, 9, 10) are their squadrons' containers; their craft
    # follow the map objects in company order.
    craft = [row[0] for row in setup["units"][35:62]]
    if [container for container, _ in setup["squadrons"]] != [2, 3, 4, 9, 10] or             [member for _, members in setup["squadrons"] for member in members] != craft or             craft != list(range(36, 36 + len(craft))):
        errors.append("#75: each squadron company's craft after the map objects, one squadron per company")
    return errors


def check_replay_runs(program: str, fixtures: pathlib.Path, work: pathlib.Path,
                      expected_state: str = TICK_ZERO_STATE) -> tuple[list[str], dict | None]:
    errors = []
    outputs = {}
    metadata = decode_setup((fixtures / FIXTURE).read_bytes())["match_identity"]
    root = os.environ.get("EAWR_EAW_GAME_ROOT")
    if metadata and not root:
        print("FoC MTID replay: skipped (set EAWR_EAW_GAME_ROOT for content verification)")
        return errors, None
    game_arguments = ("--game-root", root) if root else ()
    for workers in ("1", "2", "4"):
        hashes, snapshots, census = (work / f"{name}-{workers}.{ext}" for name, ext in
                                     (("hashes", "csv"), ("snapshots", "csv"), ("census", "json")))
        completed = run(program, "--replay", str(fixtures / FIXTURE), "--hash-out", str(hashes),
                        "--snapshot-out", str(snapshots), "--census-out", str(census), "--workers", workers, *game_arguments)
        if completed.returncode != 0:
            errors.append(f"workers {workers}: exit {completed.returncode}: {completed.stdout}")
            continue
        outputs[workers] = (hashes.read_bytes(), snapshots.read_bytes(), census.read_bytes())
    if len(outputs) == 3 and not (outputs["1"] == outputs["2"] == outputs["4"]):
        errors.append("outputs differ across 1, 2 and 4 workers")
    if "1" not in outputs:
        return errors, None
    hash_rows = outputs["1"][0].decode("utf-8").splitlines()
    if hash_rows[0] != "tick,sha256" or len(hash_rows) != FINAL_TICKS + 1:
        errors.append("hash output has a header and 30 rows")
    census = json.loads(outputs["1"][2])
    if census["source"] != "replay":
        errors.append("the census source is replay")
    if not root and census["tick_zero"]["state_sha256"] != expected_state:
        errors.append(f"the content-free replay census carries the tick-zero hash (found {census['tick_zero']['state_sha256']})")
    if root and census["tick_zero"]["sensor_profiles"] == 0:
        errors.append("installed replay census must bind sensor profiles")
    snapshot_rows = outputs["1"][1].decode("utf-8").splitlines()
    if snapshot_rows[1] != f"0,{census['tick_zero']['snapshot_sha256']}":
        errors.append("the census snapshot digest is row 0 of the snapshot output")
    print("replay census and snapshot assertions reached")
    repo = pathlib.Path(__file__).resolve().parents[2]
    if root and fixtures.resolve() != repo / "tests" / "skirmish" / "fixtures":
        print("installed evidence comparator skipped: alternate fixtures")
    if root and len(outputs) == 3 and fixtures.resolve() == repo / "tests" / "skirmish" / "fixtures":
        replay_fixtures = repo / "tests" / "replay" / "fixtures"
        evidence = work / "evidence" / "replay-evidence-installed"
        evidence.mkdir(parents=True)
        (evidence / "target.txt").write_text("installed\n", encoding="utf-8", newline="\n")
        for workers in ("1", "2", "4"):
            for name, ext in (("hashes", "csv"), ("snapshots", "csv"), ("census", "json")):
                shutil.copyfile(work / f"{name}-{workers}.{ext}",
                                evidence / f"skirmish-workers-{workers}.{name}.{ext}")
            cases = (
                ("original-v1", ["--hash-out", str(evidence / f"workers-{workers}.csv")]),
                ("tactical-v2", [arg for kind, flag in (("hashes", "--hash-out"),
                    ("events", "--events-out"), ("snapshots", "--snapshot-out"))
                    for arg in (flag, str(evidence / f"tactical-v2-workers-{workers}.{kind}.csv"))]),
            )
            for name, output_args in cases:
                result = run(program, "--replay", str(replay_fixtures / f"{name}.eawr-replay"),
                             "--workers", workers, *output_args)
                if result.returncode:
                    errors.append(f"{name} workers {workers}: {result.stdout}")
        comparator = repo / "tools" / "compare_replay_hashes.py"
        result = subprocess.run([sys.executable, str(comparator), "--evidence-root", str(evidence.parent),
                                 "--target", "installed", "--audit", str(replay_fixtures / "original-v1.audit.json"),
                                 "--tactical-fixtures", str(replay_fixtures)], text=True, capture_output=True)
        print(result.stdout, end="")
        if result.returncode:
            errors.append(f"installed evidence comparator failed: {result.stderr}")
    return errors, census


def check_arguments(program: str, fixtures: pathlib.Path, work: pathlib.Path) -> list[str]:
    errors = []
    replay = str(fixtures / FIXTURE)
    v1 = str(fixtures.parent.parent / "replay" / "fixtures" / "original-v1.eawr-replay")
    cases = {
        "skirmish without a game root": ("--skirmish", "m2", "--census-out", str(work / "a.json")),
        "skirmish without an output": ("--skirmish", "m2", "--game-root", str(work)),
        "unknown skirmish": ("--skirmish", "m3", "--game-root", str(work), "--census-out", str(work / "a.json")),
        "skirmish with a hash output": ("--skirmish", "m2", "--game-root", str(work), "--census-out",
                                        str(work / "a.json"), "--hash-out", str(work / "h.csv")),
        "ticks without a replay output": ("--skirmish", "m2", "--game-root", str(work), "--census-out",
                                          str(work / "a.json"), "--ticks", "3"),
        "census that is not json": ("--replay", replay, "--hash-out", str(work / "h.csv"), "--census-out",
                                    str(work / "a.csv")),
        "replay output without skirmish": ("--replay", replay, "--hash-out", str(work / "h.csv"), "--replay-out",
                                           str(work / "r.eawr-replay")),
        "census of a v1 replay": ("--replay", v1, "--hash-out", str(work / "h.csv"), "--census-out",
                                  str(work / "a.json")),
        # #4589: --map names a mod start's map, so it needs both --skirmish and --mod-root.
        "map without a mod root": ("--skirmish", "m2", "--game-root", str(work), "--census-out",
                                   str(work / "a.json"), "--map", "Some_Map"),
        "map without skirmish": ("--replay", replay, "--hash-out", str(work / "h.csv"), "--mod-root", str(work),
                                 "--map", "Some_Map"),
        "empty map": ("--skirmish", "m2", "--game-root", str(work), "--census-out", str(work / "a.json"),
                      "--mod-root", str(work), "--map", ""),
        "one faction only": ("--skirmish", "m2", "--game-root", str(work), "--census-out", str(work / "a.json"),
                             "--seat1-faction", "Empire"),
        "both ai without factions": ("--skirmish", "m2", "--game-root", str(work), "--census-out", str(work / "a.json"),
                                     "--both-ai"),
        "team without factions": ("--skirmish", "m2", "--game-root", str(work), "--census-out", str(work / "a.json"),
                                  "--seat1-team", "0"),
        "non-numeric team": ("--skirmish", "m2", "--game-root", str(work), "--census-out", str(work / "a.json"),
                             "--seat1-faction", "Empire", "--seat2-faction", "Rebel", "--seat1-team", "no"),
        "factions without skirmish": ("--replay", replay, "--hash-out", str(work / "h.csv"),
                                      "--seat1-faction", "Empire", "--seat2-faction", "Rebel"),
        "inventory mixed with census": ("--skirmish", "m2", "--game-root", str(work),
                                        "--setup-inventory-out", str(work / "i.json"), "--census-out", str(work / "a.json")),
        "inventory mixed with combat": ("--skirmish", "m2", "--game-root", str(work),
                                        "--setup-inventory-out", str(work / "i.json"), "--combat-out", str(work / "combat.csv")),
        "census on the replay": ("--replay", replay, "--hash-out", str(work / "h.csv"), "--census-out", replay),
        "AI report without ticks": ("--skirmish", "m2", "--game-root", str(work),
                                    "--ai-report-out", str(work / "ai.json")),
        "AI report with zero ticks": ("--skirmish", "m2", "--game-root", str(work),
                                      "--ai-report-out", str(work / "ai.json"), "--ticks", "0"),
        "AI report without skirmish": ("--replay", replay, "--hash-out", str(work / "h.csv"),
                                       "--ai-report-out", str(work / "ai.json"), "--ticks", "3"),
        "AI report aliases hashes": ("--skirmish", "m2", "--game-root", str(work),
                                     "--ai-report-out", str(work / "ai.json"), "--ticks", "3",
                                     "--hash-out", str(work / "ai.json")),
        "AI report with rejected tag trace": ("--skirmish", "m2", "--game-root", str(work),
                                            "--ai-report-out", str(work / "ai.json"), "--ticks", "3",
                                            "--tag-trace-out", str(work / "tags.json")),
    }
    for label, arguments in cases.items():
        completed = run(program, *arguments)
        if completed.returncode != 2:
            errors.append(f"{label}: exit {completed.returncode}, expected 2")
    return errors


def strip_sksu(data: bytes, mismatch: bool) -> bytearray:
    """The recording without its skirmish setup metadata (tag 2); `mismatch` flips the first MTID domain digest."""
    header_size = struct.unpack_from("<H", data, 10)[0]
    offset = 108
    extensions = []
    for _ in range(struct.unpack_from("<I", data, 104)[0]):
        tag, length = struct.unpack_from("<HH", data, offset)
        body = data[offset + 4:offset + 4 + length]
        if tag != 2:
            extensions.append((tag, body))
        offset += 4 + length
    encoded = bytearray()
    for tag, body in extensions:
        if mismatch and tag == 7:
            body = bytearray(body)
            # First canonical domain's digest: valid encoding, different content.
            name_length = struct.unpack_from("<I", body, len(b"eawr-match-identity") + 8)[0]
            digest_offset = len(b"eawr-match-identity") + 8 + 4 + name_length + 4
            body[digest_offset] ^= 1
            body[-32:] = hashlib.sha256(body[:-32]).digest()
        encoded += struct.pack("<HH", tag, len(body)) + body
    stripped = bytearray(data[:108])
    struct.pack_into("<H", stripped, 10, 108 + len(encoded))
    struct.pack_into("<I", stripped, 104, len(extensions))
    stripped += encoded + data[header_size:]
    return stripped


def check_recording_identity(program: str, replay: pathlib.Path, work: pathlib.Path, root: str) -> list[str]:
    """Exercise real recording metadata, including the MTID-without-SKSU path.

    The plain `--skirmish m2` recording is built on the pinned tables, so without its skirmish
    metadata (which names no map) it still replays against the default tables.
    """
    data = replay.read_bytes()
    metadata = work / "metadata"
    metadata.mkdir()
    (metadata / FIXTURE).write_bytes(data)
    decoded = decode_setup(data)
    if not decoded["match_identity"]:
        return ["CLI recording lacks MTID"]
    errors, _ = check_replay_runs(program, metadata, metadata, tick_zero_state(decoded))
    for mismatch in (False, True):
        path = work / ("no-sksu-mismatch.eawr-replay" if mismatch else "no-sksu-match.eawr-replay")
        path.write_bytes(strip_sksu(data, mismatch))
        completed = run(program, "--replay", str(path), "--game-root", root,
                        "--hash-out", str(path.with_suffix(".csv")))
        if mismatch:
            if completed.returncode != 3 or "EAWR-MATCH-0001" not in completed.stdout or "ai-data" not in completed.stdout:
                errors.append(f"MTID without SKSU must refuse the differing ai-data domain: {completed.stdout}")
        elif completed.returncode != 0:
            errors.append(f"matching MTID without SKSU must replay: {completed.stdout}")
    if not errors:
        print("MTID recording: 1/2/4-worker outputs agree; matching no-SKSU replay accepted; ai-data mismatch refused")
    return errors


def check_game(program: str, fixtures: pathlib.Path, work: pathlib.Path, replay_census: dict | None) -> list[str]:
    root = os.environ.get("EAWR_EAW_GAME_ROOT")
    if not root:
        print("FoC skirmish start: skipped (set EAWR_EAW_GAME_ROOT)")
        return []
    errors = []
    inventory = work / "setup-inventory.json"
    listed = run(program, "--skirmish", "m2", "--game-root", root, "--setup-inventory-out", str(inventory))
    if listed.returncode != 0:
        errors.append(f"setup inventory failed: {listed.returncode}: {listed.stdout}")
    else:
        data = json.loads(inventory.read_bytes())
        if not {"Rebel", "Empire"}.issubset(data["factions"]) or not data["maps"]:
            errors.append("setup inventory omits stock factions or maps")
    selected = run(program, "--skirmish", "m2", "--game-root", root, "--census-out", str(work / "selected.json"),
                   "--seat1-faction", "Empire", "--seat2-faction", "Rebel", "--seat1-team", "1", "--seat2-team", "0", "--both-ai")
    if selected.returncode != 0 or "player 1 Empire team 1 ai" not in selected.stdout or \
            "player 2 Rebel team 0 ai" not in selected.stdout:
        errors.append(f"explicit both-AI faction selection failed: {selected.returncode}: {selected.stdout}")
    census_path = work / "fixture-census.json"
    replay_path = work / "fixture.eawr-replay"
    completed = run(program, "--skirmish", "m2", "--game-root", root, "--census-out", str(census_path),
                    "--replay-out", str(replay_path), "--ticks", str(FINAL_TICKS))
    if completed.returncode != 0:
        return [f"--skirmish m2: exit {completed.returncode}: {completed.stdout}"]
    errors += check_recording_identity(program, replay_path, work, root)
    played = run(program, "--replay", str(replay_path), "--game-root", root,
                 "--hash-out", str(work / "recorded.hashes.csv"))
    if played.returncode != 0:
        errors.append(f"CLI recording cannot replay with its own match identity: {played.stdout}")
    # The committed v5 recording predates V-18. Require the exact new header and unchanged tables.
    expected = bytearray((fixtures / FIXTURE).read_bytes())
    header_size = struct.unpack_from("<H", expected, 10)[0]
    count = struct.unpack_from("<I", expected, 104)[0]
    fog = struct.pack("<HHI", 29, 4, 1)
    expected[header_size:header_size] = fog
    struct.pack_into("<H", expected, 10, header_size + len(fog))
    struct.pack_into("<I", expected, 104, count + 1)
    if replay_path.read_bytes() != expected:
        errors.append("--skirmish m2 must reproduce the committed replay plus tag 29")
    census = json.loads(census_path.read_bytes())
    if replay_census is not None and sim_fields(census) != sim_fields(replay_census):
        errors.append("the fixture census and the replay census disagree")
    listing = completed.stdout
    for line in ("player 1 Rebel team 0 human start Team_00 colour MP_Color_Blue (78, 150, 237) credits 6000 income station "
                 "production station power 13525",
                 "player 2 Empire team 1 ai start Team_01 colour MP_Color_Red (237, 78, 78) credits 6000 income station "
                 "production station power 9590",
                 f"tick 0 state {TICK_ZERO_STATE}"):
        if line not in listing:
            errors.append(f"listing lacks: {line}")
    players = census["players"]
    if [player["ai_combat_power"]["all_launched"] for player in players[:2]] != [13525, 10075]:
        errors.append("SK-24: all-launched AI_Combat_Power")
    if any(launch["simulated"] for launch in census["launches"]) or len(census["launches"]) != 2:
        errors.append("SK-23: 2 launch rows, none simulated")
    if census["tick_zero"]["sensor_profiles"] < 13:
        errors.append("#68/#271: the fixture census must retain the original 13 sensor profiles "
                      "alongside the higher-level production closure")
    return errors


GEONOSIS_FIELDS = {"Asteroid Field Large": 4, "Asteroid Field Medium": 4, "Asteroid Field Small": 5,
                   "Space_Junk_Small": 2, "Nebula Friggin Huge": 1, "Asteroid Huge": 3}


def check_map_props(program: str, work: pathlib.Path, root: str) -> list[str]:
    """#9787: the headless start of a stock map admits the map's space props as the viewer start does.

    The map's placed object types decide the unit tables (WHZ-01), so the start inputs mark every
    asteroid field, space junk, nebula and solid asteroid the map places as a hazard prop. A mod root
    with no overrides selects the stock data through the same `--map` start a mod start uses.
    """
    mod = work / "stock-overlay"
    data = mod / "Data"
    data.mkdir(parents=True, exist_ok=True)
    census_path = work / "geonosis-census.json"
    recording = work / "geonosis.eawr-replay"
    completed = run(program, "--skirmish", "m2", "--game-root", root, "--mod-root", str(mod),
                    "--map", "data/art/maps/_mp_space_geonosis.ted", "--census-out", str(census_path),
                    "--replay-out", str(recording), "--ticks", "30")
    if completed.returncode != 0:
        return [f"--skirmish m2 --map Geonosis: exit {completed.returncode}: {completed.stdout}"]
    census = json.loads(census_path.read_bytes())
    counts: dict[str, int] = {}
    for unit in census["units"]:
        counts[unit["type"]] = counts.get(unit["type"], 0) + 1
    errors = []
    for name, expected in GEONOSIS_FIELDS.items():
        if counts.get(name, 0) != expected:
            errors.append(f"Geonosis headless start lists {counts.get(name, 0)} {name}, the viewer start admits {expected}")
    # The recording binds the selected map's tables: stripped of its map (no SKSU) it names the pinned
    # tables only, so its content identity differs and replay refuses it.
    stripped = work / "geonosis-no-map.eawr-replay"
    stripped.write_bytes(strip_sksu(recording.read_bytes(), False))
    refused = run(program, "--replay", str(stripped), "--game-root", root, "--mod-root", str(mod),
                  "--hash-out", str(stripped.with_suffix(".csv")))
    if refused.returncode != 3 or "EAWR-MATCH-0001" not in refused.stdout:
        errors.append(f"a selected-map recording without its map must be refused: {refused.stdout}")
    if not errors:
        print("Geonosis headless start: asteroid fields L4/M4/S5, 2 space junk, 1 nebula, 3 Asteroid Huge; "
              "its recording without the map is refused")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--program", required=True)
    parser.add_argument("--fixtures", required=True, type=pathlib.Path)
    parser.add_argument("--installed", action="store_true")
    args = parser.parse_args()
    if args.installed and not os.environ.get("EAWR_EAW_GAME_ROOT"):
        return 77
    errors = check_fixture(args.fixtures)
    with tempfile.TemporaryDirectory(prefix="eawr-skirmish-cli-") as temporary:
        work = pathlib.Path(temporary)
        if args.installed:
            run_errors, replay_census = check_replay_runs(args.program, args.fixtures, work)
            errors += run_errors
            errors += check_game(args.program, args.fixtures, work, replay_census)
            errors += check_map_props(args.program, work, os.environ["EAWR_EAW_GAME_ROOT"])
        else:
            errors += check_arguments(args.program, args.fixtures, work)
    for error in errors:
        print(f"FAIL: {error}")
    if errors:
        return 1
    print("sim_headless skirmish start contract passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
