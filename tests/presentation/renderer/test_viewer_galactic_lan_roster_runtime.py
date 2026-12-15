"""Exercise the mapped player list key on a GPU viewer: the Players list on the command-bar route (the shipped
RevisedMpRoster.xml mounted as a Revised layer; EAWR_MP_ROSTER_LAYOUT_FILE names another file to try)."""
import hashlib
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
CAMPAIGN = "Sandbox_Equal_Footing_Underworld"
MOD_CAMPAIGN = "GC_Mini_Web_Way_Imperial"  # a campaign of the Remake mod (Data/XML/Campaigns_Imperial_Web_Way_2Lite.xml)
WIDTH, HEIGHT = 1280, 720
BUTTON = "GalacticLanRosterButton"
PANEL = "EawrMpRoster"
LAYOUT_FILE = os.environ.get("EAWR_MP_ROSTER_LAYOUT_FILE")


def driver(steps, out_dir, quit_at):
    """steps: (seconds, action, arg). Actions: shot (png name), player_key, state (file name)."""
    flags = "".join("var done_%d = false\n" % i for i in range(len(steps)))
    body = []
    for i, (at, action, arg) in enumerate(steps):
        head = "    if elapsed > %s and not done_%d:\n        done_%d = true\n" % (at, i, i)
        if action == "shot":
            body.append(head + '        root.get_texture().get_image().save_png("%s/%s")\n' % (out_dir, arg))
        elif action == "size":
            body.append(head + ('        var file = FileAccess.open("%s/%s", FileAccess.WRITE)\n'
                                '        file.store_string(str(root.size) + " window:" + str(DisplayServer.window_get_size()))\n'
                                '        file.close()\n') % (out_dir, arg))
        elif action == "player_key":
            body.append(head + ('        for pressed in [true, false]:\n'
                                '            var event = InputEventKey.new()\n'
                                '            event.keycode = KEY_%s\n'
                                '            event.physical_keycode = KEY_%s\n'
                                '            event.pressed = pressed\n'
                                '            Input.parse_input_event(event)\n') % (arg or 'P', arg or 'P'))
        elif action == "state":
            body.append(head + ('        var file = FileAccess.open("%s/%s", FileAccess.WRITE)\n'
                                '        var button = root.find_child("%s", true, false)\n'
                                '        var panel = root.find_child("%s", true, false)\n'
                                '        var shown = panel != null and panel.is_visible_in_tree()\n'
                                '        file.store_string(("button:" + ("yes" if button != null else "no")\n'
                                '            + (" disabled:" + ("yes" if button.disabled else "no") if button != null else "")\n'
                                '            + " panel:" + ("yes" if shown else "no")))\n'
                                '        file.close()\n') % (out_dir, arg, BUTTON, PANEL))
        elif action == "icon":
            body.append(head + ('        var file = FileAccess.open("%s/%s", FileAccess.WRITE)\n'
                                '        var icon = root.find_child("*EawrMpRosterFactionIcon*", true, false)\n'
                                '        file.store_string("yes" if icon != null and icon.is_visible_in_tree() else "no")\n'
                                '        file.close()\n') % (out_dir, arg))
    return '''extends SceneTree
var elapsed = 0.0
%s
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(delta):
    elapsed += delta
%s
    if elapsed > %s:
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''' % (flags, "".join(body), quit_at)


@unittest.skipUnless(RUNTIME and GAME_ROOT and os.environ.get("EAWR_GODOT_EXECUTABLE"), "requires the GPU route and installed FoC data")
class GalacticLanRosterRuntime(unittest.TestCase):
    def run_viewer(self, steps, quit_at, extra, sheet=None, bindings="", size=(WIDTH, HEIGHT), campaign=CAMPAIGN, layer=True):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-lan-roster-"))
        script = directory / "driver.gd"
        script.write_text(driver(steps, directory.as_posix(), quit_at), encoding="utf-8")
        settings = directory / "settings.txt"
        # The list is drawn from the layered definition (the command-bar route): the shipped file is mounted as a Revised layer.
        mounted = ""
        if layer:
            layer_xml = directory / "revised" / "Data" / "XML"
            layer_xml.mkdir(parents=True)
            shutil.copyfile(pathlib.Path(LAYOUT_FILE) if LAYOUT_FILE else ROOT / "tools/revised_build_tray/RevisedMpRoster.xml",
                            layer_xml / "RevisedMpRoster.xml")
            mounted = "revised_layer_enabled=1\nrevised_layer_path=" + (directory / "revised").as_posix() + "\n"
        settings.write_text("eawr-settings 1\n" + mounted + bindings, encoding="utf-8")
        command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "%dx%d" % size, "--path",
                   str(ROOT / "apps/viewer/project"), "--script", str(script), "--",
                   "--eawr-galactic", campaign, "--eawr-game-root", GAME_ROOT, "--eawr-report", str(directory / "report.json"),
                   "--eawr-settings-file", str(settings), "--eawr-galactic-paused", "no", "--eawr-galactic-dismiss-story", "yes", *extra]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        log = result.stdout + result.stderr
        (directory / "viewer.log").write_text(log, encoding="utf-8")
        self.assertEqual(result.returncode, 0, log)
        # The engine prints unrelated renderer errors on some hosts; this case fails on a script error or a roster error only.
        self.assertNotIn("SCRIPT ERROR", log)
        self.assertNotIn("EawrMpRoster", " ".join(line for line in log.splitlines() if "ERROR" in line))
        # The eye sheet: the rig copies back what a run leaves under out/ (EAWR_EYE_OUT names another folder).
        target = pathlib.Path(os.environ.get("EAWR_EYE_OUT") or ROOT / "out" / "eye-8803")
        target.mkdir(parents=True, exist_ok=True)
        for picture in directory.glob("*.png"):
            shutil.copyfile(picture, target / ((sheet + "-" if sheet else "") + picture.name))
        shutil.copyfile(directory / "viewer.log", target / ((sheet + "-" if sheet else "") + "viewer.log"))
        return directory, log

    @staticmethod
    def sha(directory, name):
        return hashlib.sha256((directory / name).read_bytes()).hexdigest()

    def test_player_key_opens_and_closes_the_list(self):
        steps = [(15.0, "shot", "closed.png"), (15.2, "state", "closed.txt"),
                 (16.0, "player_key", ""), (18.0, "shot", "open.png"), (18.2, "state", "open.txt"),
                 (19.0, "player_key", ""), (21.0, "state", "closed-again.txt")]
        directory, log = self.run_viewer(steps, 23.0, ("--eawr-galactic-roster-fixture", "8"), "fixture8")
        self.assertEqual((directory / "closed.txt").read_text(), "button:no panel:no")
        self.assertEqual((directory / "open.txt").read_text(), "button:no panel:yes")
        self.assertEqual((directory / "closed-again.txt").read_text(), "button:no panel:no")
        self.assertNotEqual(self.sha(directory, "closed.png"), self.sha(directory, "open.png"))
        self.assertEqual(re.findall(r"EAWR galactic roster: (open|closed) rows=8", log), ["closed", "open", "closed"])

    def test_a_skin_without_the_definition_has_no_list(self):
        # No RevisedMpRoster.xml in any layer: no list, the key does nothing (the same rule as the skirmish roster).
        steps = [(15.0, "player_key", ""), (17.0, "state", "open.txt")]
        directory, log = self.run_viewer(steps, 19.0, ("--eawr-galactic-roster-fixture", "8"), layer=False)
        self.assertEqual((directory / "open.txt").read_text(), "button:no panel:no")
        self.assertNotIn("EAWR galactic roster: open", log)

    def test_rebound_and_unbound_key(self):
        fixture = ("--eawr-galactic-roster-fixture", "8")
        steps = [(15.0, "player_key", "P"), (17.0, "state", "p.txt"),
                 (18.0, "player_key", "F9"), (20.0, "state", "f9.txt")]
        directory, _ = self.run_viewer(steps, 22.0, fixture, bindings="key.TOGGLE_PLAYER_LIST=F9\n")
        self.assertEqual((directory / "p.txt").read_text(), "button:no panel:no")
        self.assertEqual((directory / "f9.txt").read_text(), "button:no panel:yes")
        directory, _ = self.run_viewer(steps, 22.0, fixture, bindings="key.TOGGLE_PLAYER_LIST=none\n")
        self.assertEqual((directory / "p.txt").read_text(), "button:no panel:no")
        self.assertEqual((directory / "f9.txt").read_text(), "button:no panel:no")

    def test_key_does_nothing_after_match_or_without_match(self):
        steps = [(15.0, "player_key", ""), (17.0, "state", "after.txt")]
        for extra in (("--eawr-galactic-roster-fixture", "8", "--eawr-galactic-roster-ended"), ()):
            directory, log = self.run_viewer(steps, 19.0, extra)
            self.assertEqual((directory / "after.txt").read_text(), "button:no panel:no")
            self.assertNotIn("EAWR galactic roster: open", log)

    def test_grouped_list_pictures(self):
        """Owner 12-03: co-op players of one faction share one faction line. Pictures of the owner's list and a three-faction
        list at 16:9 (1600x900) and 21:9 (1680x720), stock and (when EAWR_REMAKE_MOD_ROOT names it) the Remake mod, for the eye sheet."""
        arms = [("stock", (), CAMPAIGN)]
        remake = os.environ.get("EAWR_REMAKE_MOD_ROOT")
        if remake and pathlib.Path(remake).is_dir():
            # The Remake mod brings its own campaigns (it has no Sandbox_* entry): the mod arm opens one of them.
            arms.append(("mod", ("--eawr-mod-root", remake), MOD_CAMPAIGN))
        for arm, mod, campaign in arms:
            for fixture, rows in (("two", 2), ("coop", 4), ("eight", 8)):
                for size in ((1600, 900), (1680, 720)):
                    with self.subTest(arm=arm, fixture=fixture, size=size):
                        steps = [(15.0, "player_key", ""), (18.0, "size", "client.txt"), (18.1, "icon", "icon.txt"), (18.2, "shot", "list.png")]
                        sheet = "%s-%s-%dx%d" % (arm, fixture, *size)
                        fixture_args = {"two": ("--eawr-galactic-roster-fixture", "2"), "eight": ("--eawr-galactic-roster-fixture", "8"),
                                        "coop": ("--eawr-galactic-roster-fixture-set", "coop")}[fixture]
                        directory, log = self.run_viewer(steps, 20.0, (*fixture_args, *mod), sheet, size=size, campaign=campaign)
                        self.assertIn("rows=%d" % rows, " ".join(re.findall(r"EAWR galactic roster: open rows=\d+", log)))
                        self.assertEqual((directory / "icon.txt").read_text(), "yes")
                        print("client size", sheet, (directory / "client.txt").read_text())


if __name__ == "__main__":
    unittest.main(verbosity=2)
