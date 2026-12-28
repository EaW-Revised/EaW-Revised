"""Resizing the window on the galaxy map keeps the process memory bounded (#9053).

The owner saw one game session grow by about 5 GB the first time the window was resized on the galaxy map, and not
again afterwards. The galaxy draws through four full-size layer SubViewports; at a settled window size each is
re-created, and the engine frees the old targets later. Re-creating all of them in one frame keeps the old and the new
set alive together, so the process peaks at old + new and the driver keeps the extra blocks afterwards. The layers now
take the new size one at a time (resize_settle.hpp, LayerResizeStagger).

This test runs the real galaxy in a GPU viewer and samples the viewer process tree's private bytes from outside every
250 ms while the script resizes the window: a one-time nudge (+16 x +9 px), a step to a larger size and back, then a few
drags (a new size on every frame). The script also reads the engine's texture counter (RENDERING_INFO_TEXTURE_MEM_USED)
on every frame. It checks:
  - the sampler is sound: the process handle opened, no sample failed, every phase has samples, the baseline is a loaded
    galaxy (a failed read fails the test, it never counts as 0);
  - REGRESSION CHECK for the old fault: the galaxy layers take a new size one at a time. In every frame the script counts the
    layers whose size changed; two in one frame fail. With the fault all four changed in the same frame. This does not
    depend on the graphics card or its driver;
  - what the first resize, by a few pixels, needs in pictures: the texture counter rises by at most NEED_MIB (20 measured);
  - one memory block, once: the engine asks the driver for memory in blocks of 256 MiB, and a healthy game that rests just under
    the edge of a block takes the next one at any of the resizes (GTX 970 and RTX 4070 laptop, at different steps). So the
    memory at rest may be BLOCK_MIB over the start, one block and half of another, at every size; a second block fails.
    The old check allowed half a block for the first resize alone: a healthy game failed it on one card, and a higher number
    alone would have let the old fault through, which cost one block too;
  - the texture counter is back at its starting value after the window returns to the starting size (no old layer target
    stays allocated);
  - the memory does not creep per drag (the same final size after drag 3 within CREEP_MIB of drag 1) and the run's sampled
    peak stays within PEAK_MIB of the resting window.
It does NOT assert how many frames the old targets live: the memory bounds are a sampled commit bound, driver dependent, not a
direct target-lifetime check (the 3-frame gap is a measured heuristic, resize_settle.hpp). The on-screen alignment of the waiting layers is covered by the CPU tests (galactic_viewer_view_tests).
Private bytes include what the GPU driver commits for the process, which is where the growth shows. The bounds come from
rig measurements (a laptop RTX 4060, GTX 970, RTX 4070 laptop) with a margin for driver differences; they are not retail values.
Opt-in like the other graphical tests: EAWR_GODOT_VIEWER_RUNTIME_TEST, EAWR_GODOT_EXECUTABLE and EAWR_EAW_GAME_ROOT, on
Windows. The structural half runs everywhere.
"""

import ctypes
import os
import pathlib
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import unittest

RIG_HAND_STARTED_VIEWERS = True  # the test starts the pinned engine itself (Invoke-RigSuite GPU note, #9103)
ROOT = pathlib.Path(__file__).resolve().parents[3]
SRC = ROOT / "apps/viewer/src"
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
CAMPAIGN = "Sandbox_Equal_Footing_Empire"
LOW, HIGH = (1280, 720), (1920, 1080)
STEPS = ("nudge", "back", "up", "down")  # one new size each, before the drags
DRAGS = 3
DRAG_SECONDS, REST_SECONDS, BASELINE_SECONDS = 4.0, 5.0, 4.0
MIB = 1024 * 1024
LAYERS = 4           # the galaxy's full-size SubViewports
NEED_MIB = 40        # pictures the first resize of a few pixels needs for a few frames: 20 measured
BLOCK_MIB = 384      # one block of 256 MiB and half of the next: at most +297 measured at rest, a second block is +512
CREEP_MIB = 250
PEAK_MIB = 1400
MIN_SAMPLES = 8
MIN_BASELINE_MIB = 500  # a loaded galaxy holds well over this; a launcher stub holds a few MiB

STORM = '''extends SceneTree
# #9053: a window resize storm on the galaxy map. Phase markers go to stdout; the test samples the process memory.
var phase = "load"
var started = 0
var steady_since = -1
var last_us = 0
var phase_start = 0
var step = 0
var drag = 0
var tex_peak = 0
var tex_frames = []
var layers = {}
var layers_changed = 0
var layers_most = 0
var low = Vector2i(%(low_x)d, %(low_y)d)
var high = Vector2i(%(high_x)d, %(high_y)d)

func _initialize():
    call_deferred("_start")

func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
    started = Time.get_ticks_usec()
    last_us = started

func _tex():
    return RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_TEXTURE_MEM_USED)

func _begin(name):
    if phase != "load" and not tex_frames.is_empty():
        var last = tex_frames.slice(maxi(0, tex_frames.size() - 30))
        last.sort()
        var rest = last[last.size() / 2]
        var release = tex_frames.size()
        for i in range(tex_frames.size()):
            if tex_frames[i] <= rest + rest / 100 and i > 4:
                release = i
                break
        print("EAWR resize memory: textures ", phase, " peak=", tex_peak, " rest=", rest, " release_frames=", release, " frames=", tex_frames.size())
    if name == "baseline":
        for layer in ["background", "midground", "midforeground", "world"]:
            for view in root.find_children(layer, "SubViewport", true, false):
                layers[view] = view.size
    elif not layers.is_empty():
        print("EAWR resize memory: layers ", phase, " count=", layers.size(), " changed=", layers_changed, " most_in_one_frame=", layers_most)
    layers_changed = 0
    layers_most = 0
    tex_peak = 0
    tex_frames = []
    phase = name
    phase_start = Time.get_ticks_usec()
    print("EAWR resize memory: phase ", name)

func _track():
    var t = _tex()
    tex_frames.append(t)
    if t > tex_peak:
        tex_peak = t

# How many layers took a new size since the last frame.
func _count_layers():
    var new = 0
    for view in layers:
        if view.size != layers[view]:
            layers[view] = view.size
            new += 1
    layers_changed += new
    layers_most = maxi(layers_most, new)

func _process(_delta):
    _count_layers()
    var now = Time.get_ticks_usec()
    var dt = now - last_us
    last_us = now
    var since = (now - started) / 1000000.0
    if phase == "load":
        if since >= %(warmup)d:
            if dt < 100000:
                if steady_since < 0:
                    steady_since = now
                elif now - steady_since >= 3000000:
                    _begin("baseline")
            else:
                steady_since = -1
        if since > 240.0:
            print("EAWR resize memory: never steady")
            return true
    elif phase == "baseline":
        _track()
        if now - phase_start >= int(%(baseline)f * 1000000.0):
            DisplayServer.window_set_size(low + Vector2i(16, 9))
            _begin("nudge")
    elif phase == "nudge":
        _track()
        if now - phase_start >= int(%(rest_s)f * 1000000.0):
            DisplayServer.window_set_size(low)
            _begin("back")
    elif phase == "back":
        _track()
        if now - phase_start >= int(%(rest_s)f * 1000000.0):
            DisplayServer.window_set_size(high)
            _begin("up")
    elif phase == "up":
        _track()
        if now - phase_start >= int(%(rest_s)f * 1000000.0):
            DisplayServer.window_set_size(low)
            _begin("down")
    elif phase == "down":
        _track()
        if now - phase_start >= int(%(rest_s)f * 1000000.0):
            drag = 1
            step = 0
            _begin("drag-1")
    elif phase.begins_with("drag-"):
        var span = (high.x - low.x) / 8
        var k = step %% (2 * span)
        var t = k if k < span else 2 * span - k
        DisplayServer.window_set_size(Vector2i(low.x + 8 * t, low.y + int(round(8.0 * t * float(high.y - low.y) / float(high.x - low.x)))))
        step += 1
        if now - phase_start >= int(%(drag_s)f * 1000000.0):
            DisplayServer.window_set_size(high if drag %% 2 == 1 else low)
            _begin("rest-%%d" %% drag)
    elif phase.begins_with("rest-"):
        if now - phase_start >= int(%(rest_s)f * 1000000.0):
            if drag >= %(drags)d:
                _begin("end")
                print("EAWR resize memory: done")
                return true
            drag += 1
            step = 0
            _begin("drag-%%d" %% drag)
    return false
'''


class SampleError(RuntimeError):
    """The process memory could not be read: the run proves nothing and must fail, never count as 0."""


def started_at(pid: int) -> int | None:
    """When the process was started (Windows time), or None when it is gone or cannot be read."""
    kernel32 = ctypes.windll.kernel32
    kernel32.OpenProcess.restype = ctypes.c_void_p
    handle = kernel32.OpenProcess(0x1000, False, pid)  # QUERY_LIMITED
    if not handle:
        return None
    try:
        times = [ctypes.c_uint64() for _ in range(4)]  # started, ended, kernel, user
        read = kernel32.GetProcessTimes(ctypes.c_void_p(handle), *(ctypes.byref(value) for value in times))
        return times[0].value if read else None
    finally:
        kernel32.CloseHandle(ctypes.c_void_p(handle))


def descendants(root_pid: int, children: dict, started) -> list:
    """The root and every process below it. Windows keeps the number of a parent that is gone and gives it out again, so a
    process counts as a child only when it was started after its parent; otherwise a stranger's memory is counted."""
    found, todo = [root_pid], [root_pid]
    while todo:
        parent = todo.pop()
        parent_start = started(parent)
        for pid in children.get(parent, []):
            start = started(pid)
            if pid not in found and start is not None and parent_start is not None and start >= parent_start:
                found.append(pid)
                todo.append(pid)
    return found


def process_tree(root_pid: int) -> list:
    """The root process and every descendant (the rig wraps the engine in a launcher, whose own memory is tiny)."""
    class Entry(ctypes.Structure):
        _fields_ = [("dwSize", ctypes.c_ulong), ("cntUsage", ctypes.c_ulong), ("th32ProcessID", ctypes.c_ulong),
                    ("th32DefaultHeapID", ctypes.c_size_t), ("th32ModuleID", ctypes.c_ulong),
                    ("cntThreads", ctypes.c_ulong), ("th32ParentProcessID", ctypes.c_ulong),
                    ("pcPriClassBase", ctypes.c_long), ("dwFlags", ctypes.c_ulong), ("szExeFile", ctypes.c_char * 260)]

    kernel32 = ctypes.windll.kernel32
    kernel32.CreateToolhelp32Snapshot.restype = ctypes.c_void_p
    snapshot = kernel32.CreateToolhelp32Snapshot(0x2, 0)  # TH32CS_SNAPPROCESS
    if snapshot in (None, ctypes.c_void_p(-1).value):
        raise SampleError("CreateToolhelp32Snapshot failed")
    children: dict = {}
    try:
        entry = Entry()
        entry.dwSize = ctypes.sizeof(entry)
        more = kernel32.Process32First(ctypes.c_void_p(snapshot), ctypes.byref(entry))
        while more:
            children.setdefault(entry.th32ParentProcessID, []).append(entry.th32ProcessID)
            more = kernel32.Process32Next(ctypes.c_void_p(snapshot), ctypes.byref(entry))
    finally:
        kernel32.CloseHandle(ctypes.c_void_p(snapshot))
    return descendants(root_pid, children, started_at)


def private_bytes_of(pid: int) -> int:
    class Counters(ctypes.Structure):
        _fields_ = [("cb", ctypes.c_ulong), ("PageFaultCount", ctypes.c_ulong), ("PeakWorkingSetSize", ctypes.c_size_t),
                    ("WorkingSetSize", ctypes.c_size_t), ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
                    ("QuotaPagedPoolUsage", ctypes.c_size_t), ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
                    ("QuotaNonPagedPoolUsage", ctypes.c_size_t), ("PagefileUsage", ctypes.c_size_t),
                    ("PeakPagefileUsage", ctypes.c_size_t), ("PrivateUsage", ctypes.c_size_t)]

    handle = ctypes.windll.kernel32.OpenProcess(0x1000 | 0x0400, False, pid)  # QUERY_LIMITED | QUERY_INFORMATION
    if not handle:
        raise SampleError(f"OpenProcess failed for pid {pid} (error {ctypes.windll.kernel32.GetLastError()})")
    try:
        counters = Counters()
        counters.cb = ctypes.sizeof(counters)
        if not ctypes.windll.psapi.GetProcessMemoryInfo(ctypes.c_void_p(handle), ctypes.byref(counters), counters.cb):
            raise SampleError(f"GetProcessMemoryInfo failed for pid {pid} (error {ctypes.windll.kernel32.GetLastError()})")
        return int(counters.PrivateUsage)
    finally:
        ctypes.windll.kernel32.CloseHandle(handle)


def private_bytes(root_pid: int) -> int:
    """Private bytes of the whole process tree of the launched engine, in bytes. A failed read raises, never 0."""
    total = 0
    for pid in process_tree(root_pid):
        try:
            total += private_bytes_of(pid)
        except SampleError:
            if pid == root_pid:
                raise  # a child may exit between the snapshot and the read; the root may not
    if total <= 0:
        raise SampleError("the process tree reports no private bytes")
    return total


def run_storm(executable: str, directory: pathlib.Path) -> dict:
    """Runs the galaxy under the storm; returns {phase: [private MiB samples]} from the outside sampler."""
    script = directory / "resize_memory_storm.gd"
    script.write_text(STORM % {"low_x": LOW[0], "low_y": LOW[1], "high_x": HIGH[0], "high_y": HIGH[1], "warmup": 30,
                               "baseline": BASELINE_SECONDS, "drag_s": DRAG_SECONDS, "rest_s": REST_SECONDS,
                               "drags": DRAGS}, encoding="utf-8")
    report = directory / "galaxy.json"
    process = subprocess.Popen(
        [executable, "--resolution", f"{LOW[0]}x{LOW[1]}", "--max-fps", "60", "--script", str(script),
         "--log-file", str(directory / "godot.log"),  # the rig reads the name of the graphics card from it
         "--path", str(ROOT / "apps/viewer/project"), "--", "--eawr-game-root", GAME_ROOT, "--eawr-galactic", CAMPAIGN,
         "--eawr-galactic-dismiss-story", "yes", "--eawr-render-profile", "medium", "--eawr-report", str(report)],
        cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    phase = ["load"]
    lines: list[str] = []

    def read():
        for line in process.stdout:
            lines.append(line)
            if "EAWR resize memory: phase " in line:
                phase[0] = line.split("phase ", 1)[1].strip()

    reader = threading.Thread(target=read, daemon=True)
    reader.start()
    samples: dict = {}
    deadline = time.monotonic() + 300
    try:
        while process.poll() is None and time.monotonic() < deadline:
            samples.setdefault(phase[0], []).append(private_bytes(process.pid) / MIB)
            time.sleep(0.25)
    finally:
        if process.poll() is None:
            process.kill()
        process.wait(timeout=30)
        reader.join(timeout=10)
    samples["_stdout"] = "".join(lines)
    return samples


def phase_lines(stdout: str, kind: str = "textures") -> dict:
    """The script's per-phase summaries: textures {phase: {peak, rest, release_frames, frames}} in bytes/frames, layers
    {phase: {count, changed, most_in_one_frame}}."""
    found = {}
    for line in stdout.splitlines():
        if f"EAWR resize memory: {kind} " not in line:
            continue
        words = line.split(f"{kind} ", 1)[1].split()
        found[words[0]] = {key: int(value) for key, value in (word.split("=") for word in words[1:])}
    return found


def summarize(samples: dict) -> dict:
    """Baseline, memory at the end of each rest and the peak (MiB); every phase must have real samples."""
    def rest(name):
        values = samples.get(name, [])
        if len(values) < MIN_SAMPLES:
            raise SampleError(f"phase {name!r} has {len(values)} samples, need {MIN_SAMPLES}")
        if min(values) <= 0:
            raise SampleError(f"phase {name!r} holds a zero sample")
        return statistics.median(values[-8:])

    baseline = rest("baseline")
    if baseline < MIN_BASELINE_MIB:
        raise SampleError(f"the baseline {baseline:.0f} MiB is no running galaxy (need {MIN_BASELINE_MIB}): wrong process measured")
    steps = {name: rest(name) for name in STEPS}
    rests = {drag: rest(f"rest-{drag}") for drag in range(1, DRAGS + 1)}
    peak = max(max(values) for name, values in samples.items() if name not in ("_stdout", "load"))
    return {"baseline": baseline, "steps": steps, "rests": rests, "peak": peak}


def layer_problems(layers: dict) -> list:
    """The old fault of #9053: more than one galaxy layer made new in one frame. A run that saw no layer change proves nothing."""
    problems = [f"{name}: {row['most_in_one_frame']} layers took a new size in one frame" for name, row in layers.items()
                if row["most_in_one_frame"] > 1]
    for name in STEPS:
        row = layers.get(name)
        if not row or row["count"] != LAYERS or row["changed"] != LAYERS:
            problems.append(f"{name}: expected {LAYERS} galaxy layers to take the new size once, saw {row}")
    return problems


def memory_problems(result: dict, textures: dict) -> list:
    """What the first resize needs, one block allowed once, the creep per drag and the peak."""
    problems, start = [], result["baseline"]
    need = (textures["nudge"]["peak"] - textures["baseline"]["rest"]) / MIB
    if need > NEED_MIB:
        problems.append(f"the first resize (+16 px) needed {need:.0f} MiB more pictures")
    for name, value in [*result["steps"].items(), *((f"rest-{drag}", value) for drag, value in result["rests"].items())]:
        if value - start > BLOCK_MIB:
            problems.append(f"{name}: {value - start:.0f} MiB over the start, more than one block")
    creep = result["rests"][3] - result["rests"][1]  # the same final size after drag 3 as after drag 1
    if creep > CREEP_MIB:
        problems.append(f"memory crept by {creep:.0f} MiB from drag 1 to drag 3")
    if result["peak"] - start > PEAK_MIB:
        problems.append(f"the run peaked {result['peak'] - start:.0f} MiB over the resting window")
    return problems


class ResizeMemoryStructure(unittest.TestCase):
    def test_the_galaxy_layers_resize_through_the_stagger(self):
        text = (SRC / "galactic/galactic_mode.cpp").read_text(encoding="utf-8")
        self.assertIn("layer_resize.take(frames)", text)
        self.assertNotIn("if (layer.viewport->get_size() != size) layer.viewport->set_size(size);", text)
        header = (SRC / "resize_settle.hpp").read_text(encoding="utf-8")
        self.assertIn("class LayerResizeStagger", header)

    def test_the_galaxy_layers_stay_aligned_while_they_wait(self):
        text = (SRC / "galactic/galactic_mode.cpp").read_text(encoding="utf-8")
        self.assertIn("layer_picture_scales(", text)
        header = (SRC / "galactic/galaxy_view.hpp").read_text(encoding="utf-8")
        self.assertIn("stale_layer_scale", header)
        self.assertIn("stale_layer_vertical_fov", text)
        # no cut-off that leaves an edge uncovered: every waiting layer draws with a covering camera
        self.assertNotIn("stale_layers_cover_window", text + header)

    def test_the_bounds_are_ordered(self):
        self.assertLess(CREEP_MIB, PEAK_MIB)
        self.assertTrue(256 < BLOCK_MIB < 512)  # one block passes, a second one does not

    TEXTURES = {"baseline": {"rest": 254 * MIB}, "nudge": {"peak": 274 * MIB}}

    def test_one_block_is_allowed_once_at_any_step(self):
        def result(*over, peak=300):
            return {"baseline": 1980, "steps": dict(zip(STEPS, (1980 + value for value in over[:4]))),
                    "rests": dict(zip((1, 2, 3), (1980 + value for value in over[4:]))), "peak": 1980 + peak}
        # measured: RTX 4070 laptop (block at the first resize), GTX 970 (block at the larger window)
        for over in ((258, 259, 253, 268, 261, 274, 274), (3, 4, 264, 264, 276, 57, 284), (6, 6, 6, 6, 6, 6, 6)):
            self.assertEqual(memory_problems(result(*over), self.TEXTURES), [], over)
        for over, words in (((258, 259, 514, 268, 261, 274, 274), "up: 514 MiB"), ((3, 4, 264, 520, 276, 57, 284), "down: 520 MiB"),
                            ((3, 4, 5, 6, 7, 8, 300), "crept by 293 MiB"), ((3, 4, 264, 264, 276, 540, 284), "rest-2: 540 MiB")):
            problems = memory_problems(result(*over), self.TEXTURES)
            self.assertEqual(len(problems), 1, problems)
            self.assertIn(words, problems[0])
        self.assertIn("peaked", memory_problems(result(*[6] * 7, peak=1500), self.TEXTURES)[0])
        textures = {"baseline": {"rest": 254 * MIB}, "nudge": {"peak": 330 * MIB}}
        self.assertIn("76 MiB more pictures", memory_problems(result(*[6] * 7), textures)[0])

    def test_layers_made_new_together_are_the_old_fault(self):
        def seen(**most):
            return {name: {"count": 4, "changed": 4, "most_in_one_frame": most.get(name, 1)} for name in STEPS}
        self.assertEqual(layer_problems(seen()), [])
        self.assertEqual(layer_problems(seen(nudge=4)), ["nudge: 4 layers took a new size in one frame"])
        self.assertEqual(layer_problems({**seen(), "drag-2": {"count": 4, "changed": 90, "most_in_one_frame": 2}}),
                         ["drag-2: 2 layers took a new size in one frame"])
        self.assertEqual(len(layer_problems({})), len(STEPS))  # nothing seen proves nothing
        self.assertEqual(len(layer_problems({**seen(), "up": {"count": 4, "changed": 0, "most_in_one_frame": 0}})), 1)
        text = "EAWR resize memory: layers nudge count=4 changed=4 most_in_one_frame=1\nEAWR resize memory: textures nudge peak=7 rest=5"
        self.assertEqual(phase_lines(text, "layers"), {"nudge": {"count": 4, "changed": 4, "most_in_one_frame": 1}})
        self.assertEqual(phase_lines(text), {"nudge": {"peak": 7, "rest": 5}})

    def test_only_processes_started_after_their_parent_are_counted(self):
        # 10 is the game's starter, 11 the game, 12 its helper. 90 ran before 10 got the number of its long gone parent.
        children = {10: [11, 90], 11: [12], 90: [91], 12: [13]}
        started = {10: 500, 11: 510, 12: 510, 90: 100, 91: 600}
        self.assertEqual(sorted(descendants(10, children, started.get)), [10, 11, 12])

    def test_a_failed_sample_fails_the_run(self):
        with self.assertRaises(SampleError):
            summarize({"baseline": [900.0] * 3, "nudge": [900.0] * 20})
        with self.assertRaises(SampleError):
            summarize({"baseline": [900.0] * 20, "nudge": [0.0] * 20})
        with self.assertRaises(SampleError):
            summarize({"baseline": [0.8] * 20, "nudge": [0.8] * 20})  # a launcher stub, not the game


@unittest.skipUnless(RUNTIME and GAME_ROOT and sys.platform == "win32", "graphical opt-in on Windows")
class ResizeMemoryRuntime(unittest.TestCase):
    def test_resize_drags_stay_bounded(self):
        executable = os.environ.get("EAWR_GODOT_EXECUTABLE")
        self.assertTrue(executable, "EAWR_GODOT_EXECUTABLE must name the pinned Godot binary")
        with tempfile.TemporaryDirectory() as directory:
            samples = run_storm(executable, pathlib.Path(directory))
        stdout = samples.pop("_stdout")
        self.assertIn("EAWR resize memory: done", stdout, stdout[-2000:])
        result = summarize(samples)
        textures, layers = phase_lines(stdout), phase_lines(stdout, "layers")
        print("EAWR resize memory result:", result, "textures:", textures, "layers:", layers)
        self.assertEqual(sorted(result["rests"]), list(range(1, DRAGS + 1)), result)
        for name in ("baseline", *STEPS):
            self.assertIn(name, textures, f"no texture counter for the {name} phase: {stdout[-1500:]}")
        self.assertEqual(layer_problems(layers), [], layers)
        # After the window is back at the starting size the engine's texture counter is back at its starting value: no old
        # layer target stays allocated.
        for name in ("back", "down"):
            drift = abs(textures[name]["rest"] - textures["baseline"]["rest"]) / textures["baseline"]["rest"]
            self.assertLessEqual(drift, 0.02, f"the texture counter did not return to its start after {name}: {textures}")
        self.assertEqual(memory_problems(result, textures), [], result)


if __name__ == "__main__":
    unittest.main()
