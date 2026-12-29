"""Which story scripts the campaigns of a profile load, by the game's own route through the XML:

campaign registry -> campaign files -> plot files -> sub-plot entries -> Data/Scripts/Story/<Lua_Script>.lua

Every file name is looked up in the profile's effective view (a mod's file replaces the stock file of the same path). The
rules are WST-02 and WST-86 of docs/behaviour/walks/gc-story.md. The result is the union over all campaigns and
factions, so it is an upper bound for one game.
"""
from __future__ import annotations

import dataclasses
import html
import re
import xml.etree.ElementTree as ET
from pathlib import Path

from .collect import normalise

REGISTRY = "data/xml/campaignfiles.xml"
SCRIPT_DIRECTORY = "data/scripts/story/"
# For the files that are not well-formed XML: an opening tag with the text up to the next tag (the files are flat lists).
_COMMENT_OR_CDATA = re.compile(r"<!--.*?(?:-->|\Z)|<!\[CDATA\[(.*?)(?:\]\]>|\Z)", re.S)
_ELEMENT = re.compile(r"<\s*([A-Za-z_][\w.\-]*)(?:\s[^<>]*)?(?<!/)>([^<]*)")
_SEPARATORS = re.compile(r"[ ,\t\r\n]+")
_NAMED_ROUTES = {"rebel_story_name", "empire_story_name", "underworld_story_name"}


@dataclasses.dataclass
class StoryLoad:
    scripts: set[str] = dataclasses.field(default_factory=set)  # logical paths, whether or not the file exists
    plots: set[str] = dataclasses.field(default_factory=set)
    registry_found: bool = True
    missing: set[str] = dataclasses.field(default_factory=set)  # named files no layer holds loose


def _elements(path: Path) -> list[tuple[str, str]]:
    """Tag (lower case) and own text of every element, in document order."""
    data = path.read_bytes()
    try:
        # Text on both sides of a child element is joined, as in the game's reader (src/data/xml_registry.cpp).
        return [(e.tag.rpartition("}")[2].lower(), "".join([e.text or "", *(child.tail or "" for child in e)]).strip())
                for e in ET.fromstring(data).iter()]
    except (ET.ParseError, LookupError, ValueError):  # not well-formed, or an encoding Python does not know
        pass
    try:
        text = data.decode("utf-8-sig")
    except UnicodeDecodeError:
        text = data.decode("cp1252", errors="replace")
    text = _COMMENT_OR_CDATA.sub(lambda m: html.escape(m.group(1) or ""), text)
    return [(m.group(1).lower(), html.unescape(m.group(2)).strip()) for m in _ELEMENT.finditer(text)]


def _in_xml_folder(name: str) -> str | None:
    folded = name.replace("\\", "/").strip()
    return normalise(folded if folded.lower().startswith("data/") else "data/xml/" + folded)


def _campaign_plots(elements: list[tuple[str, str]]) -> list[str]:
    """The plot files the campaigns of one file name."""
    plots: list[str] = []
    stream: list[str] = []

    def flush() -> None:
        plots.extend(stream[1::2])  # adjacent tokens are faction, plot file; an element boundary does not end a pair
        stream.clear()

    for tag, text in elements:
        if tag == "campaign":
            flush()
        if not text or text.upper() == "TBD":
            continue
        if tag in _NAMED_ROUTES:
            plots.append(text)
        elif tag == "story_name":
            stream.extend(t for t in _SEPARATORS.split(text) if t)
    flush()
    return plots


def script_path(name: str) -> str | None:
    return normalise(SCRIPT_DIRECTORY + name + ("" if name.lower().endswith(".lua") else ".lua"))


def campaign_story_scripts(xml: dict[str, Path], script_files: set[str] | dict) -> StoryLoad:
    """`xml` and `script_files` are the effective views (logical path -> file) of the profile."""
    out = StoryLoad()

    def held(path: str | None, files) -> bool:
        if path is not None and path not in files:
            out.missing.add(path)
        return path is not None and path in files

    if REGISTRY in xml:
        campaign_files = [_in_xml_folder(text) for tag, text in _elements(xml[REGISTRY]) if tag == "file" and text]
    else:  # nothing to follow: any XML file may be a campaign file
        out.registry_found = False
        campaign_files = sorted(xml)
    todo: list[str] = []
    for path in campaign_files:
        if held(path, xml):
            todo += [plot for name in _campaign_plots(_elements(xml[path])) if (plot := _in_xml_folder(name))]
    for plot in todo:
        if plot in out.plots:
            continue
        out.plots.add(plot)
        if not held(plot, xml):
            continue
        script = ""  # held for the next sub-plot entry only
        for tag, text in _elements(xml[plot]):
            if tag == "lua_script":
                script = text
            elif tag in {"active_plot", "suspended_plot"}:
                name, script = script, ""
                if not text:
                    continue
                # The game skips a sub-plot it cannot open. Here the file may sit in an archive: count its script, and say so.
                held(_in_xml_folder(text), xml)
                if name and (path := script_path(name)):
                    out.scripts.add(path)
                    held(path, script_files)
    return out
