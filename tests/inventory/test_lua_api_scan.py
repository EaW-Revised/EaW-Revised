"""The Lua API coverage scan (tools/lua_api_scan): C++ binding reader, collection, matrix and baseline.

The scan itself runs on a small synthetic fixture (tests/inventory/fixtures/lua_api_scan/stock) against the real
host binding tables in src/, so a host row that stops matching its source is caught here. The assertions about the
real tables never name a gap that a later fix is meant to close.
"""
from __future__ import annotations

import io
import json
import re
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lua_api_scan import __main__ as cli  # noqa: E402
from tools.lua_api_scan import bindings, collect, cxx, extract, gap_plan, scan, story  # noqa: E402

FIXTURE = ROOT / "tests/inventory/fixtures/lua_api_scan/stock"
CONFIG = ROOT / "tools/lua_api_scan/scan_config.json"

SNIPPET = r'''
#include <x>
namespace n {
void other() { scripts.register_binding("NotThisOne", nullptr); }
void host(Scheduler& scripts) {
    const auto add = [&](std::string_view name, Binding b) { return scripts.register_binding(name, std::move(b)); };
    const auto method = [&](std::string_view name, Binding b) { return scripts.register_method(kind, name, std::move(b)); };
    add("Plain_Global", f);
    method("Plain_Method", f);
    scripts.register_binding("Dotted.Name", f); // register_binding("In_Comment", f)
    scripts.register_method(handle_game_object, "Direct_Method", f);
    for (const auto& [name, direction] : std::array<std::pair<std::string_view, std::string_view>, 2>{{{"Loop_A", "in"}, {"Loop_B", "out"}}}) {
        scripts.register_binding(std::string(name), f);
    }
    const char* text = "register_binding(\"In_String\", f)";
}
std::vector<std::string_view> implemented{"Listed_One", "Listed_Two"};
}
'''


class CxxReaderTests(unittest.TestCase):
    def test_registrations_in_a_function_body_only(self):
        found = cxx.read_registrations(SNIPPET, "x.cpp", {"add": "global", "method": "member", "register_binding": "global",
                                                           "register_method": "member"}, "host")
        names = {(r.name, r.kind) for r in found}
        self.assertIn(("Plain_Global", "global"), names)
        self.assertIn(("Plain_Method", "member"), names)
        self.assertIn(("Dotted.Name", "global"), names)
        self.assertIn(("Direct_Method", "member"), names)
        self.assertIn(("Loop_A", "global"), names)
        self.assertIn(("Loop_B", "global"), names)
        self.assertNotIn("NotThisOne", {r.name for r in found})
        # kind-first lambdas (name is the second argument) are read with member@2
        kind_first = "void h() { const auto m = [&](int k, std::string_view n, B b) {}; m(kind, \"Second_Arg\", f); }"
        self.assertEqual([r.name for r in cxx.read_registrations(kind_first, "y.cpp", {"m": "member@2"}, "h")], ["Second_Arg"])
        self.assertNotIn("In_Comment", {r.name for r in found})
        self.assertNotIn("In_String", {r.name for r in found})

    def test_a_name_chosen_between_two_literals_registers_both(self):
        text = r'''void f(S& s) {
            for (const bool b : {false, true}) {
                const std::string method = b ? "Choice_A" : "Choice_B";
                s.register_method(handle_game_object, method, noop());
                s.register_method(handle_player, b ? "Choice_C" : "Choice_D", noop());
            }
        }'''
        names = {r.name for r in cxx.read_registrations(text, "c.cpp", {"register_method": "member"}, "f")}
        self.assertEqual(names, {"Choice_A", "Choice_B", "Choice_C", "Choice_D"})

    def test_method_handle_kind_and_name_lists(self):
        found = cxx.read_registrations(SNIPPET, "x.cpp", {"register_method": "member"}, "host")
        self.assertEqual([(r.name, r.handle) for r in found], [("Direct_Method", "handle_game_object")])
        self.assertEqual(cxx.read_name_list(SNIPPET, "implemented"), ["Listed_One", "Listed_Two"])
        self.assertIn("register_binding", cxx.called_identifiers(SNIPPET, "other"))

    def test_loop_over_a_braced_name_list_registers_each_name(self):
        text = r'''void f(S& s) {
            const auto add = [&](std::string_view n, B b) { return s.register_binding(n, b); };
            for (const char* name : {"Sink_A", "Sink_B"}) add(name, noop());
            for (const char* name : {"Sink_C"}) { add(name, noop()); }
            add("Plain", f);
        }'''
        names = {r.name for r in cxx.read_registrations(text, "z.cpp", {"add": "global"}, "f")}
        self.assertEqual(names, {"Sink_A", "Sink_B", "Sink_C", "Plain"})

    def test_missing_function_is_reported(self):
        with self.assertRaises(ValueError):
            cxx.read_registrations(SNIPPET, "x.cpp", {"add": "global"}, "no_such_function")


class RealHostTableTests(unittest.TestCase):
    def test_every_galactic_host_row_still_matches_its_source(self):
        config = scan.load_config(CONFIG)
        read = bindings.read_all(ROOT, config["hosts"], config["follow"])
        for host in config["hosts"]:
            if host.get("reader") in {"pending", "parked"}:
                self.assertFalse(host["bindings"], host["id"])
                continue
            self.assertIn(host["id"], read)
            self.assertEqual(read[host["id"]].problems, [], host["id"])
            self.assertGreater(len(read[host["id"]].globals) + len(read[host["id"]].members), 3, host["id"])
        story = read["galactic_story"]
        self.assertTrue(story.knows_global("Get_Game_Mode"))
        self.assertFalse(story.stubs & set(story.globals), "a name cannot be both bound and stubbed")
        self.assertTrue(story.infrastructure, "scheduler infrastructure names are read from the host table")

    def test_object_host_reads_weighted_list_prelude(self):
        config = scan.load_config(CONFIG)
        hosts = bindings.read_all(ROOT, config["hosts"], config["follow"])
        self.assertTrue(hosts["galactic_object"].knows_member("Parse"))
        self.assertTrue(any("galactic_story_scripts.cpp" in site
                            for site in hosts["galactic_object"].members["Parse"]))

    def test_prelude_reads_only_function_assignments_on_the_configured_receiver(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "host.cpp").write_text("""const char* prelude = R"lua(
-- list.Commented = function() end
list.Parse = function() end
other.Wrong = function() end
list.Value = 1
)lua";""", encoding="utf-8")
            host = {"id": "fixture", "lua_preludes": [{"file": "host.cpp", "variable": "prelude", "receiver": "list"}]}
            found = bindings.read_host(root, host)
            self.assertEqual(found.problems, [])
            self.assertEqual(set(found.members), {"Parse"})
            (root / "host.cpp").write_text('const char* different = R"lua()lua";', encoding="utf-8")
            self.assertTrue(bindings.read_host(root, host).problems)

    def test_config_profiles_resolve_to_layers(self):
        rows = collect.load_profiles(ROOT, scan.load_config(CONFIG))
        ids = {row["id"] for row in rows}
        self.assertTrue({"remake-chain", "bfc", "raw", "aaw", "stock"} <= ids)
        self.assertTrue(next(row for row in rows if row["id"] == "remake-chain")["owner_stack"])


class CommittedBaselineTests(unittest.TestCase):
    def test_cancel_ability_is_tactical_only(self):
        config = scan.load_config(CONFIG)
        read = bindings.read_all(ROOT, config["hosts"], config["follow"])
        self.assertTrue(read["tactical_object"].knows_member("Cancel_Ability"))
        self.assertFalse(read["galactic_object"].knows_member("Cancel_Ability"))

    def test_face_immediate_is_tactical_only(self):
        config = scan.load_config(CONFIG)
        read = bindings.read_all(ROOT, config["hosts"], config["follow"])
        for host in ("tactical_object", "tactical_story"):
            self.assertTrue(read[host].knows_member("Face_Immediate"), host)
        self.assertFalse(read["galactic_object"].knows_member("Face_Immediate"))

    def test_campaign_game_is_bound_in_battles_and_in_the_galactic_ai(self):
        config = scan.load_config(CONFIG)
        read = bindings.read_all(ROOT, config["hosts"], config["follow"])
        for host in ("tactical_object", "tactical_story", "tactical_plan_space", "tactical_evaluators", "galactic_ai", "galactic_evaluators"):
            self.assertTrue(read[host].knows_global("Is_Campaign_Game"), host)

    def test_galactic_ai_plans_spawn_units(self):
        config = scan.load_config(CONFIG)
        read = bindings.read_all(ROOT, config["hosts"], config["follow"])
        self.assertTrue(read["galactic_ai"].knows_global("Spawn_Unit"))
        self.assertFalse(read["galactic_evaluators"].knows_global("Spawn_Unit"))

    def test_galactic_ai_scripts_assemble_fleets(self):
        config = scan.load_config(CONFIG)
        read = bindings.read_all(ROOT, config["hosts"], config["follow"])
        self.assertTrue(read["galactic_ai"].knows_global("Assemble_Fleet"))
        self.assertFalse(read["galactic_evaluators"].knows_global("Assemble_Fleet"))
        self.assertTrue(read["galactic_ai"].knows_member("Add_Force"))

    def test_galactic_evaluators_list_planets_and_read_corruption(self):
        config = scan.load_config(CONFIG)
        read = bindings.read_all(ROOT, config["hosts"], config["follow"])["galactic_evaluators"]
        self.assertTrue(read.knows_global("FindPlanet.Get_All_Planets"))
        self.assertTrue(read.knows_member("Is_Corrupted"))

    def test_committed_baseline_is_well_formed_and_current_with_the_config(self):
        data = json.loads((ROOT / "tools/lua_api_scan/baseline.json").read_text(encoding="utf-8"))
        keys = data["unbound"]
        self.assertEqual(keys, sorted(set(keys)), "sorted and unique, so a baseline refresh is a clean diff")
        config = scan.load_config(CONFIG)
        profiles = {p["id"] for p in config["profiles"]}
        read_hosts = {h["id"] for h in config["hosts"] if h.get("bindings")}
        for key in keys:
            profile, host, kind, name = key.split("|")
            self.assertIn(profile, profiles, key)
            self.assertIn(host, read_hosts, key)
            self.assertIn(kind, {"global", "member"}, key)
            self.assertTrue(cxx.API_NAME.match(name), key)

    def test_baseline_never_lists_a_name_the_host_registers(self):
        config = scan.load_config(CONFIG)
        read = bindings.read_all(ROOT, config["hosts"], config["follow"])
        data = json.loads((ROOT / "tools/lua_api_scan/baseline.json").read_text(encoding="utf-8"))
        for key in data["unbound"]:
            _profile, host, kind, name = key.split("|")
            if kind == "global":
                bound = read[host].knows_global(name) and name not in read[host].stubs
            else:
                bound = read[host].knows_member(name)
            self.assertFalse(bound, f"{key} is bound by the host table now: refresh the baseline")


_SCANNED: dict = {}


def fixture_result() -> dict:
    if not _SCANNED:
        _SCANNED["result"] = scan.run_scan(ROOT, scan.load_config(CONFIG), {"stock": FIXTURE}, ["stock"])
    return _SCANNED["result"]


class FixtureScanTests(unittest.TestCase):
    def setUp(self):
        self.result = fixture_result()
        self.rows = {(r["host"], r["kind"], r["name"]): r for r in self.result["rows"]}

    def test_hosts_follow_paths_and_plot_files(self):
        roots = self.result["profiles"][0]["script_roots"]
        self.assertEqual(roots["galactic_story"], 1)  # named by a campaign's plot file
        self.assertEqual(roots["tactical_story"], 2)  # the same script (mixed mode) plus the one no plot names
        self.assertEqual(roots["galactic_ai"], 1)
        self.assertEqual(roots["galactic_object"], 1)
        self.assertEqual(self.result["profiles"][0]["story_scripts_not_in_a_campaign_plot"], 1)

    def test_stubbed_story_function_is_critical_at_start(self):
        row = self.rows[("galactic_story", "global", "Find_Nearest")]
        self.assertEqual(row["status"], "stub-raises-unbound")
        self.assertEqual((row["severity"], row["timing"]), ("critical", "start"))
        # the AI host binds it
        self.assertNotIn(("galactic_ai", "global", "Find_Nearest"), self.rows)
        # the story host binds its planet list now (GA-08)
        self.assertNotIn(("galactic_story", "global", "FindPlanet.Get_All_Planets"), self.rows)

    def test_library_call_is_blocked_through_the_requiring_script(self):
        row = self.rows[("galactic_story", "global", "Find_All_Objects_With_Hint")]
        cell = row["per_profile"]["stock"]
        self.assertEqual((cell["call_sites"], cell["scripts_blocked"], cell["scripts_blocked_directly"]), (1, 1, 0))
        self.assertIn(("galactic_ai", "global", "Lock_Controls"), self.rows)

    def test_script_defined_helpers_and_forbidden_names_are_not_gaps(self):
        names = {name for (_h, _k, name) in self.rows}
        for helper in ("Fixture_Start", "Free_Local_Helper", "Lib_Helper", "Fixture_Table.Method", "Definitions"):
            self.assertNotIn(helper, names)
        self.assertNotIn("GameRandom.Free_Random", names)
        self.assertFalse([r for r in self.result["unresolved"] if r["name"] in {"Lib_Helper", "Fixture_Start"}])

    def test_method_calls_on_locals_and_ground_parking(self):
        self.assertIn(("galactic_object", "member", "Play_SFX_Event"), self.rows)
        self.assertNotIn(("galactic_object", "member", "Is_Human"), self.rows)  # bound in the object host (#7964)
        ground = self.rows[("galactic_story", "member", "Is_In_Garrison")]
        self.assertTrue(ground["ground_only"])
        self.assertEqual(ground["severity"], "parked")
        self.assertNotIn(("galactic_story", "global", "Find_Player"), self.rows)  # bound in the story host

    def test_tactical_hosts_are_read_and_ground_stays_parked(self):
        # The tactical lane's rows read the shared tactical scheduler's registration sites.
        # A declared galactic-map function, which no battle host is meant to bind.
        self.assertIn(("tactical_story", "global", "Assemble_Fleet"), self.rows)
        self.assertNotIn(("tactical_story", "global", "Find_Nearest"), self.rows)  # bound by the tactical host
        self.assertFalse([r for r in self.result["demand_for_unread_hosts"] if r["host"] != "tactical_plan_land"])

    def test_runtime_unbound_lines_are_all_accounted_for(self):
        by_name = {c["name"]: c for c in self.result["runtime_crosscheck"]}
        self.assertEqual(by_name["FindPlanet.Get_All_Planets"]["static"], "explained")  # bound since GA-08
        self.assertEqual(by_name["Is_Human"]["explain"][:5], "bound")
        self.assertEqual(by_name["Find_All_Objects_Of_Type"]["explain"][:5], "bound")


class BaselineCliTests(unittest.TestCase):
    def run_cli(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            code = cli.main(["--stock-root", str(FIXTURE), "--profiles", "stock", *args])
        return code, out.getvalue() + err.getvalue()

    def test_new_unbound_call_fails_the_baseline_and_a_fix_does_not(self):
        with tempfile.TemporaryDirectory() as tmp:
            baseline = Path(tmp) / "baseline.json"
            self.assertEqual(self.run_cli("--baseline", str(baseline), "--update-baseline")[0], 0)
            self.assertEqual(self.run_cli("--baseline", str(baseline), "--check-baseline")[0], 0)
            data = json.loads(baseline.read_text(encoding="utf-8"))
            dropped = data["unbound"].pop()
            baseline.write_text(json.dumps(data), encoding="utf-8")
            code, text = self.run_cli("--baseline", str(baseline), "--check-baseline")
            self.assertEqual(code, 1)
            self.assertIn("NEW unbound call: " + dropped, text)
            data["unbound"].append(dropped)
            data["unbound"].append("stock|galactic_story|global|Was_Fixed_Since")
            baseline.write_text(json.dumps(data), encoding="utf-8")
            code, text = self.run_cli("--baseline", str(baseline), "--check-baseline")
            self.assertEqual(code, 0)
            self.assertIn("fixed (drop from baseline): stock|galactic_story|global|Was_Fixed_Since", text)

    def test_a_present_scope_update_keeps_the_rows_of_other_profiles(self):
        with tempfile.TemporaryDirectory() as tmp:
            baseline = Path(tmp) / "baseline.json"
            other, stale = "tr|galactic_story|global|Kept_Row", "stock|galactic_story|global|Was_Fixed_Since"
            baseline.write_text(json.dumps({"unbound": [other, stale]}), encoding="utf-8")
            self.assertEqual(self.run_cli("--baseline", str(baseline), "--update-baseline", "--baseline-scope", "present")[0], 0)
            keys = json.loads(baseline.read_text(encoding="utf-8"))["unbound"]
        self.assertIn(other, keys)
        self.assertNotIn(stale, keys)
        self.assertGreater(len(keys), 2)

    def test_present_scope_without_a_profile_filter_leaves_profiles_that_are_not_installed_alone(self):
        layers = {p["id"]: p["layers_leaf_first"] for p in collect.load_profiles(ROOT, scan.load_config(CONFIG))}
        whole = next(name for name, ids in layers.items() if len(ids) == 1 and name != "stock")
        chain = next(name for name, ids in layers.items() if len(ids) > 1)
        emptied = next(name for name, ids in layers.items() if len(ids) == 1 and name not in {whole, "stock"})
        old = sorted(f"{name}|galactic_story|global|Old_Row" for name in layers)
        with tempfile.TemporaryDirectory() as tmp:
            baseline, workshop = Path(tmp) / "baseline.json", Path(tmp) / "workshop"
            script = "function Definitions() Find_Nearest() end\n"
            for layer in (layers[whole][0], layers[chain][0]):  # of the chain only the leaf mod is installed
                write_tree(workshop / layer, {"Data/Scripts/AI/Mod_Plan.lua": script})
            (workshop / layers[emptied][0]).mkdir()
            baseline.write_text(json.dumps({"unbound": old}), encoding="utf-8")

            def run(*args):
                out, err = io.StringIO(), io.StringIO()
                with redirect_stdout(out), redirect_stderr(err):
                    code = cli.main(["--stock-root", str(FIXTURE), "--workshop-root", str(workshop),
                                     "--baseline", str(baseline), "--baseline-scope", "present", *args])
                return code, out.getvalue(), err.getvalue()

            code, compared, _ = run("--check-baseline")
            self.assertEqual(code, 1)
            _, _, notes = run("--update-baseline")
            keys = json.loads(baseline.read_text(encoding="utf-8"))["unbound"]
            self.assertEqual(run("--check-baseline")[0], 0)
        installed = {"stock", whole}
        self.assertEqual({line.split(": ")[1].split("|")[0] for line in compared.splitlines() if "|" in line}, installed)
        self.assertEqual([k for k in keys if k.split("|")[0] not in installed],
                         [k for k in old if k.split("|")[0] not in installed])
        self.assertFalse([k for k in keys if k.split("|")[0] in installed and k.endswith("|Old_Row")])
        for name in layers.keys() - installed:
            self.assertIn(f"baseline rows left alone: {name}\n", notes)

    def test_markdown_and_json_outputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(self.run_cli("--out-dir", tmp)[0], 0)
            matrix = json.loads((Path(tmp) / "matrix.json").read_text(encoding="utf-8"))
            self.assertEqual(matrix["schema_version"], 1)
            text = (Path(tmp) / "matrix.md").read_text(encoding="utf-8")
            self.assertIn("FindPlanet.Get_All_Planets", text)
            self.assertNotIn(str(ROOT), text, "no local path in a report")


def write_tree(root: Path, files: dict[str, str]) -> None:
    for name, text in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")


# A synthetic stock game and a mod on top of it, with the ways a large mod names its story scripts.
STORY_STOCK = {
    "data/xml/campaignfiles.xml": "<Campaign_Files><File>Campaigns_Base.xml</File></Campaign_Files>",
    "data/xml/campaigns_base.xml": """<Campaigns><Campaign Name="Base">
        <Rebel_Story_Name>Plots_Base.xml</Rebel_Story_Name><Empire_Story_Name>Plots_Shared.xml</Empire_Story_Name>
        </Campaign></Campaigns>""",
    "data/xml/plots_base.xml": "<P><Lua_Script>Base_Story</Lua_Script><Active_Plot>Sub.xml</Active_Plot></P>",
    "data/xml/plots_shared.xml": "<P><Lua_Script>Replaced_Story</Lua_Script><Active_Plot>Sub.xml</Active_Plot></P>",
    "data/xml/sub.xml": "<Story></Story>",
    "data/scripts/story/Base_Story.lua": "",
    "data/scripts/story/Replaced_Story.lua": "",
}
STORY_MOD = {
    "Data/XML/CampaignFiles.xml": """<Campaign_Files><File>Campaigns_Base.xml</File>
        <File>Conquests\\Campaigns_Mod.xml</File><!-- <File>Campaigns_Off.xml</File> --></Campaign_Files>""",
    "Data/XML/Conquests/Campaigns_Mod.xml": """<Campaigns>
        <Campaign Name="Pairs">
            <Story_Name>
                Faction_A, Conquests\\Era\\Plots_A.xml,
                Faction_B, Conquests\\Era\\Plots_B.xml
            </Story_Name>
        </Campaign>
        <Campaign Name="One_Pair"><Story_Name>Faction_A, Plots_One.xml</Story_Name></Campaign>
        <Campaign Name="Split_Pair">
            <Rebel_Story_Name>TBD</Rebel_Story_Name>
            <Story_Name>Faction_C</Story_Name><Story_Name>Plots_Split.xml Faction_D ../XML/Plots_Climb.xml</Story_Name>
        </Campaign></Campaigns>""",
    "Data/XML/Campaigns_Off.xml": """<Campaigns><Campaign Name="Off">
        <Story_Name>Faction_A, Plots_Off.xml</Story_Name></Campaign></Campaigns>""",
    "Data/XML/Conquests/Era/Plots_A.xml": """<P><Lua_Script>Era/Governor</Lua_Script><Active_Plot>Sub.xml</Active_Plot>
        <Lua_Script> Suspended_Story.lua </Lua_Script><Suspended_Plot>Sub.xml</Suspended_Plot>
        <!-- <Lua_Script>Commented_Story</Lua_Script><Active_Plot>Sub.xml</Active_Plot> -->
        <Lua_Script>Dangling_Story</Lua_Script></P>""",
    "Data/XML/Conquests/Era/Plots_B.xml": """<P><Lua_Script>Era\\Pair_Story</Lua_Script>
        <Active_Plot>In_An_Archive.xml</Active_Plot></P>""",
    "Data/XML/Plots_One.xml": "<P><Lua_Script>One_Story</Lua_Script><Active_Plot>Sub.xml</Active_Plot></P>",
    "Data/XML/Plots_Split.xml": "<P><Lua_Script>Split_Story</Lua_Script><Active_Plot>Sub.xml</Active_Plot></P>",
    "Data/XML/Plots_Climb.xml": "<P><Lua_Script>Climb_Story</Lua_Script><Active_Plot>Sub.xml</Active_Plot></P>",
    "Data/XML/Plots_Off.xml": "<P><Lua_Script>Off_Story</Lua_Script><Active_Plot>Sub.xml</Active_Plot></P>",
    # replaces the stock plot, whose script the campaign then no longer loads
    "Data/XML/Plots_Shared.xml": "<P><Lua_Script>Mod_Story</Lua_Script><Active_Plot>Sub.xml</Active_Plot></P>",
    **{f"Data/Scripts/Story/{name}.lua": "" for name in (
        "Era/Governor", "Governor", "Suspended_Story", "Commented_Story", "Dangling_Story", "Era/Pair_Story", "One_Story",
        "Split_Story", "Climb_Story", "Off_Story", "Mod_Story")},
}


class CampaignStoryScriptTests(unittest.TestCase):
    def load(self, tmp: str, stock: dict[str, str], mod: dict[str, str]):
        write_tree(Path(tmp) / "stock", stock)
        write_tree(Path(tmp) / "mod", mod)
        cache = collect.LayerCache({"stock": (Path(tmp) / "stock").resolve(), "mod": (Path(tmp) / "mod").resolve()})
        profile = collect.build_profile({"id": "m", "title": "m", "layers_leaf_first": ["mod"], "owner_stack": False}, cache)
        return story.campaign_story_scripts(collect.effective_xml(["mod"], cache), profile.scripts)

    def test_every_script_the_campaigns_load_is_found_and_no_other(self):
        with tempfile.TemporaryDirectory() as tmp:
            found = self.load(tmp, STORY_STOCK, STORY_MOD)
        self.assertEqual(sorted(found.scripts), sorted(f"data/scripts/story/{name}.lua" for name in (
            "base_story", "mod_story", "era/governor", "suspended_story", "era/pair_story", "one_story", "split_story",
            "climb_story")))
        self.assertTrue(found.registry_found)
        self.assertEqual(found.missing, {"data/xml/in_an_archive.xml"})

    def test_files_the_campaigns_name_but_no_layer_holds_are_reported(self):
        mod = {"data/xml/campaignfiles.xml": "<F><File>Gone.xml</File><File>C.xml</File></F>",
               "data/xml/c.xml": "<C><Campaign><Story_Name>A, Gone_Plot.xml, B, P.xml</Story_Name></Campaign></C>",
               "data/xml/p.xml": "<P><Lua_Script>Gone_Story</Lua_Script><Active_Plot>Sub.xml</Active_Plot></P>"}
        with tempfile.TemporaryDirectory() as tmp:
            found = self.load(tmp, STORY_STOCK, mod)
        self.assertEqual(found.missing, {"data/xml/gone.xml", "data/xml/gone_plot.xml", "data/scripts/story/gone_story.lua"})

    def test_a_name_in_a_character_data_section_is_read(self):
        section = "<P><Lua_Script><![CDATA[Base_Story]]></Lua_Script><Active_Plot>Sub.xml</Active_Plot>"
        split = "<Lua_Script>Replaced<!-- a comment -->_St<![CDATA[ory]]></Lua_Script><Active_Plot>Sub.xml</Active_Plot>"
        for end in ("</P>", ""):  # well-formed, and one the XML reader rejects
            with self.subTest(end=end), tempfile.TemporaryDirectory() as tmp:
                found = self.load(tmp, STORY_STOCK, {"data/xml/plots_base.xml": section + split + end,
                                                     "data/xml/plots_shared.xml": "<P></P>"})
                self.assertEqual(found.scripts, {"data/scripts/story/base_story.lua", "data/scripts/story/replaced_story.lua"})
                self.assertFalse(found.missing)

    def test_without_a_registry_every_campaign_file_counts_and_the_report_says_so(self):
        stock = {k: v for k, v in STORY_STOCK.items() if not k.endswith("campaignfiles.xml")}
        with tempfile.TemporaryDirectory() as tmp:
            found = self.load(tmp, stock, {"data/readme.txt": ""})
        self.assertFalse(found.registry_found)
        self.assertEqual(found.scripts, {"data/scripts/story/base_story.lua", "data/scripts/story/replaced_story.lua"})


MOD_SCAN = {
    "data/xml/campaignfiles.xml": "<F><File>C.xml</File></F>",
    "data/xml/c.xml": "<C><Campaign><Story_Name>Faction_A, Era\\P.xml</Story_Name></Campaign></C>",
    "data/xml/era/p.xml": "<P><Lua_Script>Era_Story</Lua_Script><Active_Plot>Sub.xml</Active_Plot></P>",
    "data/xml/sub.xml": "<Story></Story>",
    "data/scripts/library/plugins/one/init.lua": "function Plugin_One() Find_All_Objects_With_Hint('a') end",
    "data/scripts/library/plugins/two/init.lua": "function Plugin_Two() Lock_Controls(1) end",
    "data/scripts/library/Unit_Class.lua": """Unit_Class = {}
        function Unit_Class:Get_Hull() return self.hull end
        function Unit_Class:Get_Shield() return self:Get_Hull() end""",
    "data/scripts/miscellaneous/Other_Folder.lua": "function Other() Suspend_AI(1) end",
    "data/scripts/story/Era_Story.lua": """require("plugins/one/init")
        require("Unit_Class")
        require("plugins/" .. chosen)
        require("No_Such_Module")
        require("Other_Folder")
State = { unit = nil }
        local Helper = {}
        function Helper.Set_Cannot_Be_Killed() end
        local names = { Take_Damage = function() end }
        function Definitions()
            local unit = Find_First_Object("X")
            unit.Attack_Move(planet)
            local list = { unit }
            list[1].Teleport_And_Face(planet)
            State.unit = unit
            State.unit.Suspend_Locomotor(true)
            unit.Get_Planet_Location().Play_Animation("a")
            Helper.Set_Cannot_Be_Killed()
            names.Take_Damage()
            Unit_Class:Get_Shield()
            unit.Not_An_Engine_Name()
            local dynamic = list[2]
            dynamic()
        end""",
}


class ModScanTests(unittest.TestCase):
    """The whole scan on a synthetic mod script that calls the engine through locals, fields and results."""

    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as tmp:
            write_tree(Path(tmp), MOD_SCAN)
            cls.result = scan.run_scan(ROOT, scan.load_config(CONFIG), {"stock": Path(tmp).resolve()}, ["stock"])
        cls.demand = {(r["kind"], r["name"]) for r in cls.result["rows"] if r["host"] == "galactic_story"}
        cls.profile = cls.result["profiles"][0]

    def test_calls_on_locals_fields_and_results_are_recorded(self):
        for name in ("Attack_Move", "Teleport_And_Face", "Suspend_Locomotor", "Play_Animation"):
            self.assertIn(("member", name), self.demand)
        self.assertIn("Not_An_Engine_Name", {r["name"] for r in self.result["unresolved"]})

    def test_functions_of_the_scripts_own_tables_are_not_engine_calls(self):
        names = {name for _kind, name in self.demand}
        for name in ("Set_Cannot_Be_Killed", "Take_Damage"):
            self.assertNotIn(name, names)

    def test_a_module_the_scan_cannot_read_leaves_the_global_tables_unproven(self):
        cell = next(r["per_profile"]["stock"] for r in self.result["skipped_calls"]
                    if (r["host"], r["reason"]) == ("galactic_story", scan.UNPROVEN))
        self.assertEqual([site.rsplit(":", 1)[0] for site in cell["example_sites"]],  # self:Get_Hull() and Unit_Class:Get_Shield()
                         ["stock:data/scripts/library/unit_class.lua", "stock:data/scripts/story/era_story.lua"])

    def test_calls_without_a_name_are_reported_as_skipped(self):
        skipped = {r["reason"]: r["per_profile"]["stock"] for r in self.result["skipped_calls"] if r["host"] == "galactic_story"}
        self.assertEqual(skipped["dynamic or shadowed local callable"]["call_sites"], 1)
        self.assertEqual(skipped["require of a computed module name"]["call_sites"], 1)

    def test_a_require_opens_the_module_of_its_folder(self):
        self.assertIn(("global", "Find_All_Objects_With_Hint"), self.demand)
        self.assertNotIn(("global", "Lock_Controls"), self.demand)  # the other folder's init

    def test_a_module_the_host_cannot_open_is_reported_and_still_read(self):
        story_script = "data/scripts/story/era_story.lua"
        for name in ("No_Such_Module", "Other_Folder"):
            self.assertIn(f"{story_script}: {name} (galactic_story)", self.profile["modules_not_found"])
        self.assertIn(("global", "Suspend_AI"), self.demand)


# Every `Lost_` name is a call that may reach the engine although a table of the scripts has a function of that name; every
# `Own_` name is a call that can only reach the scripts.
OWNERSHIP_SCRIPT = """require("Shared_Table")
do local unit = { Attack_Move = function() end, Lost_Other_Local = function() end } end
do local Lost_Filled_Local; function Lost_Filled_Local() end end
do local mod = require("Shared_Table") end
Table = { Own_Entry = function() end, ["Own_Key"] = function() end }
Table.Own_Field = function() end
Table.Sub = { Lost_Nested = function() end }
Table.Lost_Copied = function() end
Table.Lost_Copied = handle.Lost_Copied
Named = { Lost_Conditional_Alias = function() end, Lost_Beside_A_Second_Name = function() end }
function Named.Lost_Written_Through_Alias() end
do local other = Named; other.Lost_Written_Through_Alias = handle.Name end
Dynamic = { Lost_Computed_Key = function() end }
Dynamic[key] = Find_First_Object("X")
Kept = Kept or {}
function Kept.Own_Kept() end
Class = Make_Class()
function Class.Lost_Class_Function() end
function Class.Lost_On_Object() end
function Table.Own_Function() end
function Table.Lost_On_Replaced_Self() end
function Table.Lost_On_Parameter() end
function Table:Own_Method()
    self:Own_Other_Method()
    self.Own_Function()
    self.unit = { Lost_Field_Of_Self = function() end }
    self.unit.Lost_Field_Of_Self()
end
function Table:Own_Other_Method() end
function Table:Set_Unit()
    self.unit = Find_First_Object("X")
    local self = Find_First_Object("X")
    self.Lost_On_Replaced_Self()
end
local function local_function() end
function Definitions(param)
    local unit = Find_First_Object("X")
    unit.Attack_Move(planet)
    unit.Lost_Other_Local()
    Lost_Filled_Local()
    local mod = Find_First_Object("X")
    mod.Lost_Module_Function()
    local a = { Lost_After_Reassignment = function() end }
    a = Find_First_Object("X")
    a.Lost_After_Reassignment()
    local b = Find_First_Object("X")
    if param then b = { Lost_In_One_Branch = function() end } end
    b.Lost_In_One_Branch()
    local c = Named
    if param then c = param end
    c.Lost_Conditional_Alias()
    local d = param
    if d == nil then d = Named end
    d.Lost_Conditional_Alias()
    local ok, e = { }, { Lost_Second_Result = function() end }
    ok, e = pcall(Find_First_Object, "X")
    e.Lost_Second_Result()
    param.Lost_On_Parameter()
    Shared.Lost_Replaced_Elsewhere()
    Table.Lost_Copied()
    Table.Sub.Lost_Nested()
    Named.Lost_Written_Through_Alias()
    Named.Lost_Beside_A_Second_Name()
    Dynamic.Lost_Computed_Key()
    Class.Lost_Class_Function()
    local object = setmetatable({}, Class)
    object.Lost_On_Object()
    local f = function() end
    if param then f = unit.Attack_Move end
    f()
end
function Owned()
    Table.Own_Entry() Table.Own_Function() Table:Own_Method()
    Table.Own_Key() Table["Own_Field"]() Table.Own_Field()
    Kept.Own_Kept() Shared.Own_Shared()
    local late
    late = { Own_Late = function() end }
    late.Own_Late()
    local_function()
end
"""
OWNERSHIP_SHARED = """Shared = { Lost_Replaced_Elsewhere = function() end, Own_Shared_Entry = function() end }
function Shared.Own_Shared() end
function Shared.Lost_Module_Function() end
"""


class OwnershipTests(unittest.TestCase):
    """A script function hides an engine call only when the call cannot reach anything else."""

    @classmethod
    def setUpClass(cls):
        tree = {**MOD_SCAN, "data/scripts/story/Era_Story.lua": OWNERSHIP_SCRIPT + 'require("Replacing")\n',
                "data/scripts/library/Shared_Table.lua": OWNERSHIP_SHARED,
                "data/scripts/library/Replacing.lua": 'function Replace() Shared2 = 1 end\n'}
        cls.first = cls.scan(tree)
        # A script of the closure that may put a handle in the shared table's place takes the proof away.
        tree["data/scripts/library/Replacing.lua"] = 'function Replace() Shared = Find_First_Object("X") end\n'
        cls.replaced = cls.scan(tree)

    @staticmethod
    def scan(tree):
        with tempfile.TemporaryDirectory() as tmp:
            write_tree(Path(tmp), tree)
            return scan.run_scan(ROOT, scan.load_config(CONFIG), {"stock": Path(tmp).resolve()}, ["stock"])

    @staticmethod
    def reported(result, prefix):
        return {r["name"] for r in result["unresolved"] if r["host"] == "galactic_story" and r["name"].startswith(prefix)}

    def test_the_script_is_read_by_the_strict_parser(self):
        self.assertEqual(self.first["profiles"][0]["parse_errors"], 0)

    def test_a_table_of_another_local_does_not_hide_an_engine_call(self):
        self.assertIn(("galactic_story", "member", "Attack_Move"),
                      {(r["host"], r["kind"], r["name"]) for r in self.first["rows"]})

    def test_a_call_that_can_reach_something_else_is_reported(self):
        expected = set(re.findall(r"\bLost_\w+", OWNERSHIP_SCRIPT))
        self.assertEqual(self.reported(self.first, "Lost_"), expected - {"Lost_Replaced_Elsewhere"})
        self.assertEqual(self.reported(self.replaced, "Lost_"), expected)

    def test_a_call_to_a_function_of_the_scripts_is_not_reported(self):
        self.assertEqual(self.reported(self.first, "Own_"), set())

    def test_a_local_function_that_may_hold_something_else_is_marked_unchecked(self):
        reason = "dynamic or shadowed local callable"
        rows = [r for r in self.first["skipped_calls"] if r["host"] == "galactic_story" and r["reason"] == reason]
        line = OWNERSHIP_SCRIPT[:OWNERSHIP_SCRIPT.index("\n    f()")].count("\n") + 2
        self.assertEqual([r["per_profile"]["stock"]["example_sites"] for r in rows],
                         [[f"stock:data/scripts/story/era_story.lua:{line}"]])

    def test_a_script_the_strict_parser_rejects_proves_nothing_about_its_own_calls(self):
        parsed = extract.parse_script(b"x = = 1\nfunction unit.Attack_Move() end\nunit.Attack_Move()\nself.Attack_Move()\n")
        self.assertIsNotNone(parsed.parse_error)
        self.assertEqual({c.symbol: c.callee for c in parsed.calls}, {"unit.Attack_Move": None, "self.Attack_Move": None})
        self.assertTrue(parsed.held.unread)


class GapPlanUpdateTests(unittest.TestCase):
    LANES = {"story": "gc", "battle": "sk"}

    @staticmethod
    def row(host, lane, family, names, order, score, severity="high"):
        return {"id": f"{host}.member.{family}", "host": host, "kind": "member", "family": family, "names": names,
                "owner_lane": lane, "mods_blocked": 1, "order": order, "severity": severity, "call_sites": score, "score": score}

    @staticmethod
    def cell(host, name, severity="high", **sites):
        return {"host": host, "kind": "member", "name": name,
                "per_profile": {profile: {"call_sites": count, "severity": severity} for profile, count in sites.items()}}

    def test_names_join_leave_and_open_rows(self):
        plan = {"note": "n", "rows": [self.row("story", "gc", "get", ["Get_B"], 1, 5), self.row("story", "gc", "is", ["Is_Old"], 2, 3),
                                      self.row("battle", "sk", "get", ["Get_B"], 1, 2)]}
        unbound = ["m|story|member|Get_B", "m|story|member|Get_A", "m|battle|member|Get_B", "m|story|member|_Find_X",
                   "stock|story|member|Move_To", "m|story|member|Move_By"]
        # `gone` is not installed: the scan saw the stock scripts in its place, and its cells do not count.
        matrix = {"profiles": [{"id": "stock", "complete": True}, {"id": "m", "complete": True}, {"id": "n", "complete": True},
                               {"id": "gone", "complete": False}],
                  "rows": [self.cell("story", "Move_To", stock=2, gone=2), self.cell("story", "Move_By", m=2, n=1, gone=9),
                           self.cell("story", "_Find_X", "critical", stock=1, gone=1)]}
        new = gap_plan.updated_plan(plan, unbound, matrix, self.LANES)
        self.assertEqual([(r["owner_lane"], r["order"], r["id"], r["names"], r["call_sites"], r["mods_blocked"], r["score"])
                          for r in new["rows"]],
                         [("gc", 1, "story.member._find", ["_Find_X"], 1, 0, 0),
                          ("gc", 2, "story.member.move", ["Move_By", "Move_To"], 5, 2, 6),
                          ("gc", 3, "story.member.get", ["Get_A", "Get_B"], 5, 1, 5),
                          ("sk", 1, "battle.member.get", ["Get_B"], 2, 1, 2)])
        self.assertEqual(gap_plan.updated_plan(new, unbound, matrix, self.LANES), new)
        with self.assertRaises(SystemExit):
            gap_plan.updated_plan(plan, unbound, {"profiles": [], "rows": []}, self.LANES)

    def test_a_called_name_leaves_the_never_called_lists(self):
        surface = {"note": "n", "never_called_globals": [{"name": "Find_X"}, {"name": "Move_To"}],
                   "never_called_members": [{"name": "Move_To"}, {"name": "Find_X"}]}
        new = gap_plan.updated_surface(surface, ["m|story|global|Find_X.Create", "m|story|member|Move_To"])
        self.assertEqual(new, {"note": "n", "never_called_globals": [{"name": "Move_To"}],
                               "never_called_members": [{"name": "Find_X"}]})


class ExtractTests(unittest.TestCase):
    def test_approximate_fallback_still_finds_calls(self):
        parsed = extract.parse_script(b"function Definitions()\n  x = = 1\n  FindPlanet.Get_All_Planets()\n  p:Is_Human()\nend\n")
        self.assertIsNotNone(parsed.parse_error)
        self.assertIn(("FindPlanet.Get_All_Planets", "dotted"), {(c.symbol, c.kind) for c in parsed.calls})
        self.assertIn(("Is_Human", "method"), {(c.symbol, c.kind) for c in parsed.calls})

    def test_approximate_fallback_reads_calls_on_results(self):
        parsed = extract.parse_script(b"x = = 1\nFind()[1].Get_Owner().Is_Human()\n")
        self.assertIsNotNone(parsed.parse_error)
        self.assertLessEqual({("Get_Owner", "field"), ("Is_Human", "field")}, {(c.symbol, c.kind) for c in parsed.calls})

    def test_requires_are_read_from_code_only(self):
        parsed = extract.parse_script(b"-- require('Off')\nrequire 'A'\nrequire('B/C')\npcall(require, 'D')\ndofile('E.lua')\n"
                                      b"require('F' .. x)\nrequire(name)\n")
        self.assertEqual([(r.name, r.is_file) for r in parsed.requires],
                         [("A", False), ("B/C", False), ("D", False), ("E.lua", True)])
        self.assertEqual([s.line for s in parsed.skipped], [6, 7])

    def test_call_context_is_the_outermost_named_function(self):
        parsed = extract.parse_script(b"Top()\nfunction A()\n  local f = function() B() end\nend\n")
        by_symbol = {c.symbol: c.function for c in parsed.calls}
        self.assertIsNone(by_symbol["Top"])
        self.assertEqual(by_symbol["B"], "A")


if __name__ == "__main__":
    unittest.main()
