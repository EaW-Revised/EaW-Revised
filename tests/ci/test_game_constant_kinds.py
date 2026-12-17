"""GameConstants scalar kinds (src/units/unit_support.cpp, constant_kinds) must follow the engine tag table's value types.

The loader reads each constant the way the original reads its registry type (docs/research/xml-value-leniency.md): a float
takes the leading number, an integer the C integer parse, a boolean the first-letter rule. A scalar the loader reads and does
not list in `constant_kinds` is read as a float, so the engine table must type it as a float (or a unit float): a tag the
engine table does not know at all fails here instead of passing as a default float. The land spelling of a tag that
`domain_variant` renames (src/units/domain_tags.cpp) is held to the same rule, since a land battle reads that name.
"""

import json
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = (ROOT / "src/units/unit_support.cpp").read_text(encoding="utf-8")
DOMAIN_TAGS = (ROOT / "src/units/domain_tags.cpp").read_text(encoding="utf-8")
ENGINE = json.loads((ROOT / "docs/tag-coverage/engine-tags.json").read_text(encoding="utf-8"))["rows"]

KIND_OF_TYPE = {
    "float": "real", "unit float": "real",
    "signed integer": "integer", "unsigned integer": "integer",
    "boolean": "boolean", "boolean bit": "boolean",
    "spline curve": "list", "float sequence": "list", "integer sequence": "list", "linear curve": "list",
}


def registry_types():
    types = {}
    for row in ENGINE:
        if row["table_kind"] == "game-constants":
            types.setdefault(row["tag"].lower(), set()).add(row["value_type"])
    return types


def listed_kinds():
    block = SOURCE[SOURCE.index("constexpr ConstantKindRow constant_kinds[]"):]
    block = block[:block.index("};")]
    return {tag.lower(): kind for tag, kind in re.findall(r'\{"([A-Za-z_0-9]+)", ConstantKind::([a-z]+)\}', block)}


def land_spellings():
    """space spelling -> land spelling for every row of domain_tags.cpp that has a land name."""
    rows = re.findall(r'\{DomainTag::[a-z_]+, "([A-Za-z_0-9]+)", "([A-Za-z_0-9]*)"\}', DOMAIN_TAGS)
    return {space.lower(): land for space, land in rows if land}


def read_scalars():
    tags = []
    for name in ("combat_scalars", "land_formation_scalars", "land_garrison_scalars", "land_ability_scalars"):
        start = SOURCE.index(f"constexpr std::string_view {name}[]")
        body = SOURCE[start:SOURCE.index("};", start)]
        body = re.sub(r"//[^\n]*", "", body)
        tags += re.findall(r'"([A-Za-z_0-9]+)"', body)
    start = SOURCE.index('for (const auto tag : {"WalkAnimationCutoff"')
    tags += re.findall(r'"([A-Za-z_0-9]+)"', SOURCE[start:SOURCE.index("}) {", start)])
    return tags


class GameConstantKinds(unittest.TestCase):
    def test_listed_kinds_match_the_engine_table(self):
        types = registry_types()
        listed = listed_kinds()
        self.assertGreaterEqual(len(listed), 10)
        for tag, kind in listed.items():
            self.assertIn(tag, types, tag)
            self.assertEqual({KIND_OF_TYPE.get(item) for item in types[tag]}, {kind}, tag)

    def test_every_read_scalar_not_listed_is_a_float(self):
        types = registry_types()
        listed = listed_kinds()
        tags = read_scalars()
        self.assertGreaterEqual(len(tags), 60)
        for tag in tags:
            if tag.lower() in listed:
                continue
            self.assertIn(tag.lower(), types, f"{tag}: not in the engine tag table (a missing tag is not a default float)")
            self.assertEqual({KIND_OF_TYPE.get(item) for item in types[tag.lower()]}, {"real"}, tag)

    def test_land_spellings_follow_the_engine_table(self):
        types = registry_types()
        listed = listed_kinds()
        land = land_spellings()
        self.assertGreaterEqual(len(land), 3)
        checked = 0
        for tag in read_scalars():
            spelling = land.get(tag.lower())
            if spelling is None:
                continue
            checked += 1
            self.assertIn(spelling.lower(), types, f"{spelling}: the land spelling of {tag} is not in the engine tag table")
            kinds = {KIND_OF_TYPE.get(item) for item in types[spelling.lower()]}
            self.assertEqual(kinds, {listed.get(spelling.lower(), "real")}, spelling)
        self.assertGreaterEqual(checked, 1, "no GameConstants scalar has a land spelling: the check is vacuous")


if __name__ == "__main__":
    unittest.main()
