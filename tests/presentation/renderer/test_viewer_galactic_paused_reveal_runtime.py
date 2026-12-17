"""#10287: a console `reveal on` typed while the single-player galaxy is paused redraws the galaxy at once (the paused-galaxy
skip of #10260 must not keep the old picture). Native input on the stock campaign; the report counts the redraw."""
import os
import unittest

from tests.presentation.renderer import test_viewer_galactic_pause_banner_runtime as banner

RUNTIME, GAME_ROOT = banner.RUNTIME, banner.GAME_ROOT


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires the GPU route and installed FoC data")
class GalacticPausedRevealRuntime(unittest.TestCase):
    view = banner.GalacticPauseBannerRuntime.view

    @staticmethod
    def driver(clicks):
        base = banner.GalacticPauseBannerRuntime.driver([])
        console = '''    if elapsed > 18.0 and not entered and elapsed > next_try:
        next_try = elapsed + 1.5
        var overlay = root.find_child("EawrConsoleOverlay", true, false)
        if overlay != null and overlay.visible:
            entered = true
            enter_at = elapsed
            overlay.find_child("ConsoleInput", true, false).text = "reveal on"
            for pressed in [true, false]:
                var enter = InputEventKey.new()
                enter.keycode = KEY_ENTER
                enter.physical_keycode = KEY_ENTER
                enter.pressed = pressed
                Input.parse_input_event(enter)
        else:
            for pressed in [true, false]:
                var event = InputEventKey.new()
                event.keycode = KEY_QUOTELEFT
                event.physical_keycode = KEY_QUOTELEFT
                event.pressed = pressed
                Input.parse_input_event(event)
    if entered and elapsed > enter_at + 3.0 and not said:
        said = true
        print("EAWR-REVEAL console output: ", root.find_child("EawrConsoleOverlay", true, false).find_child("ConsoleOutput", true, false).get_parsed_text())
    if elapsed > 40.0 and not said:
        said = true
        print("EAWR-REVEAL console never opened")
    if elapsed > 36.0 and said:
'''
        base = base.replace("var elapsed = 0.0\n", "var elapsed = 0.0\nvar typed = false\nvar entered = false\nvar said = false\nvar next_try = 0.0\nvar enter_at = 0.0\n", 1)
        return base.replace("    if elapsed > 17.0:\n", console, 1)

    def test_console_reveal_under_the_pause_redraws(self):
        data = self.view([], extra=("--eawr-galactic-paused", "yes", "--eawr-galactic-dismiss-story", "yes"))
        session = data["live_session"]
        self.assertEqual(session["pause_depth"], 1, "the galaxy stayed paused")
        self.assertEqual(session["paused_refreshes"].get("reveal"), 1, session["paused_refreshes"])


if __name__ == "__main__":
    unittest.main()
