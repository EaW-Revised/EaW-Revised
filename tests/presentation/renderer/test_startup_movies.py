"""Capture a startup movie in real viewer windows on a GPU rig."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[3]

PROBE = '''extends Node
var first_frame := 0
var captured := false
func find_movie(node: Node) -> TextureRect:
    if node is CanvasLayer and node.layer == 100:
        for child in node.get_children():
            for picture in child.get_children():
                if picture is TextureRect and picture.texture != null:
                    return picture
    for child in node.get_children():
        var found := find_movie(child)
        if found != null:
            return found
    return null
# #9022 audio mode: meter the movie bus per movie (one segment per movie texture) until the
# startup layer is gone, optionally pressing Escape 1.5 s into the first movie.
var audio_mode := OS.get_environment("EAWR_MOVIE_PROBE_AUDIO") == "1"
var segments := []
var current_texture := 0
var seen_layer := false
var skipped := false
var stalled := false
var done := false
var started := 0
func has_layer(node: Node) -> bool:
    if node is CanvasLayer and node.layer == 100:
        return true
    for child in node.get_children():
        if has_layer(child):
            return true
    return false
func audio_process() -> void:
    if done:
        return
    if started == 0:
        started = Time.get_ticks_msec()
    var picture := find_movie(get_tree().root)
    var layer := has_layer(get_tree().root)
    if layer:
        seen_layer = true
    if picture != null and picture.texture.get_instance_id() != current_texture:
        current_texture = picture.texture.get_instance_id()
        segments.append({"start_ms": Time.get_ticks_msec(), "size": [picture.texture.get_width(), picture.texture.get_height()], "peak_db": -200.0, "mix_peak_db": -200.0, "frames": 0})
    var bus := AudioServer.get_bus_index("EAWR_Movie")
    if bus >= 0 and not segments.is_empty():
        var db: float = max(AudioServer.get_bus_peak_volume_left_db(bus, 0), AudioServer.get_bus_peak_volume_right_db(bus, 0))
        var last: Dictionary = segments[segments.size() - 1]
        last["peak_db"] = max(float(last["peak_db"]), db)
        # #10059: what is heard is the movie bus through the master-slider bus (EAWR_Mix).
        var mix := AudioServer.get_bus_index("EAWR_Mix")
        if mix >= 0:
            last["mix_peak_db"] = max(float(last["mix_peak_db"]), max(AudioServer.get_bus_peak_volume_left_db(mix, 0), AudioServer.get_bus_peak_volume_right_db(mix, 0)))
        last["frames"] = int(last["frames"]) + 1
    if OS.get_environment("EAWR_MOVIE_PROBE_SKIP") == "1" and not skipped and segments.size() == 1             and Time.get_ticks_msec() - int(segments[0]["start_ms"]) >= 1500:
        skipped = true
        var key := InputEventKey.new()
        key.keycode = KEY_ESCAPE
        key.pressed = true
        Input.parse_input_event(key)
    # FES-16: hold the main thread once, 2 s into the first movie, as a busy first start does.
    var stall := int(OS.get_environment("EAWR_MOVIE_PROBE_STALL_MS"))
    if stall > 0 and not stalled and segments.size() == 1 and Time.get_ticks_msec() - int(segments[0]["start_ms"]) >= 2000:
        stalled = true
        OS.delay_msec(stall)
    # --eawr-skip-intros: no startup layer may ever appear; settle for 8 s on the menu, then report.
    var settle_only := OS.get_environment("EAWR_MOVIE_PROBE_NONE") == "1"
    if (seen_layer and not layer) or Time.get_ticks_msec() - started > 90000 or (settle_only and Time.get_ticks_msec() - started > 8000):
        done = true
        var file := FileAccess.open(OS.get_environment("EAWR_MOVIE_PROBE") + ".audio.json", FileAccess.WRITE)
        file.store_string(JSON.stringify({"segments": segments, "bus": bus, "layer_gone": seen_layer and not layer, "skipped": skipped, "stalled": stalled, "seen_layer": seen_layer}))
        file.close()
func _process(_delta: float) -> void:
    if audio_mode:
        audio_process()
        return
    var picture := find_movie(get_tree().root)
    if not captured and picture != null:
        if first_frame == 0:
            first_frame = Time.get_ticks_msec()
        if Time.get_ticks_msec() - first_frame >= 2000:
            captured = true
            var out := OS.get_environment("EAWR_MOVIE_PROBE")
            var size := get_viewport().get_visible_rect().size
            var file := FileAccess.open(out + ".json", FileAccess.WRITE)
            var movie := picture.texture.get_size()
            file.store_string(JSON.stringify({"width": size.x, "height": size.y, "window": [get_window().size.x, get_window().size.y], "movie": [movie.x, movie.y], "rect": [picture.position.x, picture.position.y, picture.size.x, picture.size.y]}))
            file.close()
            get_viewport().get_texture().get_image().save_png(out + ".png")
'''


@unittest.skipUnless(os.name == "nt" and os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST")
                     and os.environ.get("EAWR_EAW_GAME_ROOT") and os.environ.get("EAWR_REMAKE_MOD_ROOT"),
                     "requires a GPU rig with stock and Remake")
class StartupMoviesGpu(unittest.TestCase):
    def test_real_windows(self):
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from window_close import close_windows_of
        output = Path(tempfile.mkdtemp(prefix="startup-movie-"))
        project = output / "project"
        shutil.copytree(ROOT / "apps/viewer/project", project)
        (project / "movie_probe.gd").write_text(PROBE, encoding="utf-8")
        with (project / "project.godot").open("a", encoding="utf-8") as config:
            config.write('\n[autoload]\nMovieProbe="*res://movie_probe.gd"\n')
        for name, mod in (("stock", False), ("remake", True)):
            for width, height in ((1600, 900), (1680, 720), (1600, 450)):
                prefix = output / f"{name}-{width}x{height}"
                command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(project), "--windowed",
                           "--resolution", f"{width}x{height}", "--log-file", str(prefix) + ".engine.log", "--",
                           "--eawr-front-end", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                           "--eawr-report", str(prefix) + ".report.json"]
                if mod:
                    command.extend(("--eawr-mod-root", os.environ["EAWR_REMAKE_MOD_ROOT"]))
                env = dict(os.environ, EAWR_MOVIE_PROBE=str(prefix))
                with open(str(prefix) + ".log", "w", encoding="utf-8") as log:
                    proc = subprocess.Popen(command, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
                    try:
                        deadline = time.monotonic() + 180
                        while time.monotonic() < deadline and proc.poll() is None and not prefix.with_suffix(".png").exists():
                            time.sleep(.1)
                        self.assertTrue(prefix.with_suffix(".png").exists(), str(prefix) + " movie frame missing")
                        info = json.loads(prefix.with_suffix(".json").read_text(encoding="utf-8"))
                        print(f"EAWR startup movie {name} requested {width}x{height}: {info}")
                        self.assertGreater(info["height"], 0, info)
                        self.assertLess(abs(info["width"] / info["height"] / (width / height) - 1), .01, info)
                        self.assertEqual(info["window"], [info["width"], info["height"]], info)
                        movie_w, movie_h = info["movie"]
                        self.assertGreater(min(movie_w, movie_h), 0, info)
                        scale = min(info["width"] / movie_w, info["height"] / movie_h)
                        fitted_w, fitted_h = movie_w * scale, movie_h * scale
                        expected = [(info["width"] - fitted_w) / 2, (info["height"] - fitted_h) / 2,
                                    fitted_w, fitted_h]
                        for actual, wanted in zip(info["rect"], expected):
                            self.assertAlmostEqual(actual, wanted, delta=1, msg=str(info))
                        self.assertAlmostEqual(info["rect"][2] / info["rect"][3], movie_w / movie_h,
                                               delta=.001, msg=str(info))
                        if mod:
                            self.assertAlmostEqual(movie_w / movie_h, 16 / 9, delta=.01, msg=str(info))
                            if width == 1600 and height == 900:
                                self.assertAlmostEqual(info["rect"][0], 0, delta=1, msg=str(info))
                                self.assertAlmostEqual(info["rect"][1], 0, delta=1, msg=str(info))
                            else:
                                self.assertGreater(info["rect"][0], 1, info)
                    finally:
                        close_windows_of(proc.pid)
                        try:
                            proc.wait(timeout=30)
                        except subprocess.TimeoutExpired:
                            proc.kill()
                            proc.wait()

    def test_movie_audio(self):
        """#9022: the startup movies are heard on the EAWR_Movie bus, and Escape stops the sound."""
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from window_close import close_windows_of
        output = Path(tempfile.mkdtemp(prefix="startup-movie-audio-"))
        project = output / "project"
        shutil.copytree(ROOT / "apps/viewer/project", project)
        (project / "movie_probe.gd").write_text(PROBE, encoding="utf-8")
        with (project / "project.godot").open("a", encoding="utf-8") as config:
            config.write('\n[autoload]\nMovieProbe="*res://movie_probe.gd"\n')
        # Movie lengths from the files' own headers: LucasArts 225 frames at 10000000/333667,
        # Petroglyph 273 at 30000/1001, Remake EAWRE_Intro 360 at 5000000/166833.
        runs = (("stock", False, False, {"Logo1": 7.5075, "Logo2": 9.109}),
                ("stock-skip", False, True, {"Logo2": 9.109}),
                ("remake", True, False, {"Logo1": 12.012}))
        for name, mod, skip, lengths in runs:
            prefix = output / name
            command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(project), "--windowed",
                       "--resolution", "1600x900", "--log-file", str(prefix) + ".engine.log", "--",
                       "--eawr-front-end", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                       "--eawr-report", str(prefix) + ".report.json"]
            if mod:
                command.extend(("--eawr-mod-root", os.environ["EAWR_REMAKE_MOD_ROOT"]))
            env = dict(os.environ, EAWR_MOVIE_PROBE=str(prefix), EAWR_MOVIE_PROBE_AUDIO="1",
                       EAWR_MOVIE_PROBE_SKIP="1" if skip else "0")
            log_path = Path(str(prefix) + ".log")
            with open(log_path, "w", encoding="utf-8") as log:
                proc = subprocess.Popen(command, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
                result = Path(str(prefix) + ".audio.json")
                try:
                    deadline = time.monotonic() + 240
                    while time.monotonic() < deadline and proc.poll() is None and not result.exists():
                        time.sleep(.2)
                    time.sleep(1)
                    self.assertTrue(result.exists(), name + ": probe result missing")
                finally:
                    close_windows_of(proc.pid)
                    try:
                        proc.wait(timeout=30)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
            info = json.loads(result.read_text(encoding="utf-8"))
            lines = [line for line in log_path.read_text(encoding="utf-8", errors="replace").splitlines()
                     if line.startswith("EAWR startup movie audio")]
            print(f"EAWR startup movie audio {name}: {info}")
            for line in lines:
                print(f"EAWR startup movie audio {name}: {line}")
            self.assertTrue(info["layer_gone"], info)
            self.assertGreaterEqual(info["bus"], 0, info)
            self.assertFalse(any("unavailable" in line for line in lines), lines)
            fields = {}
            for line in lines:
                parts = line.split(": ", 1)[1].split()
                fields[parts[0]] = dict(part.split("=", 1) for part in parts[1:])
            for movie, seconds in lengths.items():
                self.assertIn(movie, fields, lines)
                row = fields[movie]
                self.assertEqual(row["complete"], "true", row)
                self.assertAlmostEqual(float(row["pushed_seconds"]), seconds, delta=seconds * .02, msg=str(row))
                self.assertGreater(int(row["peak"]), 1000, row)
                self.assertLessEqual(int(row["skips"]), 2, row)
            segments = info["segments"]
            self.assertEqual(len(segments), len(lengths) + (1 if skip else 0), info)
            for segment in segments[1 if skip else 0:]:
                self.assertGreater(segment["peak_db"], -40, info)
            if skip:
                first = fields.get("Logo1")
                self.assertIsNotNone(first, lines)
                self.assertEqual(first["complete"], "false", first)
                # Escape at 1.5 s: at most Bink's front-load and the decoder's read-ahead (about 1.7 s) were handed on.
                self.assertLess(float(first["pushed_seconds"]), 3.5, first)

    def test_movie_audio_survives_main_thread_stall(self):
        """FES-16: a 1.2 s stall of the main thread during Logo1 leaves no gap in its sound."""
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from window_close import close_windows_of
        output = Path(tempfile.mkdtemp(prefix="startup-movie-stall-"))
        project = output / "project"
        shutil.copytree(ROOT / "apps/viewer/project", project)
        (project / "movie_probe.gd").write_text(PROBE, encoding="utf-8")
        with (project / "project.godot").open("a", encoding="utf-8") as config:
            config.write('\n[autoload]\nMovieProbe="*res://movie_probe.gd"\n')
        prefix = output / "stall"
        command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(project), "--windowed",
                   "--resolution", "1600x900", "--log-file", str(prefix) + ".engine.log", "--",
                   "--eawr-front-end", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                   "--eawr-report", str(prefix) + ".report.json"]
        env = dict(os.environ, EAWR_MOVIE_PROBE=str(prefix), EAWR_MOVIE_PROBE_AUDIO="1", EAWR_MOVIE_PROBE_STALL_MS="1200")
        log_path = Path(str(prefix) + ".log")
        with open(log_path, "w", encoding="utf-8") as log:
            proc = subprocess.Popen(command, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
            result = Path(str(prefix) + ".audio.json")
            try:
                deadline = time.monotonic() + 240
                while time.monotonic() < deadline and proc.poll() is None and not result.exists():
                    time.sleep(.2)
                time.sleep(1)
                self.assertTrue(result.exists(), "probe result missing")
            finally:
                close_windows_of(proc.pid)
                try:
                    proc.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
        info = json.loads(result.read_text(encoding="utf-8"))
        lines = [line for line in log_path.read_text(encoding="utf-8", errors="replace").splitlines()
                 if line.startswith("EAWR startup movie audio: Logo1")]
        print(f"EAWR startup movie stall: {info} {lines}")
        self.assertTrue(info["stalled"], info)
        self.assertEqual(len(lines), 1, lines)
        row = dict(part.split("=", 1) for part in lines[0].split(": ", 1)[1].split()[1:])
        self.assertEqual(row["complete"], "true", row)
        # When the main thread fed the sound, 0.75 s already left 33 skips on Windows and 99 on a Mac.
        self.assertLessEqual(int(row["skips"]), 2, row)

    def test_movie_follows_master_volume(self):
        """#10059: the startup movie is heard at the master slider (saved before the first frame), whatever the other sliders say."""
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from window_close import close_windows_of
        output = Path(tempfile.mkdtemp(prefix="startup-movie-master-"))
        project = output / "project"
        shutil.copytree(ROOT / "apps/viewer/project", project)
        (project / "movie_probe.gd").write_text(PROBE, encoding="utf-8")
        with (project / "project.godot").open("a", encoding="utf-8") as config:
            config.write('\n[autoload]\nMovieProbe="*res://movie_probe.gd"\n')
        peaks = {}
        for master in (0, 50, 100):
            prefix = output / f"master-{master}"
            settings = output / f"master-{master}.cfg"
            # The other three sliders at their extremes: the movie must not follow them.
            settings.write_text(f"eawr-settings 1\naudio.master={master}\naudio.sfx=0\naudio.speech=0\naudio.music=0\n", encoding="utf-8")
            command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(project), "--windowed",
                       "--resolution", "1600x900", "--log-file", str(prefix) + ".engine.log", "--",
                       "--eawr-front-end", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                       "--eawr-settings-file", str(settings), "--eawr-report", str(prefix) + ".report.json"]
            env = dict(os.environ, EAWR_MOVIE_PROBE=str(prefix), EAWR_MOVIE_PROBE_AUDIO="1", EAWR_MOVIE_PROBE_SKIP="1")
            with open(str(prefix) + ".log", "w", encoding="utf-8") as log:
                proc = subprocess.Popen(command, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
                result = Path(str(prefix) + ".audio.json")
                try:
                    deadline = time.monotonic() + 240
                    while time.monotonic() < deadline and proc.poll() is None and not result.exists():
                        time.sleep(.2)
                    time.sleep(1)
                    self.assertTrue(result.exists(), f"master {master}: probe result missing")
                finally:
                    close_windows_of(proc.pid)
                    try:
                        proc.wait(timeout=30)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
            info = json.loads(result.read_text(encoding="utf-8"))
            print(f"EAWR startup movie master {master}: {info}")
            segment = info["segments"][-1]
            # The movie itself is loud on its own bus; only the Mix bus (the master slider) differs.
            self.assertGreater(segment["peak_db"], -40, info)
            peaks[master] = segment["mix_peak_db"]
        self.assertLess(peaks[0], -60, peaks)
        self.assertGreater(peaks[100], -40, peaks)
        self.assertGreater(peaks[100] - peaks[50], 3, peaks)
        self.assertLess(peaks[100] - peaks[50], 9, peaks)

    def test_skip_intros_flag(self):
        """--eawr-skip-intros: stock and Remake play no startup movie and reach the main menu; the flag-less runs above are unchanged."""
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from window_close import close_windows_of
        output = Path(tempfile.mkdtemp(prefix="startup-movie-skip-"))
        project = output / "project"
        shutil.copytree(ROOT / "apps/viewer/project", project)
        (project / "movie_probe.gd").write_text(PROBE, encoding="utf-8")
        with (project / "project.godot").open("a", encoding="utf-8") as config:
            config.write('\n[autoload]\nMovieProbe="*res://movie_probe.gd"\n')
        for name, mod in (("stock-skip-intros", False), ("remake-skip-intros", True)):
            prefix = output / name
            command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(project), "--windowed",
                       "--resolution", "1600x900", "--log-file", str(prefix) + ".engine.log", "--",
                       "--eawr-front-end", "--eawr-skip-intros", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                       "--eawr-report", str(prefix) + ".report.json"]
            if mod:
                command.extend(("--eawr-mod-root", os.environ["EAWR_REMAKE_MOD_ROOT"]))
            env = dict(os.environ, EAWR_MOVIE_PROBE=str(prefix), EAWR_MOVIE_PROBE_AUDIO="1", EAWR_MOVIE_PROBE_NONE="1")
            log_path = Path(str(prefix) + ".log")
            with open(log_path, "w", encoding="utf-8") as log:
                proc = subprocess.Popen(command, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
                result = Path(str(prefix) + ".audio.json")
                try:
                    deadline = time.monotonic() + 240
                    while time.monotonic() < deadline and proc.poll() is None and not result.exists():
                        time.sleep(.2)
                    time.sleep(1)
                    self.assertTrue(result.exists(), name + ": probe result missing")
                finally:
                    close_windows_of(proc.pid)
                    try:
                        proc.wait(timeout=30)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
            info = json.loads(result.read_text(encoding="utf-8"))
            text = log_path.read_text(encoding="utf-8", errors="replace")
            print(f"EAWR skip intros {name}: {info}")
            self.assertFalse(info["seen_layer"], name + ": a startup layer appeared")
            self.assertEqual(info["segments"], [], name + ": a startup movie played")
            self.assertIn("EAWR front end ready", text, name + ": the menu was not reached")
