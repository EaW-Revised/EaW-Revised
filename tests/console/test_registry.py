import json
import pathlib
import unittest


class ConsoleRegistryTests(unittest.TestCase):
    def check_registry(self, registry):
        self.assertEqual(registry["blocks"], {"core": [1, 99], "battle": [100, 199],
                                               "galactic": [200, 299], "multiplayer": [300, 399]})
        seen = set()
        for verb in registry["verbs"]:
            number = verb["id"]
            low, high = registry["blocks"][verb["block"]]
            self.assertTrue(low <= number <= high)
            self.assertNotIn(number, seen)
            seen.add(number)

    def test_unique_allocated_ids_in_their_blocks(self):
        path = pathlib.Path(__file__).resolve().parents[2] / "docs/registries/console-verbs.json"
        self.check_registry(json.loads(path.read_text(encoding="utf-8")))

    def test_galactic_verbs_match_the_sim_and_campaign_tables(self):
        # DC-3/DC-5: the registry's galactic block, the sim verb constants and the campaign executor table name the same ids.
        import re
        root = pathlib.Path(__file__).resolve().parents[2]
        registry = json.loads((root / "docs/registries/console-verbs.json").read_text(encoding="utf-8"))
        listed = sorted(verb["id"] for verb in registry["verbs"] if verb["block"] == "galactic")
        header = (root / "include/eawr/sim/galactic/debug_console.hpp").read_text(encoding="utf-8")
        block = header[header.index("namespace debug_verbs {"):header.index("} // namespace debug_verbs")]
        constants = dict((name, int(value)) for name, value in re.findall(r"std::uint16_t (\w+) = (\d+);", block))
        self.assertEqual(sorted(constants.values()), listed)
        sim_table = (root / "src/sim/galactic/debug_console.cpp").read_text(encoding="utf-8")
        executors = (root / "src/campaign/debug_console_verbs.cpp").read_text(encoding="utf-8")
        for name in constants:
            self.assertIn("{debug_verbs::%s," % name, sim_table)
            self.assertIn("{verbs::%s," % name, executors)

    def test_retail_alias_table_matches_registry(self):
        # RCC aliases live in core; their context masks match registry scope rows.
        import re
        root = pathlib.Path(__file__).resolve().parents[2]
        registry = json.loads((root / "docs/registries/console-verbs.json").read_text(encoding="utf-8"))
        source = (root / "src/presentation/console/core.cpp").read_text(encoding="utf-8")
        rows = re.findall(r'\{"([^" ]+)", "([^" ]+)", "[^"]*", (\d+)\}', source)
        table = {(alias, name, int(mask)) for alias, name, mask in rows}
        expected = set()
        for alias in registry["retail_aliases"]:
            matches = [row for row in registry["commands"] if alias in row["aliases"]]
            self.assertTrue(matches, f"retail alias {alias} has no command")
            names = {row["name"] for row in matches}
            self.assertEqual(len(names), 1, f"retail alias {alias} targets different commands")
            mask = 0
            for row in matches:
                mask |= {"core": 15, "galactic": 4, "battle": 10}[row["scope"]]
            expected.add((alias, names.pop(), mask))
        self.assertEqual(table, expected)

    def test_player_guide_matches_the_registry(self):
        # The player guide's command tables are generated from the registry (tools/docs/console_guide.py --check).
        import subprocess, sys
        root = pathlib.Path(__file__).resolve().parents[2]
        result = subprocess.run([sys.executable, str(root / "tools/docs/console_guide.py"), "--root", str(root), "--check"],
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_guard_rejects_duplicate_and_out_of_block_ids(self):
        blocks = {"core": [1, 99], "battle": [100, 199],
                  "galactic": [200, 299], "multiplayer": [300, 399]}
        for verbs in ([{"id": 1, "block": "core"}, {"id": 1, "block": "core"}],
                      [{"id": 100, "block": "core"}]):
            with self.assertRaises(AssertionError):
                self.check_registry({"blocks": blocks, "verbs": verbs})


if __name__ == "__main__":
    unittest.main()
