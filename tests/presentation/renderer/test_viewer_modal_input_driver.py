"""The shared modal input driver (viewer_modal_input_driver.py), checked as text: no viewer runs here (#2904)."""
import pathlib
import unittest

from tests.presentation.renderer.viewer_modal_input_driver import GALAXY_CAMERA, modal_input_script

HERE = pathlib.Path(__file__).parent
POINTS = {"market_00": [16, 22.5], "world": [100, 100]}


def script(**changes):
    options = {"held": True, "camera": GALAXY_CAMERA, "modal": "some_modal", "close": "some_close"}
    return modal_input_script(pathlib.PurePosixPath("/run"), ["market_00"], POINTS, **{**options, **changes})


class ModalInputDriver(unittest.TestCase):
    def assert_in_order(self, text, *parts):
        at = -1
        for part in parts:
            found = text.find(part, at + 1)
            self.assertGreater(found, at, part + " is missing or too early")
            at = found

    def test_every_evidence_file_is_closed_before_the_viewer_quits(self):
        for pane, files in ((None, ["evidence_path"]), ("SomePane", ["evidence_path", "hover_evidence_path"])):
            with self.subTest(pane=pane):
                text = script(hover_pane=pane)
                self.assertEqual(text.count("FileAccess.open("), len(files))
                parts = [part for name in files
                         for part in ("FileAccess.open(" + name, "evidence.store_string(", "evidence.close()")]
                self.assert_in_order(text, *parts, "NOTIFICATION_WM_CLOSE_REQUEST", "quit()")
                self.assertEqual(text.count("quit()"), 1)

    def test_held_input_moves_first_is_cancelled_while_open_and_stays_cancelled_after_close(self):
        self.assert_in_order(script(), "modal.hide()", "origin_pose = camera_projection()", "key(KEY_RIGHT,true)",
                             "held_moved = camera_projection() != origin_pose", "modal.show()",
                             "modal_pose = camera_projection()", 'click("some_close",false)',
                             "camera_projection() == modal_pose")

    def test_the_caller_brings_the_camera_observation(self):
        own = "func camera_projection():\n    return 7\n"
        text = script(camera=own)
        self.assertIn(own, text)
        self.assertNotIn("planet_name_", text)
        with self.assertRaisesRegex(ValueError, "camera_projection"):
            script(camera="func other():\n    return 7\n")
        with self.assertRaises(TypeError):
            modal_input_script(pathlib.PurePosixPath("/run"), [], {}, held=True, modal="m", close="c")

    def test_hover_code_is_there_only_for_a_suite_that_names_a_pane(self):
        self.assertNotIn("hover", script())
        text = script(hover_pane="SomePane")
        self.assertIn('root.find_child("SomePane",true,false)', text)
        for whole in (text, script()):
            self.assertNotRegex(whole, "@[A-Z_]+@")

    def test_both_modal_suites_use_it_and_keep_no_copy(self):
        for name in ("black_market", "weapon_actions"):
            source = (HERE / f"test_viewer_galactic_{name}_runtime.py").read_text(encoding="utf-8")
            self.assertIn("modal_input_script(", source)
            self.assertNotIn("func camera_projection", source)
            self.assertNotIn("held_moved = ", source)


if __name__ == "__main__":
    unittest.main()
