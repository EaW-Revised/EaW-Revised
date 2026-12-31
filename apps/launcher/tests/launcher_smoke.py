#!/usr/bin/env python3
"""Smoke test of EAWR.exe, the first-run launcher (#3962), against a fake Godot.

Starts the built launcher in a package folder with Unicode and spaces in every path, a fixture game
installation (empty folders and made-up bytes, no retail data) and fake_godot.exe standing in for the
bundled Godot runtime. fake_godot is a console-subsystem program that records its argv and whether it
has a console window; started without CREATE_NO_WINDOW from the windowless launcher it would get a
visible console, so the recorded absence of one proves the hidden launch.

Also checks the executable itself: GUI subsystem, asInvoker manifest, and that it imports only system
DLLs (no Visual C++ redistributable, no UCRT forwarder DLLs).

Usage: launcher_smoke.py <EAWR.exe> <fake_godot.exe> <apps/viewer/project/project.godot>
"""

from __future__ import annotations

import hashlib
import json
import os
import pathlib
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unittest

LAUNCHER = FAKE_GODOT = PROJECT_GODOT = None
TIMEOUT = 120
FAKE_EXE = b"not a real StarWarsG.exe: fixture bytes"
GODOT_NAME = "Godot_v4.7.2-stable_win64.exe"

ALLOWED_IMPORTS = {"kernel32.dll", "user32.dll", "shell32.dll", "ole32.dll", "advapi32.dll",
                   "comctl32.dll", "oleaut32.dll", "gdi32.dll", "shlwapi.dll", "ntdll.dll", "uuid.dll"}
FORBIDDEN_PREFIXES = ("vcruntime", "msvcp", "msvcr", "ucrtbase", "api-ms-win-crt", "concrt", "vcomp")


def read_imports(path: pathlib.Path, late: bool = True) -> tuple[set[str], int, int]:
    """(imported and, with `late`, delay-imported DLL names, subsystem, machine) of a PE file."""
    data = path.read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[pe:pe + 4] == b"PE\0\0", "not a PE file"
    machine, sections = struct.unpack_from("<HH", data, pe + 4)
    optional_size = struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    assert struct.unpack_from("<H", data, optional)[0] == 0x20B, "expected PE32+"
    subsystem = struct.unpack_from("<H", data, optional + 68)[0]
    directories = optional + 112
    table = optional + optional_size
    spans = []
    for index in range(sections):
        _, virtual_size, virtual_address, raw_size, raw_pointer = struct.unpack_from("<8sIIII", data, table + 40 * index)
        spans.append((virtual_address, max(virtual_size, raw_size), raw_pointer))

    def offset(rva: int) -> int:
        for start, size, raw in spans:
            if start <= rva < start + size:
                return raw + rva - start
        raise AssertionError(f"RVA {rva:#x} is outside every section")

    def name_at(rva: int) -> str:
        begin = offset(rva)
        return data[begin:data.index(b"\0", begin)].decode("ascii").lower()

    names: set[str] = set()
    import_rva = struct.unpack_from("<I", data, directories + 8)[0]
    if import_rva:
        position = offset(import_rva)
        while True:
            descriptor = struct.unpack_from("<5I", data, position)
            if descriptor[3] == 0:
                break
            names.add(name_at(descriptor[3]))
            position += 20
    delay_rva = struct.unpack_from("<I", data, directories + 13 * 8)[0]
    if delay_rva and late:
        position = offset(delay_rva)
        while True:
            descriptor = struct.unpack_from("<8I", data, position)
            if descriptor[1] == 0:
                break
            names.add(name_at(descriptor[1]))
            position += 32
    return names, subsystem, machine


class Package:
    """A relocatable package folder, user data and fixture game under one Unicode-named temp folder."""

    def __init__(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="eawr launcher café 日本語 ")
        self.root = pathlib.Path(self.temp.name).resolve()
        self.package = self.root / "EAWR café package"
        (self.package / "godot").mkdir(parents=True)
        (self.package / "project").mkdir()
        shutil.copy2(LAUNCHER, self.package / "EAWR.exe")
        shutil.copy2(FAKE_GODOT, self.package / "godot" / GODOT_NAME)
        (self.package / "project" / "project.godot").write_text("config_version=5\n", encoding="utf-8")
        # runtime.json names the packaged engine; without a matching hash the launcher flags the engine as unverified.
        engine_sha = hashlib.sha256((self.package / "godot" / GODOT_NAME).read_bytes()).hexdigest()
        (self.package / "runtime.json").write_text(
            json.dumps({"schema": "eawr-player-runtime/1", "godot_sha256": engine_sha}), encoding="utf-8")
        self.game = self.root / "Games" / "Star Wars 日本 café"
        (self.game / "GameData" / "Data").mkdir(parents=True)
        (self.game / "corruption" / "Data").mkdir(parents=True)
        (self.game / "corruption" / "StarWarsG.exe").write_bytes(FAKE_EXE)
        self.user_data = self.root / "user data ü"
        self.appdata = self.root / "Godot profile ü"
        self.local = self.root / "Local ü"
        self.viewer_data = self.appdata / "Godot" / "app_userdata" / "EAWR Viewer"
        self.record = self.root / "record.json"

    def run(self, *arguments: str, env: dict | None = None) -> subprocess.CompletedProcess:
        environment = os.environ.copy()
        for name in ("EAWR_EAW_GAME_ROOT", "EAWR_GODOT_EXECUTABLE"):
            environment.pop(name, None)
        environment["EAWR_FAKE_GODOT_RECORD"] = str(self.record)
        environment["APPDATA"], environment["LOCALAPPDATA"] = str(self.appdata), str(self.local)
        environment.update(env or {})
        self.record.unlink(missing_ok=True)
        return subprocess.run([str(self.package / "EAWR.exe"), "--user-data", str(self.user_data), "--no-dialogs", *arguments],
                              stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=environment,
                              timeout=TIMEOUT)

    def recorded(self) -> dict:
        return json.loads(self.record.read_text(encoding="utf-8"))

    def launcher_log(self) -> str:
        return (self.user_data / "launcher" / "launcher.log").read_text(encoding="utf-8")

    def close(self) -> None:
        self.temp.cleanup()


class LauncherSmoke(unittest.TestCase):
    def setUp(self) -> None:
        self.package = Package()
        self.addCleanup(self.package.close)

    def test_self_check_keeps_player_data_empty(self):
        p = self.package
        p.user_data.mkdir()
        p.appdata.mkdir()
        (p.package / "launcher").mkdir()
        (p.package / "launcher" / "project.godot").write_text("config_version=5\n", encoding="utf-8")
        result = p.run("--mods", "--eawr-self-check", env={"XDG_DATA_HOME": str(p.appdata)})
        self.assertEqual(result.returncode, 0, result.stderr.decode("utf-8", "replace"))
        self.assertEqual(list(p.user_data.iterdir()), [])
        self.assertEqual(list(p.appdata.iterdir()), [])
        record = p.recorded()
        self.assertNotEqual(pathlib.Path(record["appdata"]), p.appdata)
        self.assertIn("--log-file", record["argv"])
        self.assertFalse(pathlib.Path(record["appdata"]).exists(), "temporary user directory was removed")

    def test_first_run_starts_godot_hidden_with_the_front_end_arguments(self):
        p = self.package
        result = p.run("--game-root", str(p.game / "corruption"), "--godot-quit-after", "7", "--", "--eawr-audio", "off")
        self.assertEqual(result.returncode, 0, result.stderr.decode("utf-8", "replace"))
        self.assertEqual(result.stdout, b"")
        record = p.recorded()
        self.assertFalse(record["console_window"], "Godot was started with a console window")
        self.assertEqual(pathlib.Path(record["cwd"]).resolve(), p.package)
        argv = record["argv"]
        # The game runs from the one engine copy per user: the same bytes, at a path that no update changes.
        engine = p.local / "EaW Revised" / "engine" / "EAWR Engine.exe"
        self.assertEqual(pathlib.Path(argv[0]), engine)
        self.assertEqual(engine.read_bytes(), (p.package / "godot" / GODOT_NAME).read_bytes())
        self.assertEqual(pathlib.Path(argv[argv.index("--path") + 1]), p.package / "project")
        self.assertEqual(argv[argv.index("--quit-after") + 1], "7")
        separator = argv.index("--")
        self.assertLess(argv.index("--quit-after"), separator)
        self.assertEqual(pathlib.Path(argv[argv.index("--eawr-game-root") + 1]).resolve(), p.game)
        self.assertNotIn("--eawr-font-cache", argv, "the viewer extracts the fonts itself")
        self.assertIn("--eawr-front-end", argv[separator:])
        self.assertEqual(pathlib.Path(argv[argv.index("--eawr-report") + 1]), p.user_data / "launcher" / "front-end-report.json")
        self.assertEqual(argv[-2:], ["--eawr-audio", "off"])
        self.assertFalse(any("console" in part.casefold() for part in argv))
        self.assertFalse(any(part == "--eawr-settings-file" for part in argv), "settings belong in user data")
        self.assertNotIn("--eawr-engine-unverified", argv, "the packaged engine matches runtime.json")
        self.assertFalse((p.user_data / "launcher" / "launcher.json").exists(), "an explicit --game-root is not the player's choice")
        # Nothing but user data was written: not the package, not the game.
        self.assertEqual(sorted(entry.name for entry in p.package.iterdir()), ["EAWR.exe", "godot", "project", "runtime.json"])
        self.assertEqual(sorted(entry.name for entry in p.game.iterdir()), ["GameData", "corruption"])

    def test_saved_choice_and_environment_override(self):
        p = self.package
        # The picker / Browse result is what gets saved (launcher_tests covers writing it); here it is written the way
        # launcher_state.cpp does, to prove a run without --game-root revalidates and uses it.
        state = p.user_data / "launcher" / "launcher.json"
        state.parent.mkdir(parents=True, exist_ok=True)
        state.write_text(json.dumps({"schema": "eawr-launcher/1", "game_root": str(p.game)}), encoding="utf-8")
        self.assertEqual(p.run().returncode, 0)
        self.assertEqual(pathlib.Path(p.recorded()["argv"][p.recorded()["argv"].index("--eawr-game-root") + 1]).resolve(), p.game)
        # The saved folder disappears; the environment variable names the new place and wins. (The
        # search of the real Steam/GOG registry is covered by launcher_tests with fixture data.)
        moved = p.root / "Moved game é"
        shutil.move(str(p.game), str(moved))
        self.assertEqual(p.run(env={"EAWR_EAW_GAME_ROOT": str(moved)}).returncode, 0)
        argv = p.recorded()["argv"]
        self.assertEqual(pathlib.Path(argv[argv.index("--eawr-game-root") + 1]).resolve(), moved)
        # A one-off override never replaces the saved choice.
        saved = json.loads(state.read_text(encoding="utf-8"))
        self.assertEqual(pathlib.Path(saved["game_root"]), p.game)

    def test_readable_errors_name_the_problem_and_the_log(self):
        p = self.package
        missing = p.run("--game-root", str(p.root / "no such 日本 folder"))
        self.assertEqual(missing.returncode, 2)
        self.assertFalse(p.record.exists())
        text = missing.stderr.decode("utf-8")
        self.assertIn("no such 日本 folder", text)
        self.assertIn("is not a folder", text)
        self.assertIn(str(p.user_data / "launcher" / "launcher.log"), text)
        self.assertIn("no such", p.launcher_log())

        base_only = p.root / "base only"
        (base_only / "GameData" / "Data").mkdir(parents=True)
        self.assertIn("Forces of Corruption", p.run("--game-root", str(base_only)).stderr.decode("utf-8"))

        # A missing Godot runtime: re-extract hint, no launch.
        runtime = p.package / "godot" / GODOT_NAME
        runtime.rename(p.root / "hidden.exe")
        result = p.run("--game-root", str(p.game))
        self.assertEqual(result.returncode, 2)
        self.assertIn("Godot runtime", result.stderr.decode("utf-8"))
        (p.root / "hidden.exe").rename(runtime)

        # A project folder that is not there: re-extract hint, no launch.
        (p.package / "project" / "project.godot").unlink()
        result = p.run("--game-root", str(p.game))
        self.assertEqual(result.returncode, 2)
        self.assertIn("project folder", result.stderr.decode("utf-8"))
        self.assertFalse(p.record.exists())

    def test_godot_exiting_early_is_reported_with_its_own_explanation(self):
        p = self.package
        result = p.run("--game-root", str(p.game), env={"EAWR_FAKE_GODOT_EXIT": "3",
                                                         "EAWR_FAKE_GODOT_FAILURE": "Cannot read Config.meg ü."})
        self.assertEqual(result.returncode, 3)
        text = result.stderr.decode("utf-8")
        self.assertIn("Cannot read Config.meg ü.", text)
        self.assertIn("godot.log", text)
        self.assertIn("exited with code 3", p.launcher_log())
        # Without the viewer's own message the exit code is shown.
        plain = p.run("--game-root", str(p.game), env={"EAWR_FAKE_GODOT_EXIT": "9"})
        self.assertEqual(plain.returncode, 9)
        self.assertIn("exit code 9", plain.stderr.decode("utf-8"))
        # A crash code is explained in words.
        crash = p.run("--game-root", str(p.game), env={"EAWR_FAKE_GODOT_EXIT": "-1073741819"})
        self.assertEqual(crash.returncode, 3221225477)
        text = crash.stderr.decode("utf-8")
        self.assertIn("exit code 3221225477", text)
        self.assertIn("0xC0000005 (access violation): the game crashed", text)
        self.assertIn("What to send us", text)

    def test_instance_two_has_its_own_state_appdata_and_flags(self):
        p = self.package
        p.viewer_data.mkdir(parents=True)
        (p.viewer_data / "eawr-settings.cfg").write_text("eawr-settings 1\nvideo.windowed=0\n", encoding="utf-8")
        (p.viewer_data / "eawr-profile.cfg").write_text("eawr-profile 1\nplayer.name=Dee\n", encoding="utf-8")
        # Instance 1's request files must survive an instance 2 start untouched.
        (p.user_data / "launcher").mkdir(parents=True)
        (p.user_data / "launcher" / "next-action.json").write_text('{"action":"launch-profile","profile":"one"}', encoding="utf-8")
        result = p.run("--game-root", str(p.game), "--instance", "2")
        self.assertEqual(result.returncode, 0, result.stderr.decode("utf-8", "replace"))
        record = p.recorded()
        inst = p.user_data / "instances" / "2"
        self.assertEqual(pathlib.Path(record["appdata"]), inst / "appdata")
        self.assertEqual(record["path"], os.environ.get("PATH", ""), "all other variables are inherited unchanged")
        argv = record["argv"]
        self.assertEqual(pathlib.Path(argv[argv.index("--eawr-save-dir") + 1]), p.viewer_data / "saves")
        self.assertEqual(pathlib.Path(argv[argv.index("--eawr-font-cache") + 1]), p.viewer_data / "fonts")
        self.assertEqual(pathlib.Path(argv[argv.index("--eawr-shader-store") + 1]), p.viewer_data)
        self.assertEqual(argv[argv.index("--eawr-lan-game-port") + 1], "47626")
        self.assertEqual(pathlib.Path(argv[argv.index("--eawr-report") + 1]), inst / "launcher" / "front-end-report.json")
        copied = inst / "appdata" / "Godot" / "app_userdata" / "EAWR Viewer"
        self.assertIn("video.windowed=1", (copied / "eawr-settings.cfg").read_text(encoding="utf-8"))
        self.assertIn("player.network_name=Dee #2", (copied / "eawr-profile.cfg").read_text(encoding="utf-8"))
        self.assertEqual(sorted(entry.name for entry in copied.iterdir()), ["eawr-profile.cfg", "eawr-settings.cfg"])
        self.assertEqual(json.loads((inst / "launcher" / "launch-result.json").read_text(encoding="utf-8"))["status"], "finished")
        self.assertFalse((inst / ".claim").exists(), "the slot is released at exit")
        self.assertFalse((inst / "launcher" / "game-running.json").exists())
        self.assertEqual((p.user_data / "launcher" / "next-action.json").read_text(encoding="utf-8"), '{"action":"launch-profile","profile":"one"}')
        self.assertFalse((p.user_data / "launcher" / "game-running.json").exists())
        # The first instance is unchanged: no instance flags, the inherited APPDATA.
        self.assertEqual(p.run("--game-root", str(p.game), "--instance", "1").returncode, 0)
        record = p.recorded()
        self.assertEqual(pathlib.Path(record["appdata"]), p.appdata)
        self.assertNotIn("--eawr-lan-game-port", record["argv"])
        self.assertNotIn("--eawr-save-dir", record["argv"])
        for bad in ("0", "-3", "abc", "99"):
            self.assertEqual(p.run("--game-root", str(p.game), "--instance", bad).returncode, 2, bad)

    def start(self, *arguments: str, record: str, sleep_ms: int) -> subprocess.Popen:
        p = self.package
        environment = os.environ.copy()
        environment.update({"EAWR_FAKE_GODOT_RECORD": str(p.root / record), "APPDATA": str(p.appdata), "LOCALAPPDATA": str(p.local),
                            "EAWR_FAKE_GODOT_SLEEP_MS": str(sleep_ms)})
        return subprocess.Popen([str(p.package / "EAWR.exe"), "--user-data", str(p.user_data), "--no-dialogs",
                                 "--game-root", str(p.game), *arguments], stdin=subprocess.DEVNULL,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=environment)

    def test_two_launchers_started_together_take_different_instances(self):
        p = self.package
        p.viewer_data.mkdir(parents=True)
        launchers = [self.start("--instance", "auto", record=f"record{index}.json", sleep_ms=2500) for index in range(3)]
        try:
            for launcher in launchers:
                _, stderr = launcher.communicate(timeout=TIMEOUT)
                self.assertEqual(launcher.returncode, 0, stderr.decode("utf-8", "replace"))
        finally:
            for launcher in launchers:
                if launcher.poll() is None:
                    launcher.kill()   # only the processes this test started
        ids = sorted(entry.name for entry in (p.user_data / "instances").iterdir())
        self.assertEqual(ids, ["2", "3", "4"])
        for instance in (2, 3, 4):
            result = json.loads((p.user_data / "instances" / str(instance) / "launcher" / "launch-result.json").read_text(encoding="utf-8"))
            self.assertEqual(result["instance"], instance)
            self.assertFalse((p.user_data / "instances" / str(instance) / ".claim").exists())
        records = [json.loads((p.root / f"record{index}.json").read_text(encoding="utf-8")) for index in range(3)]
        self.assertEqual(sorted(r["argv"][r["argv"].index("--eawr-lan-game-port") + 1] for r in records), ["47626", "47628", "47630"])
        self.assertEqual(len({r["appdata"] for r in records}), 3)

    def test_auto_instance_reuses_a_stale_slot_and_says_so(self):
        p = self.package
        p.viewer_data.mkdir(parents=True)
        inst = p.user_data / "instances" / "2"
        inst.mkdir(parents=True)
        (inst / ".claim").write_text('{"pid":4000000000}\n', encoding="utf-8")   # no such process
        result = p.run("--game-root", str(p.game), "--instance", "auto")
        self.assertEqual(result.returncode, 0, result.stderr.decode("utf-8", "replace"))
        self.assertEqual(pathlib.Path(p.recorded()["appdata"]), inst / "appdata")
        log = (inst / "launcher" / "launcher.log").read_text(encoding="utf-8")
        self.assertEqual(log.count("reused a stale slot claim"), 1, log)
        self.assertFalse((inst / ".claim").exists())
        self.assertFalse(list(inst.glob(".claim*")), "no lock or temporary file is left behind")

    def test_a_killed_instance_leaves_a_stale_slot_that_the_next_start_reuses(self):
        p = self.package
        p.viewer_data.mkdir(parents=True)
        launcher = self.start("--instance", "2", record="killed.json", sleep_ms=60000)
        inst = p.user_data / "instances" / "2"
        running = inst / "launcher" / "game-running.json"
        game_pid = None
        try:
            import time
            deadline = time.time() + 60
            while time.time() < deadline and not running.exists():
                time.sleep(0.1)
            self.assertTrue(running.exists(), "the instance never published its running state")
            state = json.loads(running.read_text(encoding="utf-8"))
            game_pid = state["pid"]
            self.assertEqual(state["instance"], 2)
            self.assertEqual(state["host_port"], 47626)
            # A second start of the same slot while it is live is refused, and changes nothing.
            refused = p.run("--game-root", str(p.game), "--instance", "2")
            self.assertEqual(refused.returncode, 2)
            self.assertIn("already running", refused.stderr.decode("utf-8"))
            self.assertTrue(running.exists() and (inst / ".claim").exists())
        finally:
            launcher.kill()   # the EAWR.exe this test started
            launcher.wait(timeout=30)
            if game_pid:
                # The fake game it started (read from its own state file); it is a leaf process.
                try:
                    os.kill(game_pid, signal.SIGTERM)   # TerminateProcess on Windows
                except OSError:
                    pass
                time.sleep(1)
        self.assertTrue((inst / ".claim").exists() and running.exists(), "a killed launcher cannot clean up")
        again = p.run("--game-root", str(p.game), "--instance", "2")
        self.assertEqual(again.returncode, 0, again.stderr.decode("utf-8", "replace"))
        log = (inst / "launcher" / "launcher.log").read_text(encoding="utf-8")
        self.assertIn("reused a stale slot claim", log)
        self.assertIn("removed stale game-running state", log)
        self.assertFalse((inst / ".claim").exists())

    def test_unknown_build_flag_is_passed_to_the_viewer(self):
        p = self.package
        self.assertEqual(p.run("--game-root", str(p.game)).returncode, 0)
        self.assertNotIn("--eawr-allow-unknown-build", p.recorded()["argv"])
        self.assertEqual(p.run("--game-root", str(p.game), "--allow-unknown-build").returncode, 0)
        self.assertIn("--eawr-allow-unknown-build", p.recorded()["argv"])

    def test_old_render_thread_options_start_the_game_and_reach_no_engine(self):
        # The Safe render thread is gone (#5255); an old shortcut, saved key or both still start the game.
        p = self.package
        p.viewer_data.mkdir(parents=True, exist_ok=True)
        (p.viewer_data / "eawr-settings.cfg").write_text("eawr-settings 1\nvideo.render_thread=1\n", encoding="utf-8")
        for extra in ((), ("--safe-render-thread",), ("--render-thread", "safe"), ("--render-thread", "separate")):
            with self.subTest(extra=extra):
                self.assertEqual(p.run("--game-root", str(p.game), *extra).returncode, 0)
                argv = p.recorded()["argv"]
                self.assertNotIn("--render-thread", argv)
                self.assertNotIn("--safe-render-thread", argv)

    def test_relative_and_empty_settings_overrides_match_the_child_working_directory(self):
        p = self.package
        relative = "relative settings ü.cfg"
        (p.package / relative).write_text("eawr-settings 1\nvideo.depth_prepass=0\n", encoding="utf-8")
        p.viewer_data.mkdir(parents=True)
        (p.viewer_data / "eawr-settings.cfg").write_text("eawr-settings 1\nvideo.depth_prepass=1\n", encoding="utf-8")
        self.assertNotEqual(pathlib.Path.cwd(), p.package)
        for extra, off in ((("--eawr-settings-file", relative), True),
                           (("--eawr-settings-file", relative, "--eawr-settings-file", ""), False)):
            with self.subTest(extra=extra):
                self.assertEqual(p.run("--game-root", str(p.game), "--", *extra).returncode, 0)
                argv = p.recorded()["argv"]
                self.assertEqual("--eawr-depth-prepass" in argv, off)
                self.assertEqual(argv[argv.index("--eawr-settings-file") + 1], relative)

    def test_explicit_godot_path_is_used(self):
        p = self.package
        other = p.root / "my godot é" / "Godot_v4.7.2-stable_win64.exe"
        other.parent.mkdir()
        shutil.copy2(FAKE_GODOT, other)
        (p.package / "godot" / GODOT_NAME).unlink()
        self.assertEqual(p.run("--game-root", str(p.game), "--godot", str(other)).returncode, 0)
        self.assertEqual(pathlib.Path(p.recorded()["argv"][0]), other)


class ExecutableProperties(unittest.TestCase):
    def test_gui_subsystem_and_system_dlls_only(self):
        imports, subsystem, _ = read_imports(pathlib.Path(LAUNCHER))
        self.assertEqual(subsystem, 2, "EAWR.exe must be a GUI-subsystem program (no console window)")
        self.assertTrue(imports, "no imports found: the parser is broken")
        self.assertFalse([name for name in imports if name.startswith(FORBIDDEN_PREFIXES)],
                         f"imports a C++ runtime DLL: {sorted(imports)}")
        self.assertFalse(imports - ALLOWED_IMPORTS, f"unexpected DLL dependencies: {sorted(imports - ALLOWED_IMPORTS)}")

    def test_the_start_needs_kernel32_only(self):
        # The helper role runs before anything of the launcher and must not bring its window libraries along.
        self.assertEqual(read_imports(pathlib.Path(LAUNCHER), late=False)[0], {"kernel32.dll"})

    def test_a_start_with_a_sign_of_the_helper_role_never_becomes_the_launcher(self):
        right = ["--eawr-helper", "2", "shader", "0", "0", "0", "C:\\none"]
        with tempfile.TemporaryDirectory(prefix="eawr helper role ") as temp:
            folder = pathlib.Path(temp)
            cases = [(right, False, 2), ([], True, 2), (["--mods"], True, 2), (["--mods", *right], True, 2), (right[:-1], True, 2),
                     ([*right, "--mods"], True, 2), (["--help", "--eawr-helper"], False, 2),
                     (right, True, 3),  # the exact form: the role itself ends, because these are no handles
                     ([*right[:2], "film", *right[3:]], True, 3), (["--eawr-helper", "1", *right[2:]], True, 2)]
            for arguments, marked, code in cases:
                with self.subTest(arguments=arguments, marked=marked):
                    environment = {**os.environ, "APPDATA": str(folder / "appdata"), "LOCALAPPDATA": str(folder / "local")}
                    environment.pop("EAWR_HELPER_ROLE", None)
                    if marked:
                        environment["EAWR_HELPER_ROLE"] = "1"
                    # A launcher that opened would wait in a dialog and run into the time limit.
                    done = subprocess.run([str(LAUNCHER), *arguments], cwd=folder, env=environment, capture_output=True, timeout=60)
                    self.assertEqual((done.returncode, done.stdout, done.stderr), (code, b"", b""))
            self.assertEqual(list(folder.iterdir()), [], "nothing is written")

    def test_manifest_never_elevates_and_enables_common_controls(self):
        data = pathlib.Path(LAUNCHER).read_bytes()
        self.assertIn(b'level="asInvoker"', data)
        self.assertNotIn(b"requireAdministrator", data)
        self.assertNotIn(b"highestAvailable", data)
        self.assertIn(b"Microsoft.Windows.Common-Controls", data)
        self.assertIn("Empire at War Revised launcher".encode("utf-16-le"), data)   # VERSIONINFO

    def test_project_name_is_the_godot_user_folder(self):
        # launcher_state.cpp builds %APPDATA%\Godot\app_userdata\EAWR Viewer from this name.
        text = pathlib.Path(PROJECT_GODOT).read_text(encoding="utf-8")
        self.assertIn('config/name="EAWR Viewer"', text)
        self.assertNotIn("use_custom_user_dir", text)


def main() -> int:
    global LAUNCHER, FAKE_GODOT, PROJECT_GODOT
    if len(sys.argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    LAUNCHER, FAKE_GODOT, PROJECT_GODOT = (pathlib.Path(value).resolve() for value in sys.argv[1:4])
    for path in (LAUNCHER, FAKE_GODOT, PROJECT_GODOT):
        if not path.is_file():
            print(f"launcher_smoke: {path} does not exist", file=sys.stderr)
            return 2
    suite = unittest.defaultTestLoader.loadTestsFromModule(sys.modules[__name__])
    return 0 if unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
