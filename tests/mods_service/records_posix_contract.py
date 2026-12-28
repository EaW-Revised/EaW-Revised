"""The records helper of eawr_loadcheck driven directly on POSIX (the full protocol suite is Windows only).

Checks the index, its filters and records.get on a small synthetic chain, and on Linux that the index does not keep the
tag values of every object (#5649).
"""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

KEY = "0" * 64
SHIPS = 400
TEXT = 30_000


def unit(name, tags="", base=None):
    parent = f"<Variant_Of_Existing_Type>{base}</Variant_Of_Existing_Type>" if base else ""
    return f'<SpaceUnit Name="{name}">{parent}{tags}</SpaceUnit>'


def write_chain(root, bulk=False):
    """FoC and EaW data plus two mod layers, `leaf` over `parent`. Returns the profile file and the game folder."""
    game, leaf, parent = root / "game", root / "leaf", root / "parent"
    for data in (game / "GameData/Data", game / "corruption/Data"):
        (data / "XML").mkdir(parents=True)
        (data / "MegaFiles.xml").write_text("<Mega_Files><File>fixture.meg</File></Mega_Files>")
        name, payload = b"Data/XML/fixture.xml", b"<Fixture/>"
        archive = struct.pack("<IIH", 1, 1, len(name)) + name
        archive += struct.pack("<IIIII", 0x12345678, 0, len(payload), 8 + 2 + len(name) + 20, 0) + payload
        (data / "fixture.meg").write_bytes(archive)
    for mod in (leaf, parent):
        (mod / "Data/XML").mkdir(parents=True)
    (game / "corruption/StarWarsG.exe").write_bytes(b"")
    stock = game / "corruption/Data/XML"
    for file, tag in {"HardPointDataFiles": "Hard_Point_Files", "FactionFiles": "Faction_Files",
                      "CampaignFiles": "Campaign_Files", "SFXEventFiles": "SFXEvent_Files"}.items():
        (stock / f"{file}.xml").write_text(f"<{tag}/>")

    def objects(folder, file, units):
        (folder / file).write_text("<Objects>" + "".join(units) + "</Objects>")

    def registry(folder, *files):
        (folder / "GameObjectFiles.xml").write_text(
            "<Game_Object_Files>" + "".join(f"<File>{file}</File>" for file in files) + "</Game_Object_Files>")

    if bulk:
        ships = [unit(f"Ship_{i}", f"<Text>{i} {'x' * TEXT}</Text>") for i in range(SHIPS)]
        registry(stock, "objects.xml")
        objects(stock, "objects.xml", ships)
        objects(leaf / "Data/XML", "objects.xml", ships)
    else:
        registry(stock, "objects.xml", "removed.xml")
        objects(stock, "objects.xml", [unit("A", "<Old>old</Old><Speed>1</Speed><Same>same</Same>"),
                                       unit("Base", "<Inherited>base</Inherited><Speed>5</Speed>"),
                                       unit("Untouched", "<Speed>7</Speed>")])
        objects(stock, "removed.xml", [unit("Removed", "<Old>removed</Old>")])
        registry(leaf / "Data/XML", "objects.xml")
        big = "".join(f"<T{i}>{'x' * 40000}</T{i}>" for i in range(40))
        objects(leaf / "Data/XML", "objects.xml", [
            unit("Base", "<Inherited>base</Inherited>"),
            unit("A", '<Speed>3</Speed><Same>same</Same><Empty/><Nested><Child Flag="yes">value</Child></Nested>', "Base"),
            unit("Untouched", "<Speed>7</Speed>"),
            unit("Orphan", "<Speed>9</Speed>", "Nowhere"), unit("Big", big)])
        objects(parent / "Data/XML", "objects.xml", [unit("A", "<Speed>2</Speed><Same>same</Same>")])
    profile = root / "profile.json"
    profile.write_text(json.dumps({"format": "eawr-mod-profile", "version": 1, "id": "synthetic", "name": "synthetic",
                                   "layers": [{"key": "manual:leaf", "root": str(leaf)},
                                              {"key": "manual:parent", "root": str(parent)}]}))
    return profile, game


class Helper:
    def __init__(self, program, profile, game):
        self.process = subprocess.Popen([program, "--records", str(profile), str(game), KEY],
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8")
        self.at_index = None

    def memory(self, field):
        status = Path(f"/proc/{self.process.pid}/status").read_text()
        return next(int(line.split()[1]) for line in status.splitlines() if line.startswith(field)) * 1024

    def raw(self, method, **params):
        self.process.stdin.write(json.dumps({"method": method, "params": params}) + "\n")
        self.process.stdin.flush()
        while True:
            line = self.process.stdout.readline()
            assert line, "the helper ended without an answer"
            if "stage" not in json.loads(line):
                return line
            if '"stage":"index"' in line and sys.platform == "linux":
                self.at_index = self.memory("VmRSS")

    def ask(self, method, **params):
        answer = json.loads(self.raw(method, **params))
        assert "result" in answer, answer
        return answer["result"]

    def close(self):
        self.process.stdin.close()
        assert self.process.wait(timeout=60) == 0


def check_answers(program, root):
    helper = Helper(program, *write_chain(root))

    def ids(**filters):
        return [row["id"] for row in helper.ask("records.index", limit=500, filters=filters)["rows"]]

    page = helper.ask("records.index", limit=500)
    assert [row["id"] for row in page["rows"]] == ["A", "Base", "Big", "Orphan", "Removed", "Untouched"], page
    rows = {row["id"]: row for row in page["rows"]}
    assert [name for name, row in rows.items() if "diagnostic" in row] == ["Orphan"], rows
    assert ids(tag="speed") == ["A", "Base", "Untouched"]
    assert ids(changed_by_layer="manual:leaf") == ["A", "Big"]
    assert ids(changed_by_layer="manual:parent") == ["A"]
    assert ids(changed_by_layer="manual:parent", tag="same") == []  # the parent repeats the stock value
    assert ids(changed_by_layer="nobody") == []
    assert ids(several_mods_same_tag=True) == ["A"]
    assert ids(several_mods_same_tag=True, tag="nested") == []
    assert ids(dropped=True) == ["A", "Base", "Removed"]
    assert ids(dropped=True, tag="speed") == ["Base"]
    assert ids(object="as", tag="inherited") == ["Base"]

    detail = helper.ask("records.get", id="a", category="game_objects")
    tags = {tag["tag"]: tag for tag in detail["tags"]}
    assert detail["variant_chain"] == ["A", "Base"], detail
    assert {name: tag["how"] for name, tag in tags.items()} == {
        "Empty": "added", "Inherited": "inherited", "Nested": "added", "Old": "dropped", "Same": "added",
        "Speed": "added", "Variant_Of_Existing_Type": "dropped"}, tags
    assert tags["Speed"]["effective"][0]["node"]["raw_text"] == "3" and tags["Speed"]["vanilla"][0]["node"]["raw_text"] == "1"
    assert [(row["object_id"], row["source"]["layer_id"]) for row in tags["Speed"]["authored"]] == [
        ("Base", "expansion"), ("A", "expansion"), ("A", "manual:parent"), ("A", "manual:leaf")], tags["Speed"]["authored"]
    assert [row["object_id"] for row in tags["Inherited"]["authored"]] == ["Base", "Base"], tags["Inherited"]
    counts = helper.ask("records.index", filters={"object": "a", "tag": "nested"})["counts"]
    assert counts == {how: sum(tag["how"] == how for tag in tags.values()) for how in counts}, counts

    orphan = helper.ask("records.get", id="Orphan", category="game_objects")
    assert orphan["tags"] == [] and orphan["diagnostic"]["code"] == "EAWR-XML-0008", orphan
    # A long object comes in parts; another object in between does not disturb them.
    seen, offset = [], 0
    while True:
        part = helper.ask("records.get", id="Big", category="game_objects", **({"tag_offset": offset} if offset else {}))
        seen += [tag["tag"] for tag in part["tags"]]
        assert part["tag_count"] == 40 and part["tag_offset"] == offset
        assert helper.ask("records.get", id="A", category="game_objects") == detail
        if not part.get("truncated"):
            break
        offset = part["next_tag_offset"]
    assert offset and sorted(seen) == sorted(f"T{i}" for i in range(40)), seen
    helper.close()


def check_memory(program, root):
    helper = Helper(program, *write_chain(root, bulk=True))
    assert helper.ask("records.index", limit=1)["total"] == SHIPS
    growth, texts = helper.memory("VmHWM") - helper.at_index, SHIPS * TEXT
    print(f"index stage: {growth / 1e6:.1f} MB more for {texts / 1e6:.1f} MB of tag text a layer")
    # Kept values cost several times the text (vanilla, authored, effective and the resolved objects).
    assert growth < 3 * texts, growth
    helper.close()


def main():
    for check in [check_answers] + ([check_memory] if sys.platform == "linux" else []):
        with tempfile.TemporaryDirectory() as folder:
            check(sys.argv[1], Path(folder).resolve())
    print("records helper contract passed")


if __name__ == "__main__":
    main()
