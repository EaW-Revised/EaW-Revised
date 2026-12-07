"""Every map lighting decoder must use the shared mod scale."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[3]


class LightScaleWiring(unittest.TestCase):
    def test_map_paths_call_the_shared_rule(self):
        for path in ("map_mode_ready.cpp", "map_mode_land_live.cpp",
                     "map_mode_ready_population.cpp", "space_environment_view.cpp"):
            with self.subTest(path=path):
                text = (ROOT / "apps/viewer/src" / path).read_text(encoding="utf-8")
                self.assertIn("lighting::apply_light_scale(", text)
                self.assertIn("viewer_light_scale(", text)


if __name__ == "__main__":
    unittest.main()
