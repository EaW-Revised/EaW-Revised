"""A tool split into modules keeps each name's real module (legacy #1174, T12-3).

The entry files re-export what the split moved out. Rewriting `__module__` on those names says
they live where they don't, and nothing reads the rewritten value."""

import ast
import pathlib
import unittest

TOOLS = pathlib.Path(__file__).resolve().parents[2] / "tools"


def rewrites(source: str) -> list[int]:
    """The lines that assign to some object's __module__."""
    return [node.lineno for node in ast.walk(ast.parse(source)) if isinstance(node, ast.Attribute)
            and node.attr == "__module__" and isinstance(node.ctx, ast.Store)]


class ToolFacadeTests(unittest.TestCase):
    def test_the_check_sees_an_assignment_and_ignores_a_read(self):
        self.assertEqual(rewrites("a = b.__module__\nb.__module__ = __name__\n"), [2])

    def test_no_tool_rewrites_the_module_of_a_name(self):
        found = {}
        for path in sorted(TOOLS.rglob("*.py")):
            lines = rewrites(path.read_text(encoding="utf-8-sig"))
            if lines:
                found[path.relative_to(TOOLS).as_posix()] = lines
        self.assertEqual(found, {})


if __name__ == "__main__":
    unittest.main()
