"""Temporary rig measurement of the loaded attract host across credits."""
import json
import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[3]
PROBE = r'''extends Node
var state := 0
var stamp := 0
var before := 0
var early_tick := -1.0
var snapshots := []
func locate(n: Node, wanted: String) -> Node:
    if str(n.name) == wanted:
        return n
    for c in n.get_children():
        var found := locate(c, wanted)
        if found != null:
            return found
    return null
func snap(label: String, host: Node) -> void:
    snapshots.append({"phase": label, "ms": Time.get_ticks_msec(), "id": host.get_instance_id() if host else 0,
        "visible": host.visible if host else false,
        "tick": float(host.get_meta("eawr_sim_tick", -1.0)) if host else -1.0, "static_bytes": Performance.get_monitor(Performance.MEMORY_STATIC),
        "video_bytes": Performance.get_monitor(Performance.RENDER_VIDEO_MEM_USED)})
    var phase := FileAccess.open(OS.get_environment("EAWR_JOB_CREDITS_OUT") + ".phase", FileAccess.WRITE)
    phase.store_string(label + ":" + str(OS.get_process_id()))
    phase.close()
func _process(_delta: float) -> void:
    var host = locate(get_tree().root, "EawrAttractBattle")
    if state == 0 and host != null and host.visible:
        before = host.get_instance_id()
        snap("before", host)
        var button = locate(get_tree().root, "IDC_MENU_CREDITS")
        if button == null or not button.is_visible_in_tree():
            return
        button.button_pressed = true
        stamp = Time.get_ticks_msec()
        state = 1
    elif state == 1 and early_tick < 0.0 and Time.get_ticks_msec() - stamp > 500:
        early_tick = float(host.get_meta("eawr_sim_tick", -1.0)) if host else -1.0
    elif state == 1 and Time.get_ticks_msec() - stamp > 4000:
        snap("during", host)
        var click := InputEventMouseButton.new()
        click.position = get_viewport().get_visible_rect().size * 0.5
        click.button_index = MOUSE_BUTTON_LEFT
        click.pressed = true
        Input.parse_input_event(click)
        var release := InputEventMouseButton.new()
        release.position = click.position
        release.button_index = MOUSE_BUTTON_LEFT
        release.pressed = false
        Input.parse_input_event(release)
        state = 2
        stamp = Time.get_ticks_msec()
    elif state == 2 and Time.get_ticks_msec() - stamp > 3000:
        snap("after", host)
        var f := FileAccess.open(OS.get_environment("EAWR_JOB_CREDITS_OUT"), FileAccess.WRITE)
        f.store_string(JSON.stringify({"before": before, "early_tick": early_tick, "snapshots": snapshots}))
        f.close()
        state = 3
'''


@unittest.skipUnless(os.name == "nt" and os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"), "GPU rig only")
class CreditsMeasure(unittest.TestCase):
    def test_loaded_host_identity(self):
        class Counters(ctypes.Structure):
            _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [(n, ctypes.c_size_t) for n in
                ("peak_ws", "working_set", "peak_paged", "paged", "peak_nonpaged", "nonpaged", "pagefile", "peak_pagefile")]
        output = Path(tempfile.mkdtemp(prefix="credits-measure-"))
        project = output / "project"
        shutil.copytree(ROOT / "apps/viewer/project", project)
        (project / "credits_probe.gd").write_text(PROBE, encoding="utf-8")
        with (project / "project.godot").open("a", encoding="utf-8") as config:
            config.write('\n[autoload]\nCreditsProbe="*res://credits_probe.gd"\n')
        result = output / "credits.json"
        command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(project), "--windowed", "--resolution", "1600x900",
                   "--log-file", str(output / "engine.log"), "--", "--eawr-front-end", "--eawr-menu-timeline",
                   "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"], "--eawr-report", str(output / "report.json")]
        with (output / "viewer.log").open("w", encoding="utf-8") as log:
            proc = subprocess.Popen(command, cwd=ROOT, env=dict(os.environ, EAWR_JOB_CREDITS_OUT=str(result)), stdout=log, stderr=subprocess.STDOUT)
            ctypes.windll.kernel32.OpenProcess.restype = wintypes.HANDLE
            ctypes.windll.psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(Counters), wintypes.DWORD]
            ctypes.windll.kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
            process = None
            samples = {}
            try:
                deadline = time.monotonic() + 600
                while time.monotonic() < deadline and proc.poll() is None:
                    phase_file = Path(str(result) + ".phase")
                    if phase_file.exists():
                        parts = phase_file.read_text(encoding="utf-8").strip().split(":")
                        phase = parts[0]
                        if len(parts) == 2 and not process:
                            process = ctypes.windll.kernel32.OpenProcess(0x410, False, int(parts[1]))
                        if process and phase and phase not in samples:
                            counters = Counters()
                            counters.cb = ctypes.sizeof(counters)
                            if ctypes.windll.psapi.GetProcessMemoryInfo(process, ctypes.byref(counters), counters.cb):
                                samples[phase] = {"rss": counters.working_set, "private_commit": counters.pagefile}
                    if result.exists() and "after" in samples:
                        break
                    time.sleep(.05)
                self.assertTrue(result.exists(), "credits probe did not complete")
            finally:
                sys_path = str(ROOT / "tests/presentation/renderer")
                import sys
                sys.path.insert(0, sys_path)
                from window_close import close_windows_of
                close_windows_of(proc.pid)
                try:
                    proc.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                if process:
                    ctypes.windll.kernel32.CloseHandle(process)
        info = json.loads(result.read_text(encoding="utf-8"))
        print("EAWR credits measurement", json.dumps(info))
        print("EAWR credits process samples", json.dumps(samples))
        rows = info["snapshots"]
        self.assertEqual(len(rows), 3, info)
        self.assertEqual(set(samples), {"before", "during", "after"}, samples)
        self.assertGreater(info["before"], 0, info)
        self.assertEqual([x["id"] for x in rows], [info["before"]] * 3, info)
        self.assertFalse(rows[1]["visible"], info)
        self.assertTrue(rows[2]["visible"], info)
        # The held battle does not advance its simulation while the credits cover it, and counts again afterwards.
        # The tick is 0 right when the host is first revealed, so only require that the meta is present.
        self.assertGreaterEqual(rows[0]["tick"], 0, info)
        self.assertGreaterEqual(info["early_tick"], 0, info)
        self.assertEqual(info["early_tick"], rows[1]["tick"], info)
        self.assertGreater(rows[2]["tick"], rows[1]["tick"], info)
        log = (output / "viewer.log").read_text(encoding="utf-8", errors="replace")
        for stage in range(5):
            self.assertEqual(log.count("menu_mark battle_stage" + str(stage) + " "), 1, log[-5000:])








