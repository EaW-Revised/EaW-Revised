"""legacy #10772: a station planet of Awakening of the Rebellion is drawn with its station.

The mod's station "planets" (Azzameen Station and the other deep space locations) share one galactic model. Its station body
uses the mod's own compiled effect MeshBumpReflectColorize1 (CEM-25); only a flat ring beside it uses Planet.fx. Without an
adapter for that effect the body had no selector, so the planet view showed a thin arc where the station belongs.
"""
import os
import pathlib
import tempfile
import unittest

from tests.presentation.renderer import test_viewer_galactic_mod_planet_alias_runtime as galaxy
from tests.presentation.renderer import test_viewer_planet_hud_runtime as support

AOTR_ID = "1397421866"
CAMPAIGN = "Sandbox_Awakening_of_the_Rebellion_Rebel"
STATION_MODEL = "deepspacexq.alo"
STATION_EFFECT = "meshbumpreflectcolorize1.fx"
AZZAMEEN = "97"  # Azzameen Station's planet id in this campaign: its place in the campaign's location list


def aotr_root():
    """The rig host's override for the mod, else the workshop folder beside the Remake's; None when the host has neither."""
    override = os.environ.get("EAWR_MOD_ROOT_" + AOTR_ID)
    remake = os.environ.get("EAWR_REMAKE_MOD_ROOT")
    root = override or (str(pathlib.Path(remake).parent / AOTR_ID) if remake else "")
    return root if root and (pathlib.Path(root) / "Data").is_dir() else None


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT and aotr_root(),
                     "requires GPU viewer, installed FoC and Awakening of the Rebellion")
class GalacticStationPlanetRuntime(unittest.TestCase):
    RESOLUTION = "1280x720"

    def test_the_planet_view_draws_every_surface_of_the_station_model(self):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-galactic-station-"))
        data, _ = galaxy.GalaxyRimSupport.capture_galaxy(
            self, directory, "station", "--eawr-galactic", CAMPAIGN, "--eawr-game-root", support.GAME_ROOT,
            "--eawr-mod-root", aotr_root(), "--eawr-galactic-focus", AZZAMEEN, "--eawr-galactic-flight-ms", "750")
        stations = [model for model in data["models"] if model["logical_path"].lower().endswith(STATION_MODEL)]
        self.assertTrue(stations, [model["logical_path"] for model in data["models"]])
        for model in stations:
            body = [surface for surface in model["surfaces"] if surface["shader"].lower() == STATION_EFFECT]
            self.assertTrue(body, model)
            self.assertEqual([surface for surface in model["surfaces"] if surface["status"] != "drawn"], [])

if __name__ == "__main__":
    unittest.main(verbosity=2)
