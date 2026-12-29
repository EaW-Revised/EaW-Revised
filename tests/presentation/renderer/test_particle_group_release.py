"""The last member of a particle group: the group's draw goes before the texture (legacy #12671).

A freed texture makes every material that names it wait for an update, and the engine updates the waiting materials when
an instance is freed. Freeing the texture first therefore makes the engine look for a texture that is gone.
"""

from pathlib import Path
import re
import unittest

ADAPTER = Path(__file__).resolve().parents[3] / "src/presentation/godot/particle_adapter.cpp"


def body(source: str, head: str) -> str:
    """The text of one member function, from its head to the brace that closes it."""
    start = source.index(head)
    at = source.index("{", start)
    depth = 0
    for index in range(at, len(source)):
        depth += {"{": 1, "}": -1}.get(source[index], 0)
        if depth == 0:
            return source[at:index + 1]
    raise AssertionError(f"{head} has no end")


class ParticleGroupRelease(unittest.TestCase):
    def setUp(self):
        self.source = ADAPTER.read_text(encoding="utf-8")

    def test_the_draw_goes_before_the_texture(self):
        destroy = body(self.source, "void destroy(const std::uint64_t id)")
        for kind in ("igroup", "group"):
            with self.subTest(kind=kind):
                part = destroy[destroy.index(f"found->second.{kind})"):]
                part = part[:part.index("return;")]
                order = [part.index(text) for text in
                         ("if (last) free_group_draw(", "release_emitter(", f"if (last) erase_{kind}(")]
                self.assertEqual(order, sorted(order))

    def test_the_instance_is_freed_first_and_nothing_else_frees_a_group(self):
        draw = body(self.source, "void free_group_draw(")
        self.assertIn("{instance, geometry, material}", draw)
        for kind in ("igroup", "group"):
            self.assertNotIn("free_rid", body(self.source, f"void erase_{kind}("))
        self.assertEqual(len(re.findall(r"\bfree_group_draw\(", self.source)), 3)  # its definition and the two kinds


if __name__ == "__main__":
    unittest.main()
