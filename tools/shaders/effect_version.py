"""The content fingerprint of a compiled effect file, the same value the game computes (eawr::assets::effect_version).

    python tools/shaders/effect_version.py <file.fxo or file.fx> [...]

prints one line per file: effect name, content fingerprint, texture filter fingerprint, drawing settings.  A new line of
src/scene/checked_effects.inc is made from it (docs/behaviour/checked-effects.md says how a version is checked first).

The fingerprint covers what the file draws with its first technique: the passes, their states, both programs with their
constants, and the parameters and samplers these read.  It leaves out everything that does not change the picture: comments,
debug names, the compiler's name, the order of the entries, techniques that are not drawn and parameters nobody reads.  The
texture filter is a second value of its own.  A file this reader does not fully understand has no fingerprint.

Only numbers leave this module; effect files are read from the player's own installation and nothing of them is stored.
"""

from __future__ import annotations

import hashlib
from pathlib import Path
import struct
import sys
from typing import Dict, List, Optional, Tuple

DOMAIN = b"eawr-effect-version/2"
FILTER_DOMAIN = b"eawr-effect-filter/1"
SOURCE_DOMAIN = b"eawr-effect-source/1"
EDITOR_TECHNIQUE = "max_viewport"
ABSENT = 0xFFFFFFFF
COMMENT, END, DEFINE_FLOAT = 0xFFFE, 0x0000FFFF, 81
VERTEX_SHADER, PIXEL_SHADER, TEXTURE = 146, 147, 164
FILTER_STATES = frozenset((169, 170, 171, 172, 174))  # mag, min and mip filter, level bias, anisotropy
DEPTH_WRITE, ALPHA_TEST, SOURCE, TARGET, CULLING, ALPHA_LIMIT, ALPHA_COMPARE, BLENDING = 3, 4, 6, 7, 8, 10, 11, 13
PHASES = {"terrainmesh": "terrain_mesh", "transparent": "see_through", "heat": "heat"}
OTHER_PHASES = ("fissure", "occluded", "shadow", "water")  # none of our own shaders is drawn there
KIND_TEXT, TEXTURES, SAMPLERS = 4, range(5, 10), range(10, 15)
ENGINE_NOTES = "_ALAMO_"  # parameters no program reads: the engine asks the file for them by name
CARD_NOTES = ("VENDOR_FILTER_0", "WaterLOD", "SWVP")  # a technique with one of these is not drawn on every computer
MAX_FILE = 4 * 1024 * 1024  # our own limit; the largest known file has 60 KB
NULL, NUMBER, REFERENCE, PROGRAM, EXPRESSION = range(5)


class EffectError(ValueError):
    """The file is not one this reader fully understands: it has no fingerprint."""


def _need(condition: bool, message: str) -> None:
    if not condition:
        raise EffectError(message)


class Out:
    """The canonical byte stream: little-endian words, and texts and blobs behind their length."""

    def __init__(self) -> None:
        self.data = bytearray()

    def word(self, *values: int) -> None:
        for value in values:
            self.data += struct.pack("<I", value)

    def blob(self, value: bytes) -> None:
        self.word(len(value))
        self.data += value

    def digest(self) -> str:
        return hashlib.sha256(bytes(self.data)).hexdigest()[:16]


class Type:
    def __init__(self, effect: "Effect", at: int) -> None:
        self.kind, self.category = effect.pool(at), effect.pool(at + 4)
        self.name, self.semantic = effect.text(effect.pool(at + 8)), effect.text(effect.pool(at + 12))
        self.elements = effect.pool(at + 16)
        self.rows = self.columns = 0
        _need(self.category in (0, 1, 2, 4, 5), "type of an unknown class")
        if self.category <= 2:
            _need(1 <= self.kind <= 3, "numeric type of an unknown kind")
            first, second = effect.pool(at + 20), effect.pool(at + 24)
            self.rows, self.columns = (first, second) if self.category == 2 else (second, first)

    def shape(self) -> Tuple[int, ...]:
        return self.kind, self.category, self.elements, self.rows, self.columns


class Value:
    """A typed value and what fills it: nothing but its bytes, a named parameter, or a stored payload."""

    def __init__(self, effect: "Effect", type_at: int, at: int) -> None:
        self.type, self.at = Type(effect, type_at), at
        self.reference: Optional[str] = None
        self.payload: Optional[bytes] = None
        self.samplers: List[List["State"]] = []
        if self.type.category == 4 and self.type.kind in SAMPLERS:
            for _ in range(max(1, self.type.elements)):
                count = effect.pool(at)
                at += 4
                self.samplers.append([State(effect, *(effect.pool(at + 16 * i + 4 * j) for j in range(4)))
                                      for i in range(count)])
                at += 16 * count

    def number(self, effect: "Effect") -> bytes:
        _need(self.type.category <= 2 and self.reference is None and self.payload is None, "value is not a plain number")
        size = max(1, self.type.elements) * self.type.rows * self.type.columns * 4
        _need(8 + self.at + size <= len(effect.data), "value outside the file")
        return effect.data[8 + self.at:8 + self.at + size]


class State:
    def __init__(self, effect: "Effect", identifier: int, selector: int, type_at: int, value_at: int) -> None:
        self.identifier, self.selector = identifier, selector
        self.value = Value(effect, type_at, value_at)


class Pass:
    def __init__(self, notes: List[Value], states: List[State]) -> None:
        self.notes, self.states = notes, states


class Technique:
    def __init__(self, name: str, notes: List[Value], passes: List[Pass]) -> None:
        self.name, self.notes, self.passes = name, notes, passes


class Effect:
    """The container of a compiled effect: parameters, techniques, stored objects."""

    def __init__(self, data: bytes) -> None:
        self.data, self.cursor = data, 8
        _need(len(data) >= 8 and len(data) % 4 == 0 and self.raw(0) == 0xFEFF0901, "not a compiled effect")
        self.cursor = 8 + self.raw(4)
        parameters, techniques, _unused, _objects = (self.take() for _ in range(4))
        self.parameters: List[Value] = []
        for _ in range(parameters):
            type_at, value_at, _flags, notes = (self.take() for _ in range(4))
            self.annotations(notes)
            self.parameters.append(Value(self, type_at, value_at))
        self.techniques: List[Technique] = []
        for _ in range(techniques):
            name, notes, passes = self.text(self.take()), self.take(), self.take()
            technique = Technique(name, self.annotations(notes), [])
            for _ in range(passes):
                _name, pass_notes, states = self.take(), self.take(), self.take()
                read_notes = self.annotations(pass_notes)
                technique.passes.append(Pass(read_notes, [State(self, *(self.take() for _ in range(4))) for _ in range(states)]))
            self.techniques.append(technique)
        blobs, initializers = self.take(), self.take()
        self.objects: Dict[int, bytes] = {}
        for _ in range(blobs):
            slot, size = self.take(), self.take()
            self.objects[slot] = self.payload(size)
        for _ in range(initializers):
            path = [self.take() for _ in range(4)]
            kind, size = self.take(), self.take()
            self.initialize(path, kind, self.payload(size))
        self.by_name = {value.type.name: value for value in self.parameters}

    def raw(self, at: int) -> int:
        _need(0 <= at and at + 4 <= len(self.data), "word outside the file")
        return struct.unpack_from("<I", self.data, at)[0]

    def pool(self, at: int) -> int:
        return self.raw(8 + at)

    def take(self) -> int:
        self.cursor += 4
        return self.raw(self.cursor - 4)

    def payload(self, size: int) -> bytes:
        start, self.cursor = self.cursor, self.cursor + (size + 3) // 4 * 4
        _need(self.cursor <= len(self.data), "payload outside the file")
        return self.data[start:start + size]

    def text(self, at: int) -> str:
        if at == 0:
            return ""
        size = self.pool(at)
        _need(8 + at + 4 + size <= len(self.data), "text outside the file")
        return self.data[8 + at + 4:8 + at + 4 + size].rstrip(b"\0").decode("latin-1")

    def annotations(self, count: int) -> List[Value]:
        return [Value(self, *(self.take() for _ in range(2))) for _ in range(count)]

    def initialize(self, path: List[int], kind: int, bytes_: bytes) -> None:
        try:
            if path[0] != ABSENT:
                value = self.techniques[path[0]].passes[path[1]].states[path[3]].value
            else:
                value = self.parameters[path[1]].samplers[path[2]][path[3]].value
        except IndexError:
            raise EffectError("stored value of an unknown place") from None
        if kind == 1:
            value.reference = bytes_.rstrip(b"\0").decode("latin-1")
        else:
            _need(kind == 0, "stored value of an unknown kind")
            value.payload = bytes_


def _blocks(code: bytes, at: int) -> Tuple[Dict[bytes, bytes], int]:
    """The leading comment blocks of an expression: tag -> bytes, and where they end."""
    blocks: Dict[bytes, bytes] = {}
    while at + 8 <= len(code):
        token = struct.unpack_from("<I", code, at)[0]
        if token == END or token & 0xFFFF != COMMENT:
            break
        size = (token >> 16 & 0x7FFF) * 4
        tag = code[at + 4:at + 8]
        _need(tag not in blocks and at + 4 + size <= len(code), "damaged comment block")
        blocks[tag] = code[at + 4:at + 4 + size]
        at += 4 + size
    return blocks, at


def _constants(table: Optional[bytes]) -> List[Tuple[int, int, int, Tuple[int, ...], str, bytes]]:
    """Rows of a constant table: set, first register, registers, type, name, default registers."""
    if table is None:
        return []
    base = table[4:]
    count, rows = struct.unpack_from("<2I", base, 12)
    result = []
    for index in range(count):
        name, kind, first, size, _reserved, type_at, default = struct.unpack_from("<IHHHHII", base, rows + 20 * index)
        shape = struct.unpack_from("<5H", base, type_at)
        _need(struct.unpack_from("<H", base, type_at + 10)[0] == 0, "constant of a structure type")
        words = b"" if default == 0 else base[default:default + size * (4 if kind == 0 else 16)]
        result.append((kind, first, size, shape, base[name:base.index(b"\0", name)].decode("latin-1"), words))
    return sorted(result)


class Fingerprint:
    def __init__(self, effect: Effect, technique: Technique) -> None:
        self.effect, self.out, self.filter = effect, Out(), Out()
        self.read: Dict[str, Value] = {}
        self.out.blob(DOMAIN)
        self.filter.blob(FILTER_DOMAIN)
        self.name(technique.name)
        self.notes(technique.notes)
        self.out.word(len(technique.passes))
        for number, item in enumerate(technique.passes):
            self.notes(item.notes)
            self.states(item.states, number)
        self.parameters()
        # What the engine itself reads from the file, for example the layout of a skinned mesh's vertices.
        self.notes([value for value in effect.parameters if value.type.name.upper().startswith(ENGINE_NOTES)])

    def name(self, text: str) -> None:
        self.out.blob(text.encode("latin-1"))

    def notes(self, notes: List[Value]) -> None:
        self.out.word(len(notes))
        for note in sorted(notes, key=lambda value: value.type.name):
            self.name(note.type.name)
            self.out.word(note.type.kind)
            if note.type.category <= 2:
                self.out.blob(note.number(self.effect))
            else:
                _need(note.type.kind == KIND_TEXT and note.type.elements == 0, "annotation of an unknown kind")
                self.out.blob(self.stored(note))

    def stored(self, value: Value) -> bytes:
        return self.effect.objects.get(self.effect.pool(value.at), b"")

    def states(self, states: List[State], place: int) -> None:
        kept = []
        for wanted, out in ((False, self.out), (True, self.filter)):
            kept = sorted((s for s in states if (s.identifier in FILTER_STATES) == wanted),
                          key=lambda s: (s.identifier, s.selector))
            _need(len({(s.identifier, s.selector) for s in kept}) == len(kept), "a state is set twice")
            if wanted:
                out.word(place)
            out.word(len(kept))
            for state in kept:
                out.word(state.identifier, state.selector)
                self.state(state, out)

    def state(self, state: State, out: Out) -> None:
        value = state.value
        if state.identifier in (VERTEX_SHADER, PIXEL_SHADER):
            code = b""
            if value.payload is not None:
                code = value.payload
                _need(code[2:4] in (b"\xfe\xff", b"\xff\xff"), "a program chosen by an expression")
            elif value.reference is not None:
                source = self.effect.by_name.get(value.reference)
                _need(source is not None, "a program nobody declares")
                code = self.effect.objects.get(self.effect.pool(source.at), b"")
            else:
                code = self.effect.objects.get(self.effect.pool(value.at), b"")
            if code in (b"", bytes(4)):
                out.word(NULL)
                return
            out.word(PROGRAM)
            self.program(code)
        elif value.reference is not None:
            out.word(REFERENCE)
            out.blob(value.reference.encode("latin-1"))
            _need(self.use(value.reference), "a state that names nothing")
        elif value.payload is not None:
            out.word(EXPRESSION)
            _need(out is self.out, "a texture filter chosen by an expression")
            self.expression(value.payload)
        else:
            out.word(NUMBER, *value.type.shape())
            out.blob(value.number(self.effect))

    def use(self, name: str) -> bool:
        value = self.effect.by_name.get(name)
        if value is None:
            return False
        self.read[name] = value
        return True

    def constants(self, table: Optional[bytes]) -> None:
        rows = _constants(table)
        self.out.word(len(rows))
        for kind, first, size, shape, name, default in rows:
            self.out.word(kind, first, size, *shape)
            self.name(name)
            # A register no parameter fills keeps the value the compiler stored for it.
            self.out.blob(b"" if self.use(name) else default)

    def expression(self, code: bytes) -> None:
        blocks, _end = _blocks(code, 4)
        _need(set(blocks) <= {b"CTAB", b"PRSI", b"CLIT", b"FXLC"} and b"FXLC" in blocks, "an expression of an unknown form")
        self.out.word(struct.unpack_from("<I", code)[0])
        for tag in (b"CLIT", b"FXLC", b"PRSI"):
            self.out.blob(blocks.get(tag, b""))
        self.constants(blocks.get(b"CTAB"))

    def program(self, code: bytes) -> None:
        words = struct.unpack("<%dI" % (len(code) // 4), code)
        _need(words[0] >> 16 in (0xFFFE, 0xFFFF), "not a program")
        major, kept, at = words[0] >> 8 & 255, [words[0]], 1
        blocks: Dict[bytes, bytes] = {}
        while at < len(words) and words[at] != END:
            opcode = words[at] & 0xFFFF
            if opcode == COMMENT:
                size = words[at] >> 16 & 0x7FFF
                tag = code[(at + 1) * 4:(at + 2) * 4]
                if tag in (b"CTAB", b"PRES"):
                    _need(tag not in blocks, "a program with two tables")
                    blocks[tag] = code[(at + 1) * 4:(at + 1 + size) * 4]
                at += 1 + size
                continue
            operands = 0
            if opcode == DEFINE_FLOAT:
                operands = 5
            elif major >= 2:
                operands = words[at] >> 24 & 15
            else:
                while at + 1 + operands < len(words) and words[at + 1 + operands] >> 31:
                    operands += 1
            kept += words[at:at + 1 + operands]
            at += 1 + operands
        _need(at < len(words), "a program without an end")
        self.out.blob(struct.pack("<%dI" % len(kept), *kept))
        self.constants(blocks.get(b"CTAB"))
        before = blocks.get(b"PRES", b"PRES")[4:]
        # The compiler also writes the table with no arithmetic in it.
        self.out.word(1 if len(before) > 4 else 0)
        if len(before) > 4:
            self.expression(before)

    def parameters(self) -> None:
        done: List[str] = []
        while len(done) < len(self.read):  # a sampler names the texture it reads
            name = min(set(self.read) - set(done))
            done.append(name)
            for element in self.read[name].samplers:
                for state in element:
                    if state.value.reference is not None:
                        _need(self.use(state.value.reference), "a texture nobody declares")
        self.out.word(len(done))
        self.filter.word(len(done))
        for name in sorted(done):
            value = self.read[name]
            self.name(name)
            self.name(value.type.semantic)
            self.out.word(*value.type.shape())
            if value.type.category <= 2:
                self.out.blob(value.number(self.effect))
            elif value.type.kind in SAMPLERS:
                self.filter.blob(name.encode("latin-1"))
                self.out.word(len(value.samplers))
                for number, element in enumerate(value.samplers):
                    self.states(element, number)
            else:
                _need(value.type.category == 4 and value.type.kind in TEXTURES and value.type.elements == 0,
                      "a parameter of a structure type")
                self.out.blob(self.stored(value).split(b"\0")[0])  # the picture a material gets that names none


def effect_version(data: bytes) -> Tuple[str, str]:
    """(content, texture filter) of a compiled effect file, 16 hex digits each.  EffectError: it has none."""
    try:
        _need(len(data) <= MAX_FILE, "larger than any effect file")
        effect = Effect(data)
        drawn = next((t for t in effect.techniques if t.name != EDITOR_TECHNIQUE), None)
        _need(drawn is not None, "no technique to draw")
        _need(not any(note.type.name == name for note in drawn.notes for name in CARD_NOTES),
              "the technique depends on the computer")
        result = Fingerprint(effect, drawn)
    except (struct.error, IndexError, ValueError) as error:
        raise error if isinstance(error, EffectError) else EffectError("damaged file: " + str(error)) from None
    return result.out.digest(), result.filter.digest()


def drawing_settings(data: bytes) -> str:
    """How the first pass is drawn, in the words of src/scene/checked_effects.inc: phase, writes depth, blending, alpha limit,
    hidden faces.  What the pass leaves open has the value of its phase.  EffectError: the list has no words for it."""
    try:
        effect = Effect(data)
        drawn = next((t for t in effect.techniques if t.name != EDITOR_TECHNIQUE and t.passes), None)
        _need(drawn is not None, "no technique to draw")
        states = {state.identifier: state.value for state in drawn.passes[0].states}

        def number(state: int, default: int) -> int:
            value = states.get(state)
            return default if value is None else struct.unpack("<I", value.number(effect))[0]

        word = next((effect.objects.get(effect.pool(value.at), b"").rstrip(b"\0").decode("latin-1").lower()
                     for value in effect.parameters if value.type.name.upper() == "_ALAMO_RENDER_PHASE"), "")
        _need(word not in OTHER_PHASES, "a phase none of our own shaders draws in")
        switch = states.get(BLENDING)
        if switch is not None and switch.payload is not None:
            names = [row[4] for row in _constants(_blocks(switch.payload, 4)[0].get(b"CTAB"))]
            _need(names == ["m_lightScale"], "blending that follows something else than the strength of the object")
            blending = "with_strength"
        elif number(BLENDING, 0) == 0:
            blending = "none"
        else:
            blending = {(5, 6): "mix", (2, 2): "add"}.get((number(SOURCE, 2), number(TARGET, 1)), "")
            _need(blending != "", "a way of blending the list has no word for")
        limit = 0
        if number(ALPHA_TEST, 0):
            _need(number(ALPHA_COMPARE, 8) == 5, "an alpha test the list has no word for")
            limit = number(ALPHA_LIMIT, 0)
        hidden = {1: "nothing", 2: "back"}.get(number(CULLING, 2), "")
        _need(hidden != "", "faces the list has no word for")
    except (struct.error, IndexError, ValueError) as error:
        raise error if isinstance(error, EffectError) else EffectError("damaged file: " + str(error)) from None
    return "{%s, %s, %s, %d, %s}" % (PHASES.get(word, "solid"), "true" if number(DEPTH_WRITE, 1) else "false",
                                     blending, limit, hidden)


def source_version(text: bytes) -> str:
    """The content of an effect that is mounted as source text only: its text without carriage returns."""
    out = Out()
    out.blob(SOURCE_DOMAIN)
    out.blob(text.replace(b"\r", b""))
    return out.digest()


def main(arguments: List[str]) -> int:
    if not arguments:
        print(__doc__)
        return 2
    failed = 0
    for argument in arguments:
        path = Path(argument)
        try:
            data = path.read_bytes()
            content, texture_filter = (source_version(data), "0" * 16) if path.suffix.lower() == ".fx" else effect_version(data)
            print(path.stem.lower(), content, texture_filter, end=" ")
            try:
                print("(settings: read the source text)" if path.suffix.lower() == ".fx" else drawing_settings(data))
            except EffectError as error:
                print("(settings: " + str(error) + ")")
        except (OSError, EffectError) as error:
            failed = 1
            print(path.stem.lower(), "has no fingerprint:", error)
    return failed


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
