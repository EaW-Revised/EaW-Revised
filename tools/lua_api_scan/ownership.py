"""Which calls can only reach a function the scripts define themselves.

Such a call is no engine call, so the scan leaves it out. That is only right when nothing else can stand in the function's
place. The scan does not follow values to find that out. It asks for one simple case and reports every other call:

* the function is called on the variable itself: `Table.Name()`, `Table:Name()`, or `self` in a method of the table;
* the variable is only ever given a table constructor;
* every value written to `Table.Name` is a function, written there with a literal name;
* every use of the variable is one the parser knows to be harmless (`Variable` in tools/inventory/lua_calls.py). A second
  name, an argument, a result, an entry of another table, a loop over it, a write with a computed key and a method defined
  on `self` are not.

This holds for every script that can see the variable: for a global one all the scripts that run together, and none of them
may do what the scan cannot read (`ScriptVariables.unread`). All uses are collected first, so their order says nothing.

A function called by its own name is the scripts' when its variable is only ever given functions. (For a global one `unread`
does not count: the stock library uses `_G`, so no helper function would be left.)

What the host may give a global variable (`Closure.supplied`) no script shows, so such a variable is never proven.
"""
from __future__ import annotations

import dataclasses
import functools
from collections.abc import Iterable

from tools.inventory.lua_calls import Variable

_SELF = "self#"


def _given(variable: Variable) -> set[str]:
    return {kind for kind, _ in variable.values}


def is_local(path: str) -> bool:
    """Whether the path belongs to one script; the global ones are shared by the scripts that run together."""
    return "#" in path.split(".", 1)[0]


@dataclasses.dataclass
class ScriptVariables:
    """What one script does with its variables."""
    variables: dict[str, Variable] = dataclasses.field(default_factory=dict)
    unread: bool = False  # it may write global variables in a way the scan does not read
    debug: bool = False  # it uses the debug library, which reaches local variables too

    @functools.cached_property
    def given(self) -> dict[str, set[str]]:
        """The global variables the script writes, and the kinds of values it gives them. Read it when the script is parsed."""
        return {name: _given(held) for name, held in self.variables.items() if held.values and not is_local(name)}


_THREAD = "_Thread"


class Closure:
    """The scripts that run together. `unread`: they run a module the scan did not find. `host_names`: the global variables
    the host may fill, whatever the scripts write to them."""

    def __init__(self, scripts: list[ScriptVariables], unread: bool = False, host_names: Iterable[str] = ()):
        self.scripts = scripts
        self.given: dict[str, set[str]] = {}
        for script in scripts:
            for name, kinds in script.given.items(): self.given.setdefault(name, set()).update(kinds)
        self.supplied = set(host_names)
        if "TaskForce" in self.given:  # an AI plan: the host fills a variable for each task force `Name` with a `Name_Thread`
            self.supplied |= {name.removesuffix(_THREAD) for name in self.given if name.endswith(_THREAD)}
        self.unread = unread or any(script.unread for script in scripts)
        self.debug = any(script.debug for script in scripts)


def _kinds(uses: list[Variable], name: str) -> set[str]:
    return {kind for variable in uses for kind in variable.members.get(name, ())}


class Ownership:
    """Answers for one script of a closure."""

    def __init__(self, own: ScriptVariables, closure: Closure):
        self.own, self.closure = own, closure
        self._closed: dict[str, bool] = {}

    def _uses(self, table: str) -> list[Variable]:
        """The variable and the `self` of its methods, in every script that can see it."""
        scripts = [self.own] if is_local(table) else self.closure.scripts
        return [script.variables[name] for script in scripts for name in (table, _SELF + table) if name in script.variables]

    def _given(self, variable: str) -> set[str]:
        """The kinds of values the scripts give the variable."""
        if not is_local(variable): return self.closure.given.get(variable, set())
        return _given(self.own.variables[variable]) if variable in self.own.variables else set()

    def _is_supplied(self, variable: str) -> bool:
        return not is_local(variable) and variable in self.closure.supplied

    def _is_closed(self, table: str) -> bool:
        """Whether all that is ever written to the table is what the scripts write to the variable by name."""
        if table not in self._closed:
            uses = self._uses(table)
            self._closed[table] = (
                not (self.closure.debug or self.closure.unread and not is_local(table) or self._is_supplied(table))
                and {kind for variable in uses for kind in _given(variable)} == {"table"}
                and not any(variable.loose for variable in uses)
                # `Table:Name()` hands the table over: harmless only to a method, whose `self` is among the uses.
                and all(_kinds(uses, name) == {"method"} for variable in uses for name in variable.passed))
        return self._closed[table]

    @staticmethod
    def _split(path: str) -> tuple[str, str, str]:
        """The called variable, the variable of the table (another one for `self`), and the name of the function."""
        variable, _, name = path.partition(".")
        owner = variable.removeprefix(_SELF)
        return variable, variable if owner.isdigit() else owner, name  # "self#3" is a local variable of that name

    def is_script_function(self, path: str) -> bool:
        """Whether a call of the path can only reach a function of the scripts."""
        variable, table, name = self._split(path)
        if not name:
            return not (self.closure.debug if is_local(variable) else self._is_supplied(variable)) \
                and self._given(variable) == {"function"}
        uses = self._uses(table)
        kinds = _kinds(uses, name)
        if not kinds or "other" in kinds or not self._is_closed(table): return False
        # A method that is read, not called as `Table:Name()`, can run with another `self`.
        return variable == table or not any(key == "?" or "method" in _kinds(uses, key)
                                            for held in uses for key in held.read)

    def is_unproven(self, path: str) -> bool:
        """Whether the scripts put a function under the path, but a call of it may reach something else."""
        variable, table, name = self._split(path)
        kinds = _kinds(self._uses(table), name) if name else self._given(variable)
        return bool(kinds & {"function", "method"}) and not self.is_script_function(path)

    def is_ambiguous(self, variable: str) -> bool:
        """Whether a local variable is given more than one value, so that its name alone does not say what a call reaches."""
        held = self.own.variables.get(variable)
        return held is not None and len(set(held.values)) > 1
