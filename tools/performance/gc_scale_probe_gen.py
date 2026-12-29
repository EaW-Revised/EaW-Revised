"""Generate a synthetic galactic-conquest mod overlay at an arbitrary planet/faction scale (#4286).

The overlay is built only from the installed FoC XML: planets are renamed clones of the Equal Footing planets laid out
at the stock route-graph density, factions beyond the stock three are renamed clones of Empire and Rebel (same AI
player types, units shared through multi-value Affiliation), and the campaign hands every faction an even share of
the planets with the stock per-planet starting forces. Output is a loose-file mod root (Data/XML/*.xml), without a
MegaFiles.xml: a mod's own list replaces the game's and would unmount the expansion's archives (ML-09). It is derived
from retail data: keep it out of the repository and out of tickets.
"""
from __future__ import annotations

import json
import math
import random
import re
import sys
from pathlib import Path

TEMPLATE_CAMPAIGN = "Sandbox_Equal_Footing_Underworld"
ARCHETYPES = ("Empire", "Rebel")  # AI-controlled stock archetypes that get cloned


def extract_effective_xml(game_root: Path, destination: Path) -> Path:
    """Write the effective data/xml view of an installed FoC below destination and return its data/xml folder."""
    root = str(Path(__file__).resolve().parents[2])
    if root not in sys.path:
        sys.path.insert(0, root)
    from tools.inventory.corpus import Corpus  # noqa: PLC0415
    for source in Corpus(game_root).iter_sources("foc", ".xml", "effective"):
        if source.logical_path.startswith("data/xml/"):
            target = destination / source.logical_path
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(source.data)
    return destination / "data" / "xml"


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def block(text: str, tag: str, name: str) -> tuple[int, int]:
    match = re.search(r'<%s\s+Name="%s"\s*>.*?</%s>' % (tag, re.escape(name), tag), text, re.S | re.I)
    if not match:
        raise SystemExit(f"{tag} {name} not found in the stock XML")
    return match.span()


def split_names(value: str) -> list[str]:
    return [item.strip() for item in value.replace("\n", " ").split(",") if item.strip()]


class Stock:
    def __init__(self, xml_root: Path) -> None:
        self.root = xml_root
        self.campaigns = read(xml_root / "campaigns_underworld_gc.xml")
        self.planets = read(xml_root / "planets.xml")
        self.routes = read(xml_root / "traderoutes.xml")
        self.factions = read(xml_root / "factions.xml")
        self.expansion = read(xml_root / "expansion_factions.xml")
        span = block(self.campaigns, "Campaign", TEMPLATE_CAMPAIGN)
        self.campaign = self.campaigns[span[0]:span[1]]
        self.locations = split_names(re.search(r"<Locations>(.*?)</Locations>", self.campaign, re.S).group(1))
        self.positions: dict[str, tuple[float, float, float]] = {}
        self.planet_blocks: dict[str, str] = {}
        for match in re.finditer(r'<Planet\s+Name="(\w+)"\s*>.*?</Planet>', self.planets, re.S | re.I):
            self.planet_blocks[match.group(1)] = match.group(0)
            pos = re.search(r"<Galactic_Position>\s*([-\d.]+)\s*,\s*([-\d.]+)\s*,\s*([-\d.]+)", match.group(0))
            if pos:
                self.positions[match.group(1)] = tuple(float(v) for v in pos.groups())
        constants = read(xml_root / "gameconstants.xml")
        self.max_distance = float(re.search(r"<MaximumFleetMovementDistance>\s*([-\d.]+)", constants).group(1))
        self.forces = [(f, l, t) for f, l, t in re.findall(
            r"<Starting_Forces>\s*(\w+)\s*,\s*(\w+)\s*,\s*([\w\-]+)\s*</Starting_Forces>", self.campaign)]
        self.special = re.findall(
            r"<Special_Case_Production>\s*(\w+)\s*,\s*(\w+)\s*,\s*([\w\-]+)\s*</Special_Case_Production>", self.campaign)
        self.route_names = split_names(re.search(r"<Trade_Routes>(.*?)</Trade_Routes>", self.campaign, re.S).group(1))
        # Real planets of the template campaign: art-only objects have no Planet behaviour.
        self.template_planets = [l for l in self.locations if l in self.planet_blocks
                                 and re.search(r"<Behavior>[^<]*\bPLANET\b", self.planet_blocks[l])
                                 and l != "The_Maw"]
        # Per-archetype kit: ordered (stock planet -> unit types) in order of appearance.
        self.kits: dict[str, list[tuple[str, list[str]]]] = {}
        for faction, location, kind in self.forces:
            kit = self.kits.setdefault(faction, [])
            if not kit or kit[-1][0] != location:
                existing = [entry for entry in kit if entry[0] == location]
                if existing:
                    existing[0][1].append(kind)
                    continue
                kit.append((location, []))
            kit[-1][1].append(kind)
        self.route_templates = []
        for name in self.route_names:
            span = block(self.routes, "TradeRoute", name)
            self.route_templates.append(self.routes[span[0]:span[1]])


def graph_degree(points: list[tuple[float, float]], limit: float) -> float:
    total = 0
    for i, p in enumerate(points):
        for j, q in enumerate(points):
            if i != j and math.dist(p, q) <= limit:
                total += 1
    return total / len(points)


def scatter(count: int, area: float, aspect: float, minimum: float, rng: random.Random) -> list[tuple[float, float]]:
    height = math.sqrt(area / aspect)
    width = aspect * height
    points: list[tuple[float, float]] = []
    attempts = 0
    while len(points) < count:
        attempts += 1
        if attempts > count * 4000:
            raise ValueError("could not place the planets: separation too large for the area")
        candidate = (rng.uniform(-width / 2, width / 2), rng.uniform(-height / 2, height / 2))
        if all(math.dist(candidate, other) >= minimum for other in points):
            points.append(candidate)
    return points


def calibrate(stock: Stock, seed: int) -> tuple[float, float, float]:
    """Area per planet so a synthetic galaxy has the stock distance-graph degree at the movement limit."""
    real = [stock.positions[l][:2] for l in stock.template_planets]
    target = graph_degree(real, stock.max_distance)
    xs = [p[0] for p in real]
    ys = [p[1] for p in real]
    aspect = (max(xs) - min(xs)) / (max(ys) - min(ys))
    nearest = min(math.dist(p, q) for i, p in enumerate(real) for j, q in enumerate(real) if i != j)
    low, high = 1500.0, 20000.0
    for _ in range(14):
        middle = (low + high) / 2
        degrees = []
        for trial in range(6):
            rng = random.Random(seed * 1000 + trial)
            try:
                degrees.append(graph_degree(scatter(len(real), middle * len(real), aspect, nearest, rng), stock.max_distance))
            except ValueError:
                degrees.append(math.inf)  # too dense to place at this separation
        if sum(degrees) / len(degrees) > target:
            low = middle
        else:
            high = middle
    return (low + high) / 2, aspect, nearest


def components(count: int, edges: list[tuple[int, int]]) -> list[int]:
    parent = list(range(count))

    def find(x: int) -> int:
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x
    for a, b in edges:
        parent[find(a)] = find(b)
    return [find(i) for i in range(count)]


def build_routes(points: list[tuple[float, float]], limit: float, per_planet: float, rng: random.Random) -> list[tuple[int, int]]:
    count = len(points)
    near = [(i, j) for i in range(count) for j in range(i + 1, count) if math.dist(points[i], points[j]) <= limit]
    routes: list[tuple[int, int]] = []
    linked = set(near)
    # Bridge every distance-graph component to the rest with its shortest cross link, as the stock designers did.
    while True:
        comp = components(count, near + routes)
        if len(set(comp)) == 1:
            break
        best = min(((math.dist(points[i], points[j]), i, j) for i in range(count) for j in range(i + 1, count)
                    if comp[i] != comp[j]), key=lambda row: row[0])
        routes.append((best[1], best[2]))
        linked.add((best[1], best[2]))
    target = round(count * per_planet)
    candidates = [(i, j) for i in range(count) for j in range(i + 1, count)
                  if (i, j) not in linked and limit < math.dist(points[i], points[j]) <= limit * 1.4]
    rng.shuffle(candidates)
    for pair in candidates:
        if len(routes) >= target:
            break
        routes.append(pair)
    return routes


def territories(points: list[tuple[float, float]], factions: int) -> tuple[list[int], list[int]]:
    """Balanced contiguous-ish shares: farthest-point seeds, greedy nearest assignment with equal capacities."""
    count = len(points)
    seeds = [min(range(count), key=lambda i: (points[i][0] + points[i][1], i))]
    while len(seeds) < factions:
        seeds.append(max((i for i in range(count) if i not in seeds),
                         key=lambda i: (min(math.dist(points[i], points[s]) for s in seeds), -i)))
    capacity = [count // factions + (1 if f < count % factions else 0) for f in range(factions)]
    pairs = sorted(((math.dist(points[i], points[s]), i, f) for i in range(count) for f, s in enumerate(seeds)))
    owner = [-1] * count
    left = list(capacity)
    for _, i, f in pairs:
        if owner[i] < 0 and left[f] > 0:
            owner[i] = f
            left[f] -= 1
    return owner, seeds


def faction_roster(factions: int) -> list[tuple[str, str]]:
    """(name, archetype). Stock Empire, Rebel, Underworld (human) first, then alternating clones."""
    roster = [("Empire", "Empire"), ("Rebel", "Rebel"), ("Underworld", "Underworld")]
    index = {"Empire": 2, "Rebel": 2}
    kinds = ["Empire", "Rebel"]
    for n in range(factions - 3):
        kind = kinds[n % 2]
        roster.append((f"{kind}_{index[kind]}", kind))
        index[kind] += 1
    return roster[:factions]


def patch_affiliations(text: str, clones: dict[str, list[str]]) -> str:
    def repl(match: re.Match) -> str:
        names = split_names(match.group(2))
        extra = [c for n in list(names) for c in clones.get(n, []) if c not in names]
        if not extra:
            return match.group(0)
        return f"{match.group(1)}{', '.join(names + extra)}{match.group(3)}"
    return re.sub(r"(<Affiliation>)([^<]*)(</Affiliation>)", repl, text, flags=re.I)


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")


def generate(stock: Stock, out: Path, planets: int, factions: int, seed: int) -> dict:
    rng = random.Random(seed)
    area, aspect, nearest = calibrate(stock, seed)
    points = scatter(planets, area * planets, aspect, nearest, rng)
    roster = faction_roster(factions)
    route_pairs = build_routes(points, stock.max_distance, len(stock.route_names) / len(stock.template_planets), rng)
    names = [f"Synth_Planet_{index + 1:03d}" for index in range(planets)]
    owner, seeds = territories(points, factions)

    # --- planets.xml: stock plus synthetic clones of the template planets, new names and positions.
    synth_planets = []
    template_of = []
    for index, name in enumerate(names):
        template = stock.template_planets[index % len(stock.template_planets)]
        template_of.append(template)
        body = stock.planet_blocks[template]
        body = re.sub(r'(<Planet\s+Name=")\w+(")', rf"\g<1>{name}\g<2>", body, count=1, flags=re.I)
        x, y = points[index]
        body = re.sub(r"<Galactic_Position>[^<]*</Galactic_Position>",
                      f"<Galactic_Position>{x:.1f}, {y:.1f}, {stock.positions[template][2]:.1f}</Galactic_Position>",
                      body, count=1)
        synth_planets.append(body)
    planets_xml = stock.planets.replace("</Planets>", "\n\t<!-- synthetic scale-probe planets -->\n"
                                        + "\n\n".join(synth_planets) + "\n\n</Planets>")
    assert planets_xml != stock.planets

    # --- traderoutes.xml
    route_names = []
    route_xml = []
    for index, (a, b) in enumerate(route_pairs):
        name = f"Synth_Route_{index + 1:03d}"
        route_names.append(name)
        body = stock.route_templates[index % len(stock.route_templates)]
        body = re.sub(r'(<TradeRoute\s+Name=")\w+(")', rf"\g<1>{name}\g<2>", body, count=1)
        body = re.sub(r"<Point_A>[^<]*</Point_A>", f"<Point_A>{names[a]}</Point_A>", body)
        body = re.sub(r"<Point_B>[^<]*</Point_B>", f"<Point_B>{names[b]}</Point_B>", body)
        route_xml.append(body)
    routes_xml = stock.routes.replace("</TradeRoutes>", "\n".join(route_xml) + "\n</TradeRoutes>") \
        if "</TradeRoutes>" in stock.routes else None
    if routes_xml is None or routes_xml == stock.routes:
        raise SystemExit("traderoutes.xml has no </TradeRoutes> root to append to")

    # --- factions: clones of the stock Empire/Rebel blocks with a free-for-all enemy list.
    clones: dict[str, list[str]] = {a: [] for a in ARCHETYPES}
    for name, kind in roster[3:]:
        clones[kind].append(name)
    everyone = [name for name, _ in roster]
    stock_factions = stock.factions
    expansion = stock.expansion

    def patch_enemies(text: str, own: str) -> str:
        def repl(match: re.Match) -> str:
            existing = split_names(match.group(2))
            extra = [n for n in everyone if n != own and n not in existing]
            return match.group(1) + ", ".join(existing + extra) + match.group(3)
        return re.sub(r"(<Enemies>)([^<]*)(</Enemies>)", repl, text, flags=re.I)

    def patch_all_blocks(text: str) -> str:
        def repl(match: re.Match) -> str:
            return patch_enemies(match.group(0), match.group(1))
        return re.sub(r'<Faction\s+Name="(\w+)"\s*>.*?</Faction>', repl, text, flags=re.S | re.I)
    stock_factions = patch_all_blocks(stock_factions)
    expansion = patch_all_blocks(expansion)
    clone_blocks = []
    for name, kind in roster[3:]:
        span = block(stock.factions, "Faction", kind)
        body = stock.factions[span[0]:span[1]]
        body = re.sub(r'(<Faction\s+Name=")\w+(")', rf"\g<1>{name}\g<2>", body, count=1, flags=re.I)
        enemies = ", ".join(n for n in everyone if n != name) + ", Pirates, Hostile, Sarlacc, Hutts"
        body = re.sub(r"<Enemies>[^<]*</Enemies>", f"<Enemies>{enemies}</Enemies>", body, flags=re.I)
        primary = next(n for n, k in roster if k != kind and n != name)
        body = re.sub(r"<Primary_Enemy>[^<]*</Primary_Enemy>", f"<Primary_Enemy> {primary} </Primary_Enemy>", body, flags=re.I)
        clone_blocks.append(body)
    if "</Factions>" not in expansion:
        raise SystemExit("expansion_factions.xml has no </Factions> root")
    expansion = expansion.replace("</Factions>", "\n".join(clone_blocks) + "\n</Factions>")

    # --- campaign
    def stock_tag(tag: str, faction: str) -> list[str]:
        return re.findall(r"<%s>\s*%s\s*,[^<]*</%s>" % (tag, faction, tag), stock.campaign)
    lines = [f'\t<Campaign Name="Synth_{planets}_{factions}">', "",
             "\t\t<Campaign_Set> Sandbox_Equal_Footing </Campaign_Set>", "\t\t<Sort_Order>99</Sort_Order>",
             "\t\t<Text_ID> TEXT_CAMPAIGN_SINGLE_56 </Text_ID>",
             "\t\t<Description_Text> TEXT_CAMPAIGN_SINGLE_DESCRIPTION_56 </Description_Text>",
             f"\t\t<Camera_Shift_X> 0.0 </Camera_Shift_X>", "\t\t<Camera_Shift_Y> 0.0 </Camera_Shift_Y>",
             f"\t\t<Camera_Distance> {1200.0 * math.sqrt(planets / len(stock.template_planets)):.1f} </Camera_Distance>"]
    lines.append("\t\t<Locations>\n\t\t\t\tGalaxy_Core_Art_Model,\n\t\t\t\t" + ",\n\t\t\t\t".join(names) + "\n\t\t</Locations>")
    lines.append("\t\t<Trade_Routes>\n\t\t\t\t" + ",\n\t\t\t\t".join(route_names) + "\n\t\t</Trade_Routes>")
    homes = {}
    for f, (name, kind) in enumerate(roster):
        mine = [i for i in range(planets) if owner[i] == f]
        centre = min(mine, key=lambda i: math.dist(points[i], points[seeds[f]]))
        homes[name] = names[centre]
        lines.append(f"\t\t<Home_Location> {name}, {names[centre]} </Home_Location>")
    lines.append("\t\t<Starting_Active_Player> Underworld </Starting_Active_Player>")
    for tag in ("Rebel_Story_Name", "Empire_Story_Name", "Underworld_Story_Name"):
        story = re.search(r"<%s>[^<]*</%s>" % (tag, tag), stock.campaign)
        if story:
            lines.append("\t\t" + story.group(0))
    lines.append("\t\t<AI_Player_Control> Empire, BasicEmpire </AI_Player_Control>")
    lines.append("\t\t<AI_Player_Control> Rebel, BasicRebel </AI_Player_Control>")
    lines.append("\t\t<AI_Player_Control> Pirates, None </AI_Player_Control>")
    for name, kind in roster[3:]:
        lines.append(f"\t\t<AI_Player_Control> {name}, {'BasicEmpire' if kind == 'Empire' else 'BasicRebel'} </AI_Player_Control>")
    for name, kind in roster:
        lines.append(f"\t\t<Markup_Filename> {name}, DefaultGalacticHints </Markup_Filename>")
    lines.append("\t\t<Markup_Filename> Pirates, DefaultGalacticHints </Markup_Filename>")
    lines += ["\t\t<Supports_Custom_Settings>True</Supports_Custom_Settings>", "\t\t<Show_Completed_Tab>True</Show_Completed_Tab>",
              "\t\t<Human_Victory_Conditions>\n\t\t\t\tGalactic_All_Planets_Controlled\n\t\t</Human_Victory_Conditions>",
              "\t\t<AI_Victory_Conditions>\n\t\t\t\tGalactic_All_Planets_Controlled\n\t\t</AI_Victory_Conditions>"]
    for name, kind in roster:
        for tag in ("Starting_Credits", "Starting_Tech_Level", "Max_Tech_Level"):
            for value in stock_tag(tag, kind):
                lines.append("\t\t" + re.sub(r"(<%s>\s*)%s" % (tag, kind), rf"\g<1>{name}", value))
    # Starting forces: each planet gets the next stock kit of its owner's archetype.
    cursor = {name: 0 for name, _ in roster}
    kit_planet: dict[int, str] = {}
    for index in range(planets):
        name, kind = roster[owner[index]]
        kit = stock.kits[kind]
        template_name, types = kit[cursor[name] % len(kit)]
        cursor[name] += 1
        kit_planet[index] = template_name
        for kind_name in types:
            lines.append(f"\t\t<Starting_Forces> {name}, {names[index]}, {kind_name} </Starting_Forces>")
    # Planet-specific special production follows the template of each synthetic planet.
    for index in range(planets):
        for faction, location, structure in stock.special:
            if location != template_of[index]:
                continue
            for name, kind in roster:
                if kind == faction:
                    lines.append(f"\t\t<Special_Case_Production> {name}, {names[index]}, {structure} </Special_Case_Production>")
    lines.append("\t</Campaign>")
    campaign_xml = "\n".join(lines)
    campaigns_xml = stock.campaigns
    end = campaigns_xml.rindex("</Campaigns>") if "</Campaigns>" in campaigns_xml else None
    if end is None:
        raise SystemExit("campaigns_underworld_gc.xml has no </Campaigns> root")
    campaigns_xml = campaigns_xml[:end] + "\n" + campaign_xml + "\n" + campaigns_xml[end:]

    # --- Affiliation patches over every stock XML that names an archetype.
    data = out / "Data"
    xml_out = data / "XML"
    written = {"planets.xml": planets_xml, "traderoutes.xml": routes_xml,
               "campaigns_underworld_gc.xml": campaigns_xml, "factions.xml": stock_factions,
               "expansion_factions.xml": expansion}
    patched = 0
    for source in sorted(stock.root.rglob("*.xml")):
        relative = source.relative_to(stock.root)
        key = relative.as_posix().lower()
        if key in written:
            text = written[key]
        else:
            original = read(source)
            if "affiliation" not in original.lower():
                continue
            text = original
        text2 = patch_affiliations(text, clones)
        if key in written:
            written[key] = text2
        elif text2 != text:
            written[key] = text2
            patched += 1
    for key, text in written.items():
        write(xml_out / key, text)
    real = [points[i] for i in range(planets)]
    stats = {
        "planets": planets, "factions": factions, "seed": seed,
        "campaign": f"Synth_{planets}_{factions}", "routes": len(route_names),
        "roster": roster, "homes": homes,
        "owned_planets": {name: sum(1 for i in range(planets) if owner[i] == f) for f, (name, _) in enumerate(roster)},
        "distance_degree_at_limit": round(graph_degree(real, stock.max_distance), 3),
        "stock_distance_degree_at_limit": round(graph_degree([stock.positions[l][:2] for l in stock.template_planets],
                                                             stock.max_distance), 3),
        "area_per_planet": round(area, 1), "max_distance": stock.max_distance,
        "affiliation_files_patched": patched,
        "extent": [round(min(p[0] for p in real), 1), round(max(p[0] for p in real), 1),
                   round(min(p[1] for p in real), 1), round(max(p[1] for p in real), 1)],
    }
    write(out / "scale-probe.json", json.dumps(stats, indent=1))
    return stats
