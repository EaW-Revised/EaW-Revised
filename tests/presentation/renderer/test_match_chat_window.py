"""The in-game match chat window (#9181, docs/ui/mp-chat-window.md).

The structural half runs everywhere: the wiring the window needs (key routing before the world, the key map row, the
shipped data file with its source tags), and the rules that keep it presentation only (no retail number in code, no pause,
no file written, one hide-interface call site).

The graphical half is opt-in (EAWR_GODOT_VIEWER_RUNTIME_TEST, EAWR_GODOT_EXECUTABLE, EAWR_EAW_GAME_ROOT). It runs the REAL
presenter (`--eawr-match-chat`, ui_gallery_chat.cpp) over a harness hub in two real windows, 16:9 (1600x900) and 21:9
(2560x1080), in the four states of the four-state rule: idle, typing to ALL, typing team-only (Tab through Godot's input
dispatch) and a refused send (the rate cap's notice), plus the spectator's box. The pictures go to
EAWR_MATCH_CHAT_PICTURE_DIR when it is set.
"""

import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/presentation/renderer"))
from viewer_mode_sources import source_text  # noqa: E402

sys.path.insert(0, str(ROOT / "tools/common"))
import eawr_python_helpers as python_helpers  # noqa: E402

TOOL = ROOT / "tools/fonts/extract_eaw_fonts.py"
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
PICTURES = os.environ.get("EAWR_MATCH_CHAT_PICTURE_DIR")
WINDOWS = {"16x9": "1600x900", "21x9": "2560x1080"}
CHAT_SOURCES = (
    "apps/viewer/src/match_chat_overlay.cpp",
    "src/presentation/ui/match_chat_window.cpp",
    "src/platform/net/lan_match_chat.cpp",
    "src/net/match_chat_hub.cpp",
)


def code_of(path):
    """The source without its // comments, so a rule about code is not tripped by a sentence that names what it forbids."""
    return re.sub(r"//[^\n]*", "", source_text(path))


class MatchChatStructure(unittest.TestCase):
    def test_the_host_offers_every_key_to_the_chat_before_the_world(self):
        host = source_text("apps/viewer/src/viewer_host_camera_setup.cpp")
        console = host.index("console_toggle_pressed(event)")
        chat = host.index("EawrMatchChat::active()")
        world = host.index("sync_modal_holds();")
        self.assertLess(console, chat, "the console key is checked first: a key typed in the box is text, never the console")
        self.assertLess(chat, world, "the chat takes its keys before any consumer")
        overlay = source_text("apps/viewer/src/match_chat_overlay.cpp")
        self.assertIn('effective_key(settings != nullptr ? *settings : defaults, "INITIATE_CHAT")', overlay,
                      "Enter is the key map's INITIATE_CHAT binding, not a literal")
        self.assertIn("focus.text_focus || focus.modal_open", overlay, "never opens over another text box or a modal dialog")

    def test_both_match_modes_start_the_window_and_one_window_serves_every_view(self):
        self.assertIn("EawrMatchChat::ensure(state.filesystem", source_text("apps/viewer/src/map_mode_ready.cpp"))
        self.assertIn("EawrMatchChat::ensure(filesystem", source_text("apps/viewer/src/galactic/galactic_mode.cpp"))
        self.assertIn("match_chat_overlay.cpp", source_text("apps/viewer/src/sources.cmake"))

    def test_the_skirmish_window_gets_the_mounted_content_not_an_empty_filesystem(self):
        # Owner 12-03: the call sat in configure_ready_options, before mount_ready_content assigned state.filesystem, so the window
        # of a skirmish LAN/online battle held no content and never built. It belongs after the mount step.
        ready = source_text("apps/viewer/src/map_mode_ready.cpp")
        mount = ready.index("state.mount_ready_content(context.host")
        ensure = [match.start() for match in re.finditer(r"EawrMatchChat::ensure\(state\.filesystem", ready)]
        self.assertEqual(len(ensure), 1, "one start of the skirmish chat window")
        self.assertGreater(ensure[0], mount, "the window is started after the match's content is mounted")
        first_assignment = ready.index("state.filesystem =")
        self.assertGreater(ensure[0], first_assignment, "state.filesystem is assigned before the window takes it")

    def test_the_key_map_row_has_a_consumer(self):
        table = source_text("include/eawr/presentation/ui/key_map_table.inc")
        self.assertIn('"INITIATE_CHAT", "IDC_EDIT_INITIATE_CHAT", 4, 13, 0, "Enter", "", "MPC-01 chat"', table)

    def test_the_shipped_file_carries_the_retail_numbers_with_their_source_tags(self):
        text = source_text("tools/revised_mp_chat/RevisedMpChat.xml")
        for tag in ("WGUI-82", "WGUI-83", "WGUI-151", "WGUI-152", "WGUI-148", "project"):
            self.assertIn(tag, text, tag)
        for number in ("0.01 0.075", "<Font_Name>Arial</Font_Name>", "<Font_Size>9</Font_Size>", "<Wrap_Width>0.8</Wrap_Width>",
                       "<Expiry_Ms>10000</Expiry_Ms>", "<Max_Lines>24</Max_Lines>"):
            self.assertIn(number, text, number)
        self.assertIn("Data/XML/RevisedMpChat.xml", source_text("tools/release/revised-layer-manifest.json"))
        self.assertIn("revised_mp_chat/RevisedMpChat.xml", source_text("tools/install_selection_advisor.py"))

    def test_no_retail_number_is_in_code(self):
        # Retail values come from the data file (the hardcode rule, owner 11-30): none of them is spelled in these sources.
        for path in CHAT_SOURCES:
            text = code_of(path)
            for literal in ("0.075", "10000", "\"Arial\"", "0.8", "WGUI-82"):
                self.assertNotIn(literal, text.replace("0.85F", ""), f"{path}: {literal}")

    def test_chat_is_presentation_only_no_pause_no_file_no_log(self):
        for path in (*CHAT_SOURCES, "include/eawr/net/match_chat_hub.hpp", "include/eawr/presentation/ui/match_chat_window.hpp"):
            text = code_of(path)
            for forbidden in ("PausePayload", "pause_request", "set_pause", "request_pause", "ofstream", "fopen", "<fstream>",
                              "SeatInput", "SealedBatch", "journal.append", "replay"):
                self.assertNotIn(forbidden, text, f"{path}: {forbidden}")

    def test_the_hide_interface_switch_has_one_call_site(self):
        overlay = source_text("apps/viewer/src/match_chat_overlay.cpp")
        self.assertEqual(overlay.count("HIDE-UI-HOOK"), 1)
        header = source_text("apps/viewer/src/match_chat_overlay.hpp")
        self.assertIn("InterfaceSwitch::Subscription interface_follow_", header)
        self.assertIn("chat_.set_interface_hidden(hidden)", header)
        self.assertIn("InterfaceSwitch::instance().hidden()", overlay)
        self.assertIn("InterfaceSwitch::instance().subscribe(follower_)", overlay)
        self.assertIn("if (hidden_ || !resources_", overlay)
        self.assertIn("if (hidden) resources_->edit->release_focus()", overlay)
        self.assertIn("else resources_->edit->grab_focus()", overlay)


def run_state(test, directory, cache, layer, state, label, resolution):
    executable = os.environ.get("EAWR_GODOT_EXECUTABLE")
    test.assertTrue(executable, "EAWR_GODOT_EXECUTABLE must name the pinned Godot binary")
    name = f"match-chat-{state}-{label}"
    report = directory / f"{name}.json"
    capture = directory / f"{name}.png"
    width, height = (int(value) for value in resolution.split("x"))
    driver = directory / f"{name}.gd"
    driver.write_text('extends SceneTree\nvar started = false\nfunc _process(_delta):\n'
                      '    if started: return false\n    started = true\n    root.mode = Window.MODE_WINDOWED\n'
                      f'    root.size = Vector2i({width}, {height})\n'
                      '    var scene = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()\n'
                      '    root.add_child(scene)\n    current_scene = scene\n    return false\n', encoding="utf-8")
    completed = python_helpers.run_viewer(
        [executable, "--resolution", resolution, "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
         "--eawr-ui-gallery", "--eawr-game-root", GAME_ROOT, "--eawr-mod-root", str(layer), "--eawr-font-cache", str(cache),
         "--eawr-match-chat", state, "--eawr-report", str(report), "--eawr-capture", str(capture)],
        cwd=ROOT, timeout=300)
    test.assertTrue(report.is_file(), completed.stdout)
    result = python_helpers.read_json(report)
    test.assertEqual(completed.returncode, 0, result.get("failure") or completed.stdout)
    test.assertEqual(result["status"], "captured", result.get("failure"))
    test.assertEqual(result["viewport"]["width"], width, result["viewport"])
    test.assertTrue(height - 40 <= result["viewport"]["height"] <= height, result["viewport"])
    test.assertNotIn("ERROR:", completed.stdout)
    if PICTURES:
        pathlib.Path(PICTURES).mkdir(parents=True, exist_ok=True)
        shutil.copyfile(capture, pathlib.Path(PICTURES) / capture.name)
    return result


@unittest.skipUnless(RUNTIME and GAME_ROOT,
                     "set EAWR_GODOT_VIEWER_RUNTIME_TEST, EAWR_GODOT_EXECUTABLE and EAWR_EAW_GAME_ROOT")
class MatchChatGraphical(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-match-chat-"))
        cls.cache = pathlib.Path(tempfile.mkdtemp(prefix="eawr-font-cache-"))
        extracted = subprocess.run([sys.executable, str(TOOL), "--game-root", GAME_ROOT, "--out", str(cls.cache),
                                    "--allow-unknown-build", "--json"], capture_output=True, text=True, timeout=120, check=False)
        if extracted.returncode != 0:
            raise RuntimeError(extracted.stderr)
        # The Revised layer's file, as the kit installs it: a mod layer over the game data.
        cls.layer = cls.directory / "layer"
        (cls.layer / "Data/XML").mkdir(parents=True)
        shutil.copyfile(ROOT / "tools/revised_mp_chat/RevisedMpChat.xml", cls.layer / "Data/XML/RevisedMpChat.xml")

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.cache, ignore_errors=True)

    def texts(self, result):
        return [row["text"] for row in result["match_chat"]["rows"]]

    def test_four_states_in_both_windows(self):
        for label, resolution in WINDOWS.items():
            with self.subTest(window=label):
                idle = run_state(self, self.directory, self.cache, self.layer, "idle", label, resolution)
                lines = self.texts(idle)
                self.assertIn("Bo (All): Form up on the Corellian cruiser", lines)
                self.assertIn("Cy (All): You will not hold that sector", lines)
                colours = {row["text"]: row.get("colour") for row in idle["match_chat"]["rows"]}
                self.assertEqual(colours["Bo (All): Form up on the Corellian cruiser"], [240, 80, 80])
                self.assertEqual(colours["Cy (All): You will not hold that sector"], [80, 160, 240])
                self.assertIn("Bo (Team): Hit their shipyard first", lines)
                self.assertNotIn("Cy (Team): Fall back to the repair dock", lines, "the enemy's team line is display-filtered")
                self.assertFalse(idle["match_chat"]["typing"])
                every = run_state(self, self.directory, self.cache, self.layer, "all", label, resolution)
                self.assertTrue(every["match_chat"]["typing"])
                self.assertFalse(every["match_chat"]["team_only"])
                team = run_state(self, self.directory, self.cache, self.layer, "team", label, resolution)
                self.assertTrue(team["match_chat"]["team_only"], "Tab ticked the authored team-only box")
                refused = run_state(self, self.directory, self.cache, self.layer, "refused", label, resolution)
                self.assertTrue(any(row["notice"] for row in refused["match_chat"]["rows"]), "the rate cap shows a notice")

    def test_a_spectator_sends_all_only_and_is_tagged(self):
        result = run_state(self, self.directory, self.cache, self.layer, "spectator", "16x9", WINDOWS["16x9"])
        lines = self.texts(result)
        self.assertIn("[Spec] Dax (All): Good luck, everyone", lines)
        self.assertFalse([line for line in lines if "(Team)" in line], "a spectator never sees team lines")
        self.assertTrue(result["match_chat"]["spectator"])


if __name__ == "__main__":
    unittest.main()
