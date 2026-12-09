"""Legacy #9844: the main-menu overlay backdrop (Localized_Menu_Overlay) keeps its shape on a wide window.

Owner ultrawide rule (2026-10-31): 16:9 output stays as it is; a wider or narrower window shows the picture
undistorted in the largest centred 16:9 box (UI-L6, fit_16x9), the backdrop around it, never stretched.

Source contracts always run: the front end places the overlay in the fit_16x9 box on every layout pass (the layout
runs every frame, so a live resize refits it) and no longer sizes it to the whole window.

The GPU case drives real interactive windows with an autoload probe. The probe waits for the main menu, then walks
the window through 16:9, 21:9 and wider sizes (setting the real window size, as a drag would) and back to the first
size. For every size it reads the overlay's rectangle, takes a picture of the root viewport, samples the side strips
and hashes the picture. The overlay must equal the centred 16:9 box of the viewport, the strips outside it must be
the black backdrop, the box must show picture content, and the 16:9 picture after the walk must hash the same as
before it (a live resize leaves no trace). EAWR_OVERLAY_FIT_PICTURES names a folder the pictures are copied to;
EAWR_OVERLAY_FIT_MODS names the Workshop ids to run beside the Remake chain root from EAWR_REMAKE_MOD_ROOT
(default: DEFAULT_MODS, those installed on the host).
"""
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[3]


def text(path):
    return (ROOT / path).read_text(encoding="utf-8")


def fit_16x9(width, height):
    """The same box as layout.cpp fit_16x9 (UI-L6), in integers where it can be."""
    if width <= 0 or height <= 0:
        return (0.0, 0.0, 0.0, 0.0)
    if width * 9 == height * 16:
        return (0.0, 0.0, float(width), float(height))
    if width * 9 > height * 16:
        box = math.floor(height * 16 / 9)
        return (float(math.floor((width - box) / 2)), 0.0, float(box), float(height))
    box = math.floor(width * 9 / 16)
    return (0.0, float(math.floor((height - box) / 2)), float(width), float(box))


class OverlayFitContracts(unittest.TestCase):
    def test_the_overlay_is_laid_out_in_the_16x9_box(self):
        source = text("apps/viewer/src/front_end_mode.cpp")
        layout = source.split("void FrontEndMode::State::layout() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("model::fit_16x9(", layout)
        self.assertIn("overlay->set_position(", layout)
        self.assertIn("overlay->set_size(Vector2(static_cast<float>(box.width), static_cast<float>(box.height)));", layout)
        # The whole-window sizing of the overlay is gone; the backdrop and the fade still cover the window.
        self.assertNotIn("overlay->set_size(size);", source)
        self.assertIn("backdrop->set_size(size);", layout)
        self.assertIn("fade->set_size(size);", layout)

    def test_the_layout_runs_every_frame_so_a_resize_refits_the_overlay(self):
        source = text("apps/viewer/src/front_end_mode.cpp")
        process = source.split("std::optional<int> FrontEndMode::process() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("state.layout();", process)

    def test_the_box_table_matches_the_cpp_rule(self):
        self.assertEqual(fit_16x9(1600, 900), (0.0, 0.0, 1600.0, 900.0))
        self.assertEqual(fit_16x9(1680, 720), (200.0, 0.0, 1280.0, 720.0))
        self.assertEqual(fit_16x9(2560, 1080), (320.0, 0.0, 1920.0, 1080.0))
        self.assertEqual(fit_16x9(1280, 1024), (0.0, 152.0, 1280.0, 720.0))


PROBE = '''extends Node
# Waits for the main menu, then walks the window through the sizes in EAWR_OF_SIZES ("WxH,WxH,...") and reads the
# front end's overlay (the TextureRect under the shell's backdrop, layer 9) at each one.
var out := OS.get_environment("EAWR_OF_PROBE")
var sizes := []
var index := 0
var stage := 0
var stage_start := 0
var started := 0
var seen_startup := false
var result := {"steps": [], "overlay_found": false}
func now() -> int:
    return Time.get_ticks_msec()
func go(next: int) -> void:
    stage = next
    stage_start = now()
func startup_layer_present(node: Node) -> bool:
    if node is CanvasLayer and node.get_class() == "CanvasLayer" and node.layer == 100:
        return true
    for child in node.get_children():
        if startup_layer_present(child):
            return true
    return false
func find_overlay(node: Node) -> TextureRect:
    if node is CanvasLayer and node.layer == 9:
        for child in node.get_children():
            if child is ColorRect:
                for sub in child.get_children():
                    if sub is TextureRect:
                        return sub
    for child in node.get_children():
        var found := find_overlay(child)
        if found != null:
            return found
    return null
func step() -> void:
    var overlay := find_overlay(get_tree().root)
    var image := get_viewport().get_texture().get_image()
    var path := out + "-%d-%dx%d.png" % [index, image.get_width(), image.get_height()]
    image.save_png(path)
    var hashing := HashingContext.new()
    hashing.start(HashingContext.HASH_SHA256)
    hashing.update(image.get_data())
    var row := {"requested": sizes[index], "window": [get_window().size.x, get_window().size.y],
        "viewport": [get_viewport().get_visible_rect().size.x, get_viewport().get_visible_rect().size.y],
        "picture": path, "image": [image.get_width(), image.get_height()], "sha256": hashing.finish().hex_encode(),
        "overlay": null, "strips": [], "inside": []}
    if overlay != null:
        var rect := overlay.get_global_rect()
        row["overlay"] = {"rect": [rect.position.x, rect.position.y, rect.size.x, rect.size.y],
            "visible": overlay.is_visible_in_tree(),
            "texture": [overlay.texture.get_width(), overlay.texture.get_height()] if overlay.texture != null else null}
        result["overlay_found"] = true
        var height := image.get_height()
        var width := image.get_width()
        # Side strips (outside the box): one column of samples 4 px in from each window edge.
        for y in [height / 5, height / 2, height * 4 / 5]:
            for x in [4, width - 5]:
                if x < rect.position.x - 8 or x > rect.position.x + rect.size.x + 8:
                    var c := image.get_pixel(x, y)
                    row["strips"].append([x, y, c.r8, c.g8, c.b8])
        # Inside the box: a grid of samples; a picture shows several distinct colours, a black fill shows one.
        for gx in range(1, 9):
            for gy in range(1, 6):
                var px := int(rect.position.x + rect.size.x * gx / 9.0)
                var py := int(rect.position.y + rect.size.y * gy / 6.0)
                var c := image.get_pixel(px, py)
                row["inside"].append([c.r8, c.g8, c.b8])
    result["steps"].append(row)
func save() -> void:
    var file := FileAccess.open(out + ".json", FileAccess.WRITE)
    file.store_string(JSON.stringify(result))
    file.close()
func _process(_delta: float) -> void:
    if started == 0:
        started = now()
        stage_start = started
        for item in OS.get_environment("EAWR_OF_SIZES").split(","):
            var parts := item.split("x")
            sizes.append([int(parts[0]), int(parts[1])])
    var elapsed := now() - stage_start
    match stage:
        0:
            var present := startup_layer_present(get_tree().root)
            if present:
                seen_startup = true
            if not present and ((seen_startup and elapsed > 1000) or now() - started > 20000):
                go(1)
        1:
            # The menu fades up from black over two seconds the first time it shows.
            if elapsed > 4500:
                get_window().size = Vector2i(sizes[0][0], sizes[0][1])
                go(2)
        2:
            if elapsed > 1500:
                step()
                index += 1
                if index >= sizes.size():
                    result["done"] = true
                    save()
                    go(100)
                else:
                    get_window().size = Vector2i(sizes[index][0], sizes[index][1])
                    go(2)
'''


def _wait_for(path, proc, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline and proc.poll() is None and not path.exists():
        time.sleep(.2)
    return path.exists()


# Remake Clone Wars and Republic at War: two installed mods beside the Remake chain root (skipped where not installed).
DEFAULT_MODS = "3848022526 1129810972"


def _mods():
    mods = [("stock", None)]
    remake = os.environ.get("EAWR_REMAKE_MOD_ROOT")
    if remake:
        mods.append(("remake", Path(remake)))
        workshop = Path(remake).parent
        for mod_id in filter(None, os.environ.get("EAWR_OVERLAY_FIT_MODS", DEFAULT_MODS).replace(",", " ").split()):
            if (workshop / mod_id / "Data").is_dir():
                mods.append((mod_id, workshop / mod_id))
    return mods


@unittest.skipUnless(os.name == "nt" and os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST")
                     and os.environ.get("EAWR_EAW_GAME_ROOT"), "requires a GPU rig with the installed game")
class OverlayFitGpu(unittest.TestCase):
    def run_walk(self, label, mod, sizes):
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from window_close import close_windows_of
        output = Path(tempfile.mkdtemp(prefix="overlay-fit-"))
        project = output / "project"
        shutil.copytree(ROOT / "apps/viewer/project", project)
        (project / "overlay_fit_probe.gd").write_text(PROBE, encoding="utf-8")
        with (project / "project.godot").open("a", encoding="utf-8") as config:
            config.write('\n[autoload]\nOverlayFitProbe="*res://overlay_fit_probe.gd"\n')
        prefix = output / label
        first = sizes[0]
        command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(project), "--windowed",
                   "--resolution", f"{first[0]}x{first[1]}", "--log-file", str(prefix) + ".engine.log", "--",
                   "--eawr-front-end", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                   "--eawr-attract", "off", "--eawr-audio", "off",
                   "--eawr-save-dir", str(output / "saves"), "--eawr-report", str(prefix) + ".report.json"]
        if mod is not None:
            command += ["--eawr-mod-root", str(mod)]
        env = dict(os.environ, EAWR_OF_PROBE=str(prefix), EAWR_OF_SIZES=",".join(f"{w}x{h}" for w, h in sizes))
        log_path = Path(str(prefix) + ".log")
        with open(log_path, "w", encoding="utf-8") as log:
            proc = subprocess.Popen(command, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
            try:
                result_path = Path(str(prefix) + ".json")
                self.assertTrue(_wait_for(result_path, proc, 240), label + ": probe result missing")
                info = json.loads(result_path.read_text(encoding="utf-8"))
            finally:
                close_windows_of(proc.pid)
                try:
                    proc.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
        keep = os.environ.get("EAWR_OVERLAY_FIT_PICTURES")
        if keep:
            target = Path(keep) / label
            target.mkdir(parents=True, exist_ok=True)
            for item in info["steps"]:
                shutil.copy2(item["picture"], target / Path(item["picture"]).name)
            (target / "probe.json").write_text(json.dumps(info, indent=1), encoding="utf-8")
        print(f"EAWR overlay fit {label}: {json.dumps(info)}")
        return info

    def check(self, label, mod, sizes, picture_shows=False):
        info = self.run_walk(label, mod, sizes)
        self.assertTrue(info.get("done"), (label, info))
        self.assertTrue(info["overlay_found"], (label, info))
        steps = info["steps"]
        self.assertEqual(len(steps), len(sizes), (label, info))
        for step in steps:
            width, height = step["viewport"]
            self.assertEqual(step["window"], step["viewport"], (label, step))
            self.assertEqual(step["image"], step["viewport"], (label, step))
            overlay = step["overlay"]
            self.assertTrue(overlay["visible"], (label, step))
            self.assertIsNotNone(overlay["texture"], (label, step))
            wanted = fit_16x9(int(width), int(height))
            for got, want in zip(overlay["rect"], wanted):
                self.assertAlmostEqual(got, want, delta=0.5, msg=(label, step))
            # Aspect kept: the box is 16:9 whatever the window is.
            self.assertAlmostEqual(overlay["rect"][2] / overlay["rect"][3], 16 / 9, delta=0.01, msg=(label, step))
            # Outside the box the backdrop shows: black.
            for _, _, red, green, blue in step["strips"]:
                self.assertEqual((red, green, blue), (0, 0, 0), (label, step))
            # Stock: inside the box the picture shows (several colours; a black fill would be one). A mod's overlay may
            # be a nearly black plate (the Remake one is), so only its rectangle is asserted there.
            if picture_shows:
                self.assertGreater(len({tuple(sample) for sample in step["inside"]}), 3, (label, step))
        # The walk returns to the first size: the 16:9 picture is byte-identical before and after.
        self.assertEqual(steps[0]["sha256"], steps[-1]["sha256"], (label, steps[0], steps[-1]))
        return steps

    def sizes(self):
        # 16:9, 21:9, a wider one, and the first again; the real window follows a resize like a drag.
        return [(1600, 900), (1680, 720), (1920, 800), (1280, 1024), (1600, 900)]

    def test_stock(self):
        steps = self.check("stock", None, self.sizes(), picture_shows=True)
        self.assertEqual(steps[0]["overlay"]["rect"][:2], [0.0, 0.0])

    def test_mods(self):
        mods = [item for item in _mods() if item[1] is not None]
        if not mods:
            self.skipTest("no Workshop mod root on this host")
        for label, mod in mods:
            self.check(label, mod, self.sizes())


if __name__ == "__main__":
    unittest.main()
