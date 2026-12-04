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
  - REGRESSION CHECK that fails on main: the first resize, even by a few pixels, raises the sampled private bytes by at
    most NUDGE_MIB over the resting window. Main re-creates the whole layer set at once and the driver keeps one more
    block (+257 MiB, size independent, measured twice on a laptop RTX 4060); the fix measures about +6 MiB;
  - the texture counter is back at its starting value after the window returns to the starting size (no old layer target
    stays allocated);
  - the memory does not creep per drag (the same final size after drag 3 within CREEP_MIB of drag 1) and the run's sampled
    peak stays within PEAK_MIB of the resting window.
It does NOT assert how many frames the old targets live or that the old and the new set never coexist: the bounds are a
sampled commit bound, driver dependent, not a direct target-lifetime check (the 3-frame gap is a measured heuristic,
resize_settle.hpp). The on-screen alignment of the waiting layers is covered by the CPU tests (galactic_viewer_view_tests).
Private bytes include what the GPU driver commits for the process, which is where the growth shows. The bounds come from
rig measurements (a laptop RTX 4060, GTX 970) with a margin for driver differences; they are not retail values.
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
DRAGS = 3
DRAG_SECONDS, REST_SECONDS, BASELINE_SECONDS = 4.0, 5.0, 4.0
MIB = 1024 * 1024
NUDGE_MIB = 128      # first resize of a few pixels: main +257, fix about +6 (a laptop RTX 4060)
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

func _process(_delta):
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
    found, todo = [], [root_pid]
    while todo:
        pid = todo.pop()
        if pid not in found:
            found.append(pid)
            todo.extend(children.get(pid, []))
    return found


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


def texture_lines(stdout: str) -> dict:
    """The script's per-phase texture counter summaries: {phase: {peak, rest, release_frames, frames}} in bytes/frames."""
    found = {}
    for line in stdout.splitlines():
        if "EAWR resize memory: textures " not in line:
            continue
        words = line.split("textures ", 1)[1].split()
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
    nudge = rest("nudge")
    rests = {drag: rest(f"rest-{drag}") for drag in range(1, DRAGS + 1)}
    peak = max(max(values) for name, values in samples.items() if name not in ("_stdout", "load"))
    return {"baseline": baseline, "nudge": nudge, "rests": rests, "peak": peak}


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
        self.assertLess(NUDGE_MIB, 257)  # main's first-resize cost must break the bound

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
        textures = texture_lines(stdout)
        print("EAWR resize memory result:", result, "textures:", textures)
        self.assertEqual(sorted(result["rests"]), list(range(1, DRAGS + 1)), result)
        nudge = result["nudge"] - result["baseline"]
        self.assertLessEqual(nudge, NUDGE_MIB, f"the first resize (+16 px) raised the memory by {nudge:.0f} MiB: {result}")
        for name in ("back", "up", "down"):
            self.assertIn(name, textures, f"no texture counter for the {name} phase: {stdout[-1500:]}")
        # After the window is back at the starting size the engine's texture counter is back at its starting value: no old
        # layer target stays allocated (the counter does not show main's brief old + new overlap, the private bytes do).
        for name in ("back", "down"):
            drift = abs(textures[name]["rest"] - textures["baseline"]["rest"]) / textures["baseline"]["rest"]
            self.assertLessEqual(drift, 0.02, f"the texture counter did not return to its start after {name}: {textures}")
        creep = result["rests"][3] - result["rests"][1]  # the same final size after drag 3 as after drag 1
        self.assertLessEqual(creep, CREEP_MIB, f"memory crept by {creep:.0f} MiB from drag 1 to drag 3: {result}")
        rise = result["peak"] - result["baseline"]
        self.assertLessEqual(rise, PEAK_MIB, f"the run peaked {rise:.0f} MiB over the resting window: {result}")


if __name__ == "__main__":
    unittest.main()
