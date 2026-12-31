"""Protocol 1.20 and 1.21 over the real helper and a synthetic installation: patches.list, patches.draft, patches.save and the load check."""
import base64
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

import mods_service_contract as contract
from conflicts_contract import meg, write

SERVICE, HELPER = map(Path, sys.argv[1:3])
contract.SERVICE = SERVICE
CONSTANTS = b"<GameConstants>\r\n\t<Queue>5</Queue>\r\n\t<Range>2000</Range>\r\n</GameConstants>\r\n"
SCRIPT = b"function A()\n  x = 1\nend\n"


def patch(path, change):
    return f'<patch><file path="{path}">{change}</file></patch>'.encode()


class PatchContracts(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="eawr-patches-")
        self.root = Path(self.temporary.name).resolve()
        self.user, self.game = self.root / "user", self.root / "game"
        for data in (self.game / "corruption/Data", self.game / "GameData/Data"):
            write(data / "MegaFiles.xml", b"<Mega_Files><File>Data/Config.meg</File></Mega_Files>")
            meg(data / "Config.meg", [("Data/Text/A.txt", b"a")])
        (self.game / "corruption/StarWarsG.exe").write_bytes(b"")
        mods = self.game / "corruption/Mods"
        self.mod, self.submod, self.outside = mods / "Mod", mods / "Submod", self.root / "Outside"
        write(self.mod / "Data/Xml/GameConstants.xml", CONSTANTS)
        write(self.mod / "Data/Scripts/A.lua", SCRIPT)
        write(self.submod / "Data/EAWR/Patches/queue.eawpatch", patch("Xml/GameConstants.xml", '<set sel="/GameConstants/Queue" value="15"/>'))
        write(self.submod / "Data/EAWR/Patches/code.eawpatch", patch("Scripts/A.lua", "<append>y = = 1</append>"))
        write(self.submod / "Data/EAWR/Patches/gone.eawpatch", patch("Xml/GameConstants.xml", '<remove sel="/GameConstants/Old"/>'))
        write(self.outside / "Data/Xml/GameConstants.xml", CONSTANTS.replace(b"2000", b"1"))
        self.client = contract.Interactive(args=["--user-data", str(self.user), "--loadcheck-helper", str(HELPER),
                                                 "--records-helper", str(HELPER)])
        self.counter = 0
        self.ok("hello")
        self.ok("game.find", hint=str(self.game))
        self.ok("mods.discover", manual_folders=[str(self.outside)])
        self.save(["mods:Submod", "mods:Mod"])

    def tearDown(self):
        self.client.close()
        self.client.wait()
        self.temporary.cleanup()

    def save(self, keys):
        roots = {"mods:Submod": self.submod, "mods:Mod": self.mod, "manual:Outside": self.outside}
        self.ok("profile.save", profile={"id": "p", "name": "P", "layers": [{"key": key, "root": str(roots[key])} for key in keys],
                                         "launch": {"frame_rate_limit": 60}})

    def call(self, method, **params):
        self.counter += 1
        self.client.send(contract.hello(self.counter, min_minor=20) if method == "hello" else contract.request(self.counter, method, **params))
        while True:
            response = self.client.receive()
            if "event" not in response:
                return response

    def ok(self, method, **params):
        response = self.call(method, **params)
        self.assertIn("result", response, response)
        return response["result"]

    def refused(self, method, reason, /, code="EAWR-MODS-SVC-0005", **params):
        response = self.call(method, **params)
        self.assertEqual(response.get("error", {}).get("code"), code, response)
        self.assertIn(reason, response["error"]["message"])

    def test_features_of_a_chain(self):
        found = self.ok("patches.list", profile="p")
        rows = {row["name"]: row for row in found["features"]}
        self.assertEqual(sorted(rows), ["code", "gone", "queue"])
        self.assertEqual((found["unfit"], found["left_out"]), (2, 0))
        self.assertEqual((rows["queue"]["state"], rows["queue"]["problem"], rows["queue"]["files"], rows["queue"]["layer"]),
                         ("fits", None, ["data/xml/gameconstants.xml"], "mods:Submod"))
        self.assertEqual(rows["gone"]["state"], "unfit")
        self.assertIn("/GameConstants/Old", rows["gone"]["problem"])
        self.assertIn("does not compile", rows["code"]["problem"])
        self.save(["mods:Mod"])
        self.assertEqual(self.ok("patches.list", profile="p")["features"], [])

    def test_identical_append_is_reported(self):
        write(self.submod / "Data/EAWR/Patches/code.eawpatch",
              patch("Scripts/A.lua", '<append adds="A">function A() x=1 end</append>'))
        row = next(r for r in self.ok("patches.list", profile="p")["features"] if r["name"] == "code")
        self.assertEqual(row["state"], "fits")
        self.assertEqual(row["notes"], ["scripts/a.lua: already in the mod: A"])
        report = self.ok("loadcheck.start", profile="p")["report"]
        group = next(d for d in report["diagnostics"] if d["code"] == "EAWR-VFS-0016")
        self.assertEqual(group["severity"], "info")
        self.assertIn("code has an append already in the mod", group["examples"][0])
        summary = self.ok("loadnotes.read", profile="p")["report"]
        self.assertTrue(any("already in the mod" in note["message"] for group in summary["groups"] for note in group["notes"]))

    def test_a_patch_from_an_edited_copy(self):
        write(self.submod / "Data/XML/gameconstants.xml", CONSTANTS.replace(b"2000", b"750"))
        self.assertIn("already patches", self.ok("patches.draft", profile="p", layer="mods:Submod", path="data/xml/gameconstants.xml")["problem"])
        for name in ("queue", "gone"):
            (self.submod / f"Data/EAWR/Patches/{name}.eawpatch").unlink()
        draft = self.ok("patches.draft", profile="p", layer="mods:Submod", path="data/xml/gameconstants.xml")
        self.assertEqual((draft["problem"], draft["changes"], draft["base_layer"]), (None, 1, "mods:Mod"))
        self.assertIn('old="2000" value="750"', draft["text"])
        self.assertTrue((self.submod / "Data/XML/gameconstants.xml").is_file())

        save = dict(profile="p", layer="mods:Submod", path="data/xml/gameconstants.xml", name="range", text=draft["text"])
        self.refused("patches.save", "name must be", **dict(save, name="../x"))
        self.refused("patches.save", "already has a patch", **dict(save, name="code"))
        self.refused("patches.save", "no copy", **dict(save, path="data/xml/other.xml"))
        self.refused("patches.save", "unsafe", **dict(save, path="data/../x.xml"))
        self.refused("patches.save", "patch file", **dict(save, text="x"))
        saved = self.ok("patches.save", **save)
        self.assertEqual(Path(saved["file"]).read_text(encoding="utf-8"), draft["text"])
        self.assertEqual(Path(saved["file"]), self.submod / "Data/EAWR/Patches/range.eawpatch")
        self.assertEqual(Path(saved["kept_copy"]).read_bytes(), CONSTANTS.replace(b"2000", b"750"))
        self.assertEqual(Path(saved["kept_copy"]).parts[len(self.submod.parts)], "Edited copies")
        self.assertFalse((self.submod / "Data/XML/gameconstants.xml").exists())
        self.assertEqual((self.mod / "Data/Xml/GameConstants.xml").read_bytes(), CONSTANTS)
        states = {row["name"]: row["state"] for row in self.ok("patches.list", profile="p")["features"]}
        self.assertEqual(states["range"], "fits")

        # Again: the first kept copy stays. (Where case counts, the mod now has the folders XML, empty, and Xml.)
        Path(saved["file"]).unlink()
        write(self.submod / "Data/Xml/GameConstants.xml", CONSTANTS.replace(b"2000", b"900"))
        again = self.ok("patches.draft", profile="p", layer="mods:Submod", path="data/xml/gameconstants.xml")
        second = self.ok("patches.save", **dict(save, text=again["text"]))
        self.assertNotEqual(second["kept_copy"], saved["kept_copy"])
        self.assertTrue(Path(saved["kept_copy"]).is_file())

    def data_folders(self, mod):
        return sorted(path.name for path in mod.iterdir() if path.name.lower() == "data")

    def test_a_patch_goes_into_the_data_folder_the_mod_has(self):
        """#12748: on a case-sensitive disk a second folder Data would hide the mod's own files."""
        for spelling in ("data", "DATA"):
            with self.subTest(spelling=spelling):
                shutil.rmtree(self.submod)
                write(self.submod / spelling / "xml/gameconstants.xml", CONSTANTS.replace(b"2000", b"750"))
                write(self.submod / spelling / "Scripts/A.lua", SCRIPT + b"-- own\n")
                write(self.submod / spelling / "eawr/patches/old.eawpatch", patch("Scripts/A.lua", "<append>y = 1</append>"))
                draft = self.ok("patches.draft", profile="p", layer="mods:Submod", path="data/xml/gameconstants.xml")
                save = dict(profile="p", layer="mods:Submod", path="data/xml/gameconstants.xml", name="range", text=draft["text"])
                self.refused("patches.save", "already has a patch", **dict(save, name="old"))
                saved = self.ok("patches.save", **save)
                self.assertEqual(self.data_folders(self.submod), [spelling])
                self.assertEqual(Path(saved["file"]), self.submod / spelling / "eawr/patches/range.eawpatch")
                self.assertEqual(Path(saved["file"]).read_text(encoding="utf-8"), draft["text"])
                self.assertFalse((self.submod / spelling / "xml/gameconstants.xml").exists())
                states = {row["name"]: row["state"] for row in self.ok("patches.list", profile="p")["features"]}
                self.assertEqual(states.get("range"), "fits")
                # The mod's own files are still in the merged view.
                self.ok("loadcheck.start", profile="p")
                copies = self.ok("copy.list", profile="p", path="data/scripts/a.lua")["copies"]
                self.assertIn("mods:Submod", [copy["layer"] for copy in copies])

    def test_a_copy_goes_into_the_data_folder_the_patch_mod_has(self):
        self.save(["mods:Mod"])
        self.ok("loadcheck.start", profile="p")
        own = lambda path: self.ok("copy.list", profile="p", path=path)["copies"][0]["copy_id"]
        done = self.ok("patch.copy", profile="p", copy_ids=[own("data/scripts/a.lua")])
        folder = Path(done["folder"])
        self.assertEqual(self.data_folders(folder), ["Data"]) # a new mod keeps the usual name
        (folder / "Data").rename(folder / "other")
        (folder / "other").rename(folder / "data")
        (folder / "data/Scripts/A.lua").rename(folder / "data/Scripts/a.LUA")
        again = self.ok("patch.copy", profile="p", copy_ids=[own("data/scripts/a.lua"), own("data/xml/gameconstants.xml")])
        self.assertEqual((again["files"], again["already_there"]), (1, 1))
        self.assertEqual(self.data_folders(folder), ["data"])
        self.assertEqual((folder / "data/Xml/GameConstants.xml").read_bytes(), CONSTANTS)

    def test_patched_files_in_the_conflict_view(self):
        path, merged = "data/xml/gameconstants.xml", CONSTANTS.replace(b">5<", b">15<")
        weak = self.root / "Outside"
        (weak / "Data/Xml/GameConstants.xml").unlink()
        write(weak / "Data/EAWR/Patches/tray.eawpatch", patch("Xml/GameConstants.xml", '<set sel="/GameConstants/Queue" value="9"/>'))
        self.save(["mods:Submod", "manual:Outside", "mods:Mod"])
        self.ok("loadcheck.start", profile="p")
        page = lambda row, section, **more: self.ok("conflicts.page", profile="p", row=row, section=section, hide_identical=True, **more)["items"]
        overview = self.ok("conflicts.overview", profile="p")
        rows = {row["row"]: row for row in overview["rows"]}
        self.assertEqual((overview["index_version"], rows["mods:Submod"]["wins"], rows["mods:Mod"]["nothing_read"]), (3, 2, False))
        self.assertIn({"winner": "mods:Submod", "loser": "mods:Mod", "files": 1, "never_read": 0}, overview["pairs"])
        over_mod, over_weak = page("mods:Submod", "wins")
        self.assertEqual([(i["path"], i["other"], i["partial"], i["identical"]) for i in (over_mod, over_weak)],
                         [(path, "mods:Mod", False, False), (path, "manual:Outside", True, False)])
        # Only the feature that fits: "gone" and "code" of the same submod do not.
        self.assertEqual(over_mod["patches"], [{"feature": "queue", "changes": 1, "edits": [
            {"action": "set", "place": "/GameConstants/Queue", "before": "9", "after": "15",
             "replaces": {"layer": "manual:Outside", "feature": "tray"}}]}])
        self.assertIsNone(over_mod["other_patches"])
        self.assertEqual(over_weak["other_patches"][0]["feature"], "tray")
        self.assertEqual([(i["other"], i["other_patches"][0]["feature"]) for i in page("mods:Mod", "loses")], [("manual:Outside", "tray"), ("mods:Submod", "queue")])
        self.assertEqual(rows["mods:Mod"]["loses"], 2)
        self.assertEqual(page("mods:Mod", "loses", against="mods:Submod")[0]["other_patches"], over_mod["patches"])
        self.assertTrue(page("manual:Outside", "loses")[0]["partial"])
        self.assertNotIn("patches", page("mods:Submod", "no_conflicts")[0])

        copies = self.ok("copy.list", profile="p", path=path)["copies"]
        self.assertEqual([(c["row"], c["state"], c.get("patched_by")) for c in copies],
                         [("mods:Submod", "used", ["queue"]), ("manual:Outside", "overridden", ["tray"]), ("mods:Mod", "overridden", None)])
        self.assertEqual(copies[0]["copy_id"], over_mod["copy_id"])
        read = lambda copy, offset=0: base64.b64decode(self.ok("copy.read", profile="p", copy_id=copy, offset=offset, length=4096)["data"])
        self.assertEqual((read(copies[0]["copy_id"]), read(copies[0]["copy_id"], 10), read(copies[2]["copy_id"])), (merged, merged[10:], CONSTANTS))

        # "Edit as patch" gives the file as the game reads it, and the new full copy then says so.
        done = self.ok("patch.copy", profile="p", copy_ids=[copies[0]["copy_id"]])
        written = Path(done["folder"]) / "Data/Xml/GameConstants.xml"
        self.assertEqual((done["files"], done["bytes"], written.read_bytes()), (1, len(merged), merged))
        self.assertEqual((self.mod / "Data/Xml/GameConstants.xml").read_bytes(), CONSTANTS)
        roots = {"mods:Submod": self.submod, "mods:Mod": self.mod}
        self.ok("profile.save", profile={"id": "p", "name": "P", "launch": {"frame_rate_limit": 60},
            "layers": [done["mod_layer"], *({"key": key, "root": str(root)} for key, root in roots.items())]})
        self.ok("loadcheck.start", profile="p")
        lost = page("mods:Submod", "loses")[0]
        self.assertEqual((lost["other"], lost["partial"], lost["patches"][0]["feature"]), (done["mod_layer"]["key"], False, "queue"))

    def test_only_the_authors_own_mods_are_written(self):
        self.save(["manual:Outside", "mods:Mod"])
        draft = self.ok("patches.draft", profile="p", layer="manual:Outside", path="data/xml/gameconstants.xml")
        self.assertIsNone(draft["problem"])
        self.refused("patches.save", "Mods folder", profile="p", layer="manual:Outside", path="data/xml/gameconstants.xml", name="x", text=draft["text"])
        self.refused("patches.save", "not in the profile", profile="p", layer="mods:Submod", path="data/xml/gameconstants.xml", name="x", text=draft["text"])
        self.assertTrue((self.outside / "Data/Xml/GameConstants.xml").is_file())


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
