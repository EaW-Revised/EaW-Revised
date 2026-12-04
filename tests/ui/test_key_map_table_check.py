"""The key-map freshness check fails on a stale generated table and on a drifted doc table (#9031 PR 3)."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "src" / "presentation" / "ui" / "generate_key_map_table.py"
DOC = ROOT / "docs" / "ui" / "keyboard-map.md"
GENERATED = ROOT / "include" / "eawr" / "presentation" / "ui" / "key_map_table.inc"


def check(*extra: str) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, str(SCRIPT), "--check", *extra], capture_output=True, text=True, cwd=ROOT)


class KeyMapTableCheck(unittest.TestCase):
    def test_checked_in_files_are_fresh(self):
        result = check()
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_a_drifted_doc_row_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            doc = Path(directory) / "keyboard-map.md"
            text = DOC.read_text(encoding="utf-8")
            self.assertIn("| 14 | G | GUARD | 1 | OR-01 |", text)
            doc.write_text(text.replace("| 14 | G | GUARD | 1 | OR-01 |", "| 14 | H | GUARD | 1 | OR-01 |"), encoding="utf-8")
            result = check("--doc", str(doc))
            self.assertEqual(result.returncode, 1)
            self.assertIn("GUARD", result.stderr)

    def test_a_missing_doc_row_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            doc = Path(directory) / "keyboard-map.md"
            lines = [line for line in DOC.read_text(encoding="utf-8").splitlines() if not line.startswith("| 122 | ")]
            doc.write_text("\n".join(lines) + "\n", encoding="utf-8")
            self.assertEqual(check("--doc", str(doc)).returncode, 1)

    def test_a_stale_generated_table_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "key_map_table.inc"
            output.write_text(GENERATED.read_text(encoding="utf-8").replace('"GUARD"', '"GUARDX"'), encoding="utf-8")
            result = check("--output", str(output))
            self.assertEqual(result.returncode, 1)
            self.assertIn("stale", result.stderr)


if __name__ == "__main__":
    unittest.main()
