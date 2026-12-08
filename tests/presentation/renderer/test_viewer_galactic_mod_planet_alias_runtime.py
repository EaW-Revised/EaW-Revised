"""#9671: a galaxy under a mod whose compiled Planet.fx is the Planet_Deathstar alias keeps running.

The galaxy draws a planet whose mounted Planet effect is the compiled Planet_Deathstar alias (scene::compiled_effect_alias:
the mod's Planet.fxo and Planet_Deathstar.fxo are the same bytes) through the legacy selector, and that material carries no
planet light uniforms. The galactic light update writes those uniforms only to surfaces that carry them. The first version of
the planet clouds wrote them to every planet-route surface: the update failed and the viewer exited with code 2 a few ticks
into the campaign. This case mounts the alias for real (a temporary mod folder), runs the real viewer past the first light
update and asserts both halves: the alias planets are drawn without the uniforms and the run ends cleanly; a mod whose
Planet.fx is not the alias keeps the effect-plan route, and its surfaces still get the uniforms.
"""
import pathlib
import tempfile
import unittest

from tests.galactic.test_galactic_viewer_mode import run_viewer
from tests.presentation.renderer import test_viewer_planet_hud_runtime as support

TICKS = "30"


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticModPlanetAliasRuntime(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        from tools.inventory.corpus import Corpus

        cls.directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-galactic-planet-alias-"))
        stock = Corpus(support.GAME_ROOT).read_effective("foc", "data/art/shaders/planet.fxo")
        assert stock is not None, "the installed game has no Planet.fxo"
        cls.stock_effect = bytes(stock.data)

    def mod(self, name, deathstar):
        """A mod folder with the stock compiled Planet effect and the given compiled Planet_Deathstar effect."""
        root = self.directory / name
        shaders = root / "Data/Art/Shaders"
        shaders.mkdir(parents=True, exist_ok=True)
        (root / "Data/MegaFiles.xml").write_text("<Mega_Files><File>Missing.meg</File></Mega_Files>", encoding="utf-8")
        (shaders / "Planet.fxo").write_bytes(self.stock_effect)
        (shaders / "Planet_Deathstar.fxo").write_bytes(deathstar)
        return root

    def planet_surfaces(self, result):
        surfaces = [surface for model in result["models"] for surface in model["surfaces"]
                    if surface["route"] == "planet" and surface["status"] == "drawn"]
        self.assertTrue(surfaces, f"no planet-route surface was drawn: {result['models']}")
        return surfaces

    def run_mod(self, name, mod):
        # A failed light update ends the viewer with exit code 2 ("the galactic planet light could not be updated"):
        # run_viewer asserts exit 0 and a captured report.
        result, _ = run_viewer(self, self.directory, name, "--eawr-game-root", support.GAME_ROOT,
                               "--eawr-mod-root", str(mod), "--eawr-galactic-ticks", TICKS)
        self.assertEqual(result["snapshot"]["tick"], int(TICKS))
        self.assertFalse(result["paused"])
        self.assertFalse(result.get("failure"), result.get("failure"))
        return result

    def test_the_planet_deathstar_alias_is_drawn_without_the_planet_light_uniforms_and_does_not_exit(self):
        result = self.run_mod("alias", self.mod("alias-mod", self.stock_effect))
        for surface in self.planet_surfaces(result):
            # The legacy selector material: no effect-plan uniforms, so the light update must skip it.
            self.assertFalse(surface["effect_light"], surface)

    def test_another_compiled_planet_effect_keeps_the_effect_plan_route_and_its_uniforms(self):
        # One byte more than the mounted Planet.fxo: the content hashes differ, so there is no alias.
        result = self.run_mod("other-shader", self.mod("other-shader-mod", self.stock_effect + b"\0"))
        for surface in self.planet_surfaces(result):
            self.assertTrue(surface["effect_light"], surface)

    def test_stock_content_keeps_the_effect_plan_route_and_its_uniforms(self):
        result, _ = run_viewer(self, self.directory, "stock", "--eawr-game-root", support.GAME_ROOT,
                               "--eawr-galactic-ticks", TICKS)
        for surface in self.planet_surfaces(result):
            self.assertTrue(surface["effect_light"], surface)


if __name__ == "__main__":
    unittest.main(verbosity=2)
