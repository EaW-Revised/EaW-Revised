"""When a call counts as a call to a function of the scripts (tools/lua_api_scan/ownership.py), and what the scan does with a
script that is cut off or damaged."""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.inventory.test_lua_api_scan import CONFIG, MOD_SCAN, write_tree  # noqa: E402
from tools.lua_api_scan import extract, scan  # noqa: E402
from tools.lua_api_scan.ownership import Closure, Ownership  # noqa: E402

TABLE = "T = { Attack_Move = function() end }\n"
CALL = "T.Attack_Move(planet)\n"
ENGINE_VALUE = "Find_First_Object('X').Attack_Move"

# Each of these can put an engine function in the table T, or cannot be told from one that does.
WRITES = {name: text.replace("VALUE", ENGINE_VALUE) + "\n" for name, text in {
    "another value": "T = Find_First_Object('X')",
    "the field": "T.Attack_Move = VALUE",
    "a text key": "T['Attack_Move'] = VALUE",
    "a text key with an escape": "T['\\65ttack_Move'] = VALUE",
    "a long text key": "T[ [[Attack_Move]] ] = VALUE",
    "one target of several": "local a\na, T.Attack_Move = pcall(Find_First_Object, 'X')",
    "a computed key": "T[key] = VALUE",
    "a key of a pairs loop": "for key, value in pairs(handle) do T[key] = value end",
    "a key from next": "local key, value = next(handle)\nT[key] = value",
    "a second name": "local u = T\nu.Attack_Move = VALUE",
    "a second name inside a table": "local box = { ref = T }\nbox.ref.Attack_Move = VALUE",
    "one of two tables": "local u = other or T\nu.Attack_Move = VALUE",
    "a list entry": "local list = {}\ntable.insert(list, T)\nlist[1].Attack_Move = VALUE",
    "a loop value": "for _, t in pairs({ T }) do t.Attack_Move = VALUE end",
    "a loop key": "for t in pairs({ [T] = true }) do t.Attack_Move = VALUE end",
    "rawset": "rawset(T, 'Attack_Move', VALUE)",
    "setmetatable": "setmetatable(T, { __index = handle })",
    "__newindex": "local proxy = setmetatable({}, { __newindex = T })\nlocal key = 'Attack_Move'\nproxy[key] = VALUE",
    "an argument": "local function Set(t) t.Attack_Move = VALUE end\nSet(T)",
    "an argument of an unknown function": "Get_Handler()(T)",
    "an argument handed on": "pcall(Set, T)",
    "a spread result as argument": "local function Args() return 0, T end\n"
                                   "local function Set(_, p) p.Attack_Move = VALUE end\nSet(Args())",
    "unpack": "local function Set(...) arg[1].Attack_Move = VALUE end\nSet(unpack({ T }))",
    "a value from any number of arguments": "local function Set(...) T = unpack(arg) end\nSet(handle)",
    "a result": "local function Get() return T end\nGet().Attack_Move = VALUE",
    "self": "function T:Set() self.Attack_Move = VALUE end",
    "a computed key of self": "function T:Set(key, value) self[key] = value end",
    "self handed on": "function T:Set() Change(self) end",
    "a method defined on self": "function T:Set()\nfunction self:Patch() self.Attack_Move = VALUE end\nself:Patch()\nend\nT:Set()",
    "a method defined on self at a deeper level": "function T:Set()\nfunction self:A() function self:B() self.Attack_Move = VALUE end end\n"
                                                  "end\nT:Set()\nT:A()\nT:B()",
    "the first parameter of a function called as a method": "function T.Set(t) t.Attack_Move = VALUE end\nT:Set()",
    "the debug library": "debug.setlocal(1, 1, handle)",
}.items()}
# These reach a global table only.
GLOBAL_WRITES = {name: text.replace("VALUE", ENGINE_VALUE) + "\n" for name, text in {
    "the table of globals": "_G['T'].Attack_Move = VALUE",
    "the table of globals with a computed key": "_G[name] = Find_First_Object('X')",
    "getfenv": "getfenv(1)[name] = Find_First_Object('X')",
    "setfenv": "setfenv(1, handle)",
    "loadstring": "loadstring(text)()",
    "loadfile": "loadfile('X.lua')()",
    "dofile": "dofile('X.lua')",
    "a module with a computed name": "require(name)",
    "require under a second name": "local open = require\nopen('X')",
}.items()}
# Calls that are not made on a variable whose only value is a table of the scripts.
INDIRECT = {
    "a second name": [TABLE + "local u = T\nu.Attack_Move()\n"],
    "a table in a table": ["T = { unit = { Attack_Move = function() end } }\nT.unit.Attack_Move()\n"],
    "a function from elsewhere": ["T = { Attack_Move = Helper }\nT.Attack_Move()\n"],
    "a table that is one of two": ["T = Other or { Attack_Move = function() end }\nT.Attack_Move()\n"],
    "a table nothing shows": ["function T.Attack_Move() end\nT.Attack_Move()\n"],
    "an object of a class": ["Class = {}\nfunction Class.Attack_Move() end\nlocal o = setmetatable({}, Class)\no.Attack_Move()\n"],
    "the result of a module": ["local m = require('Other')\nm.Attack_Move()\n", "return { Attack_Move = function() end }\n"],
    "a method that can run with another self": [
        "T = {}\nfunction T:Attack_Move() end\nfunction T:Go() self:Attack_Move() end\nT.Go(handle)\n"],
    "a method read with a computed key": [
        "T = {}\nfunction T:Attack_Move() end\nfunction T:Go() self:Attack_Move() end\nT[key](handle)\n"],
}
OWN = {
    "an entry of the table": [TABLE + CALL],
    "a local table": ["local " + TABLE + CALL],
    "a function statement": ["T = {}\nfunction T.Attack_Move() end\n" + CALL],
    "a text key": ["T = { ['Attack_Move'] = function() end }\nT['Attack_Move']()\n"],
    "a table kept when there is one": ["T = T or {}\nT.Attack_Move = function() end\n" + CALL],
    "a table of another script": [CALL, TABLE],
    "other fields with literal keys": [TABLE + "T.unit = Find_First_Object('X')\nT[1] = handle\nT['a b'] = handle\n" + CALL],
    "a field that is emptied": [TABLE + "T.Attack_Move = nil\n" + CALL],
    "uses that only read": [TABLE + "if T == nil or not T then Stop() end\nlocal value = T[key]\nPrint(T.unit)\n" + CALL],
    "a method on self": ["T = {}\nfunction T:Attack_Move() end\nfunction T:Go() self:Attack_Move() end\nT:Go()\n"],
    "a method on a local variable named self": [
        "local self = { Attack_Move = function() end }\nfunction self:Go() self.Attack_Move() end\nself:Go()\n"],
    "another variable of that name": [TABLE + "do local T = Find_First_Object('X')\nT[key] = handle end\n" + CALL],
}

# The calls the third review found missing: the field `unit` of a table changes, and the call uses it under a second name.
UNIT_CALL = """function Definitions()
    local state = { unit = { Attack_Move = function() end } }
    %s
    local u = state.unit
    u.Attack_Move(planet)
end
"""
REVIEWED = {
    "a table as a key": UNIT_CALL % """local owners = { [state] = true }
    for s in pairs(owners) do s.unit = Find_First_Object("X") end""",
    "a write a metatable passes on": UNIT_CALL % """local proxy = setmetatable({}, { __newindex = state })
    local key = "unit"
    proxy[key] = Find_First_Object("X")""",
    "a table as a second result": UNIT_CALL % """local function Args() return 0, state end
    local function Set(_, p) p.unit = Find_First_Object("X") end
    Set(Args())""",
    "a second name inside a table": UNIT_CALL % """local box = { ref = state }
    box.ref.unit = Find_First_Object("X")""",
}
COMPUTED_KEY = """function Definitions()
    local t = { Attack_Move = function() end }
    t.Attack_Move(planet)
    local key = 'Attack_Move'
    t[key] = Find_First_Object('X').Attack_Move
end
"""
OWN_TABLE = """function Definitions()
    local t = { Attack_Move = function() end }
    t.Attack_Move(planet)
end
"""
SETTER = """function Set(p)
    local key = "Attack_Move"
    p[key] = Find_First_Object("X").Attack_Move
end
"""
LOCAL_CALLABLE = """function Definitions()
    local t = { Attack_Move = function() end }
    Set(t)
    local fire = t.Attack_Move
    fire(planet)
    local own = function() end
    own()
end
"""
# The calls the fourth review found missing.
LOCAL_ALIAS = """function Definitions()
    local nearest = Find_Nearest
    if not nearest then
        function Find_Nearest(x) return nil end
        return
    end
    nearest(planet)
end
"""
NESTED_METHOD = """function Definitions()
    local t = { Attack_Move = function() end }
    function t:Install()
        function self:Patch()
            self.Attack_Move = Find_First_Object("X").Attack_Move
        end
        self:Patch()
    end
    t:Install()
    t.Attack_Move(planet)
end
"""
SUPPLIED = """function Evaluate()
    if not PlayerObject then
        PlayerObject = { Get_ID = function() return -1 end }
    end
    return PlayerObject.Get_ID()
end
"""

TRUNCATED = """require("Shared")
Table = { [1] = 'text', ["key"] = [[long]], Name = function(a, ...) return a end } -- a comment
function Table.Sub:Method(one, two) self.unit = one or two end
local function helper() for i = 1, 2 do repeat Call{ i } until x ~= nil end end
for k, v in pairs(Table) do if k then v.Attack_Move(k) elseif v then k:Go "a" else return end end
--[[ the end ]] pcall(require, "Module") while true do break end
"""


def call_classes(name: str, sources: list[str], declared_globals: set[str], wrappers: set[str]) -> set[str]:
    """How the calls of `name` are classified. It is a declared member."""
    parsed = [extract.parse_script(source.encode()) for source in sources]
    together = Closure([p.held for p in parsed], host_names=declared_globals | wrappers)
    defined = {helper for p in parsed for helper in p.helpers}
    return {scan.classify_call(call, defined, declared_globals, {name}, wrappers, Ownership(p.held, together))[0]
            for p in parsed for call in p.calls if call.symbol.endswith(name)}


def attack_move_classes(sources: list[str]) -> set[str]:
    return call_classes("Attack_Move", sources, set(), set())


class ScriptFunctionTests(unittest.TestCase):
    def check(self, expected: str, cases: dict[str, list[str]]) -> None:
        for name, sources in cases.items():
            with self.subTest(name):
                self.assertEqual(attack_move_classes(sources), {expected})

    def test_a_write_takes_the_proof_away_wherever_it_stands(self):
        for name, write in {**WRITES, **GLOBAL_WRITES}.items():
            self.check("engine", {f"{name}, before the call": [TABLE + write + CALL], f"{name}, after the call": [TABLE + CALL + write],
                                  f"{name}, in a script read later": [TABLE + CALL, write],
                                  f"{name}, in a script read first": [write, TABLE + CALL]})

    def test_the_same_for_a_local_table(self):
        for name, write in WRITES.items():
            self.check("engine", {f"{name}, before the call": ["local " + TABLE + write + CALL],
                                  f"{name}, after the call": ["local " + TABLE + CALL + write]})

    def test_code_the_scan_cannot_read_does_not_reach_a_local_table(self):
        self.check("script", {name: ["local " + TABLE + write + CALL] for name, write in GLOBAL_WRITES.items()})

    def test_a_script_the_parser_rejects_can_write_any_global_table(self):
        self.check("engine", {"global": [TABLE + CALL, "x = = 1\n"]})
        self.check("script", {"local": ["local " + TABLE + CALL, "x = = 1\n"]})

    def test_a_call_that_is_not_made_on_the_table_itself_is_an_engine_call(self):
        self.check("engine", INDIRECT)
        self.check("engine", {name: [source] for name, source in REVIEWED.items()})

    def test_a_table_with_literal_writes_only_is_the_scripts_own(self):
        self.check("script", OWN)

    def test_a_global_function_the_host_may_supply_is_not_the_scripts_own(self):
        fallback = "if not Find_Nearest then\nfunction Find_Nearest() end\nend\n"
        for name, source in {"a second name": LOCAL_ALIAS, "the name itself": fallback + "Find_Nearest(planet)\n",
                             "a second name after the fallback": fallback + "local nearest = Find_Nearest\nnearest(planet)\n"}.items():
            with self.subTest(name):
                self.assertEqual(call_classes("Find_Nearest", [source], {"Find_Nearest"}, set()), {"engine"})
                self.assertEqual(call_classes("Find_Nearest", [source], set(), set()), {"script"})

    def test_a_global_function_that_is_also_given_something_else_is_not_the_scripts_own(self):
        helper = "function Helper() end\n"
        for call in ("Helper()\n", "local f = Helper\nf()\n"):
            with self.subTest(call):
                self.assertEqual(call_classes("Helper", [helper + call], set(), set()), {"script"})
                self.assertEqual(call_classes("Helper", [helper + call, "Helper = handle.Attack_Move\n"], set(), set()), {"unresolved"})

    def test_a_global_table_the_host_may_supply_is_not_the_scripts_own(self):
        wrappers = set(scan.load_config(CONFIG)["wrapper_variables"])
        _, members = scan.declared_api(ROOT)
        self.assertIn("Get_ID", members)
        kept = "PlayerObject = PlayerObject or { Get_ID = function() end }\nPlayerObject.Get_ID()\n"
        for source in (SUPPLIED, kept):
            with self.subTest(source):
                self.assertEqual(call_classes("Get_ID", [source], set(), wrappers), {"engine"})
        self.assertEqual(call_classes("Get_ID", ["local PlayerObject = { Get_ID = function() end }\nPlayerObject.Get_ID()\n"],
                                      set(), wrappers), {"script"})

    def test_a_task_force_is_supplied_by_the_host(self):
        force = "T = T or { Attack_Move = function() end }\nfunction T_Thread() T.Attack_Move() end\n"
        self.check("engine", {"a plan": [force + "TaskForce = { { 'T' } }\n"], "in another script": [force, "TaskForce = { { 'T' } }\n"]})
        self.check("script", {"no plan": [force]})

    def test_a_module_that_was_not_found_can_write_any_global_table(self):
        parsed = extract.parse_script((TABLE + CALL).encode())
        for unread in (False, True):
            self.assertIs(Ownership(parsed.held, Closure([parsed.held], unread)).is_script_function("T.Attack_Move"), not unread)


class DamagedScriptTests(unittest.TestCase):
    def test_a_script_cut_off_anywhere_is_read_and_diagnosed(self):
        self.assertIsNone(extract.parse_script(TRUNCATED.encode()).parse_error)
        for end in range(len(TRUNCATED)):
            with self.subTest(end=end):
                extract.parse_script(TRUNCATED[:end].encode())
        for source in (b"function", b"function test", b"function a.", b"local function", b"require(", b"x = 'text", b"x = [[text",
                       b"Go() --[[ text", b"x = 'a\\", b"\x1bLua\x00\x01", b"x = 'a\ny = 1"):
            with self.subTest(source):
                self.assertRegex(extract.parse_script(source).parse_error, r"^LuaError: .+ \(line [12]\)$")

    def test_calls_around_a_damaged_text_are_kept(self):
        parsed = extract.parse_script(b"require('A')\nx = 'open\nunit.Attack_Move()\n")
        self.assertEqual(([r.name for r in parsed.requires], [c.symbol for c in parsed.calls]),
                         (["A"], ["require", "unit.Attack_Move"]))


class WholeScanTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scripts = {"Nested_Alias": REVIEWED["a second name inside a table"], "Computed_Key": COMPUTED_KEY, "Own_Table": OWN_TABLE,
                   "Local_Alias": LOCAL_ALIAS, "Nested_Method": NESTED_METHOD,
                   "Local_Callable": 'require("Setter")\n' + LOCAL_CALLABLE, "Local_Callable_One_File": SETTER + LOCAL_CALLABLE}
        plots = "".join(f"<Lua_Script>{name}</Lua_Script><Active_Plot>Sub.xml</Active_Plot>" for name in scripts)
        tree = {**MOD_SCAN, "data/xml/era/p.xml": f"<P>{plots}</P>", "data/scripts/story/Cut_Off.lua": "function",
                "data/scripts/library/Setter.lua": SETTER,
                "data/scripts/story/Cut_Text.lua": "x = 'text",
                "data/scripts/evaluators/Bound.lua": SUPPLIED,
                **{f"data/scripts/story/{name}.lua": text for name, text in scripts.items()}}
        with tempfile.TemporaryDirectory() as tmp:
            write_tree(Path(tmp), tree)
            cls.result = scan.run_scan(ROOT, scan.load_config(CONFIG), {"stock": Path(tmp).resolve()}, ["stock"])

    def test_the_calls_are_reported(self):
        row = next(r for r in self.result["rows"] if (r["host"], r["name"]) == ("galactic_story", "Attack_Move"))
        self.assertEqual(row["per_profile"]["stock"]["example_roots"],
                         ["data/scripts/story/computed_key.lua", "data/scripts/story/nested_alias.lua",
                          "data/scripts/story/nested_method.lua"])

    def test_a_second_name_of_a_stub_is_reported(self):
        row = next(r for r in self.result["rows"] if (r["host"], r["kind"], r["name"]) == ("galactic_story", "global", "Find_Nearest"))
        self.assertEqual(row["status"], "stub-raises-unbound")
        self.assertEqual(row["per_profile"]["stock"]["example_roots"], ["data/scripts/story/local_alias.lua"])

    def unchecked(self, reason: str, host: str = "galactic_story") -> list[str]:
        return [site for r in self.result["skipped_calls"] if (r["host"], r["reason"]) == (host, reason)
                for site in r["per_profile"]["stock"]["example_sites"]]

    def test_a_local_function_read_from_a_table_is_marked_unchecked(self):
        self.assertEqual(self.unchecked("dynamic or shadowed local callable"),
                         ["stock:data/scripts/story/local_callable.lua:6", "stock:data/scripts/story/local_callable_one_file.lua:9"])

    def test_a_script_function_without_proof_is_marked_unchecked(self):
        self.assertEqual(self.unchecked(scan.UNPROVEN), [f"stock:data/scripts/story/{site}" for site in (
            "computed_key.lua:3", "local_alias.lua:7", "nested_method.lua:7", "nested_method.lua:9", "nested_method.lua:10")])
        self.assertEqual(self.unchecked(scan.UNPROVEN, "galactic_evaluators"), ["stock:data/scripts/evaluators/bound.lua:5"])

    def test_a_cut_off_script_gets_a_diagnostic_and_the_scan_goes_on(self):
        profile = self.result["profiles"][0]
        self.assertEqual(profile["parse_errors"], 2)
        self.assertEqual([line.split(": ")[0] for line in profile["parse_diagnostics"]],
                         ["data/scripts/story/cut_off.lua", "data/scripts/story/cut_text.lua"])


if __name__ == "__main__":
    unittest.main()
