"""Measurement driver (a batch-only rig case, not a gate): what a console spawn costs per frame.

Types `spawn` lines into the real console of a live space skirmish, with --eawr-perf-trace on, and reports for each line
the frames that grew a model slot and the longest frames that followed, split by the trace's call-site columns. Cases:
- a type with no free slot for this owner (the first and second one, then three at once);
- a type of the player's own build menu, whose slots were composed at load;
- a type no player in the battle can build (Rebel against Rebel), so nothing has read its files yet;
- the same capital ship bought twice on its station and dragged in as a reinforcement (the HUD clicks);
- with the Remake chain mounted, a Venator the same way as the first case (its own test, needs the mod).
It asserts only that the lines were sent and the reinforcements accepted. The numbers are in
<capture dir>/<scene>_spawns.json and on stdout; the used trace columns are kept as <scene>_frames.txt (CSV).

Before and after on one run: stage another build of the viewer extension (-ExtraArtifact <dll>=before.dll
-Env EAWR_JOB_BEFORE_VIEWER={artifact:before.dll}); every case then runs with it first (<scene>_before) and with the
worktree's own build after it (<scene>_after).
"""
import contextlib
import csv
import json
import os
import pathlib
import re
import shutil
import statistics
import subprocess
import tempfile
import unittest

from tests.presentation.renderer.test_viewer_console_runtime import DRIVER, GAME_ROOT, ROOT, RUNTIME, keep_directory

STEPS_DRIVER = DRIVER.split("func _process(delta):", 1)[0] + '''var lines = LINES
var index = 0
func _process(delta):
    elapsed += delta
    if elapsed > 600:
        finish("spawn lag driver timed out at phase " + str(phase))
        return false
    if elapsed < wait_until: return false
    match phase:
        0:
            if elapsed < READY: return false
            key(KEY_QUOTELEFT)
            phase = 1; wait_until = elapsed + 1.0
        1:
            if index < lines.size():
                run_line(lines[index])
                index += 1
                wait_until = elapsed + 12.0
            else:
                trace["output"] = output_text()
                shot("after")
                finish("")
    return false
'''

# Per-frame call-site columns of the trace (apps/viewer/src/perf_trace.cpp). live_frame_ms encloses slot_growth_ms.
COLUMNS = ("tick", "viewer_main_ms", "live_frame_ms", "slot_growth_ms", "slots_grown", "tick_wait_ms", "tick_ms",
           "session_tail_ms", "submit_ms", "bookkeeping_ms", "pose_ms", "clip_pose_ms", "compose_ms", "refresh_ms",
           "opacity_ms", "hud_ms", "audio_ms", "fog_ms", "particle_ms", "emitter_frame_ms", "effects_frame_ms",
           "debris_frame_ms", "idle_frame_ms", "hangar_warm_ms", "render_setup_cpu_ms", "launch_read_bytes")
PIPELINES = ("pipelines_canvas", "pipelines_mesh", "pipelines_surface", "pipelines_draw", "pipelines_specialization")
# The frames of a console line start two ticks before the tick its log line names: the line is handled as input after
# frame tick-2, the model is built in frame tick-1.
LEAD = 2


def keep_columns(trace_csv, destination):
    """The used columns only: the whole trace of a long run is larger than what the rig copies back."""
    names = (*COLUMNS, "wall_frame_ms", "outside_viewer_ms", *PIPELINES, "arrival_types")
    with open(trace_csv, newline="", encoding="utf-8") as source, open(destination, "w", newline="", encoding="utf-8") as out:
        writer = csv.DictWriter(out, names, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(csv.DictReader(source))


def spawn(type_name, count=1):
    return "spawn %s %d me camera" % (type_name, count)


def read_frames(trace_csv):
    with open(trace_csv, newline="", encoding="utf-8") as stream:
        rows = list(csv.DictReader(stream))
    frames = []
    # A row's wall_frame_ms and outside_viewer_ms belong to the frame before it: take them from the next row.
    for row, after in zip(rows, rows[1:]):
        frame = {name: float(row.get(name) or 0) for name in COLUMNS}
        frame["wall_ms"] = float(after["wall_frame_ms"] or 0)
        frame["outside_viewer_ms"] = float(after["outside_viewer_ms"] or 0)
        frame["pipelines_compiled"] = sum(float(after.get(name) or 0) - float(row.get(name) or 0) for name in PIPELINES)
        frame["arrival_types"] = row.get("arrival_types") or ""
        frames.append(frame)
    return frames


def window_summary(frames, label, tick, end):
    window = [frame for frame in frames if tick <= frame["tick"] < end]
    worst = sorted(window, key=lambda frame: frame["wall_ms"], reverse=True)[:3]
    grown = [frame for frame in window if frame["slots_grown"] > 0]
    return {"line": label, "tick": tick, "frames": len(window), "worst_frames": worst,
            "slots_grown": sum(frame["slots_grown"] for frame in grown),
            "slot_growth_ms": sum(frame["slot_growth_ms"] for frame in grown), "growth_frames": grown,
            "hangar_warm_ms": sum(frame["hangar_warm_ms"] for frame in window),
            "arrivals": [[frame["tick"], frame["arrival_types"]] for frame in window if frame["arrival_types"]]}


def summarise(frames, windows):
    median = statistics.median(frame["wall_ms"] for frame in frames) if frames else None
    return {"median_wall_ms": median, "commands": [window_summary(frames, *window) for window in windows]}


def console_windows(log, lines):
    ticks = [int(match) for match in re.findall(r"EAWR console debug-use count=\d+ tick=(\d+) opcode=39", log)]
    return [(line, tick - LEAD, ticks[position + 1] - LEAD if position + 1 < len(ticks) else tick + 600)
            for position, (line, tick) in enumerate(zip(lines, ticks))]


def battle_arguments(slots, fleets, ticks, map_name="yavin"):
    arguments = ["--eawr-live-session", "skirmish", "--eawr-skirmish-map", "data/art/maps/_mp_space_%s.ted" % map_name,
                 "--eawr-live-step", "1", "--eawr-live-ticks", str(ticks), "--eawr-live-ai", "off",
                 "--eawr-live-input", "f5:click:hud=begin", "--eawr-populate"]
    for slot in slots:
        arguments += ["--eawr-skirmish-slot", slot]
    for fleet in fleets:
        arguments += ["--eawr-skirmish-fleet", fleet]
    return arguments


def model_lines(log):
    """What the viewer says about each model: a console spawn getting one (with the frames and ms it was on the field
    without it, when it was composed over frames), a hangar recipe composed, a launch that built or ran out of slots."""
    wanted = re.compile(r"EAWR (console spawn drawn|hangar recipe read|hangar launch growth|hangar preload fallback|live append)")
    return [line.strip() for line in log.splitlines() if wanted.search(line)]


BEFORE_VIEWER = os.environ.get("EAWR_JOB_BEFORE_VIEWER")
VARIANTS = ("before", "after") if BEFORE_VIEWER else ("after",)


@contextlib.contextmanager
def viewer_build(variant):
    """The project's viewer extension is the other build while the `before` cases run, and its own again after."""
    if variant != "before":
        yield
        return
    library = ROOT / "apps/viewer/project/bin/libeawr_viewer.windows.template_release.x86_64.dll"
    own = library.with_name(library.name + ".own")
    shutil.copyfile(library, own)
    shutil.copyfile(BEFORE_VIEWER, library)
    try:
        yield
    finally:
        shutil.copyfile(own, library)
        own.unlink()


def run_viewer(directory, arguments, driver=None):
    settings = directory / "settings.txt"
    settings.write_text("eawr-settings 1\n", encoding="utf-8")
    result = subprocess.run([
        os.environ["EAWR_GODOT_EXECUTABLE"], "--render-thread", "separate", "--resolution", "1600x900",
        "--disable-vsync", "--max-fps", "120", "--path", str(ROOT / "apps/viewer/project"),
        *(["--script", str(driver)] if driver else []), "--",
        *arguments, "--eawr-game-root", GAME_ROOT, "--eawr-audio", "off", "--eawr-lighting", "sh",
        "--eawr-settings-file", str(settings), "--eawr-save-dir", str(directory / "saves")],
        cwd=ROOT, capture_output=True, text=True, timeout=900)
    return result.returncode, result.stdout + result.stderr


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires the viewer GPU lane and installed game data")
class ConsoleSpawnLagGpu(unittest.TestCase):
    def run_case(self, shots, name, slots, lines, mods=(), ready=40.0, ticks=20000, map_name="yavin"):
        with tempfile.TemporaryDirectory(prefix="spawn-lag-") as temporary:
            directory = pathlib.Path(temporary).resolve()
            trace = directory / "trace.json"
            driver = directory / "driver.gd"
            frames = directory / "frames.csv"
            driver.write_text(STEPS_DRIVER.replace("TRACE", json.dumps(str(trace).replace("\\", "/")))
                              .replace("SCENE", json.dumps(name)).replace("LINES", json.dumps(lines))
                              .replace("CAPTURE", json.dumps(str(shots).replace("\\", "/"))).replace("READY", str(ready)),
                              encoding="utf-8")
            arguments = battle_arguments(slots, ["1:none", "2:none"], ticks, map_name) + list(mods)
            arguments += ["--eawr-perf-trace", str(frames), "--eawr-perf-no-render-timing"]
            _, log = run_viewer(directory, arguments, driver)
            (shots / (name + "_viewer.log")).write_text(log, encoding="utf-8")
            if frames.is_file():
                keep_columns(frames, shots / (name + "_frames.txt"))
            self.assertTrue(trace.is_file(), log[-6000:])
            data = json.loads(trace.read_text(encoding="utf-8"))
            self.assertEqual(data["error"], "", data)
            self.assertEqual(data["output"].count("Sent to the battle: spawn"), len(lines), data["output"])
            summary = summarise(read_frames(frames), console_windows(log, lines))
            summary["model_lines"] = model_lines(log)
        (shots / (name + "_spawns.json")).write_text(json.dumps(summary, indent=1), encoding="utf-8")
        print(name, json.dumps(summary), flush=True)

    def probe(self, directory, name, arguments):
        report = directory / (name + ".json")
        _, log = run_viewer(directory, arguments + ["--eawr-report", str(report)])
        self.assertTrue(report.is_file(), log[-6000:])
        return json.loads(report.read_text(encoding="utf-8"))

    def run_reinforcement_case(self, shots, name, type_name):
        slots = ["1:Empire:0:human", "2:Rebel:1:ai"]
        station_type = "Skirmish_Empire_Star_Base_5"
        fleets = ["1:" + station_type, "2:none"]
        buys, panel, calls, end_tick = (40, 60), 2400, (2420, 2800), 3500
        with tempfile.TemporaryDirectory(prefix="spawn-lag-") as temporary:
            directory = pathlib.Path(temporary).resolve()
            setup = self.probe(directory, "setup", battle_arguments(slots, fleets, 30))["live_session"]
            station = next(row for row in setup["start_fleet"] if row["type"].lower() == station_type.lower())["entity"]
            x, y, _ = next(row for row in setup["start_markers"]
                           if row["player"] == 1 and row["use"] == "station")["position"]
            selected = ["--eawr-skirmish-credits", "30000", "--eawr-live-input", "10:click:unit=%d" % station,
                        "--eawr-live-follow-group", "1:1"]
            menu = self.probe(directory, "menu", battle_arguments(slots, fleets, 30) + selected)
            drawn = menu["hud"]["unit_cards"]["drawn"]
            card = next((row for row in drawn if row["type"].lower() == type_name.lower()), None)
            self.assertIsNotNone(card, drawn)
            inputs = ["%d:click:card=%d" % (tick, card["slot"]) for tick in buys]
            inputs.append("%d:click:hud=b_reinforcement" % panel)
            for position, tick in enumerate(calls):
                place = "@%d,%d,0" % (x + 700 + 900 * position, y - 500)
                inputs += ["%d:press:hud=r_0000" % tick, "%d:hover:%s" % (tick + 10, place),
                           "%d:release:%s" % (tick + 20, place)]
            frames = directory / "frames.csv"
            report = directory / "report.json"
            arguments = battle_arguments(slots, fleets, end_tick) + selected
            for item in inputs:
                arguments += ["--eawr-live-input", item]
            arguments += ["--eawr-perf-trace", str(frames), "--eawr-perf-no-render-timing",
                          "--eawr-report", str(report), "--eawr-capture", str(shots / (name + "_end.png"))]
            _, log = run_viewer(directory, arguments)
            (shots / (name + "_viewer.log")).write_text(log, encoding="utf-8")
            if frames.is_file():
                keep_columns(frames, shots / (name + "_frames.txt"))
            self.assertTrue(report.is_file(), log[-6000:])
            result = json.loads(report.read_text(encoding="utf-8"))
            live = result["live_session"]
            summary = summarise(read_frames(frames), [
                ("buy %s x2, until the panel opens" % type_name, buys[0] - LEAD, panel),
                ("reinforce %s (first)" % type_name, panel, calls[1]),
                ("reinforce %s (second)" % type_name, calls[1], end_tick - 10)])
            summary["economy_requests"] = live["economy_requests"]
            summary["rejected"] = live["rejected"]
            summary["input_log"] = result["battle_input"]["log"]
        (shots / (name + "_spawns.json")).write_text(json.dumps(summary, indent=1), encoding="utf-8")
        print(name, json.dumps(summary), flush=True)
        requests = summary["economy_requests"]
        self.assertEqual((requests["buys"], requests["reinforcements"], requests["refused"], summary["rejected"]),
                         (2, 2, 0, []), summary)

    def test_console_spawn_frames(self):
        shots = keep_directory()
        for variant in VARIANTS:
            with viewer_build(variant):
                self.run_case(shots, "lag_rebel_empire_" + variant, ["1:Rebel:0:human", "2:Empire:1:ai"], [
                    spawn("Star_Destroyer"), spawn("Star_Destroyer"), spawn("Star_Destroyer", 3),
                    spawn("Calamari_Cruiser"), spawn("Calamari_Cruiser")])
                self.run_case(shots, "lag_rebel_rebel_" + variant, ["1:Rebel:0:human", "2:Rebel:1:ai"], [
                    spawn("Star_Destroyer"), spawn("Star_Destroyer")])
                self.run_reinforcement_case(shots, "lag_reinforcement_" + variant, "Star_Destroyer")

    def first_two_player_map(self, shots, slots, mods):
        """The Remake replaces stock maps, some with one-player versions: the first of these that starts a battle."""
        names = ("sco_shola_vanilla", "sco_geonosis", "ryloth", "felucia", "kamino", "saleucami")
        refusals = []
        for name in names:
            with tempfile.TemporaryDirectory(prefix="spawn-lag-") as temporary:
                directory = pathlib.Path(temporary).resolve()
                report = directory / "probe.json"
                arguments = battle_arguments(slots, ["1:none", "2:none"], 30, name) + list(mods)
                _, log = run_viewer(directory, arguments + ["--eawr-report", str(report)])
                data = json.loads(report.read_text(encoding="utf-8")) if report.is_file() else {}
            if "live_session" in data and not data.get("failure"):
                print("remake map", name, flush=True)
                return name
            refusals.append((name, data.get("failure") or log.strip().splitlines()[-1][-300:]))
        self.fail("no map starts a two-player Remake battle: %s" % refusals)

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_CHAIN"), "requires the Remake mod chain")
    def test_remake_console_spawn_frames(self):
        shots = keep_directory()
        slots = ["1:Rebel:0:human", "2:Empire:1:ai"]
        mods = ("--eawr-mod-root", os.environ.get("EAWR_REMAKE_MOD_CHAIN", ""))
        map_name = self.first_two_player_map(shots, slots, mods)
        # The Remake loads far longer than stock: wait longer before typing, and run more ticks.
        for variant in VARIANTS:
            with viewer_build(variant):
                self.run_case(shots, "lag_remake_" + variant, slots, [
                    spawn("Venator_Rep"), spawn("Venator_Rep"), spawn("Venator_Rep"), spawn("Venator_Rep", 3)],
                    mods=mods, ready=180.0, ticks=60000, map_name=map_name)


if __name__ == "__main__":
    unittest.main()
