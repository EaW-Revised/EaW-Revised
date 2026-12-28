"""tools/particle_inventory.py names the V1 emitters render_plan.cpp refuses: kite flag with triangle primitives (PS-31, legacy #9070)."""

import json
import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
TOOL = ROOT / "tools" / "particle_inventory.py"


def chunk(kind: int, payload: bytes, group: bool = False) -> bytes:
    return struct.pack("<II", kind, len(payload) | (0x80000000 if group else 0)) + payload


def emitter(**flags: int) -> bytes:
    """One V1 emitter with the given property bytes: heat 0x3b, kite 0x41, primitives 0x05."""
    keys = {"primitives": (0x05, "<I"), "heat": (0x3B, "<B"), "kite": (0x41, "<B")}
    props = b"".join(struct.pack("BB", keys[name][0], struct.calcsize(keys[name][1])) + struct.pack(keys[name][1], value)
                     for name, value in flags.items())
    return chunk(0x700, chunk(2, props), True)


def particle(*emitters: bytes) -> bytes:
    return chunk(0x900, chunk(0x800, b"".join(emitters), True), True)


class TriangleKiteTests(unittest.TestCase):
    def scan(self, files: dict[str, bytes]) -> dict:
        with tempfile.TemporaryDirectory() as folder:
            root = pathlib.Path(folder)
            for name, data in files.items():
                path = root / "mod" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
            subprocess.run([sys.executable, str(TOOL), "--game-root", str(root / "game"), "--mod-root", str(root / "mod"),
                            "--output", str(root / "out.json")], check=True, timeout=60)
            return json.loads((root / "out.json").read_text(encoding="utf-8"))

    def test_only_triangle_kites_are_listed(self) -> None:
        report = self.scan({
            "a.alo": particle(emitter(kite=1, primitives=1), emitter(kite=1, primitives=0, heat=1), emitter(primitives=0, heat=1)),
            "b.alo": particle(emitter(kite=1, primitives=0)),
            "c.alo": particle(emitter(kite=1)),  # an absent primitive field means quads
        })
        self.assertEqual(report["undrawn_triangle_kites"], [
            {"source": "remake:loose/a.alo", "emitter": 1, "heat": True},
            {"source": "remake:loose/b.alo", "emitter": 0, "heat": False},
        ])
        self.assertEqual(report["counts"]["particle_v1_emitters"], 5)
        self.assertEqual(report["scan_errors"], [])

    def test_a_clean_layer_lists_none(self) -> None:
        self.assertEqual(self.scan({"a.alo": particle(emitter(kite=1, primitives=1, heat=1))})["undrawn_triangle_kites"], [])


if __name__ == "__main__":
    unittest.main()
