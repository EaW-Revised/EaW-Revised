"""effect_version: the content fingerprint of an invented effect, the same value tests/assets/effect_version_tests.cpp expects."""

from __future__ import annotations

from pathlib import Path
import struct
import sys
from typing import List, Sequence
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "shaders"))

import effect_version as ev  # noqa: E402

CONTENT, FILTER, SOURCE = "e8f719f9a6deabb9", "e71ee1962ea1525a", "1a95b4c94da7c9ca"
SKINNED, PICTURE = "1606335ba920ff5a", "168f40c95e9442b1"
ABSENT = 0xFFFFFFFF


def words(*values: int) -> bytes:
    return struct.pack("<%dI" % len(values), *values)


def number(value: float) -> int:
    return struct.unpack("<I", struct.pack("<f", value))[0]


def packed(text: str) -> bytes:
    data = text.encode("ascii") + b"\0"
    return data + bytes(-len(data) % 4)


def comment(body: bytes) -> bytes:
    return words(len(body) // 4 << 16 | 0xFFFE) + body


def table(version: int, compiler: str, target: str, constants: bool) -> bytes:
    """A constant table; the texts lie in front of the rows here, in the C++ builder behind them."""
    body = bytearray(words(28, 0, version, 0, 0, 0, 0))

    def add(data: bytes) -> int:
        body.extend(data)
        return len(body) - len(data)

    struct.pack_into("<I", body, 4, add(packed(compiler)))
    struct.pack_into("<I", body, 24, add(packed(target)))
    rows = b""
    if constants:
        sampler = words(add(packed("BaseSampler")), 3, 1, add(words(0x000C0004, 0x00010001, 1, 0)), 0)
        rows = sampler + words(add(packed("Tint")), 2, 1, add(words(0x00030001, 0x00040001, 1, 0)), 0)
    struct.pack_into("<2I", body, 12, len(rows) // 20, add(rows))
    return b"CTAB" + bytes(body)


def effect(literal: float = 0.5, tint: float = 0.25, compiler: str = "invented compiler 1", remark: str = "", address: int = 1,
           texture_filter: int = 2, blend: int = 1, end: int = 0xFFFF, engine_note: Sequence[str] = (), picture: str = "",
           technique_note: str = "", settings: Sequence[int] = ()) -> bytes:
    pool = bytearray(4)

    def add(*values: int) -> int:
        pool.extend(words(*values))
        return len(pool) - 4 * len(values)

    def text(value: str) -> int:
        at = add(len(value) + 1)
        pool.extend(packed(value))
        return at

    def kind(code: int, category: int, name: str = "", semantic: str = "", shape: Sequence[int] = ()) -> int:
        named, meant = text(name) if name else 0, text(semantic) if semantic else 0
        return add(code, category, named, meant, 0, *shape)

    integer = kind(2, 0, shape=(1, 1))
    reference = kind(5, 4)
    sampler_states: List[int] = [169, 0, integer, add(texture_filter), 165, 0, integer, add(address), 164, 0, reference, add(2)]
    parameters = [(kind(12, 4, "BaseSampler"), add(3, *sampler_states)), (kind(5, 4, "Base"), add(1)),
                  (kind(3, 1, "Tint", "COLOR", (4, 1)), add(number(tint), 0, 0, number(1.0)))]
    if engine_note:
        parameters.append((kind(4, 4, engine_note[0]), add(5)))
    vertex = (words(0xFFFE0101) + comment(table(0xFFFE0101, compiler, "vs_1_1", False))
              + words(31, 0x80000000, 0x900F0000, 1, 0xC00F0000, 0x90E40000, 0xFFFF))
    pixel = (words(0xFFFF0200) + (comment(packed(remark)) if remark else b"") + comment(table(0xFFFF0200, compiler, "ps_2_0", True))
             + words(0x05000051, 0xA00F0001, number(literal), 0, 0, number(1.0), 0x0200001F, 0x80000000, 0xB0030000,
                     0x0200001F, 0x90000000, 0xA00F0800, 0x03000042, 0x800F0000, 0xB0E40000, 0xA0E40800,
                     0x03000005, 0x800F0000, 0x80E40000, 0xA0E40000, 0x03000005, 0x800F0000, 0x80E40000, 0xA0E40001,
                     0x02000001, 0x800F0800, 0x80E40000, end))
    body = words(len(parameters), 1, 0, 6 if engine_note else 5) + b"".join(words(a, b, 0, 0) for a, b in parameters)
    notes = words(kind(2, 0, technique_note, shape=(1, 1)), add(1)) if technique_note else b""
    body += words(text("t0"), len(notes) // 8, 1) + notes + words(text("p0"), 0, 3 + len(settings) // 2)
    body += words(147, 0, kind(15, 4), add(4), 146, 0, kind(16, 4), add(3), 27, 0, integer, add(blend))
    body += b"".join(words(state, 0, integer, add(value)) for state, value in zip(settings[::2], settings[1::2]))
    body += words(3 if engine_note else 2, 2)
    for slot, stored in ((1, picture), (5, engine_note[1] if engine_note else "")):
        if slot == 1 or engine_note:
            body += words(slot, len(stored) + 1) + packed(stored) if stored else words(slot, 0)
    body += words(3, len(vertex)) + vertex
    body += words(ABSENT, 0, 0, 2, 1, 5) + packed("Base")
    body += words(0, 0, ABSENT, 0, 0, len(pixel)) + pixel
    return words(0xFEFF0901, len(pool)) + bytes(pool) + body


class Fingerprint(unittest.TestCase):
    def test_the_value_the_game_computes(self) -> None:
        self.assertEqual(ev.effect_version(effect()), (CONTENT, FILTER))
        self.assertEqual(ev.source_version(b"invented\r\nsource\n"), SOURCE)
        self.assertEqual(ev.source_version(b"invented\nsource\n"), SOURCE)

    def test_what_changes_the_picture_changes_it(self) -> None:
        versions = [effect(literal=0.75), effect(tint=0.5), effect(address=3), effect(blend=0)]
        found = {ev.effect_version(data)[0] for data in versions}
        self.assertEqual(len(found - {CONTENT}), len(versions))

    def test_what_the_engine_reads_from_the_file_changes_it(self) -> None:
        layout = "_ALAMO_VERTEX_TYPE"
        found = [ev.effect_version(effect(engine_note=(layout, text)))[0] for text in ("PlainLayout", "SkinnedLayout")]
        found.append(ev.effect_version(effect(picture="invented.tga"))[0])
        self.assertEqual(len(set(found) | {CONTENT}), 4)
        self.assertEqual(found[1], SKINNED)
        self.assertEqual(found[2], PICTURE)

    def test_a_technique_that_depends_on_the_computer_has_none(self) -> None:
        for name in ("VENDOR_FILTER_0", "WaterLOD", "SWVP"):
            with self.assertRaises(ev.EffectError):
                ev.effect_version(effect(technique_note=name))
        self.assertNotEqual(ev.effect_version(effect(technique_note="LOD"))[0], CONTENT)

    def test_a_file_above_the_limit_is_not_taken_apart(self) -> None:
        with self.assertRaisesRegex(ev.EffectError, "larger"):
            ev.effect_version(bytes(ev.MAX_FILE + 1))

    def test_comments_and_the_compiler_do_not(self) -> None:
        self.assertEqual(ev.effect_version(effect(compiler="another compiler, 2.0", remark="a remark")), (CONTENT, FILTER))

    def test_the_texture_filter_is_a_value_of_its_own(self) -> None:
        content, texture_filter = ev.effect_version(effect(texture_filter=1))
        self.assertEqual(content, CONTENT)
        self.assertNotEqual(texture_filter, FILTER)

    def test_a_file_that_cannot_be_read_has_none(self) -> None:
        whole = effect()
        for damaged in (b"", b"text", whole[:-4], whole[:200], effect(end=0)):
            with self.assertRaises(ev.EffectError):
                ev.effect_version(damaged)

    def test_how_the_first_pass_is_drawn(self) -> None:
        phase = "_ALAMO_RENDER_PHASE"
        for word, name in (("Opaque", "solid"), ("transparent", "see_through"), ("TerrainMesh", "terrain_mesh"),
                           ("Heat", "heat"), ("InventedPhase", "solid")):
            self.assertEqual(ev.drawing_settings(effect(engine_note=(phase, word))), "{%s, true, none, 0, back}" % name)
        self.assertEqual(ev.drawing_settings(effect()), "{solid, true, none, 0, back}")
        mixed = (3, 0, 13, 1, 6, 5, 7, 6)
        self.assertEqual(ev.drawing_settings(effect(settings=mixed)), "{solid, false, mix, 0, back}")
        self.assertEqual(ev.drawing_settings(effect(settings=(*mixed, 4, 1, 10, 8, 11, 5, 8, 1))), "{solid, false, mix, 8, nothing}")
        self.assertEqual(ev.drawing_settings(effect(settings=(13, 1, 6, 2, 7, 2))), "{solid, true, add, 0, back}")
        for unknown in (effect(engine_note=(phase, "Water")), effect(settings=(13, 1, 6, 9, 7, 1)),
                        effect(settings=(4, 1, 10, 8, 11, 7)), effect(settings=(8, 3)), b"text"):
            with self.assertRaises(ev.EffectError):
                ev.drawing_settings(unknown)


if __name__ == "__main__":
    unittest.main()