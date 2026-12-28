#!/usr/bin/env python3
"""Refresh the FoC space-skirmish roster and its mechanic evidence (UC-01..06)."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import sys
import xml.etree.ElementTree as ET
from collections import Counter, defaultdict, deque
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
from tools.inventory.corpus import Corpus, CorpusError


def tag_family(tag):
    """Split broad coverage tickets into mechanics a validation matrix can target."""
    patterns = (
        ("ability parameters", r"^Abilities/|^Unit_Abilities_Data/"),
        ("production limits and prerequisites", r"Build_Limit|Prerequisite|Initially_Locked"),
        ("station and mine upgrades", r"Upgrade|Next_Level_Base|Enable_Special_Weapon"),
        ("income streams", r"Income|Interval_In_Secs"),
        ("production and reinforcement", r"Tactical_Build|Production|Population|Reinforcement|Transport"),
        ("carrier spawning and team lifecycle", r"Spawn|Squadron|Team|Garrison"),
        ("weapon damage and armor", r"Damage|Armor|Health|Diminishing_Firepower"),
        ("projectile collision and guidance", r"Projectile|Collision|Shield_Penetration|Detonation"),
        ("weapon firing and hardpoints", r"Fire_|Weapon|Hardpoint|Muzzle"),
        ("target acquisition and orders", r"Target|Chase|Guard|Attack_Move|Formation"),
        ("shield and energy pools", r"Shield|Energy|Stun"),
        ("repairs", r"Repair"),
        ("locomotion and spatial placement", r"Speed|Thrust|Accel|Decel|Braking|Turn|Rate_Of|Bank|Layer|Footprint|Obstacle"),
        ("sensors and concealment", r"Reveal|Fog|Stealth|Cloak|Radar"),
        ("capture and construction", r"Capture|Under_Construction|Sell|Respawn|Child"),
        ("hazard interaction", r"Nebula|Asteroid"),
        ("identity and lifecycle", r"Hero|Victory|Death|Destroy|Behavior|SpaceBehavior"),
    )
    return next((title for title, pattern in patterns if re.search(pattern, tag, re.I)), "other runtime inputs")


def committed_display_ids(path):
    """The checked-in snapshot's mechanic id -> display id, retired mechanics included."""
    if not path.is_file():
        return {}
    try:
        snapshot = json.loads(path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        raise ValueError(f"{path.name} holds the display IDs to keep and is not valid JSON ({exc}); "
                         "after a merge conflict take either side of the file first, then regenerate") from exc
    return {**snapshot.get("retired_mechanics", {}),
            **{m["id"]: m["display_id"] for m in snapshot["mechanics"]}}


def stable_display_ids(mechanics, committed):
    """(display ids, retired ids): a known mechanic keeps its number, a new one is appended, none is reused."""
    current, retired, taken = {}, {}, set()
    # Two merged branches may each have appended the same number: the mechanic in use, then the first by id, keeps it.
    for key in sorted(committed, key=lambda k: (k not in mechanics, k)):
        if committed[key] not in taken:
            taken.add(committed[key])
            (current if key in mechanics else retired)[key] = committed[key]
    last = max((int(display_id[1:]) for display_id in taken), default=0)
    for number, key in enumerate(sorted(set(mechanics) - set(current)), last + 1):
        current[key] = f"M{number:03}"
    return current, retired
