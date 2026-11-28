"""The generated fault-name header declares exactly as many names as it lists (a merge once left 104 for 103 names, and
the empty last name made every galactic story session fail to build its scheduler)."""
from __future__ import annotations

import re
import unittest
from pathlib import Path

HEADER = Path(__file__).resolve().parents[2] / "src/script/authoritative/galactic_api_inventory.hpp"


class GalacticFaultHeaderTests(unittest.TestCase):
    def test_declared_size_matches_the_listed_names(self):
        text = HEADER.read_text(encoding="utf-8")
        declared = int(re.search(r"std::array<std::string_view, (\d+)> missing_galactic_globals", text).group(1))
        names = re.findall(r'^\s+"([^"]*)",$', text, re.M)
        self.assertEqual(declared, len(names))
        self.assertTrue(all(names), "an empty name in the list")
        self.assertEqual(sorted(set(names)), names, "names must be sorted and unique")
        self.assertIn("static_assert(!missing_galactic_globals.back().empty()", text)


if __name__ == "__main__":
    unittest.main()
