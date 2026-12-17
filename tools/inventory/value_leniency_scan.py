#!/usr/bin/env python3
"""Value-leniency scan (#8608): which authored XML values would a strict reader refuse or mis-read?

Classifies every leaf XML value under the given layers by the engine tag table's value type
(docs/tag-coverage/engine-tags.json): empty, whitespace-only, `TBD`, non-numeric text, number then text, comma
lists, out-of-Q24-range, fractions in integer tags, negatives in unsigned tags, boolean spellings, vector
shapes and list punctuation. The original reads all of these leniently (docs/unit-data.md, "Value rules"), so the
counts say where a reader that is stricter than the original would change what a mod loads as.

A layer is a mod root (its `Data/` folder: loose XML first, then every non-`*Disabled*` MEG) or a plain folder of
XML files (for example an unpacked stock tree). Layer roots come from the command line; nothing here knows
where a game or workshop folder lives and no mod text is written to the output (counts and `file:line`
examples with at most 40 value characters).

Usage: value_leniency_scan.py --layer LABEL=DIR [--layer LABEL=DIR ...] --out scan.json [--engine-tags FILE]
"""

from __future__ import annotations

import argparse
import collections
import json
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO))
from tools.megx import read_index  # noqa: E402

DEFAULT_ENGINE_TAGS = REPO / "docs/tag-coverage/engine-tags.json"
TYPES: dict[str, set[str]] = {}


def load_engine_tags(path: Path) -> None:
    """Fill TYPES (lower-case tag -> the value types the engine table gives it)."""
    TYPES.clear()
    for row in json.loads(path.read_text(encoding="utf-8"))["rows"]:
        TYPES.setdefault(row["tag"].lower(), set()).add(row["value_type"])


FLOAT = {'float', 'double', 'unit float', 'unit double'}
SINT = {'signed integer', 'signed 8-bit integer'}
UINT = {'unsigned integer', 'unsigned 8-bit integer', 'unsigned 8-bit percentage', 'unsigned integer percentage',
        'unsigned 32-bit integer'}
BOOL = {'boolean', 'boolean bit'}
VEC = {'2D vector': 2, '3D vector': 3, '4D vector': 4, 'RGBA colour': 4}
SEQ = {'string sequence', 'object reference sequence', 'float sequence', 'integer sequence', 'enum sequence',
       'hardpoint string sequence array'}
ENUM = {'enum conversion', '64-bit enum conversion', 'enum reference'}
NAMEREF = {'object reference', 'string', 'faction reference', 'sound event reference', 'speech event reference',
           'music event reference'}

TOK = re.compile(r'<!--.*?-->|<!\[CDATA\[(.*?)\]\]>|<\?.*?\?>|<!DOCTYPE[^>]*>|</\s*([^\s>]+)\s*>|<\s*([^\s/>!?]+)((?:[^>"\']|"[^"]*"|\'[^\']*\')*?)(/?)>|([^<]+)', re.S)

NUM = re.compile(r'^[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?$')
NUMPREFIX = re.compile(r'^\s*[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?')


def leaves(text):
    """yield (path_tuple, tag, value_text, line) for leaf elements; path excludes the leaf."""
    text = re.sub(r'<!--.*?-->', lambda m: chr(10) * m.group(0).count(chr(10)), text, flags=re.S)
    text = re.sub(r'<!\[CDATA\[(.*?)\]\]>', lambda m: m.group(1).replace('<', '&lt;'), text, flags=re.S)
    stack = []
    parts = text.split('<')
    line = 1 + parts[0].count(chr(10))
    for p in parts[1:]:
        i = p.find('>')
        if i < 0:
            line += p.count(chr(10))
            continue
        head, tail = p[:i], p[i + 1:]
        if head[:1] in '?!':
            pass
        elif head[:1] == '/':
            name = head[1:].strip()
            while stack and stack[-1][0].lower() != name.lower():
                stack.pop()
            if stack:
                nm, haschild, parts_, ln = stack.pop()
                if not haschild:
                    yield tuple(x[0] for x in stack), nm, ''.join(parts_), ln
        else:
            selfclose = head.endswith('/')
            name = head.rstrip('/').split(None, 1)[0] if head.strip('/ ') else ''
            if name:
                if stack:
                    stack[-1][1] = True
                if selfclose:
                    yield tuple(x[0] for x in stack), name, '', line
                else:
                    stack.append([name, False, [], line])
        if stack and tail:
            stack[-1][2].append(tail)
        line += p.count(chr(10))


def num_class(v, kind):
    t = v.strip()
    if v == '':
        return 'empty'
    if t == '':
        return 'whitespace-only'
    if t == 'TBD':
        return 'TBD'
    if NUM.match(t) or (len(t) > 1 and t[-1] in 'fF' and NUM.match(t[:-1])):
        body = t[:-1] if t[-1] in 'fF' else t
        try:
            val = float(body)
        except ValueError:
            return 'plain'
        if abs(val) >= 2 ** 39:
            return 'out-of-Q24-range'
        if kind in ('sint', 'uint') and (('.' in body and float(body) != int(float(body))) or 'e' in body.lower()):
            if val != int(val):
                return 'fraction-in-integer-tag'
        if kind == 'uint' and val < 0:
            return 'negative-in-unsigned-tag'
        if t[-1] in 'fF':
            return 'plain-f-suffix'
        return 'plain'
    m = NUMPREFIX.match(t)
    if m:
        rest = t[m.end():]
        if rest[:1] in 'fF' and rest[1:].strip() == '':
            return 'plain-f-suffix'
        r = rest.strip()
        if r.startswith(','):
            return 'trailing-comma-or-comma-list'
        if r.startswith(';'):
            return 'trailing-semicolon'
        if re.match(r'^[+-]?\d', r):
            return 'two-numbers-space-separated'
        if r.startswith('%'):
            return 'trailing-percent'
        return 'number-then-text'
    if re.match(r'^0[xX][0-9a-fA-F]+$', t):
        return 'hex'
    if t.lower() in ('inf', 'nan', '-inf', '+inf', 'infinity'):
        return 'inf-nan-word'
    if t.lower() == 'tbd':
        return 'tbd-wrong-case'
    return 'non-numeric-text'


def bool_class(v):
    t = v.strip()
    if v == '':
        return 'empty'
    if t == '':
        return 'whitespace-only'
    if t == 'TBD':
        return 'TBD'
    tl = t.lower()
    if tl in ('yes', 'no', 'true', 'false', '1', '0'):
        return 'canonical' if t in ('Yes', 'No', 'True', 'False', 'yes', 'no', 'true', 'false', '1', '0') else 'canonical-other-case'
    if tl in ('y', 'n', 't', 'f'):
        return 'single-letter'
    return 'other:' + t[:20]


def vec_class(v, n, colour):
    t = v.strip()
    if v == '':
        return 'empty'
    if t == '':
        return 'whitespace-only'
    if t == 'TBD':
        return 'TBD'
    sep = []
    if ';' in t: sep.append('semicolon')
    toks = [x for x in re.split(r'[,\s;]+', t) if x != '']
    trailing = bool(re.search(r'[,;]\s*$', t))
    bad = [x for x in toks if not NUM.match(x.rstrip('fF') if len(x) > 1 else x)]
    if bad:
        return 'component-not-a-number'
    if len(toks) != n:
        return ('too-few-components' if len(toks) < n else 'too-many-components')
    if trailing:
        return 'trailing-comma'
    if sep:
        return 'semicolon-separator'
    if colour:
        vals = [float(x.rstrip('fF')) for x in toks]
        if any(x < 0 or x > 255 for x in vals):
            return 'colour-component-out-of-0-255'
        if any(x != int(x) for x in vals):
            return 'colour-component-fractional'
    return 'ok'


def seq_class(v):
    t = v.strip()
    if v == '':
        return 'empty'
    if t == '':
        return 'whitespace-only'
    if t == 'TBD':
        return 'TBD'
    cls = []
    if ';' in t: cls.append('semicolon')
    if re.search(r'[,;]\s*$', t): cls.append('trailing-separator')
    if re.search(r',\s*,', t): cls.append('empty-entry')
    return '+'.join(cls) or 'ok'


def classify(tag, value):
    ty = TYPES.get(tag.lower())
    if not ty:
        return None, None
    out = []
    for t in sorted(ty):
        if t in FLOAT: out.append((t, num_class(value, 'float')))
        elif t in SINT: out.append((t, num_class(value, 'sint')))
        elif t in UINT: out.append((t, num_class(value, 'uint')))
        elif t in BOOL: out.append((t, bool_class(value)))
        elif t in VEC: out.append((t, vec_class(value, VEC[t], t == 'RGBA colour')))
        elif t in SEQ: out.append((t, seq_class(value)))
        elif t in ENUM:
            tt = value.strip()
            out.append((t, 'empty' if value == '' else 'whitespace-only' if tt == '' else 'TBD' if tt == 'TBD' else
                        'trailing-sep' if re.search(r'[,;]\s*$', tt) else 'ok'))
        elif t in NAMEREF:
            tt = value.strip()
            out.append((t, 'empty' if value == '' else 'whitespace-only' if tt == '' else 'TBD' if tt == 'TBD' else
                        'trailing-sep' if re.search(r'[,;]\s*$', tt) else 'ok'))
    return ty, out


def mod_sources(root):
    data = root / 'Data'
    seen = {}
    if data.is_dir():
        for p in data.rglob('*'):
            if p.suffix.lower() == '.xml' and p.is_file():
                seen[str(p.relative_to(data)).replace('\\', '/').lower()] = ('loose', p, None)
    for meg in sorted(data.rglob('*.meg')) if data.is_dir() else []:
        if 'disabled' in meg.name.lower():
            continue
        try:
            for e in read_index(meg):
                n = e.name.replace('\\', '/').lower()
                if n.endswith('.xml') and n not in seen:
                    seen[n] = ('meg:' + meg.name, meg, e)
        except Exception as ex:  # noqa
            print('meg fail', meg, ex, file=sys.stderr)
    return seen


def read(src):
    kind, p, e = src
    if e is None:
        b = p.read_bytes()
    else:
        with open(p, 'rb') as f:
            f.seek(e.offset)
            b = f.read(e.size)
    for enc in ('utf-8-sig', 'utf-16', 'latin-1'):
        try:
            return b.decode(enc)
        except Exception:
            pass
    return b.decode('latin-1')


def scan(label, sources, agg, examples, totals):
    for name, src in sources.items():
        try:
            text = read(src)
        except Exception as ex:
            print('read fail', name, ex, file=sys.stderr)
            continue
        for path, tag, value, line in leaves(text):
            ty, res = classify(tag, value)
            if res is None:
                continue
            totals[label] += 1
            for t, c in res:
                if c in ('ok', 'canonical', 'plain'):
                    continue
                key = (label, t, tag, c)
                agg[key] += 1
                ex = examples[key]
                if len(ex) < 3:
                    ex.append(f"{name}:{line} <{'/'.join(path[-2:])}/{tag}>{value.strip()[:40]!r}")


def layer_sources(root: Path) -> dict:
    """The XML sources of one layer: a mod root's Data folder, else every XML file under the folder."""
    if (root / "Data").is_dir():
        return mod_sources(root)
    return {
        str(p.relative_to(root)).replace("\\", "/").lower(): ("loose", p, None)
        for p in root.rglob("*.xml") if p.is_file()
    }


def run(layers: dict[str, Path], engine_tags: Path = DEFAULT_ENGINE_TAGS) -> dict:
    load_engine_tags(engine_tags)
    agg: collections.Counter = collections.Counter()
    examples: dict = collections.defaultdict(list)
    totals: collections.Counter = collections.Counter()
    for label, root in layers.items():
        sources = layer_sources(root)
        print(label, len(sources), "xml files", file=sys.stderr)
        scan(label, sources, agg, examples, totals)
    return {"totals": dict(totals), "rows": [
        {"mod": k[0], "type": k[1], "tag": k[2], "class": k[3], "count": v, "examples": examples[k]}
        for k, v in sorted(agg.items())]}


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--layer", action="append", default=[], metavar="LABEL=DIR", help="a layer to scan (repeatable)")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--engine-tags", type=Path, default=DEFAULT_ENGINE_TAGS)
    args = parser.parse_args(argv)
    layers = {}
    for item in args.layer:
        label, sep, directory = item.partition("=")
        if not sep or not label or not directory:
            parser.error(f"--layer needs LABEL=DIR, got {item!r}")
        layers[label] = Path(directory)
    if not layers:
        parser.error("at least one --layer is required")
    result = run(layers, args.engine_tags)
    args.out.write_text(json.dumps(result, indent=1) + chr(10), encoding="utf-8")
    print("rows", len(result["rows"]), result["totals"], file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
