"""Structure of the preshader oracle capture (preshader_oracle_cases.py, #3824 SH-PRE-08).

The capture itself needs a Direct3D 9 hardware device and the system effect runtime, so it is not a suite: it runs on a
debug-build host's console desktop with tools/rig/Invoke-RigConsoleScript.ps1 (docs in that script's header). This
contract only checks that the case tables are well formed on any host.
"""

from __future__ import annotations

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import preshader_oracle_cases as capture  # noqa: E402


class PreshaderOracleCaptureTables(unittest.TestCase):
    def test_every_parameter_has_the_same_number_of_value_sets(self) -> None:
        counts = {len(rows) for rows in capture.VALUES.values()}
        self.assertEqual(len(counts), 1)

    def test_expressions_are_unique_and_parameter_only(self) -> None:
        self.assertEqual(len(capture.EXPRESSIONS), len(set(capture.EXPRESSIONS)))
        for expression in capture.EXPRESSIONS:
            self.assertNotIn("tex", expression)

    def test_wrapped_source_declares_one_technique(self) -> None:
        source = capture.wrap("c * s")
        self.assertIn("technique T", source)
        self.assertEqual(source.count("PixelShader"), 1)


if __name__ == "__main__":
    unittest.main()
