#!/usr/bin/env python3
"""The sound route table: for each sound tag of the data, what starts it in a space and in a land battle.

A tag that is read can still never sound: a land battle runs other functions of BattleAudio than a space battle. The
tag registry has no column for that. docs/tag-coverage/sound-routes.json therefore gives every sound tag one state per
battle mode, and `check` compares the states with the source:

    plays <function>[:<reason>]          the function runs in this mode and names this start reason there
    partly #<issue> <function>[:<reason>]  the same, but some cases are still silent
    gap #<issue> <reason>                nothing starts it; this reason must not be startable in this mode
    gap #<issue> unread                  nothing starts it, and no source file names the tag
    gap #<issue> unplayed                a source file names the tag, but nothing starts it
    none <why>                           does not apply in this mode

A gap has to end with its fix, so it always says what the fix changes. In addition no gap may name a tag that the tag
registry calls applied in a function this mode runs. An `unplayed` gap has only that second sign: a handler tag such as
SFXEvent_Activate is named for other handlers already.

The mode of a call is read from the `if (options_.land)` guards around it, starting at the functions the viewer calls.
It is a text reading, not a compiler: a guard hidden behind another variable is not seen.
"""

import argparse
import json
import pathlib
import re
import sys

MODES = ("space", "land")
SOURCE = "apps/viewer/src/battle_audio_events.cpp"
TABLE = "docs/tag-coverage/sound-routes.json"
INVENTORY = "plan/inventories/xml-tags.json"
REGISTRY = "docs/tag-coverage"
READERS = ("src", "include", "apps")
SOUND = re.compile(r"sfx|sound|speech|music", re.I)
DEFINITION = re.compile(r"^(?!\s|//|\[\[|#)[^\n;]*?\bBattleAudio::(\w+)\(", re.M)
COMPARED = re.compile(r"(?:[=!]=\s*|\b(?:starts|ends)_with\()$")
GUARD = re.compile(r"\bif \(")
LAND = re.compile(r"(!?)\b(?:live\.)?options(?:_|\(\))\.land\b")
STATE = re.compile(r"(?:plays (?P<plays>\w+(?::\w+)?)|partly #(?P<partly>\d+) (?P<route>\w+(?::\w+)?)"
                   r"|gap #(?P<gap>\d+) (?P<reason>\w+)|none (?P<none>\S.*))")
LITERAL = re.compile(r"\"(\w+)(?=[\"{])")


def blank(text, strings):
    """The text with comments (and, on request, string contents) replaced by spaces; every position stays."""
    pattern = r"//[^\n]*|/\*.*?\*/|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])'"

    def cover(match):
        found = match.group()
        if found[0] == "/" or strings:
            return re.sub(r"[^\n]", " ", found)
        return found
    return re.sub(pattern, cover, text, flags=re.S)


def closing(text, at):
    """The position after the bracket that closes the one at `at`."""
    depth = 0
    for position in range(at, len(text)):
        depth += (text[position] in "({[") - (text[position] in ")}]")
        if depth == 0:
            return position + 1
    raise ValueError(f"unclosed bracket at {at}")


def statement(text, at):
    """The end of the statement that starts at or after `at`."""
    at += len(text[at:]) - len(text[at:].lstrip())
    if text[at] == "{":
        return closing(text, at)
    if text.startswith("if (", at):
        end = statement(text, closing(text, at + 3))
        other = re.match(r"\s*else\b", text[end:])
        return statement(text, end + other.end()) if other else end
    if re.match(r"(?:for|while) \(", text[at:]):
        return statement(text, closing(text, text.index("(", at)))
    while text[at] != ";":
        at = closing(text, at) if text[at] in "({[" else at + 1
    return at + 1


def branches(condition):
    """The modes of the then branch and of the else branch of a condition."""
    both = set(MODES)
    found = LAND.findall(condition)
    if len(found) != 1 or "||" in condition:
        return both, both
    then = {"space"} if found[0] else {"land"}
    return then, both if "&&" in condition else both - then


def functions(source):
    """{function: [(start, end)]} of the member function bodies."""
    text = blank(source, True)
    bodies = {}
    for match in DEFINITION.finditer(text):
        after = closing(text, match.end() - 1)
        opening = re.match(r"[^;{]*\{", text[after:])
        if opening:
            start = after + opening.end() - 1
            bodies.setdefault(match.group(1), []).append((start, closing(text, start)))
    return bodies


def routes(source):
    """{mode: {"function", "function:reason", ...}}: what a battle of that mode can run."""
    code, words = blank(source, True), blank(source, False)
    limits = []
    for match in GUARD.finditer(code):
        after = closing(code, match.end() - 1)
        then, other = branches(code[match.end():after - 1])
        end = statement(code, after)
        limits.append((after, end, then))
        follow = re.match(r"\s*else\b", code[end:])
        if follow:
            limits.append((end + follow.end(), statement(code, end + follow.end()), other))
        # A guard that leaves the function decides the mode of everything after it in its block.
        elif re.match(r"\s*(?:\{\s*)?return\b", code[after:end]) and then != set(MODES):
            block = end
            depth = 0
            while block < len(code) and depth >= 0:
                depth += (code[block] == "{") - (code[block] == "}")
                block += 1
            limits.append((end, block, other))
    limits = [limit for limit in limits if limit[2] != set(MODES)]

    def modes(at):
        allowed = set(MODES)
        for start, end, only in limits:
            if start <= at < end:
                allowed &= only
        return allowed

    bodies = functions(source)
    names = re.compile(r"(?<![\w.>:])(" + "|".join(sorted(bodies, key=len, reverse=True)) + r")\(")
    calls, reasons = {}, {}
    for name, spans in bodies.items():
        for start, end in spans:
            for match in names.finditer(code, start, end):
                calls.setdefault(name, []).append((match.group(1), modes(match.start())))
            for match in re.finditer(r"\"([a-z][a-z0-9_]*)\"", words[start:end]):
                at = start + match.start()
                if not COMPARED.search(words, max(start, at - 20), at):  # `reason == "x"` tests a reason, it starts nothing
                    reasons.setdefault(name, []).append((match.group(1), modes(at)))
    called = {target for found in calls.values() for target, _ in found}
    result = {}
    for mode in MODES:
        pending, seen = [name for name in bodies if name not in called], set()
        while pending:
            name = pending.pop()
            if name in seen:
                continue
            seen.add(name)
            pending += [target for target, allowed in calls.get(name, ()) if mode in allowed]
        result[mode] = seen | {f"{name}:{reason}" for name in seen
                               for reason, allowed in reasons.get(name, ()) if mode in allowed}
    return result


def tag_name(path):
    """The name a tag has in the table: a tag of an ability handler keeps the handler's name."""
    parts = path.split("/")
    return "/".join(parts[-2:] if len(parts) > 2 and parts[-3].lower() == "abilities" else parts[-1:])


def tags(inventory, ignored):
    """The sound tags of the stock data; a tag of an ability handler keeps the handler's name."""
    skip = {name.lower() for name in ignored}
    found = {}
    for row in inventory["rows"]:
        name = row["tag_name"]
        if row["profile"] != "foc" or not SOUND.search(name) or name.lower() in skip:
            continue
        shown = tag_name(row["tag_path"])
        found.setdefault(shown.lower(), shown)
    return found


def literals(repo):
    """The words the source files have in quotes, in lower case; a word that a format string goes on with counts too."""
    found = set()
    for folder in READERS:
        for path in (repo / folder).rglob("*"):
            if path.suffix in (".cpp", ".hpp"):
                text = re.sub(r"//[^\n]*", "", path.read_text(encoding="utf-8", errors="replace"))
                found.update(word.lower() for word in LITERAL.findall(text))
    return found


def is_read(tag, words):
    """Whether a source file names the tag, whole or as the start of a composed name ("SFXEvent_HUD_Point_" + seconds)."""
    name = tag.split("/")[-1].lower()
    return name in words or any(word.endswith("_") and len(word) > len("sfxevent_") and name.startswith(word) for word in words)


def applied(registry, source):
    """{tag: {function, ...}}: the functions of the source that the tag registry names as the ones that apply a tag."""
    code, bodies = blank(source, True), functions(source)
    found = {}
    for row in registry:
        for use in row.get("applied", ()):
            path, _, symbol = use["code"].partition("#")
            if path != SOURCE:
                continue
            symbol = symbol.split("::")[-1]
            names = {symbol} if symbol in bodies else {
                name for name, spans in bodies.items()
                if any(re.search(rf"\b{re.escape(symbol)}\b", code[start:end]) for start, end in spans)}
            found.setdefault(tag_name(row["tag"]).lower(), set()).update(names)
    return found


def load(repo):
    """What `problems` needs, from the files of the repository."""
    source = (repo / SOURCE).read_text(encoding="utf-8")
    table = json.loads((repo / TABLE).read_text(encoding="utf-8"))
    inventory = json.loads((repo / INVENTORY).read_text(encoding="utf-8"))
    registry = [row for path in sorted((repo / REGISTRY).glob("statuses-*.json"))
                for row in json.loads(path.read_text(encoding="utf-8"))["rows"]]
    return table, tags(inventory, table["not_events"]), routes(source), literals(repo), applied(registry, source)


def problems(table, wanted, reachable, words, uses):
    """What is wrong with the table, one line each. `words`: see literals; `uses`: see applied."""
    out = []
    rows = {}
    for row in table["rows"]:
        key = row["tag"].lower()
        if key in rows:
            out.append(f"{row['tag']}: two rows")
        rows[key] = row
    out += [f"{wanted[key]}: a sound tag of the data without a row; say what starts it, or which issue covers the gap"
            for key in sorted(wanted.keys() - rows.keys())]
    out += [f"{rows[key]['tag']}: no such sound tag in the data" for key in sorted(rows.keys() - wanted.keys())]
    for row in rows.values():
        for mode in MODES:
            state = STATE.fullmatch(row.get(mode, ""))
            if not state:
                out.append(f"{row['tag']} ({mode}): {row.get(mode)!r} is not a state")
                continue
            route = state["plays"] or state["route"]
            if route and route not in reachable[mode]:
                out.append(f"{row['tag']} ({mode}): a {mode} battle never reaches {route}; the sound is silent there")
            if not state["gap"]:
                continue
            reason, read = state["reason"], is_read(row["tag"], words)
            if reason == "unread" and read:
                out.append(f"{row['tag']} ({mode}): #{state['gap']} is listed as unread, but a source file names the tag "
                           f"now; change the row to plays or partly, or to unplayed if it is still silent")
            elif reason == "unplayed" and not read:
                out.append(f"{row['tag']} ({mode}): #{state['gap']} is listed as unplayed, but no source file names the "
                           f"tag; change the row to unread")
            elif any(entry.endswith(":" + reason) for entry in reachable[mode]):
                out.append(f"{row['tag']} ({mode}): #{state['gap']} is listed as a gap, but {reason} "
                           f"can start now; change the row to plays or partly")
            running = sorted(uses.get(row["tag"].lower(), set()) & reachable[mode])
            if running:
                out.append(f"{row['tag']} ({mode}): #{state['gap']} is listed as a gap, but the tag registry has it applied "
                           f"in {', '.join(running)}, which a {mode} battle runs; change the row to plays or partly")
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("check", "routes"))
    parser.add_argument("--repo", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parents[2])
    options = parser.parse_args()
    if options.command == "routes":
        reachable = routes((options.repo / SOURCE).read_text(encoding="utf-8"))
        for entry in sorted(reachable["space"] | reachable["land"]):
            print(" ".join(mode if entry in reachable[mode] else "-" * len(mode) for mode in MODES), entry)
        return 0
    table, *facts = load(options.repo)
    found = problems(table, *facts)
    for line in found:
        print(line)
    print(f"sound routes: {len(table['rows'])} tags, {len(found)} problems")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
