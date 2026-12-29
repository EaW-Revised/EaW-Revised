"""Static call extraction for one Lua script (no execution) and the require closure of script roots."""
from __future__ import annotations

import dataclasses
import re
from pathlib import Path

from tools.inventory.lua_calls import LuaError, LuaParser, Token, Variable, lex_lua

from .collect import normalise
from .ownership import Closure, Ownership, ScriptVariables, is_local

_DEFINED = re.compile(r"^\s*(?:function\s+([A-Za-z_]\w*)|local\s+function\s+([A-Za-z_]\w*)|([A-Za-z_]\w*)\s*=)", re.M)
STANDARD_GLOBALS = {
    "assert", "collectgarbage", "dofile", "error", "gcinfo", "getfenv", "getmetatable", "ipairs", "loadfile", "loadlib",
    "loadstring", "next", "pairs", "pcall", "print", "rawequal", "rawget", "rawset", "require", "setfenv", "setmetatable",
    "tonumber", "tostring", "type", "unpack", "xpcall",
}
STANDARD_PREFIXES = {"coroutine", "debug", "io", "math", "os", "string", "table"}


@dataclasses.dataclass(frozen=True)
class Call:
    symbol: str
    kind: str  # global | dotted | method | field (`x.Name()` where x is a local variable or an expression)
    line: int
    function: str | None
    approx: bool = False
    callee: str | None = None  # the called variable and the fields that lead from it (CallSite.callee), when the script names one


@dataclasses.dataclass(frozen=True)
class Skipped:
    """A call no static name can be given to, so the scan cannot check it."""
    reason: str
    line: int
    function: str | None


@dataclasses.dataclass(frozen=True)
class Require:
    name: str
    is_file: bool  # dofile: the name is a file, not a module


@dataclasses.dataclass
class Parsed:
    calls: list[Call]
    helpers: set[str]  # global function names the script defines
    defined: set[str]  # every top-level name the script assigns or defines
    requires: list[Require]
    parse_error: str | None
    skipped: list[Skipped] = dataclasses.field(default_factory=list)
    held: ScriptVariables = dataclasses.field(default_factory=ScriptVariables)  # what it does with its variables


def _decode(data: bytes) -> str:
    try:
        return data.decode("utf-8-sig")
    except UnicodeDecodeError:
        return data.decode("cp1252", errors="replace")


def _approx_calls(toks: list[Token]) -> list[Call]:
    """Token-level fallback for a script the strict parser rejects: name chains followed by a call."""
    out: list[Call] = []
    for i, tok in enumerate(toks[:-1]):
        if tok.kind != "name" or (i and toks[i - 1].value == "function"):
            continue
        on_result = i > 1 and toks[i - 1].value in {".", ":"} and toks[i - 2].value in {")", "]", "}"}
        if i and toks[i - 1].value in {".", ":"} and not on_result:
            continue
        chain, j, method = [tok.value], i + 1, False
        while j + 1 < len(toks) and toks[j].value in {".", ":"} and toks[j + 1].kind == "name":
            method = toks[j].value == ":"
            chain.append(toks[j + 1].value)
            j += 2
        nxt = toks[j] if j < len(toks) else None
        if nxt is None or nxt.value not in {"(", "{"} and nxt.kind != "string":
            continue
        if on_result:
            method = method or (len(chain) == 1 and toks[i - 1].value == ":")
            out.append(Call(chain[-1], "method" if method else "field", tok.line, None, True))
        elif len(chain) == 1:
            out.append(Call(chain[0], "global", tok.line, None, True))
        else:
            out.append(Call(chain[-1] if method else ".".join(chain), "method" if method else "dotted", tok.line, None, True))
    return out


def _requires(toks: list[Token]) -> tuple[list[Require], list[int]]:
    """The modules the script requires by a literal name, and the lines where the name is computed or the function handed on."""
    literal: list[Require] = []
    computed: list[int] = []
    for i, tok in enumerate(toks[:-1]):
        if tok.kind != "name" or tok.value not in {"require", "dofile"} or (i and toks[i - 1].value in {"function", ".", ":"}):
            continue
        after = toks[i + 1]
        if after.kind == "string":
            name = after
        elif after.value in {"(", ","}:  # require("x") and pcall(require, "x")
            name = toks[i + 2]
            if name.kind != "string" or toks[i + 3].value != ")":
                computed.append(tok.line)
                continue
        else:
            computed.append(tok.line)  # the function itself, passed or assigned
            continue
        value = name.value[2:-2] if name.value.startswith("[[") else name.value[1:-1].replace("\\\\", "\\")
        literal.append(Require(value, tok.value == "dofile"))
    return literal, computed


_SCRIPT_LOCAL = "script-local function"
_DYNAMIC = "dynamic or shadowed local callable"
# Names that run code the scan does not read, or reach a global variable without naming it.
_UNREAD = {"_G", "getfenv", "setfenv", "loadstring", "loadfile", "load", "loadlib", "dofile", "debug"}


def parse_script(data: bytes) -> Parsed:
    text = _decode(data)
    errors: list[LuaError] = []
    toks = lex_lua(text, errors)
    requires, computed = _requires(toks)
    skipped = [Skipped("require of a computed module name", line, None) for line in computed]
    defined = {a or b or c for a, b, c in _DEFINED.findall(text)}
    names = {tok.value for before, tok in zip([None, *toks], toks)
             if tok.kind == "name" and not (before and before.value in {".", ":"})}
    held = ScriptVariables(unread=bool(computed or names & _UNREAD), debug="debug" in names)
    try:
        parser = LuaParser(text)
        sites, helpers = parser.parse()
    except (LuaError, RecursionError) as exc:
        held.unread = True
        helpers = set(re.findall(r"^\s*function\s+([A-Za-z_]\w*)\s*\(", text, re.M))
        held.variables = {name: Variable([("function", None)]) for name in helpers}
        where = f" (line {exc.line})" if isinstance(exc, LuaError) else ""
        return Parsed(_approx_calls(toks), helpers, defined, requires, f"{type(exc).__name__}: {exc}{where}", skipped,
                      held)
    held.variables = dict(parser.variables)
    here = Ownership(held, Closure([held]))  # enough for a local variable: no other script can name it
    calls: list[Call] = []
    for site in sites:
        line = site.line or 0
        # A variable with two meanings: the alias is only the one written last, so the other is reported beside it.
        variable = (site.callee or "").split(".", 1)[0]
        ambiguous = is_local(variable) and here.is_ambiguous(variable)
        if site.symbol and (not site.reason or site.call_kind == "method"):
            calls.append(Call(site.symbol, site.call_kind, line, site.function, False, site.callee))
            if ambiguous and site.call_kind != "method":
                if site.member:
                    calls.append(Call(site.member, "field", line, site.function, False, site.callee))
                else:
                    skipped.append(Skipped(_DYNAMIC, line, site.function))
        elif site.member:  # a dot call on a local variable or an expression still names its function
            calls.append(Call(site.member, "field", line, site.function, False, site.callee))
        elif not (site.callee and is_local(site.callee) and here.is_script_function(site.callee)):
            reason = _DYNAMIC if site.reason == _SCRIPT_LOCAL else site.reason  # a local that also holds something else
            skipped.append(Skipped(reason or "unknown callable", line, site.function))
    # `function Name()` fills a local variable of that name when there is one: it is no function of the other scripts then.
    helpers = {name for name in helpers if name in held.variables and held.variables[name].values}
    return Parsed(calls, helpers, defined, requires, None, skipped, held)


def is_standard(symbol: str, kind: str) -> bool:
    return (kind == "global" and symbol in STANDARD_GLOBALS) or (
        kind in {"dotted", "method"} and symbol.split(".", 1)[0] in STANDARD_PREFIXES)


def resolve_module(module: Require, files, search_dirs: list[str]) -> str | None:
    """The script a require opens: the name itself, then the name under each search directory of the host, in order.

    The name keeps its folders, so two modules that share a file name (every `init`) stay apart. None when no file matches,
    where the game raises an error."""
    names = [module.name, module.name + ".lua"] if module.is_file else [module.name + ".lua"]
    for directory in ["", *search_dirs]:
        for name in names:
            path = normalise(directory + name)
            if path is not None and path in files:
                return path
    return None


def _elsewhere(module: Require, files) -> str | None:
    """A script of that path under a folder the host does not search, so that what it calls is still counted."""
    path = normalise(module.name if module.is_file else module.name + ".lua")
    return min((f for f in files if path and f.endswith("/" + path)), default=None)


def closure(root: str, parsed: dict[str, Parsed], search_dirs: list[str]) -> tuple[list[str], set[tuple[str, str]]]:
    """The root script plus every script its literal requires reach, root first, deterministic; and the (script, module)
    pairs the host cannot open. A module that lies in another script folder is followed all the same."""
    seen, todo, order = {root}, [root], [root]
    missing: set[tuple[str, str]] = set()
    while todo:
        current = todo.pop()
        for module in parsed[current].requires:
            target = resolve_module(module, parsed, search_dirs)
            if target is None:
                missing.add((current, module.name))
                target = _elsewhere(module, parsed)
            if target is not None and target not in seen:
                seen.add(target)
                order.append(target)
                todo.append(target)
    return order, missing
