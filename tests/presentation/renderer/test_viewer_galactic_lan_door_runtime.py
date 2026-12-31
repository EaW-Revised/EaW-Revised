"""Hot join C5: what the host, a player who stays and the new person see, drawn by the viewer's door fixture on a campaign map
without a match (pictures for the eye check; the texts themselves are net_galactic_lan_hud_contracts)."""
import pathlib
import shutil
import subprocess
import unittest

from tests.presentation.renderer import test_lan_lobby as lobby
from tests.presentation.renderer import test_viewer_galactic_lan_roster_runtime as roster

SIZE = (1920, 1080)
# fixture value -> the control that must be on screen
VIEWS = {"host": "GalacticLanDoorPanel", "host-progress": "GalacticLanNotice", "host-battle": "GalacticLanEntryRefuse1",
         "stayer": "GalacticLanNotice", "newcomer": "GalacticLanRejoinPanel"}
# The host's option is offered for an online room only, and a picture run has no relay: this shows the real control in a LAN room.
SHOW_JOINING = '''extends SceneTree
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(_delta):
    var option = root.find_child("EAWR_GC_JOINING", true, false)
    if option != null:
        option.visible = true
    return false
'''


@unittest.skipUnless(roster.RUNTIME and roster.GAME_ROOT and roster.os.environ.get("EAWR_GODOT_EXECUTABLE"),
                     "requires the GPU route and installed FoC data")
class GalacticLanDoorRuntime(unittest.TestCase):
    def view(self, extra, panel, sheet):
        rig = roster.GalacticLanRosterRuntime()
        shown, roster.PANEL = roster.PANEL, panel
        try:
            steps = [(17.8, "state", "state.txt"), (18.2, "shot", "view.png")]
            directory, _ = rig.run_viewer(steps, 20.0, extra, "hotjoin-" + sheet, size=SIZE)
        finally:
            roster.PANEL = shown
        return (directory / "state.txt").read_text()

    def test_each_person_sees_their_part(self):
        for name, panel in VIEWS.items():
            with self.subTest(view=name):
                self.assertIn("panel:yes", self.view(("--eawr-galactic-door-fixture", name), panel, name))

    def test_nothing_shows_without_the_fixture(self):
        self.assertIn("panel:no", self.view((), "GalacticLanDoorPanel", "before"))

    def test_the_hosts_lobby_option(self):
        rig = lobby.LanLobbyGraphical
        rig.setUpClass()
        self.addCleanup(rig.tearDownClass)
        script = rig.directory / "show-joining.gd"
        script.write_text(SHOW_JOINING, encoding="utf-8")
        target = pathlib.Path(roster.os.environ.get("EAWR_EYE_OUT") or roster.ROOT / "out" / "eye-8803")
        target.mkdir(parents=True, exist_ok=True)
        for name, engine in (("hotjoin-lobby-before", ()), ("hotjoin-lobby-option", ("--script", str(script)))):
            with self.subTest(picture=name):
                steps = ("resize:%dx%d" % SIZE, "sleep:10", "host_options", "host_dropdown:game_type=TEXT_GAME_TYPE_CAMPAIGN",
                         "host:Campaign night", "wait:staging@60", "options:open", "sleep:20", "shot:" + name,
                         "options:cancel", "cancel", "cancel")
                completed = subprocess.run(
                    lobby.command(rig.cache, name, rig.pictures, rig.pictures / (name + "-end.png"), "--eawr-lan-name", "Host",
                                  "--eawr-lan-game-port", "0", *[arg for step in steps for arg in ("--eawr-lan-do", step)],
                                  resolution="%dx%d" % SIZE, engine=engine),
                    cwd=roster.ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False, timeout=600)
                self.assertEqual(completed.returncode, 0, completed.stdout[-3000:])
                shutil.copyfile(rig.pictures / (name + ".png"), target / (name + ".png"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
