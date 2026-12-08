"""Installed land and space captures for the mod lighting extension."""
import os
from pathlib import Path
import tempfile
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from map_mode_test_support import MapModeRunner, pinned_reference


@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
                     "requires viewer and installed game")
class LightScaleGpu(MapModeRunner, unittest.TestCase):
    def test_land_and_space(self):
        output = Path(tempfile.mkdtemp(prefix="eawr-light-scale-"))
        mod = output / "mod"
        xml = mod / "Data/XML/RevisedLightScale.xml"
        xml.parent.mkdir(parents=True)
        root = Path(os.environ["EAWR_EAW_GAME_ROOT"])
        land = pinned_reference("m1_reference", "land")["logical_path"]
        for theatre, map_path in (("land", land), ("space", "data/art/maps/_mp_space_coruscant.ted")):
            captures = {}
            for name, content in (("absent", None), ("identity", "<Sun>1</Sun>"),
                                  ("scaled", "<Sun>0.1</Sun><Fill>0.1</Fill><Ambient>0.1</Ambient>"
                                             "<Specular>0.1</Specular><Shadow_Strength>0</Shadow_Strength>")):
                if content is None:
                    xml.unlink(missing_ok=True)
                else:
                    xml.write_text("<Revised_Light_Scale>" + content + "</Revised_Light_Scale>", encoding="utf-8")
                capture = output / f"{theatre}-{name}.png"
                args = ("--eawr-mod-root", str(mod), "--eawr-environment", "map", "--eawr-lighting", "sh",
                        "--eawr-populate", "--eawr-capture", str(capture))
                self._run(root, map_path, output / f"{theatre}-{name}.json", args)
                self.assertTrue(capture.exists())
                captures[name] = capture.read_bytes()
            self.assertEqual(captures["absent"], captures["identity"], f"{theatre}: identity changed capture")
            self.assertNotEqual(captures["absent"], captures["scaled"], f"{theatre}: scale did not change capture")
        print(f"Lighting captures: {output}", flush=True)


if __name__ == "__main__":
    unittest.main()
