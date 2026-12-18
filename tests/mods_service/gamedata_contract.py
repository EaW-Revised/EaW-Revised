"""Protocol 1.19 over the real helper and a synthetic installation: game.find's edition, launch.game_data, gamedata.report."""
from pathlib import Path
import sys
import tempfile
import unittest

import mods_service_contract as contract
from conflicts_contract import meg, write

SERVICE, HELPER = map(Path, sys.argv[1:3])
contract.SERVICE = SERVICE
MAPS = "Data/Art/Maps/"


class GameDataContracts(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="eawr-gamedata-")
        self.root = Path(self.temporary.name).resolve()
        self.user, self.mod = self.root / "user", self.root / "mod"
        write(self.mod / MAPS / "_MP_Space_One.ted", b"mod")
        self.client = contract.Interactive(args=["--user-data", str(self.user), "--loadcheck-helper", str(HELPER),
                                                 "--records-helper", str(HELPER)])
        self.counter = 0

    def tearDown(self):
        self.client.close()
        self.client.wait()
        self.temporary.cleanup()

    def game(self, name, patched):
        game = self.root / name
        for data in (game / "corruption/Data", game / "GameData/Data"):
            write(data / "MegaFiles.xml", b"<Mega_Files><File>Data/Maps.meg</File></Mega_Files>")
            meg(data / "Maps.meg", [(MAPS + "_MP_Space_One.ted", b"old one"), (MAPS + "_MP_Space_Two.ted", b"old two"),
                                    (MAPS + "Planet.ted", b"old planet"), (MAPS + "Same.ted", b"same")])
            if patched:
                meg(data / "Patch2.meg", [(MAPS + "_MP_Space_One.ted", b"new one"), (MAPS + "_MP_Space_Two.ted", b"new two!"),
                                          (MAPS + "Planet.ted", b"new planet"), (MAPS + "Same.ted", b"same"), ("Data/XML/A.xml", b"<A/>")])
                meg(data / "64Patch.meg", [("Data/Scripts/a.lua", b"-- text")])
        (game / "corruption/StarWarsG.exe").write_bytes(b"")
        return game

    def call(self, method, **params):
        self.counter += 1
        self.client.send(contract.hello(self.counter, min_minor=19) if method == "hello" else contract.request(self.counter, method, **params))
        while True:
            response = self.client.receive()
            if "event" not in response:
                return response

    def ok(self, method, **params):
        response = self.call(method, **params)
        self.assertIn("result", response, response)
        return response["result"]

    def test_edition_choice_and_report(self):
        self.assertIn("gamedata.report", self.ok("hello")["capabilities"])
        found = self.ok("game.find", hint=str(self.game("plain", patched=False)))
        self.assertEqual((found["edition"], found["patched"]), ("steam", False))
        found = self.ok("game.find", hint=str(self.game("patched", patched=True)))
        self.assertEqual((found["edition"], found["patched"]), ("steam", True))

        profile = {"id": "p", "name": "P", "layers": [], "launch": {"frame_rate_limit": 60, "game_data": "shared"}}
        self.assertEqual(self.ok("profile.save", profile=profile)["profile"]["launch"]["game_data"], "shared")
        older_client = dict(profile, launch={"frame_rate_limit": 72})
        self.assertEqual(self.ok("profile.save", profile=older_client)["profile"]["launch"]["game_data"], "shared")
        self.assertEqual(self.call("profile.save", profile=dict(profile, launch={"game_data": "newest"}))["error"]["code"], "EAWR-MODS-SVC-0005")

        report = self.ok("gamedata.report", profile="p")
        self.assertTrue(report["known"])
        self.assertEqual(report["older"], {"planet_maps": 1, "skirmish_maps": 2})
        self.assertEqual([row["path"] for row in report["rows"]],
                         ["data/art/maps/_mp_space_one.ted", "data/art/maps/_mp_space_two.ted", "data/art/maps/planet.ted"])
        self.assertEqual(len(self.ok("gamedata.report", profile="p", limit=1)["rows"]), 1)

        # A mod's own map is not an older file of the game.
        self.ok("mods.discover", manual_folders=[str(self.mod)])
        self.ok("profile.save", profile=dict(profile, layers=[{"key": "manual:mod", "root": str(self.mod)}]))
        modded = self.call("gamedata.report", profile="p")
        if "result" in modded:
            self.assertEqual((modded["result"]["total"], modded["result"]["older"]["skirmish_maps"]), (2, 1))

        cleared = self.ok("profile.save", profile=dict(profile, launch={"game_data": "installed"}))
        self.assertNotIn("game_data", cleared["profile"]["launch"])
        nothing = self.ok("gamedata.report", profile="p")
        self.assertEqual((nothing["known"], nothing["total"]), (False, 0))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
