"""Textured trade routes, independent relation slots, sparks and travelling lines."""
import json
import math
import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires the GPU route and installed FoC data")
class GalaxyRoutesRuntime(unittest.TestCase):
    def capture(self, focused=False, paused=False, style=None, fixture=None, seat=1, simplified=None):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-galaxy-routes-"))
        args = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720", "--path",
                str(ROOT / "apps/viewer/project"), "--", "--eawr-galactic", "synthetic",
                "--eawr-game-root", GAME_ROOT, "--eawr-galactic-paused", "yes" if paused else "no",
                "--eawr-report", str(directory / "report.json"), "--eawr-capture", str(directory / "capture.png")]
        if focused:
            args += ["--eawr-galactic-focus", "101", "--eawr-galactic-flight-ms", "650"]
        if fixture:
            args += ["--eawr-galactic-hud-fixture", fixture, "--eawr-galactic-seat", str(seat)]
        if simplified is not None:
            settings = directory / "settings.cfg"
            settings.write_text(f"eawr-settings 1\ngameplay.simplified_faction_colours={int(simplified)}\n", encoding="utf-8")
            args += ["--eawr-settings-file", str(settings)]
        if style:
            width, colour = style
            xml = directory / "mod" / "Data" / "XML" / "TradeRouteLines.xml"
            xml.parent.mkdir(parents=True)
            (xml.parent.parent / "MegaFiles.xml").write_text(
                "<Mega_Files><File>Absent.meg</File></Mega_Files>", encoding="utf-8")
            slots = "".join(
                f'<Settings_For_Faction Name="{relation}"><Width>{width}</Width>'
                f'<Color_Zoomed_In>{colour}</Color_Zoomed_In><Color_Zoomed_Out>{colour}</Color_Zoomed_Out>'
                '<Render_Mode>ADDITIVE</Render_Mode></Settings_For_Faction>'
                for relation in ("Neutral", "Enemy", "Ally", "Good", "Evil", "Corrupt"))
            xml.write_text(f'<TradeRouteLines><TradeRouteLine Name="Default">{slots}</TradeRouteLine></TradeRouteLines>', encoding="utf-8")
            args += ["--eawr-mod-root", str(directory / "mod")]
        result = subprocess.run(args, cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        self.assertTrue((directory / "report.json").is_file(), result.stdout + result.stderr)
        data = json.loads((directory / "report.json").read_text(encoding="utf-8"))
        self.assertEqual(result.returncode, 0, data.get("failure") or result.stdout + result.stderr)
        self.assertEqual(data["status"], "captured")
        return data, directory / "capture.png"

    def test_simplified_colours_reach_fleet_icons_and_lines(self):
        # Inspect the actual button tint and the colour submitted to the route geometry,
        # not a second invocation of the resolver. The fixture moves fleet 601 and
        # keeps both local and foreign fleet badges at the source planet.
        off, _ = self.capture(paused=True, fixture="fleet-transit", seat=3, simplified=False)
        on, _ = self.capture(paused=True, fixture="fleet-transit", seat=3, simplified=True)
        off_fleets = {row["fleet"]: row for row in off["fleets"]}
        on_fleets = {row["fleet"]: row for row in on["fleets"]}
        moving = off_fleets[601]
        self.assertTrue(moving["transit"])
        self.assertIn("line_colour", moving)
        self.assertEqual(moving["line_colour"], moving["colour"], "off preserves the marker's authored colour")
        self.assertEqual(on_fleets[601]["line_colour"], [50, 209, 63], "local route uses Player_Color")
        # WGUI-187-S6: the model colourisation the fleet's own model was given follows the same resolver as its route line.
        self.assertIn("model_colour", moving)
        self.assertEqual(moving["model_colour"], moving["colour"], "option off keeps the authored colour on the model")
        self.assertEqual(on_fleets[601]["model_colour"], [50, 209, 63], "the local fleet model uses Player_Color")
        for fleet, row in on_fleets.items():
            if "model_colour" not in row: continue
            expected = [50, 209, 63] if row["owner"] == moving["owner"] else [239, 9, 9]
            self.assertEqual(row["model_colour"], expected, row)
            self.assertEqual(off_fleets[fleet]["model_colour"], off_fleets[fleet]["colour"], row)
        local = moving["owner"]
        off_icons = {(row["planet"], row["icon"]): row for row in off["fleet_hud"]["presence"] if not row["ground"]}
        on_icons = {(row["planet"], row["icon"]): row for row in on["fleet_hud"]["presence"] if not row["ground"]}
        owners = {row["owner"]: row["colour"] for row in off["fleets"]}
        self.assertTrue(any(row["owner"] == local for row in off_icons.values()), off_icons)
        self.assertTrue(any(row["owner"] != local for row in off_icons.values()), off_icons)
        for key, before in off_icons.items():
            after = on_icons[key]
            self.assertEqual(before["owner"], after["owner"])
            self.assertEqual([round(c * 255) for c in before["tint"]], owners[before["owner"]], before)
            expected = [50, 209, 63] if before["owner"] == local else [239, 9, 9]
            self.assertEqual([round(c * 255) for c in after["tint"]], expected, after)

    def test_relation_slots_textures_sparks_and_fleet_lines(self):
        data, _ = self.capture()
        self.assertEqual(data["route_geometry"]["strips"], 12)
        self.assertEqual(data["route_geometry"]["sparks"], 24)
        # FT-12b reads actual membership: the synthetic owner seeds departure
        # orbits until locomotion publishes travel, rather than inventing transit.
        self.assertEqual(data["route_geometry"]["fleet_lines"], 0)
        self.assertTrue(all(not fleet["transit"] for fleet in data["fleets"]))
        routes = {route["id"]: route for route in data["routes"]}
        self.assertEqual(routes[201]["line_type"], "good")
        self.assertEqual(routes[210]["line_type"], "evil")
        self.assertEqual(routes[203]["line_type"], "neutral")
        for route in routes.values():
            self.assertEqual(route["width"], 3)
            self.assertTrue(route["texture"].lower().endswith("w_galaxy_line_alpha.tga"))
            self.assertTrue(route["spark_texture"].lower().endswith("w_galaxy_dot.tga"))
        fleet = next(model for model in data["models"] if model["logical_path"].lower().endswith("w_planet_fleet.alo"))
        self.assertEqual(fleet["status"], "drawn", fleet)

    def test_focused_zoom_removes_sparks_and_uses_zoomed_in_colours(self):
        data, _ = self.capture(focused=True)
        self.assertEqual(data["route_geometry"]["sparks"], 0)
        self.assertTrue(all(route["zoom"] == 1 for route in data["routes"]))

    def test_pause_freezes_route_animation(self):
        data, _ = self.capture(paused=True)
        self.assertEqual(data["animation_updates"], 1)
        self.assertEqual(data["route_geometry"]["animation_updates"], 1)

    def test_fleet_holding_a_death_star_draws_the_override_model(self):
        """#6940 / WGP-16: the stock Death Star authors Galactic_Fleet_Override_Model_Name, so a moving fleet that holds
        one draws that model; the same fleet without it keeps the stock marker. Paths and instances come from the report;
        the capture is looked at by eye (out/eyecheck/6940)."""
        expected = {"fleet-transit": "w_planet_fleet_ds.alo", "fleet-transit-plain": "w_planet_fleet.alo"}
        for fixture, leaf in expected.items():
            with self.subTest(fixture=fixture):
                data, _ = self.capture(paused=True, fixture=fixture, seat=3)
                moving = [fleet for fleet in data["fleets"] if fleet["transit"] and fleet["faction"] == "Empire"]
                self.assertTrue(moving, data["fleets"])
                for fleet in moving:
                    self.assertTrue(fleet["model"].lower().endswith("/" + leaf), (fixture, fleet))
                    self.assertGreater(fleet["world_model_instances"], 0, fleet)
                drawn = {model["logical_path"].lower().rsplit("/", 1)[-1]: model["status"] for model in data["models"]}
                self.assertEqual(drawn.get(leaf), "drawn", drawn)

    def test_fleet_models_consume_their_owners_colour(self):
        checked = set()
        for seat, faction in ((3, "Empire"), (4, "Underworld")):
            data, capture = self.capture(paused=True, fixture="fleet-transit", seat=seat)
            from space_map_test_support import decode_png
            rows = decode_png(capture.read_bytes())[2]
            camera = data["camera"]
            def dot(a, b):
                return sum(x * y for x, y in zip(a, b))
            def unit(a):
                length = math.sqrt(dot(a, a))
                return [x / length for x in a]
            forward = unit([a - b for a, b in zip(camera["target"], camera["eye"])])
            right = unit([-forward[2], 0, forward[0]])
            up = [right[1] * forward[2] - right[2] * forward[1],
                  right[2] * forward[0] - right[0] * forward[2],
                  right[0] * forward[1] - right[1] * forward[0]]
            focal = camera["height"] / (2 * math.tan(math.radians(camera["vertical_fov"]) / 2))
            for fleet in data["fleets"]:
                # WGP-07/16: parked fleets use HUD icons; travelling fleets draw
                # the owner-colourised world model. Prove the model is present.
                if not fleet["transit"] or fleet["faction"] != faction:
                    continue
                self.assertGreater(fleet["world_model_instances"], 0, fleet)
                source = fleet["position"]
                offset = [a - b for a, b in zip([source[0], source[2], -source[1]], camera["eye"])]
                depth = dot(offset, forward)
                x = round(camera["width"] / 2 + focal * dot(offset, right) / depth)
                y = round(camera["height"] / 2 - focal * dot(offset, up) / depth)
                self.assertTrue(8 <= x < camera["width"] - 8 and 8 <= y < camera["height"] - 8,
                                f"fleet {fleet['fleet']} colour probe lies outside the viewport: {(x, y)}")
                pixels = [rows[py][px] for py in range(max(0, y - 8), min(camera["height"], y + 9))
                          for px in range(max(0, x - 8), min(camera["width"], x + 9))]
                if fleet["faction"] == "Empire":
                    coloured = sum(b > 35 and b > r * 1.4 and b > g * 1.15 for r, g, b, *_ in pixels)
                else:
                    coloured = sum(g > 35 and r > b * 2 and g > b * 2 and r < g * 2 for r, g, b, *_ in pixels)
                self.assertGreaterEqual(coloured, 3, f"fleet {fleet['fleet']} ignores {fleet['faction']} colour")
                checked.add(fleet["faction"])
        self.assertEqual(checked, {"Empire", "Underworld"})

    def test_effective_style_width_and_colour_change_pixels(self):
        from space_map_test_support import decode_png
        _, thin = self.capture(paused=True, style=(1, "0,0,255,255"))
        _, wide = self.capture(paused=True, style=(9, "0,0,255,255"))
        _, green = self.capture(paused=True, style=(9, "0,255,0,255"))
        rows = [decode_png(path.read_bytes())[2] for path in (thin, wide, green)]
        pixels = [[pixel for row in image for pixel in row] for image in rows]
        self.assertGreater(sum(a != b for a, b in zip(pixels[0], pixels[1])), 100)
        shifted = sum(b[1] > a[1] + 15 and a[2] > b[2] + 15
                      for a, b in zip(pixels[1], pixels[2]))
        self.assertGreater(shifted, 40)

    def test_additive_lane_blend_is_one_one_without_alpha_weight(self):
        # The original's additive prim pass blends ONE/ONE (debug build): the texture and vertex alpha never
        # weight the colour, so a lane adds texel.rgb * colour. Same pixels, lane colour vs a black lane (WGP-12): over
        # dark backdrops the number of pixels carrying at least 0.9 of the authored byte is the ONE/ONE count (the
        # alpha-weighted blend on main gave 7291 / 7016 of the same pixels); over bright backdrops the rise never exceeds
        # what two overlapping lanes add and the lane core still adds the full byte.
        from space_map_test_support import decode_png
        _, black = self.capture(paused=True, style=(6, "0,0,0,255"))
        base = [pixel for row in decode_png(black.read_bytes())[2] for pixel in row]
        for byte in (31, 96):
            _, lit = self.capture(paused=True, style=(6, f"{byte},{byte},{byte},255"))
            px = [pixel for row in decode_png(lit.read_bytes())[2] for pixel in row]
            dark = [b[1] - a[1] for a, b in zip(base, px) if sum(a[:3]) < 90]
            core = sum(rise >= 0.9 * byte for rise in dark)
            self.assertGreaterEqual(core, 8000, (byte, core))
            self.assertLessEqual(core, 9500, (byte, core))
            bright = [b[1] - a[1] for a, b in zip(base, px) if sum(a[:3]) > 330 and a[1] <= 150]
            self.assertTrue(bright, byte)
            self.assertGreaterEqual(max(bright), byte - 3, (byte, max(bright)))
            self.assertLessEqual(max(bright), 2 * byte + 3, (byte, max(bright)))


if __name__ == "__main__":
    unittest.main()
