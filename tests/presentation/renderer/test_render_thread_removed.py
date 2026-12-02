"""The Safe render thread is removed (owner decision 11-28): Separate is the only mode.

Source contracts: the Options list has no render-thread entry, the viewer reads no render-thread setting, and an old
launcher's Safe request (`--render-thread safe`, `--safe-render-thread`) is tolerated: ignored with one log line.
"""

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]


def text(relative):
    return (ROOT / relative).read_text(encoding="utf-8")


class RenderThreadRemoved(unittest.TestCase):
    def test_options_have_no_render_thread_entry(self):
        options = text("apps/viewer/src/options_screen.cpp")
        self.assertNotIn("RENDER_THREAD", options)
        self.assertNotIn("render_thread", options)
        self.assertNotIn("TEXT_EAWR_RENDER_THREAD", text("src/data/ui/text_database.cpp"))

    def test_settings_carry_no_render_thread_field(self):
        self.assertNotIn("RenderThreadSetting render_thread", text("include/eawr/presentation/ui/settings.hpp"))
        self.assertNotIn("video.render_thread", text("src/presentation/ui/settings.cpp"))

    def test_old_safe_request_is_ignored_with_one_registered_line(self):
        ready = text("apps/viewer/src/map_mode_ready.cpp")
        header = text("include/eawr/presentation/render_thread_request.hpp")
        self.assertIn("find_safe_request", ready)
        self.assertIn("note_safe_render_thread_request", ready)
        self.assertIn("headless", text("apps/viewer/src/render_thread_notice.hpp"))  # a dummy renderer is not a Safe request
        self.assertNotIn("Safe render thread removed\"", ready)  # no hard-coded line outside the registry
        self.assertIn('"EAWR-RENDER-0010"', header)
        self.assertIn("EAWR-RENDER-0010", text("docs/rendering.md"))

    def test_rig_adds_no_default_render_thread_flag(self):
        rig = [relative for relative in ("tools/rig/rig_suite_runner.py", "tools/rig/lan_acceptance.py")
               if (ROOT / relative).is_file()]
        if not rig:
            self.skipTest("the rig tools are not in this tree")
        for relative in rig:
            with self.subTest(file=relative):
                self.assertNotIn("'--render-thread', 'safe'", text(relative))
                self.assertNotIn('"--render-thread", "safe"', text(relative))

    def test_no_safe_entry_points_ship(self):
        self.assertNotIn("Safe render thread", text("tools/release/finish_kit.py"))


if __name__ == "__main__":
    unittest.main()
