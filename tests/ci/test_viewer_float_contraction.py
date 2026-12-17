"""The game build (apps/viewer) compiles all of its own code with -ffp-contract=off, like every target of the main build.

Without it, clang on arm64 fuses a*b+c into FMA and the game's unit tables (so its match identity) differ from the x86
builds: a Mac game was refused by Windows and Linux hosts with "match identity mismatch: units"."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]


class ViewerFloatContractionTests(unittest.TestCase):
    def test_every_viewer_project_target_disables_contraction(self):
        text = (ROOT / "apps/viewer/CMakeLists.txt").read_text(encoding="utf-8")
        built = set(re.findall(r"^add_library\((eawr_\w+) (?:STATIC|SHARED)\b", text, re.MULTILINE))
        self.assertTrue({"eawr_viewer_script", "eawr_viewer_core", "eawr_viewer"} <= built, built)
        block = re.search(r"if\(NOT MSVC\)\s*foreach\(eawr_viewer_target IN ITEMS ([^)]*)\)\s*"
                          r"target_compile_options\(\$\{eawr_viewer_target\} PRIVATE -ffp-contract=off\)", text)
        self.assertIsNotNone(block, "apps/viewer/CMakeLists.txt no longer turns contraction off")
        self.assertEqual(set(block.group(1).split()), built)

    def test_main_build_rule_is_unchanged(self):
        text = (ROOT / "cmake/EawrWarnings.cmake").read_text(encoding="utf-8")
        self.assertIn("-ffp-contract=off", text)


if __name__ == "__main__":
    unittest.main()
