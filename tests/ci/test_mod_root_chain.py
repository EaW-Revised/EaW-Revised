"""ML-02 (#1446): every viewer mode mounts a mod's whole folder chain.

vfs::mod_chain_roots turns the mod folder option into its ordered layers. A mode that adds one hand-made "mod" layer
instead shows a submod without its base mod, so this guard keeps that shape out of the viewer."""

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SINGLE_ROOT = re.compile(r'(?:emplace_back|push_back)\s*\(\s*\{?\s*(?:vfs::LayerRoot\s*\{\s*)?"mod"\s*,')


class ModRootChain(unittest.TestCase):
    def test_no_viewer_mode_builds_a_single_mod_root(self):
        found = []
        for path in sorted((ROOT / "apps/viewer/src").rglob("*.[ch]pp")):
            text = path.read_text(encoding="utf-8")
            found += [f"{path.relative_to(ROOT).as_posix()}:{text.count(chr(10), 0, match.start()) + 1}"
                      for match in SINGLE_ROOT.finditer(text)]
        self.assertEqual(found, [], "use vfs::mod_chain_roots for the mod folder option")

    def test_the_pattern_finds_the_old_shapes(self):
        for line in ('roots.emplace_back("mod", path);', 'roots.push_back({"mod", path});',
                     'roots.push_back(vfs::LayerRoot{"mod", path});'):
            self.assertRegex(line, SINGLE_ROOT)
        self.assertNotRegex("roots = vfs::mod_chain_roots(mod_root);", SINGLE_ROOT)

    def test_the_two_screens_that_had_it_use_the_chain(self):
        for name in ("ui_gallery_mode.cpp", "options_screen.cpp"):
            with self.subTest(name=name):
                self.assertIn("vfs::mod_chain_roots(", (ROOT / "apps/viewer/src" / name).read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
