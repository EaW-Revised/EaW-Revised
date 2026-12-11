"""Protocol 1.18 over the real load-check helper and a synthetic installation: conflicts, copy reads and Edit as patch."""
import base64
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

import mods_service_contract as contract

SERVICE, HELPER = map(Path, sys.argv[1:3])
contract.SERVICE = SERVICE


def meg(path: Path, files: list) -> None:
    head = struct.pack("<II", len(files), len(files))
    for name, _ in files:
        head += struct.pack("<H", len(name)) + name.encode()
    offset = len(head) + 20 * len(files)
    for index, (_, payload) in enumerate(files):
        head += struct.pack("<IIIII", index + 1, index, len(payload), offset, index)
        offset += len(payload)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(head + b"".join(payload for _, payload in files))


def dat(entries: list) -> bytes:
    out = struct.pack("<I", len(entries))
    for key, value in entries:
        out += struct.pack("<III", zlib.crc32(key.encode()), len(value), len(key))
    out += b"".join(value.encode("utf-16-le") for _, value in entries)
    return out + b"".join(key.encode() for key, _ in entries)


def write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


class ConflictContracts(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="eawr-conflicts-")
        self.root = Path(self.temporary.name).resolve()  # the service reports long names, never 8.3 ones
        self.game, self.user, self.revised = (self.root / name for name in ("game", "user", "revised"))
        self.mod = self.game / "corruption/Mods/Leaf"
        for data in (self.game / "corruption/Data", self.game / "GameData/Data"):
            write(data / "MegaFiles.xml", b"<Mega_Files><File>Data/Config.meg</File></Mega_Files>")
            meg(data / "Config.meg", [("Data/XML/Official.xml", b"<Official/>")])
        (self.game / "corruption/StarWarsG.exe").write_bytes(b"")
        meg(self.game / "corruption/Data/64Patch.meg", [("Data/Art/q.txt", b"official patch")])
        write(self.game / "corruption/Data/Art/shared.txt", b"expansion")
        write(self.game / "corruption/Data/Text/MasterTextFile_ENGLISH.dat", dat([("TEXT_B", "two"), ("TEXT_A", "one")]))
        write(self.mod / "Data/Art/shared.txt", b"leaf bytes")
        write(self.mod / "Data/Text/MasterTextFile_ENGLISH.dat", dat([("TEXT_A", "changed é")]))
        meg(self.mod / "Data/64Patch.meg", [("Data/Art/stand.png", b"x")])
        meg(self.mod / "Data/Extra.meg", [("Data/Art/Hidden.txt", b"never mounted")])
        write(self.revised / "Data/Art/revised.txt", b"revised")
        # Revised sits between the mods and Forces of Corruption: it beats the game, a mod beats it.
        write(self.game / "corruption/Data/Art/rv.txt", b"expansion rv")
        write(self.revised / "Data/Art/rv.txt", b"revised rv")
        write(self.game / "corruption/Data/Art/rv2.txt", b"expansion rv2")
        write(self.revised / "Data/Art/rv2.txt", b"revised rv2")
        write(self.mod / "Data/Art/rv2.txt", b"leaf rv2")
        # A small patch archive whose file the game's own loose copy beats: not a stand-in.
        write(self.game / "corruption/Data/Art/shared2.txt", b"expansion shared2")
        meg(self.mod / "Data/Patch2.meg", [("Data/Art/shared2.txt", b"patched")])
        write(self.user / "eawr-settings.cfg", f"eawr-settings 1\nrevised_layer_path={self.revised}\n".encode())
        self.client = contract.Interactive(args=["--user-data", str(self.user), "--loadcheck-helper", str(HELPER)])
        self.counter = 0
        hello = self.call("hello")
        for name in ("conflicts.overview", "conflicts.page", "copy.list", "copy.read", "copy.strings", "patch.copy"):
            self.assertIn(name, hello["result"]["capabilities"])
        self.ok("game.find", hint=str(self.game))
        self.profile = {"id": "p", "name": "My profile", "layers": [{"key": "mods:Leaf", "root": str(self.mod)}]}
        self.ok("profile.save", profile=self.profile)

    def tearDown(self):
        self.client.close()
        self.client.wait()
        self.temporary.cleanup()

    def call(self, method, **params):
        self.counter += 1
        self.client.send(contract.hello(self.counter, min_minor=18) if method == "hello"
                         else contract.request(self.counter, method, **params))
        while True:
            response = self.client.receive()
            if "event" not in response:
                self.assertEqual(response.get("id"), self.counter)
                return response

    def ok(self, method, **params):
        response = self.call(method, **params)
        self.assertIn("result", response, response)
        return response["result"]

    def ask(self, method, **params):
        return self.ok(method, profile="p", **params)

    def refused(self, code, method, **params):
        response = self.call(method, profile="p", **params)
        self.assertEqual(response.get("error", {}).get("code"), code, response)

    def build(self):
        self.ok("loadcheck.start", profile="p")
        overview = self.ask("conflicts.overview")
        self.assertTrue(overview["ready"], overview)
        return overview

    def copies(self, path):
        return self.ask("copy.list", path=path)["copies"]

    def test_overview_pages_and_reads(self):
        missing = self.ask("conflicts.overview")
        self.assertFalse(missing["ready"])
        self.assertTrue(missing["requires_loadcheck"])
        self.refused("EAWR-MODS-SVC-0005", "conflicts.page", row="mods:Leaf", section="wins")
        overview = self.build()
        rows = {row["row"]: row for row in overview["rows"]}
        self.assertEqual([row["row"] for row in overview["rows"]],
                         ["slot:64patch.meg", "slot:patch2.meg", "mods:Leaf", "builtin:revised", "expansion", "base"])
        small = rows["slot:patch2.meg"]
        self.assertEqual((small["nothing_read"], small["used"]), (True, 0))
        self.assertEqual([(p["row"], p["holder"], p["files"], p["stand_in"]) for p in overview["patches"]],
                         [("slot:64patch.meg", "mods:Leaf", 1, True), ("slot:patch2.meg", "mods:Leaf", 1, False)])
        self.assertEqual(rows["builtin:revised"]["no_conflicts"], 1)
        self.assertEqual(rows["mods:Leaf"]["never_read"], 1)
        self.assertEqual(rows["mods:Leaf"]["never_read_archives"],
                         [{"archive": "Extra.meg", "reason": "unlisted", "cause": "expansion", "files": 1}])
        patch = overview["patches"][0]
        self.assertEqual((patch["holder"], patch["stand_in"], patch["replaced"]),
                         ("mods:Leaf", True, [{"layer": "expansion", "files": 1}]))
        pairs = {(row["winner"], row["loser"]): row for row in overview["pairs"]}
        # rv.txt, and rv2.txt where the leaf beats Revised first: only the next weaker row counts
        self.assertEqual(pairs[("builtin:revised", "expansion")]["files"], 2)
        self.assertEqual(pairs[("mods:Leaf", "builtin:revised")]["files"], 1)
        self.assertEqual(pairs[("expansion", "slot:patch2.meg")]["files"], 1)
        chain = self.copies("data/art/rv2.txt")
        self.assertEqual([(c["row"], c["state"]) for c in chain], [("mods:Leaf", "used"),
                         ("builtin:revised", "overridden"), ("expansion", "overridden")])
        self.assertEqual([(c["row"], c["state"]) for c in self.copies("data/art/rv.txt")],
                         [("builtin:revised", "used"), ("expansion", "overridden")])
        self.assertEqual(pairs[("slot:64patch.meg", "expansion")]["never_read"], 1)
        wins = self.ask("conflicts.page", row="mods:Leaf", section="wins", against="expansion", limit=1)
        self.assertEqual(wins["total"], 2)
        self.assertEqual(wins["items"][0]["path"], "data/art/shared.txt")
        self.assertFalse(wins["items"][0]["identical"])
        more = self.ask("conflicts.page", row="mods:Leaf", section="wins", against="expansion", limit=1,
                        cursor=wins["next_cursor"])
        self.assertEqual(more["items"][0]["path"], "data/text/mastertextfile_english.dat")
        self.assertIsNone(more["next_cursor"])
        self.refused("EAWR-MODS-SVC-0005", "conflicts.page", row="mods:Leaf", section="loses", cursor=wins["next_cursor"])
        dead = self.ask("conflicts.page", row="mods:Leaf", section="never_read")["items"][0]
        self.assertEqual((dead["path"], dead["archive"], dead["reason"], dead["other"]),
                         ("data/art/hidden.txt", "Extra.meg", "unlisted", None))
        used, weaker = self.copies("Data\\Art\\shared.txt")
        self.assertEqual((used["state"], weaker["state"], used["row"], weaker["row"]),
                         ("used", "overridden", "mods:Leaf", "expansion"))
        part = self.ask("copy.read", copy_id=used["copy_id"], offset=5, length=100)
        self.assertEqual((part["total"], base64.b64decode(part["data"])), (10, b"bytes"))
        packed = self.copies("data/art/q.txt")[0]
        self.assertEqual((packed["state"], packed["reason"], packed["cause"]),
                         ("never_read", "replaced", "slot:64patch.meg"))
        self.assertEqual(base64.b64decode(self.ask("copy.read", copy_id=packed["copy_id"], offset=0, length=64)["data"]),
                         b"official patch")
        table = self.copies("data/text/mastertextfile_english.dat")
        first = self.ask("copy.strings", copy_id=table[1]["copy_id"], limit=1)
        self.assertEqual((first["total"], first["rows"]), (2, [["TEXT_A", "one"]]))
        second = self.ask("copy.strings", copy_id=table[1]["copy_id"], limit=1, cursor=first["next_cursor"])
        self.assertEqual(second["rows"], [["TEXT_B", "two"]])
        self.assertEqual(self.ask("copy.strings", copy_id=table[0]["copy_id"])["rows"], [["TEXT_A", "changed é"]])
        self.refused("EAWR-MODS-SVC-0018", "copy.strings", copy_id=used["copy_id"])
        self.refused("EAWR-MODS-SVC-0005", "copy.read", copy_id="nonsense", offset=0, length=1)
        self.refused("EAWR-MODS-SVC-0005", "copy.read", copy_id=used["copy_id"], offset=0, length=524289)
        self.refused("EAWR-MODS-SVC-0005", "copy.read", copy_id=used["copy_id"], offset=0, length=0)
        past = self.ask("copy.read", copy_id=used["copy_id"], offset=10_000, length=64)
        self.assertEqual((past["total"], past["offset"], past["data"]), (10, 10, ""))
        self.refused("EAWR-MODS-SVC-0005", "copy.list", path="data/art/absent.txt")
        # files.page keeps its shape and now shows the Revised layer.
        layers = [layer["key"] for layer in self.ask("files.page")["layers"]]
        self.assertIn("builtin:revised", layers)

    def test_edit_as_patch(self):
        self.build()
        shared = self.copies("data/art/shared.txt")[1]["copy_id"]
        hidden = self.copies("data/art/hidden.txt")[0]["copy_id"]
        folder = self.game / "corruption/Mods/My profile patch"
        dry = self.ask("patch.copy", copy_ids=[shared, hidden], dry_run=True)
        self.assertEqual((dry["files"], dry["bytes"], dry["from_archive"], dry["already_there"], dry["paths"]),
                         (2, len(b"expansion") + len(b"never mounted"), 1, 0, []))
        self.assertFalse(folder.exists())
        before = {path: path.read_bytes() for path in self.mod.rglob("*") if path.is_file()}
        done = self.ask("patch.copy", copy_ids=[shared, hidden])
        self.assertEqual(done["mod_layer"], {"key": "mods:My profile patch", "root": done["folder"]})
        self.assertEqual(Path(done["folder"]), folder)
        self.assertEqual((folder / "Data/Art/shared.txt").read_bytes(), b"expansion")
        self.assertEqual((folder / "Data/Art/Hidden.txt").read_bytes(), b"never mounted")
        self.assertEqual(json.loads((folder / "eawr-patch.json").read_text()), {"profile": "p"})
        self.assertEqual(len(done["paths"]), 2)
        self.assertEqual(before, {path: path.read_bytes() for path in self.mod.rglob("*") if path.is_file()})
        self.assertFalse(list(folder.rglob("*.eawr-part")) + list(folder.rglob("*.source")))
        # The launcher adds the layer; the new folder is a known mod and an edited file stays as it is.
        (folder / "Data/Art/shared.txt").write_bytes(b"edited by the player")
        profile = dict(self.profile, layers=[done["mod_layer"], *self.profile["layers"]])
        self.ok("profile.save", profile=profile)
        self.assertEqual([row["state"] for row in self.ok("profile.load", id="p")["rows"]][:2], ["installed", "installed"])
        self.refused("EAWR-MODS-SVC-0005", "patch.copy", copy_ids=[shared])  # the chain changed
        self.build()
        again = self.ask("patch.copy", copy_ids=[self.copies("data/art/shared.txt")[-1]["copy_id"]])
        self.assertEqual((again["files"], again["already_there"], again["folder"]), (0, 1, done["folder"]))
        self.assertEqual((folder / "Data/Art/shared.txt").read_bytes(), b"edited by the player")

    def test_unwritable_patch_folder_copies_nothing(self):
        folder = self.game / "corruption/Mods/My profile patch"
        write(folder / "eawr-patch.json", b'{"profile":"p"}')
        write(folder / "Data", b"a file where the folder belongs")
        self.build()
        shared = self.copies("data/art/shared.txt")[-1]["copy_id"]
        self.refused("EAWR-MODS-SVC-0017", "patch.copy", copy_ids=[shared])
        self.assertEqual(sorted(path.name for path in folder.rglob("*")), ["Data", "eawr-patch.json"])

    def test_a_foreign_folder_of_that_name_is_left_alone(self):
        foreign = self.game / "corruption/Mods/My profile patch"
        write(foreign / "Data/keep.txt", b"keep")
        self.build()
        done = self.ask("patch.copy", copy_ids=[self.copies("data/art/shared.txt")[0]["copy_id"]])
        self.assertEqual(Path(done["folder"]).name, "My profile patch 2")
        self.assertEqual([path.name for path in (foreign / "Data").iterdir()], ["keep.txt"])


    def test_unsafe_member_names_are_refused_and_nothing_is_written(self):
        meg(self.mod / "Data/Odd.meg", [("Data/Art/bad:name.txt", b"a"), ("Data/Art/CON.txt", b"b"),
                                        ("Data/Art/good.txt", b"c")])
        self.build()
        folder = self.game / "corruption/Mods/My profile patch"
        good = self.copies("data/art/good.txt")[0]["copy_id"]
        for name in ("data/art/bad:name.txt", "data/art/con.txt"):
            bad = self.copies(name)[0]["copy_id"]
            self.refused("EAWR-MODS-SVC-0005", "patch.copy", copy_ids=[good, bad])
        self.assertFalse(folder.exists())
        self.assertEqual(self.ask("patch.copy", copy_ids=[good])["files"], 1)

    def test_a_link_inside_the_patch_mod_is_refused(self):
        self.build()
        shared = self.copies("data/art/shared.txt")[1]["copy_id"]
        folder = self.game / "corruption/Mods/My profile patch"
        outside = self.root / "outside"
        outside.mkdir()
        write(folder / "eawr-patch.json", b'{"profile":"p"}')
        (folder / "Data").mkdir()
        link = folder / "Data/Art"
        if sys.platform == "win32":
            made = subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(outside)], capture_output=True).returncode == 0
        else:
            os.symlink(outside, link)
            made = True
        if not made:
            self.skipTest("cannot create a link here")
        self.refused("EAWR-MODS-SVC-0005", "patch.copy", copy_ids=[shared])
        self.assertEqual(list(outside.iterdir()), [])

    def test_a_running_profile_locks_the_patch_mod_but_not_a_dry_run(self):
        self.build()
        shared = self.copies("data/art/shared.txt")[1]["copy_id"]
        write(self.user / "launcher/game-running.json", json.dumps(
            {"profile": "p", "pid": os.getpid(), "process_start_time": contract.own_start_time()}).encode())
        self.refused("EAWR-MODS-SVC-0016", "patch.copy", copy_ids=[shared])
        self.assertEqual(self.ask("patch.copy", copy_ids=[shared], dry_run=True)["files"], 1)
        self.assertFalse((self.game / "corruption/Mods/My profile patch").exists())

    def test_a_part_left_by_a_crash_does_not_block_the_copy(self):
        self.build()
        shared = self.copies("data/art/shared.txt")[1]["copy_id"]
        folder = self.game / "corruption/Mods/My profile patch"
        write(folder / "eawr-patch.json", b'{"profile":"p"}')
        write(folder / "Data/Art/shared.txt.eawr-part", b"half a file")
        self.assertEqual(self.ask("patch.copy", copy_ids=[shared])["files"], 1)
        self.assertEqual((folder / "Data/Art/shared.txt").read_bytes(), b"expansion")
        self.assertFalse(list(folder.rglob("*.eawr-part")))

    def test_archives_of_one_name_in_two_folders_are_two_entries(self):
        meg(self.mod / "Data/Megs/Dup.meg", [("Data/Art/one.txt", b"1")])
        meg(self.mod / "Data/Other/Dup.meg", [("Data/Art/two.txt", b"2")])
        overview = self.build()
        rows = {row["row"]: row for row in overview["rows"]}
        archives = {(a["archive"], a["files"]) for a in rows["mods:Leaf"]["never_read_archives"]}
        self.assertEqual(archives, {("Extra.meg", 1), ("Megs/Dup.meg", 1), ("Other/Dup.meg", 1)})
        items = self.ask("conflicts.page", row="mods:Leaf", section="never_read")["items"]
        self.assertEqual({(i["path"], i["archive"]) for i in items},
                         {("data/art/hidden.txt", "Extra.meg"), ("data/art/one.txt", "Megs/Dup.meg"),
                          ("data/art/two.txt", "Other/Dup.meg")})

if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
