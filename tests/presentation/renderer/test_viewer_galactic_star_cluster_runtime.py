"""A galaxy planet made of particles is drawn, and a surface naming an absent effect draws the placeholder.

Thrawn's Revenge gives some planets (The Redoubt, Aturi, Jagas Cluster) a model whose meshes are all hidden: the star
cluster is its four particle proxies (WGP-215). Its D'Qar model (Sunrise) has one shown mesh on the grid-shell alternate
that names alDefault.fx, which no mounted folder or archive holds (ALDEFAULT-01).
"""
import os
import pathlib
import tempfile
import unittest

from tests.presentation.renderer import test_viewer_galactic_mod_planet_alias_runtime as galaxy
from tests.presentation.renderer import test_viewer_planet_hud_runtime as support

TR_ID = "1125571106"
CAMPAIGN = "FullLarge_Era_3_Empire"
STARS = "w_planet_stars.alo"
DQAR = "w_planet_dqar_low.alo"


def tr_root():
    """The rig host's override for the mod, else the workshop folder beside the Remake's; None when the host has neither."""
    override = os.environ.get("EAWR_MOD_ROOT_" + TR_ID)
    remake = os.environ.get("EAWR_REMAKE_MOD_ROOT")
    root = override or (str(pathlib.Path(remake).parent / TR_ID) if remake else "")
    return root if root and (pathlib.Path(root) / "Data").is_dir() else None


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT and tr_root(),
                     "requires GPU viewer, installed FoC and Thrawn's Revenge")
class GalacticStarClusterRuntime(unittest.TestCase):
    RESOLUTION = "1280x720"

    def test_particle_planets_and_the_absent_effect_surface_are_drawn(self):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-galactic-stars-"))
        data, _ = galaxy.GalaxyRimSupport.capture_galaxy(
            self, directory, "stars", "--eawr-galactic", CAMPAIGN, "--eawr-game-root", support.GAME_ROOT,
            "--eawr-mod-root", tr_root())
        clusters = [planet for planet in data["planets"] if planet["model"].lower().endswith(STARS)]
        self.assertTrue(clusters)
        self.assertEqual([planet for planet in clusters if planet["drawn"] != "model"], [])
        # Four proxies each, on the world layer.
        self.assertGreaterEqual(data["model_particles"]["effects"], 4 * len(clusters))
        self.assertGreater(data["model_particles"]["particles"], 0)
        shell = [surface for model in data["models"] if model["logical_path"].lower().endswith(DQAR)
                 for surface in model["surfaces"] if surface["shader"].lower() == "aldefault.fx"]
        self.assertTrue(shell)
        self.assertEqual([surface for surface in shell if surface["status"] != "drawn"], [])

if __name__ == "__main__":
    unittest.main(verbosity=2)
