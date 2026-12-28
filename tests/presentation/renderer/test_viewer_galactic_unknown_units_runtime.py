"""GHUD-S104: units the player can count but not name show the unknown-unit picture on the galaxy map."""
import unittest

try:
    from . import test_viewer_planet_hud_runtime as support
    from . import test_viewer_galactic_fleet_runtime as fleets
    from . import test_viewer_galactic_fleet_stack_popup_runtime as popups
except ImportError:
    import test_viewer_planet_hud_runtime as support
    import test_viewer_galactic_fleet_runtime as fleets
    import test_viewer_galactic_fleet_stack_popup_runtime as popups

UNKNOWN = "i_button_unknown.tga"


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticUnknownUnitsRuntime(unittest.TestCase):
    render_thread = "separate"

    def capture(self, fixture):
        data, capture = fleets.GalacticFleetRuntime.capture(self, fixture, True)
        print("UNKNOWN UNITS", fixture, capture, flush=True)
        return data, capture

    def hover(self, fixture, badge):
        data = popups.GalacticFleetStackPopupRuntime.hover(self, fixture, badge)
        print("UNKNOWN UNITS", fixture, badge, self.last_native, flush=True)
        shown = data["fleet_hud"]["stack_popup"]["popup"]["tooltip"]
        self.assertIsNotNone(shown, data["fleet_hud"]["stack_popup"])
        return data, shown

    def grey_pixels(self, capture, rect):
        """Near-white neutral pixels of the picture: the stock question mark has them, the planet and its clouds do not."""
        from PIL import Image
        x, y, width, height = rect
        with Image.open(capture) as image:
            box = image.convert("RGB").crop((int(x), int(y), int(x + width), int(y + height)))
            return sum(min(pixel) > 170 and max(pixel) - min(pixel) < 30 for pixel in box.getdata())

    def panel(self, data):
        """The other owner's panel: the drawn cells in cell order."""
        cells = [row for row in data["fleet_hud"]["controls"] if row["name"].startswith("q1_") and row["visible"]
                 and row["name"] not in ("q1_0000", "q1_fleet")]
        return sorted(cells, key=lambda row: row["name"])

    def test_fleet_box_draws_one_unknown_unit_per_type(self):
        data, capture = self.capture("fleet-unknown")
        enemy = [card for card in data["fleet_hud"]["cards"] if not card["local"]]
        self.assertEqual(len(enemy), 3)
        self.assertTrue(all(group["type"] is None and group["representative"] is None
                            for card in enemy for group in card["groups"]), enemy)
        cells = self.panel(data)
        # Three fleets, three types: the two shared types add up.
        self.assertEqual([cell["count"] for cell in cells], ["x2", "x2", ""], cells)
        # WGUI-73: the hidden two-cell ship keeps both its cells, so the next picture starts in the third column.
        self.assertEqual([cell["name"] for cell in cells][:2], ["q1_0001", "q1_0003"], cells)
        size = cells[0]["portrait_rect"][2:]
        for cell in cells:
            self.assertEqual(cell["portrait_rect"][2:], size, "every unknown unit is the same one-cell picture")
            self.assertAlmostEqual(cell["portrait_rect"][0] + size[0] / 2, cell["rect"][0] + cell["rect"][2] / 2, delta=1.5)
            self.assertGreater(self.grey_pixels(capture, cell["portrait_rect"]), 40, (cell, str(capture)))
            self.assertIsNone(cell["stealth_mark"], cell)

    def test_strongest_ship_is_named_once_for_the_planet(self):
        data, _ = self.capture("fleet-strongest")
        named = [group["type"] for card in data["fleet_hud"]["cards"] if not card["local"]
                 for group in card["groups"] if group["type"] is not None]
        self.assertEqual(named, [1000], "one strongest ship per planet, not one per fleet")
        _, shown = self.hover("fleet-strongest", "fleet_presence_101_0")
        self.assertEqual([cell["icon"] == UNKNOWN for cell in shown["cells"]], [True, True, False], shown["cells"])

    def test_two_foreign_owners_share_one_strongest_ship(self):
        data, _ = self.capture("fleet-strongest-owners")
        enemy = [card for card in data["fleet_hud"]["cards"] if not card["local"]]
        self.assertEqual({card["owner"] for card in enemy}, {2, 3}, enemy)
        self.assertEqual([(card["owner"], group["type"]) for card in enemy for group in card["groups"]
                          if group["type"] is not None], [(2, 1000)], "one strongest ship per planet, not one per owner")
        self.assertEqual(len(self.panel(data)), 3, "both owners' ships stand in one panel")
        # Each owner has its own stack icon; the second owner's card names nothing.
        for badge, unknown in (("fleet_presence_101_0", [True, True, False]), ("fleet_presence_101_2", [True, True])):
            _, shown = self.hover("fleet-strongest-owners", badge)
            self.assertEqual([cell["icon"] == UNKNOWN for cell in shown["cells"]], unknown, (badge, shown["cells"]))

    def test_fleet_card_shows_unknown_units_and_the_population(self):
        data, shown = self.hover("fleet-unknown", "fleet_presence_101_0")
        self.assertEqual([(cell["icon"], cell["count"], cell["mark"]) for cell in shown["cells"]],
                         [(UNKNOWN, 2, ""), (UNKNOWN, 2, ""), (UNKNOWN, 1, "")], shown["cells"])
        # The badge is the same total the named fleet would show.
        self.assertLess(shown["population"], 0, shown)
        for cell in shown["cells"]:
            self.assertGreater(self.grey_pixels(self.last_native, cell["rect"]), 40, str(self.last_native))

    def test_ground_pads_draw_one_unknown_unit_per_company(self):
        data, capture = self.capture("ground-unknown")
        hud = data["ground_hud"]
        self.assertEqual(hud["unknown_companies"], 3, hud)
        pads = sorted((row for row in hud["controls"] if row["name"].startswith("Pad_")), key=lambda row: row["name"])
        self.assertFalse(any(row["enabled"] for row in pads), "an unknown company cannot be picked up")
        self.assertTrue(all(row["object"] == 0 for row in hud["widgets"]), hud["widgets"])
        drawn = [self.grey_pixels(capture, row["rect"]) > 40 for row in pads]
        self.assertEqual(drawn, [True] * 3 + [False] * (len(pads) - 3), (pads, str(capture)))

    def test_ground_card_shows_one_unknown_unit_per_company_type(self):
        _, shown = self.hover("ground-unknown", "ground_presence_101")
        self.assertEqual([(cell["icon"], cell["count"], cell["mark"]) for cell in shown["cells"]],
                         [(UNKNOWN, 2, ""), (UNKNOWN, 1, "")], shown["cells"])
        self.assertLess(shown["population"], 0, shown)


if __name__ == "__main__":
    unittest.main()
