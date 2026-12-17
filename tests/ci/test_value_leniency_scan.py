"""The value-leniency scan (tools/inventory/value_leniency_scan.py) on a synthetic tree: it names each pattern a strict reader would refuse."""

import json
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "inventory"))

import value_leniency_scan as scan  # noqa: E402

TAGS = [
    ("Fire_Cone_Height", "float"), ("Fire_Cone_Width", "float"), ("Fire_Range_Distance", "float"),
    ("Fire_Pulse_Delay_Seconds", "float"), ("Defense_Duration_In_Secs", "float"), ("Max_Squad_Size", "unsigned integer"),
    ("Build_Time_Seconds", "signed integer"), ("Is_Escort", "boolean"), ("Turret_Rest_Angle", "3D vector"),
    ("Squadron_Units", "object reference sequence"),
]

# One synthetic value per pattern of the step-1 list; no text of any mod.
XML = """<Test_Objects>
  <Item Name="A">
    <Fire_Cone_Height>130.0.0</Fire_Cone_Height>
    <Fire_Cone_Width></Fire_Cone_Width>
    <Fire_Range_Distance>   </Fire_Range_Distance>
    <Fire_Pulse_Delay_Seconds>O.5</Fire_Pulse_Delay_Seconds>
    <Defense_Duration_In_Secs>999999999999999</Defense_Duration_In_Secs>
    <Max_Squad_Size>-1</Max_Squad_Size>
    <Build_Time_Seconds>12.5</Build_Time_Seconds>
    <Is_Escort>Nos</Is_Escort>
    <Turret_Rest_Angle>- 0.0, 0.0, 0.0</Turret_Rest_Angle>
    <Squadron_Units>Alpha, Beta,</Squadron_Units>
    <Fire_Cone_Height>TBD</Fire_Cone_Height>
    <Fire_Range_Distance>1100.0f</Fire_Range_Distance>
  </Item>
</Test_Objects>
"""


class ValueLeniencyScan(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        root = pathlib.Path(self.dir.name)
        (root / "tags.json").write_text(
            json.dumps({"rows": [{"tag": tag, "value_type": kind} for tag, kind in TAGS]}), encoding="utf-8")
        (root / "layer").mkdir()
        (root / "layer" / "objects.xml").write_text(XML, encoding="utf-8")
        self.result = scan.run({"synthetic": root / "layer"}, root / "tags.json")

    def classes(self):
        return {(row["tag"], row["class"]): row["count"] for row in self.result["rows"]}

    def test_each_strict_reader_pattern_is_named(self):
        found = self.classes()
        for key in [
            ("Fire_Cone_Height", "number-then-text"), ("Fire_Cone_Height", "TBD"), ("Fire_Cone_Width", "empty"),
            ("Fire_Range_Distance", "whitespace-only"), ("Fire_Pulse_Delay_Seconds", "non-numeric-text"),
            ("Defense_Duration_In_Secs", "out-of-Q24-range"), ("Max_Squad_Size", "negative-in-unsigned-tag"),
            ("Build_Time_Seconds", "fraction-in-integer-tag"), ("Is_Escort", "other:Nos"),
            ("Turret_Rest_Angle", "component-not-a-number"), ("Squadron_Units", "trailing-separator"),
        ]:
            self.assertIn(key, found, key)

    def test_clean_and_suffixed_values_are_not_reported(self):
        self.assertNotIn(("Fire_Range_Distance", "plain"), self.classes())
        self.assertNotIn(("Fire_Range_Distance", "number-then-text"), self.classes())

    def test_output_carries_no_more_than_a_short_value(self):
        for row in self.result["rows"]:
            for example in row["examples"]:
                self.assertLessEqual(len(example.split(">", 2)[-1]), 45)


if __name__ == "__main__":
    unittest.main()
