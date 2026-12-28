"""Interactive land must follow the real window without a capture camera config."""
import ctypes
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import threading
import time
import unittest

ROOT = Path(__file__).resolve().parents[3]
RUNTIME = os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT")

DRIVER = '''extends SceneTree
var rows = []
var output = ""
var begun = false
var ready_frames = 0
var phase_frame = 0
var frames = 0
func arg(name, fallback):
    var args = OS.get_cmdline_user_args()
    var i = args.find(name)
    return args[i + 1] if i >= 0 else fallback
func pair(v): return [v.x, v.y]
func snapshot(stage):
    var loading = root.find_child("EawrLoadingScreen", true, false)
    var row = {"stage":stage, "window":pair(root.size), "viewport":pair(root.get_visible_rect().size), "target":pair(root.get_texture().get_size()), "scale_factor":root.content_scale_factor, "scale_size":pair(root.content_scale_size), "scale_mode":root.content_scale_mode}
    if loading != null:
        row["loading_rect"] = pair(loading.size)
        row["loading_visible"] = loading.is_visible_in_tree()
    rows.append(row)
    var file = FileAccess.open(output + ".viewport.json", FileAccess.WRITE)
    file.store_string(JSON.stringify(rows, "  "))
    file.close()
func _initialize():
    output = arg("--eawr-report", "user://viewport.json")
    root.content_scale_factor = float(arg("--probe-scale", "1"))
    root.size_changed.connect(func(): snapshot("size_changed"))
    snapshot("load")
    var instance = load("res://main.tscn").instantiate()
    root.add_child(instance)
    current_scene = instance
func key(code, pressed):
    var event = InputEventKey.new()
    event.keycode = code
    event.physical_keycode = code
    event.pressed = pressed
    Input.parse_input_event(event)
func pointer(pressed):
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_MIDDLE
    event.ctrl_pressed = true
    event.pressed = pressed
    event.position = root.get_visible_rect().size * Vector2(0.8, 0.3)
    Input.parse_input_event(event)
func _process(_delta):
    frames += 1
    if frames > 900:
        snapshot("timeout")
        quit(2)
        return false
    # The window manager may clamp the initial decorated window to the
    # desktop. Request the real client size again after the first resize notification.
    var requested = Vector2i(int(arg("--probe-width", "0")), int(arg("--probe-height", "0")))
    if frames == 3 and (root.size.x < requested.x or root.size.y < requested.y):
        root.borderless = true
        root.max_size = requested
        root.size = requested
    if frames < 10: return false
    if not begun:
        var loading = root.find_child("EawrLoadingScreen", true, false)
        if loading == null: return false
        var screen = loading.get_parent()
        if not screen.get_meta("loading_ready", false): return false
        ready_frames += 1
        if ready_frames == 1:
            snapshot("ready")
            root.get_texture().get_image().save_png(output + ".ready.png")
            root.size -= Vector2i(80, 40)
        if ready_frames < 8: return false
        snapshot("ready_resized")
        key(KEY_ENTER, true)
        begun = true
        return false
    phase_frame += 1
    if phase_frame == 2: key(KEY_ENTER, false)
    if phase_frame == 10:
        snapshot("begin")
        root.get_texture().get_image().save_png(output + ".battle.png")
        root.propagate_notification(Node.NOTIFICATION_APPLICATION_FOCUS_IN)
        key(KEY_RIGHT, true)
    if phase_frame == 14: key(KEY_CTRL, true)
    if phase_frame == 15: pointer(true)
    if phase_frame == 17:
        var motion = InputEventMouseMotion.new()
        motion.position = root.get_visible_rect().size * Vector2(0.8, 0.3) + Vector2(40, 0)
        motion.ctrl_pressed = true
        motion.relative = Vector2(40, 0)
        Input.parse_input_event(motion)
    if phase_frame == 19: pointer(false)
    if phase_frame == 20: key(KEY_CTRL, false)
    if phase_frame == 30:
        key(KEY_RIGHT, false)
        root.size -= Vector2i(80, 40)
    if phase_frame == 40:
        snapshot("resized")
        root.get_texture().get_image().save_png(output + ".resized.png")
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
'''


LOBBY_DRIVER = '''extends SceneTree
func find(name): return root.find_child(name, true, false)
func settle():
    for frame in range(12): await process_frame
    await RenderingServer.frame_post_draw
func arg(name):
    var args = OS.get_cmdline_user_args()
    return args[args.find(name) + 1]
func _initialize():
    call_deferred("run")
func run():
    var output = arg("--probe-output")
    var scene = load("res://main.tscn").instantiate()
    root.add_child(scene)
    current_scene = scene
    for frame in range(1800):
        await process_frame
        if find("EawrSetupPreview") != null and find("IDC_STAGING_MAP_LIST") != null: break
    var types = find("IDC_GAME_TYPE_LIST")
    var maps = find("IDC_STAGING_MAP_LIST")
    var preview = find("EawrSetupPreview")
    if types == null or maps == null or preview == null:
        quit(2)
        return
    await settle()
    types.select(0)
    await settle()
    var rows = []
    for name in ["Naboo", "Dagobah", "Yavin", "Hoth"]:
        for i in range(maps.item_count):
            if maps.get_item_text(i).contains(name):
                maps.select(i)
                break
        await settle()
        var markers = []
        var emblems = 0
        for backing in preview.get_children():
            if backing.is_queued_for_deletion(): continue
            var centre = backing.position + backing.size * 0.5
            markers.append([centre.x / preview.size.x, centre.y / preview.size.y])
            for child in backing.get_children():
                if child is TextureRect and child.visible: emblems += 1
        var texture = preview.texture
        rows.append({"map": name, "texture": [texture.get_width(), texture.get_height()] if texture else [0, 0],
            "markers": markers, "emblems": emblems})
        root.get_texture().get_image().save_png(output.path_join(name.to_lower() + ".png"))
    var file = FileAccess.open(output.path_join("lobby.json"), FileAccess.WRITE)
    file.store_string(JSON.stringify(rows))
    file.close()
    quit()
'''

LOBBY_TIMING_DRIVER = '''extends SceneTree
func find(name): return root.find_child(name, true, false)
func arg(name, fallback):
    var args = OS.get_cmdline_user_args()
    var i = args.find(name)
    return args[i + 1] if i >= 0 else fallback
func _initialize():
    call_deferred("run")
func frames(count):
    for frame in range(count): await process_frame
# The longest frame while the choice takes effect: a map read on the main thread blocks exactly that frame.
func choose(list, index):
    var longest = 0.0
    var total = Time.get_ticks_usec()
    list.select(index)
    var last = Time.get_ticks_usec()
    for frame in range(3):
        await process_frame
        var now = Time.get_ticks_usec()
        longest = max(longest, (now - last) / 1000.0)
        last = now
    return longest
func run():
    var output = arg("--probe-output", "user://")
    var scene = load("res://main.tscn").instantiate()
    root.add_child(scene)
    current_scene = scene
    for frame in range(3600):
        await process_frame
        if find("EawrSetupPreview") != null and find("IDC_STAGING_MAP_LIST") != null: break
    var types = find("IDC_GAME_TYPE_LIST")
    var maps = find("IDC_STAGING_MAP_LIST")
    if types == null or maps == null:
        quit(2)
        return
    await frames(20)
    # With "--probe-wait ready" Land opens once the viewer has read every land map, however long this host needs.
    var began = Time.get_ticks_msec()
    while arg("--probe-wait", "") == "ready" and Engine.get_meta("eawr_land_maps_unread", -1) != 0:
        if Time.get_ticks_msec() - began > 400000:
            quit(3)
            return
        await process_frame
    var rows = [{"map": "wait", "ms": Time.get_ticks_msec() - began}]
    rows.append({"map": "open_land", "ms": await choose(types, 0)})
    for i in range(maps.item_count):
        rows.append({"map": maps.get_item_text(i), "ms": await choose(maps, i)})
    var file = FileAccess.open(output.path_join("timing.json"), FileAccess.WRITE)
    file.store_string(JSON.stringify(rows))
    file.close()
    quit()
'''


# The player's own way in: the main menu, Single Player, Skirmish, then real clicks on the game type and the map lists, with
# the demo battle behind them. Every row: what was clicked, the time to the new preview picture, the longest frame of the
# click, and all frames of the half second after it that took over 25 ms.
SETUP_CLICK_DRIVER = '''extends SceneTree
var rows = []
func arg(name, fallback):
    var args = OS.get_cmdline_user_args()
    var i = args.find(name)
    return args[i + 1] if i >= 0 else fallback
func shown(name):
    for node in root.find_children(name, "Control", true, false):
        if node.is_visible_in_tree(): return node
    return null
func pointer(at, kind):
    var event = InputEventMouseMotion.new() if kind == "move" else InputEventMouseButton.new()
    event.position = at
    event.global_position = at
    if kind != "move":
        event.button_index = MOUSE_BUTTON_LEFT
        event.pressed = kind == "down"
    root.push_input(event, true)
func appear(name, seconds):
    var end = Time.get_ticks_msec() + seconds * 1000
    while shown(name) == null:
        if Time.get_ticks_msec() > end:
            print("SETUP-CLICK missing ", name)
            quit(4)
            return null
        await process_frame
    return shown(name)
func press(name):
    var control = await appear(name, 300)
    if control == null: return
    var at = control.get_global_transform_with_canvas() * (control.size / 2.0)
    pointer(at, "move")
    await process_frame
    pointer(at, "down")
    await process_frame
    pointer(at, "up")
func click(kind, list, index):
    list.get_v_scroll_bar().value = max(0.0, list.get_item_rect(index).position.y - 20.0)
    await process_frame
    var rect = list.get_item_rect(index)
    await measure(kind, list.get_global_transform_with_canvas() * (rect.get_center() - Vector2(rect.size.x * 0.25, list.get_v_scroll_bar().value)))
    rows[-1].item = list.get_item_text(index)
    rows[-1].chosen = list.is_selected(index)
func click_button(kind, name):
    var control = await appear(name, 60)
    if control != null: await measure(kind, control.get_global_transform_with_canvas() * (control.size / 2.0))
func measure(kind, at):
    pointer(at, "move")
    for frame in range(3): await process_frame
    var preview = shown("EawrSetupPreview")
    var before = preview.texture
    var began = Time.get_ticks_usec()
    pointer(at, "down")
    pointer(at, "up")
    var last = began
    var longest = 0.0
    var changed = -1.0
    var slow = []
    while last - began < 500000 or changed < 0.0 and last - began < 8000000:
        await process_frame
        var now = Time.get_ticks_usec()
        var ms = (now - last) / 1000.0
        longest = max(longest, ms)
        if ms > 25.0: slow.append(snapped(ms, 0.1))
        if changed < 0.0 and preview.texture != before and (preview.texture != null or shown("IDC_STAGING_MAP_LIST").item_count == 0): changed = (now - began) / 1000.0
        last = now
    rows.append({"kind": kind, "item": "", "chosen": true, "usable_ms": changed, "longest_ms": longest, "slow": slow,
        "unread": Engine.get_meta("eawr_land_maps_unread", -1)})
func finish():
    var file = FileAccess.open(arg("--probe-output", "user://").path_join("clicks.json"), FileAccess.WRITE)
    file.store_string(JSON.stringify(rows))
    file.close()
    quit()
func _initialize():
    call_deferred("run")
func run():
    var scene = load("res://main.tscn").instantiate()
    root.add_child(scene)
    current_scene = scene
    await appear("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES", 300)
    # The viewer first counts the unread maps once the demo battle shows, and "ready" waits until none is left.
    var began = Time.get_ticks_msec()
    # Without the read-ahead nothing is counted: every map is then read when it is chosen, however long the menu stood.
    while not OS.get_cmdline_user_args().has("--eawr-no-land-preload") and Engine.get_meta("eawr_land_maps_unread", -1) < 0 or arg("--probe-wait", "") == "ready" and Engine.get_meta("eawr_land_maps_unread", -1) != 0:
        if Time.get_ticks_msec() - began > 400000:
            quit(3)
            return
        await process_frame
    rows.append({"kind": "wait", "item": "", "usable_ms": Time.get_ticks_msec() - began})
    await press("IDC_MAIN_MENU_SINGLE_PLAYER_GAMES")
    await appear("IDC_SKIRMISH_GAMES_BUTTON", 60)
    var opened = Time.get_ticks_usec()
    await press("IDC_SKIRMISH_GAMES_BUTTON")
    var maps = await appear("IDC_STAGING_MAP_LIST", 60)
    var types = await appear("IDC_GAME_TYPE_LIST", 60)
    if maps == null or types == null: return
    rows.append({"kind": "open_setup", "item": "", "usable_ms": (Time.get_ticks_usec() - opened) / 1000.0})
    await click("open_land", types, 0)
    var few = int(arg("--probe-maps", "0"))
    for i in range(1, min(few, maps.item_count) if few else maps.item_count): await click("land", maps, i)
    if few:
        # The last chosen map becomes startable without another click.
        var start = shown("IDC_SKIRMISH_START_GAME_BUTTON")
        var chosen = Time.get_ticks_msec()
        while start.disabled and Time.get_ticks_msec() - chosen < 120000: await process_frame
        rows.append({"kind": "startable", "item": "", "chosen": not start.disabled, "usable_ms": Time.get_ticks_msec() - chosen})
        finish()
        return
    # A mod may list its land maps as custom ones only.
    await click_button("open_custom", "IDC_SELECT_CUSTOM_MAPS")
    for i in range(1, maps.item_count): await click("custom_land", maps, i)
    await click_button("open_official", "IDC_SELECT_OFFICIAL_MAPS")
    await click("open_space", types, 1)
    for i in range(1, maps.item_count): await click("space", maps, i)
    await click("reopen_land", types, 0)
    for i in range(1, min(6, maps.item_count)): await click("land_again", maps, i)
    finish()
'''


MENU_TIMING_DRIVER = '''extends SceneTree
func _initialize():
    call_deferred("run")
func run():
    var user = OS.get_cmdline_user_args()
    var pid = FileAccess.open(user[user.find("--probe-output") + 1].path_join("pid.txt"), FileAccess.WRITE)
    pid.store_string(str(OS.get_process_id()))
    pid.close()
    var scene = load("res://main.tscn").instantiate()
    root.add_child(scene)
    current_scene = scene
    var until = Time.get_ticks_msec() + int(user[user.find("--probe-seconds") + 1]) * 1000
    var long_frames = []
    var last = Time.get_ticks_usec()
    while Time.get_ticks_msec() < until:
        await process_frame
        var now = Time.get_ticks_usec()
        if now - last > 25000: long_frames.append([now / 1000.0, (now - last) / 1000.0])
        last = now
    var args = OS.get_cmdline_user_args()
    var file = FileAccess.open(args[args.find("--probe-output") + 1].path_join("frames.json"), FileAccess.WRITE)
    file.store_string(JSON.stringify(long_frames))
    file.close()
    quit()
'''


class PrivateMemory:
    """The private bytes of the viewer that wrote `pid_file`, every 50 ms, read from outside it: (unix seconds, MiB)."""

    def __init__(self, pid_file):
        self.pid_file, self.samples, self.stop = pid_file, [], threading.Event()
        self.thread = threading.Thread(target=self.run, daemon=True)

    def __enter__(self):
        if os.name == "nt":
            self.thread.start()
        return self

    def __exit__(self, *_):
        self.stop.set()
        if self.thread.ident:
            self.thread.join()

    def run(self):
        class Counters(ctypes.Structure):
            _fields_ = [("cb", ctypes.c_uint32), ("faults", ctypes.c_uint32)] + [(name, ctypes.c_size_t) for name in (
                "peak_working_set", "working_set", "peak_paged", "paged", "peak_nonpaged", "nonpaged", "pagefile",
                "peak_pagefile", "private")]

        kernel = ctypes.WinDLL("kernel32")
        kernel.OpenProcess.restype = ctypes.c_void_p
        kernel.CloseHandle.argtypes = [ctypes.c_void_p]
        kernel.K32GetProcessMemoryInfo.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32]
        handle = None
        while not self.stop.wait(0.05):
            if handle is None:
                pid = self.pid_file.read_text(encoding="utf-8") if self.pid_file.exists() else ""
                handle = kernel.OpenProcess(0x1000, False, int(pid)) if pid else None  # QUERY_LIMITED_INFORMATION
                continue
            counters = Counters(cb=ctypes.sizeof(Counters))
            if kernel.K32GetProcessMemoryInfo(handle, ctypes.byref(counters), counters.cb) and counters.private:
                self.samples.append((time.time(), counters.private / 1048576.0))
        if handle:
            kernel.CloseHandle(handle)


def purge_file_cache(root):
    """Drops the files under `root` from the Windows file cache (opening a file unbuffered does; best effort, no
    elevation). Returns the files and MiB opened, and the time to read 64 MiB of the largest one right after (cold)
    and again (cached), as evidence that the purge took."""
    if os.name != "nt":
        return None
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateFileW.restype = ctypes.c_void_p
    kernel.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p,
                                   ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
    paths = [path for path in root.rglob("*") if path.is_file()]

    def purge():
        opened = 0
        for path in paths:
            # GENERIC_READ, FILE_SHARE_READ | WRITE | DELETE, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING
            handle = kernel.CreateFileW(str(path), 0x80000000, 7, None, 3, 0x20000000, None)
            if handle not in (None, ctypes.c_void_p(-1).value):
                kernel.CloseHandle(handle)
                opened += 1
        return opened

    def read_ms(path):
        start = time.perf_counter()
        with path.open("rb") as stream:
            stream.read(64 * 1048576)
        return round((time.perf_counter() - start) * 1000.0, 1)

    opened = purge()
    largest = max(paths, key=lambda path: path.stat().st_size)
    cold, cached = read_ms(largest), read_ms(largest)
    purge()
    return {"files": opened, "mib": round(sum(path.stat().st_size for path in paths) / 1048576),
            "largest": largest.name, "read_64mib_cold_ms": cold, "read_64mib_cached_ms": cached}


# What one choice in the setup screen may cost the main thread. All parts together take about 6 ms on a rig.
SETUP_CHOICE_PARTS = {"read_ms", "factions_ms", "rows_ms", "picture_ms", "icons_ms", "validate_ms"}
SETUP_CHOICE_BUDGET_MS = 100.0

# Stock land starts as fractions of the map from its upper left (map data), Naboo, Dagobah, Yavin, Hoth.
LOBBY_STARTS = {
    "Naboo": (4980, [(935, 4155), (4189, 4055)]),
    "Dagobah": (4980, [(1049, 2355), (3963, 2833), (2580, 4049)]),
    "Yavin": (4360, [(1103, 3419), (3272, 953)]),
    "Hoth": (4360, [(2875, 2407), (728, 3152)]),
}


@unittest.skipUnless(RUNTIME, "requires the rig viewer and installed FoC data")
class LandViewportGpu(unittest.TestCase):
    def main_menu_timing(self, directory):
        """The start to the main menu (--eawr-menu-timeline), interleaved with and without the read-ahead. The first start
        fills the shader and file caches and is reported apart."""
        driver = directory / "menu.gd"
        driver.write_text(MENU_TIMING_DRIVER, encoding="utf-8")
        runs = {"warm_up": [], "off": [], "on": []}
        for number, label in enumerate(("warm_up", "off", "on", "on", "off")):
            mode = "on" if label == "on" else "off"
            with PrivateMemory(directory / f"menu-{number}-{label}" / "pid.txt") as memory:
                output = self.run_lobby_probe(driver, directory / f"menu-{number}-{label}",
                    directory / f"facts-menu{number}", ["--eawr-front-end", "--eawr-skip-intros", "--eawr-menu-timeline"],
                    mode, False, ("--probe-seconds", "25" if label == "warm_up" else "66"))

            def field(line_start, key):
                found = re.search(re.escape(line_start) + r"[^\n]*? " + key + r"=([0-9.]+)", output)
                return float(found.group(1)) if found else None

            hitches = [float(value) for value in re.findall(r"EAWR menu_hitch n=\d+ dt_ms=([0-9.]+)", output)]
            shown = field("EAWR menu_mark attract_visible", "t_ms")
            begun = field("EAWR menu_mark attract_start_begin", "t_ms")
            menu_at = field("EAWR menu_frame n=1 ", "unix_us")
            shown_at = field("EAWR menu_mark attract_visible", "unix_us")

            def private_mib(pick, since, until):
                window = [value for at, value in memory.samples if since is not None and since <= at * 1e6 <= until]
                return round(pick(window), 1) if window else None

            # The frames after the demo battle shows, where the read-ahead runs (over 25 ms at a 60 fps cap).
            long_frames = json.loads((directory / f"menu-{number}-{label}" / "frames.json").read_text(encoding="utf-8"))
            settled = [length for at, length in long_frames if shown is not None and at > shown + 1500.0]
            summary = re.search(r"menu_frames_summary frames=600 over_50ms=(\d+) max_ms=([0-9.]+)", output)
            runs[label].append({
                "setup_ready_ms": field("EAWR menu_mark setup_ready", "t_ms"),
                "first_menu_frame_ms": field("EAWR menu_frame n=1 ", "t_ms"),
                "private_mib_600": field("EAWR menu_frames_summary", "private_mib"),
                "peak_mib": private_mib(max, menu_at, float("inf")),
                "peak_after_backdrop_mib": private_mib(max, shown_at, float("inf")),
                "held_60s_mib": private_mib(min, menu_at and menu_at + 60e6, (menu_at or 0) + 61e6),
                "preload_done_ms": field("EAWR land_preload complete", "t_ms"),
                "preload_pictures": field("EAWR land_preload complete", "pictures"),
                "preload_picture_bytes": field("EAWR land_preload complete", "picture_bytes"),
                "backdrop_load_ms": round(shown - begun, 1) if shown and begun else None,
                "after_backdrop": {"over_25ms": len(settled), "over_50ms": sum(1 for length in settled if length > 50.0),
                                   "max_ms": max(settled, default=None)},
                "hitches_ms": hitches,
                "over_50ms": int(summary.group(1)) if summary else None,
                "max_frame_ms": float(summary.group(2)) if summary else None})
        return runs

    def run_lobby_probe(self, driver, output, facts, arguments, preload, purge, extra=()):
        """One viewer start with the facts folder `facts` (the suite runner gives every start a new user folder, so a
        restart is a start that names the same one); `preload` "off" is the lobby without the read-ahead."""
        output.mkdir()
        purged = purge_file_cache(Path(os.environ["EAWR_EAW_GAME_ROOT"])) if purge else None
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720", "--max-fps", "60",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--", *arguments,
            "--eawr-setup-profile", str(output / "profile.txt"), "--eawr-audio", "off",
            "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
            "--eawr-font-cache", os.environ.get("EAWR_FONT_CACHE", str(ROOT / "out/fonts")),
            "--eawr-facts-cache", str(facts), "--probe-output", str(output), *extra,
            *(["--eawr-no-land-preload"] if preload == "off" else [])],
            cwd=ROOT, env=dict(os.environ), stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, timeout=600)
        (output / "viewer.log").write_text(result.stdout, encoding="utf-8")
        if purged is not None:
            (output / "purged.json").write_text(json.dumps(purged), encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout[-6000:])
        return result.stdout

    def lobby_probe(self, directory, label, facts, preload, purge, wait):
        """One start of the setup screen that then chooses every land map; its numbers and what the read-ahead reported."""
        driver = directory / "lobby.gd"
        driver.write_text(LOBBY_TIMING_DRIVER, encoding="utf-8")
        output = directory / label
        stdout = self.run_lobby_probe(driver, output, directory / ("facts-" + facts),
            ["--eawr-skirmish-setup", "--eawr-menu-timeline"], preload, purge, ("--probe-wait", wait))
        waited, *rows = json.loads((output / "timing.json").read_text(encoding="utf-8"))
        times = [row["ms"] for row in rows]
        done = re.search(r"EAWR land_preload complete pictures=(\d+) picture_bytes=(\d+)", stdout)
        return {"maps": len(rows) - 1, "read_ms": waited["ms"], "open_land_ms": times[0], "max_ms": max(times),
            "sum_ms": sum(times), "over_100ms": sum(1 for value in times if value > 100.0),
            "pictures": int(done.group(1)) if done else None, "picture_bytes": int(done.group(2)) if done else None,
            "purged": json.loads((output / "purged.json").read_text(encoding="utf-8")) if purge else None, "rows": rows}

    def test_land_lobby_read_ahead(self):
        """The setup screen reads every land map and its picture ahead without a choice; then each of them can be chosen."""
        result = self.lobby_probe(Path(tempfile.mkdtemp(prefix="eawr-land-read-ahead-")), "ahead", "ahead", "on", False, "ready")
        self.assertGreater(result["maps"], 20, result)
        self.assertEqual(result["pictures"], result["maps"], result)

    @unittest.skipUnless(os.environ.get("EAWR_JOB_LAND_LOBBY_TIMING") == "1",
        "a measurement of several minutes that empties the game folder from the file cache; EAWR_JOB_LAND_LOBBY_TIMING=1")
    def test_land_lobby_first_open_timing(self):
        """How long the first choice of each land map blocks a frame, with and without the read-ahead (a new facts store
        with the game files out of the file cache, a restart, an immediate open), and what the main menu pays for it.
        Numbers only: nothing here is judged by the wall clock of a shared host."""
        retained = os.environ.get("EAWR_LAND_HUD_CAPTURE_DIR") or os.environ.get("EAWR_JOB_LAND_HUD_CAPTURE_DIR")
        directory = Path(tempfile.mkdtemp(prefix="eawr-land-lobby-timing-"))
        # label: (facts folder, read-ahead, game files purged from the file cache, what Land waits for)
        results = {label: self.lobby_probe(directory, label, *case) for label, case in {
            "cold_off": ("off", "off", True, "none"), "cold_on": ("on", "on", True, "ready"),
            "restart_on": ("on", "on", False, "none"), "cold_on_immediate": ("now", "on", True, "none")}.items()}
        results["main_menu"] = self.main_menu_timing(directory)
        print("LAND_LOBBY_TIMING " + json.dumps({key: value if key == "main_menu" else
            {name: field for name, field in value.items() if name != "rows"} for key, value in results.items()}))
        (directory / "timing-summary.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
        if retained:
            shutil.copy(directory / "timing-summary.json", Path(retained) / "lobby-timing.json")

    def setup_clicks(self, directory, label, facts, wait, mods="", maps=0, intros=False):
        """One start through the main menu that clicks through Land, Space and Land again (`maps`: only that many land
        maps): the clicks as a player sees them, and what each choice cost the main thread, part by part."""
        driver = directory / "clicks.gd"
        driver.write_text(SETUP_CLICK_DRIVER, encoding="utf-8")
        output = directory / label
        output.mkdir()
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1920x1080", "--max-fps", "120", "--disable-vsync",
            "--audio-driver", "Dummy", "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-front-end", *([] if intros else ["--eawr-skip-intros"]), "--eawr-menu-timeline",
            "--eawr-setup-profile", str(output / "profile.txt"), "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
            *(["--eawr-mod-root", mods] if mods else []), "--probe-maps", str(maps),
            "--eawr-font-cache", os.environ.get("EAWR_FONT_CACHE", str(ROOT / "out/fonts")),
            "--eawr-facts-cache", str(directory / ("facts-" + facts)), "--probe-output", str(output), "--probe-wait", wait,
            *(["--eawr-no-land-preload"] if label == "read_in_frame" else [])],
            cwd=ROOT, env=dict(os.environ), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=900)
        (output / "viewer.log").write_text(result.stdout, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout[-6000:])
        choices = [dict(re.findall(r"(\w+)=(\S+)", line)) for line in re.findall(r"EAWR setup_choice ([^\n]*)", result.stdout)]
        return {"clicks": json.loads((output / "clicks.json").read_text(encoding="utf-8")), "choices": choices}

    def test_land_choice_never_reads_a_map_in_a_frame(self):
        """Land opened as soon as the menu shows, with no stored facts: every chosen map shows at once, none is read on the
        main thread, and the last one becomes startable by itself. One read took 700 ms on average and up to 1.5 s."""
        result = self.setup_clicks(Path(tempfile.mkdtemp(prefix="eawr-land-choice-")), "fresh", "fresh", "battle", maps=8)
        land = [choice for choice in result["choices"] if choice["domain"] == "land"]
        self.assertGreaterEqual(len(land), 8, result)
        self.assertIn("1", [choice["pending"] for choice in land], "no choice came before its map was read")
        for choice in land:
            cost = sum(float(value) for key, value in choice.items() if key in SETUP_CHOICE_PARTS)
            with self.subTest(map=choice["map"]):
                self.assertEqual(choice.get("main_reads"), "0", choice)
                self.assertLess(cost, SETUP_CHOICE_BUDGET_MS, choice)
        self.assertTrue(all(click["chosen"] for click in result["clicks"] if "chosen" in click), result["clicks"])

    @unittest.skipUnless(os.environ.get("EAWR_JOB_LAND_LOBBY_TIMING") == "1",
        "a measurement of several minutes; EAWR_JOB_LAND_LOBBY_TIMING=1")
    def test_land_and_space_setup_clicks(self):
        """Land beside Space in the same start: stock, the Remake chain (its patch in front where the host has it, one start
        with the intro movies) and Thrawn's Revenge, as far as the host has them. Numbers only."""
        remake = os.environ.get("EAWR_REMAKE_MOD_CHAIN") or os.environ.get("EAWR_REMAKE_MOD_ROOT") or ""
        game = Path(os.environ["EAWR_EAW_GAME_ROOT"])
        patch = next((path for path in (game / "corruption/Mods/EAWR-Remake4-Patch", game / "Mods/EAWR-Remake4-Patch")
                      if path.is_dir()), None)
        sets = {"stock": ""}
        if remake:
            sets["remake_patch" if patch else "remake"] = ";".join([*([str(patch)] if patch else []), remake])
            thrawn = Path(remake.split(";")[0]).parent / "1125571106"
            if thrawn.is_dir():
                sets["thrawn"] = str(thrawn)
        wanted = os.environ.get("EAWR_JOB_LAND_LOBBY_DATA", "").split()
        for data, root in sets.items():
            if wanted and not any(data.startswith(name) for name in wanted):
                continue
            directory = Path(tempfile.mkdtemp(prefix=f"eawr-setup-clicks-{data}-"))
            results = {label: self.setup_clicks(directory, label, *case, root, intros=label == "intros")
                       for label, case in {"land_at_once": ("now", "battle"), "all_read": ("read", "ready"),
                                           "restart": ("read", "battle"), "intros": ("intros", "battle"),
                                           "read_in_frame": ("frame", "battle")}.items()
                       if label != "intros" or data.startswith("remake")}
            (directory / "clicks-summary.json").write_text(json.dumps(results, indent=1), encoding="utf-8")

    def test_land_lobby_map_preview(self):
        """WSS-10/63: the land lobby shows the map's own picture with an emblem or number at each start."""
        retained = os.environ.get("EAWR_LAND_HUD_CAPTURE_DIR") or os.environ.get("EAWR_JOB_LAND_HUD_CAPTURE_DIR")
        for resolution in ("1920x1080", "1280x720"):
            directory = Path(tempfile.mkdtemp(prefix="eawr-land-lobby-"))
            driver = directory / "lobby.gd"
            driver.write_text(LOBBY_DRIVER, encoding="utf-8")
            result = subprocess.run([
                os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", resolution, "--max-fps", "60",
                "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--", "--eawr-skirmish-setup",
                "--eawr-setup-profile", str(directory / "profile.txt"), "--eawr-audio", "off",
                "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                "--eawr-font-cache", os.environ.get("EAWR_FONT_CACHE", str(ROOT / "out/fonts")),
                "--probe-output", str(directory)],
                cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=300)
            self.assertEqual(result.returncode, 0, result.stdout[-6000:])
            rows = json.loads((directory / "lobby.json").read_text(encoding="utf-8"))
            if retained:
                for name in LOBBY_STARTS:
                    shutil.copy(directory / (name.lower() + ".png"),
                                Path(retained) / f"lobby-{name.lower()}-{resolution}.png")
            self.assertEqual([row["map"] for row in rows], list(LOBBY_STARTS))
            for row in rows:
                size, starts = LOBBY_STARTS[row["map"]]
                with self.subTest(resolution=resolution, map=row["map"]):
                    self.assertEqual(row["texture"], [512, 512], row)
                    self.assertEqual(row["emblems"], 2, row)
                    self.assertEqual(len(row["markers"]), len(starts), row)
                    for (x, y), (fx, fy) in zip(starts, row["markers"]):
                        self.assertAlmostEqual(fx, 0.05 + 0.9 * x / size, delta=0.006, msg=str(row))
                        self.assertAlmostEqual(fy, 0.05 + 0.9 * (1 - y / size), delta=0.006, msg=str(row))

    def run_view(self, domain, size, scale):
        directory = Path(tempfile.mkdtemp(prefix=f"eawr-{domain}-viewport-"))
        driver = directory / "viewport.gd"
        driver.write_text(DRIVER, encoding="utf-8")
        report = directory / "view.json"
        map_name = "_mp_land_naboo.ted" if domain == "land" else "_mp_space_coruscant.ted"
        command = [os.environ["EAWR_GODOT_EXECUTABLE"],
                   "--resolution", f"{size[0]}x{size[1]}", "--max-fps", "30",
                   "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                   "--eawr-map", "data/art/maps/" + map_name,
                   "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"], "--eawr-report", str(report),
                   "--eawr-populate", "--eawr-live-session", "skirmish", "--eawr-camera-interactive",
                   "--eawr-live-begin", "manual", "--eawr-skirmish-players", "1,2",
                   "--eawr-skirmish-slot", "1:Rebel:0:human", "--eawr-skirmish-slot", "2:Empire:1:human",
                   "--eawr-skirmish-fleet", "1:none", "--eawr-skirmish-fleet", "2:none",
                   "--eawr-map-effects", "off", "--eawr-lighting", "sh", "--eawr-environment", "map",
                   "--eawr-shadows", "on", "--eawr-audio", "off", "--probe-scale", str(scale),
                   "--probe-width", str(size[0]), "--probe-height", str(size[1])]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        rows = json.loads(Path(str(report) + ".viewport.json").read_text(encoding="utf-8"))
        stages = {row["stage"]: row for row in rows}
        for stage in ("load", "ready", "ready_resized", "begin", "resized"):
            self.assertIn(stage, stages, rows)
            row = stages[stage]
            self.assertEqual(row["scale_mode"], 0, row)  # CONTENT_SCALE_MODE_DISABLED
            self.assertEqual(row["scale_factor"], scale, row)
            # The root texture is the window scaled by the content scale factor (engine fact, any probe scale);
            # the visible rect is the window divided by it, which the loading-screen checks below rely on.
            for extent, window in zip(row["target"], row["window"]):
                expected = window * scale
                # Exact unless the scaled window is a half pixel, which the engine rounds.
                self.assertAlmostEqual(extent, expected, delta=0.0 if expected == int(expected) else 0.5, msg=row)
        granted = stages["ready"]["window"]
        if all(got >= want for got, want in zip(granted, size)):
            self.assertEqual(granted, list(size), stages)
        self.assertEqual(stages["ready"]["loading_rect"], stages["ready"]["viewport"], stages)
        self.assertEqual(stages["begin"]["viewport"], stages["ready_resized"]["viewport"], stages)
        self.assertEqual(stages["ready_resized"]["loading_rect"], stages["ready_resized"]["viewport"], stages)
        self.assertFalse(stages["begin"]["loading_visible"], stages)
        self.assertNotEqual(stages["resized"]["viewport"], stages["begin"]["viewport"], stages)
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertFalse(data.get("failure"), data.get("failure"))
        if domain == "land":
            camera = data["map_camera"]
            self.assertFalse(camera["capture_locked"], camera)
            self.assertGreater(camera["events_routed"], 0, camera)
            self.assertGreater(camera["resize_notifications"], 0, camera)
            self.assertNotEqual(camera["final"]["target"][::2],
                                [camera["initial"]["target_source"][0], -camera["initial"]["target_source"][1]], camera)
            self.assertNotEqual(camera["final"]["yaw_degrees"], camera["initial"]["yaw_degrees"], camera)
            viewport = data["capture_identity"]["viewport"]
            # The identity records whole pixels; the visible rect is fractional when the content scale is not 1.
            for recorded, visible in zip((viewport["width"], viewport["height"]), stages["resized"]["viewport"]):
                self.assertAlmostEqual(recorded, visible, delta=0.5, msg=stages["resized"])
            self.assertTrue(any(row["drawn"] and row["owner"] == 1 for row in data["land_live"]["pose_trace"]))
        if any(got < want for got, want in zip(granted, size)):
            # Every other check above ran at the granted size; only the requested-size claim was not tested.
            self.skipTest(f"the host granted a {granted[0]}x{granted[1]} window for the requested "
                          f"{size[0]}x{size[1]}: its screen is smaller than the case; run on a host with a larger screen")
        return directory


def _case(domain, size, scale):
    def run(self):
        self.run_view(domain, size, scale)
    return run


# One test per case (not subTests): the rig runner counts a case that passes and a case that skips
# separately, and a suite with a skipped subTest would record no pass at all.
for _domain, _name in (("land", "window_and_input_matrix"), ("space", "window_control_matrix")):
    for _size in ((2558, 1360), (3840, 2160)):
        for _scale in (1.0, 1.5):
            _label = f"test_{_domain}_{_name}_{_size[0]}x{_size[1]}_scale{str(_scale).replace('.', '_')}"
            setattr(LandViewportGpu, _label, _case(_domain, _size, _scale))


if __name__ == "__main__":
    unittest.main()
