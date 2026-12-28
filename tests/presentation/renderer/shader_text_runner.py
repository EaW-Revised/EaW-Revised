"""Runs the vertex-free arithmetic of a small Godot shader source in Python, so a test can hold the shader's own text to
numbers without a graphics card.

Only what the hull adapters use is understood: functions, declarations, assignments, `if` with a scalar condition, `for`
with a constant range, vectors, swizzle reads, 4x4 matrices and the built-in functions listed below. Anything else raises.
A component may be a float or an array: pass `numpy` as `lib` to run many pixels at once.
"""
import math
import re


class Vec:
    __array_ufunc__ = None  # an array times a Vec is the Vec's business

    def __init__(self, items):
        self.items = list(items)

    def __getattr__(self, name):
        if name.startswith("_") or any(letter not in "xyzwrgba" for letter in name):
            raise AttributeError(name)
        picked = [self.items["xyzw".find(c) if c in "xyzw" else "rgba".find(c)] for c in name]
        return picked[0] if len(picked) == 1 else Vec(picked)

    def __getitem__(self, index):
        return self.items[index]

    def _with(self, other, act):
        if isinstance(other, Vec):
            if len(other.items) != len(self.items):
                raise TypeError("vector sizes differ")
            return Vec(act(a, b) for a, b in zip(self.items, other.items))
        return Vec(act(a, other) for a in self.items)

    def __add__(self, o): return self._with(o, lambda a, b: a + b)
    def __radd__(self, o): return self._with(o, lambda a, b: b + a)
    def __sub__(self, o): return self._with(o, lambda a, b: a - b)
    def __rsub__(self, o): return self._with(o, lambda a, b: b - a)
    def __mul__(self, o): return self._with(o, lambda a, b: a * b)
    def __rmul__(self, o): return self._with(o, lambda a, b: b * a)
    def __truediv__(self, o): return self._with(o, lambda a, b: a / b)
    def __neg__(self): return Vec(-a for a in self.items)


class Mat4:
    def __init__(self, columns):
        self.columns = [Vec(column) for column in columns]

    def __getitem__(self, index):
        return self.columns[index]

    def __mul__(self, vector):
        return Vec(sum(self.columns[c][r] * vector[c] for c in range(4)) for r in range(4))


def builtins(lib=math):
    array = lib is not math
    low, high = (lib.minimum, lib.maximum) if array else (min, max)

    def each(act):
        def call(*values):
            size = next((len(v.items) for v in values if isinstance(v, Vec)), 0)
            if not size:
                return act(*values)
            return Vec(act(*(v.items[i] if isinstance(v, Vec) else v for v in values)) for i in range(size))
        return call

    def make(size):
        def call(*parts):
            flat = [x for part in parts for x in (part.items if isinstance(part, Vec) else [part])]
            if len(flat) == 1:
                flat *= size
            if len(flat) != size:
                raise TypeError("vector constructor size")
            return Vec(flat)
        return call

    def dot(a, b):
        return sum(x * y for x, y in zip(a.items, b.items))

    def smoothstep(a, b, x):
        t = low(high((x - a) / (b - a), 0.0), 1.0)
        return t * t * (3.0 - 2.0 * t)

    def pick(test, a, b):
        if not array or not isinstance(test, lib.ndarray):
            return a if test else b
        if isinstance(a, Vec):
            return Vec(lib.where(test, x, y) for x, y in zip(a.items, b.items))
        return lib.where(test, a, b)

    return {
        "vec2": make(2), "vec3": make(3), "vec4": make(4), "dot": dot,
        "cross": lambda a, b: Vec([a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]),
        "length": lambda v: lib.sqrt(dot(v, v)), "reflect": lambda i, n: i - n * (2.0 * dot(n, i)),
        "min": each(low), "max": each(high), "abs": each(abs), "clamp": each(lambda x, a, b: low(high(x, a), b)),
        "mix": each(lambda a, b, t: a * (1.0 - t) + b * t), "sqrt": each(lib.sqrt),
        "inversesqrt": each(lambda x: 1.0 / lib.sqrt(x)), "exp2": each(lambda x: 2.0 ** x), "pow": each(lambda x, y: x ** y),
        "smoothstep": smoothstep,
        "step": each((lambda edge, x: (x >= edge) * 1.0)), "range": range,
        "choose": pick,
    }


KINDS = r"(?:void|float|int|vec2|vec3|vec4|mat3|mat4)"


def function_text(source, name):
    """The body and parameter names of one shader function."""
    head = re.search(r"\b%s %s\(([^)]*)\) \{" % (KINDS, re.escape(name)), source)
    if head is None:
        raise KeyError(name)
    depth, at = 1, head.end()
    while depth:
        depth += {"{": 1, "}": -1}.get(source[at], 0)
        at += 1
    return source[head.end():at - 1], [part.split()[-1] for part in head.group(1).split(",") if part.strip()]


def expression(text):
    text = " ".join(text.split())
    ternary = re.fullmatch(r"([^?]+)\?([^:]+):(.+)", text)
    if ternary:
        text = "choose(%s, %s, %s)" % tuple(part.strip() for part in ternary.groups())
    if re.search(r"&&|\|\||[!?;{}]", text):
        raise SyntaxError("not understood: " + text)
    return text


def translate(source, name, outputs=()):
    """Python text of one shader function; `outputs` are returned as a tuple by a void function."""
    body, parameters = function_text(re.sub(r"//[^\n]*", "", source), name)
    lines, indent, at = ["def %s(%s):" % (name, ", ".join(parameters))], 1, 0

    def put(text):
        lines.append("    " * indent + text)
    while at < len(body):
        rest = body[at:]
        gap = re.match(r"\s+", rest)
        loop = re.match(r"for \(int (\w+) = 0; \1 < (\d+); \1\+\+\) \{", rest)
        if gap:
            at += gap.end()
        elif loop:
            put("for %s in range(%s):" % loop.groups())
            indent, at = indent + 1, at + loop.end()
        elif rest.startswith("if ("):
            end = rest.index(") {")
            put("if %s:" % expression(rest[4:end]))
            indent, at = indent + 1, at + end + 3
        elif rest[0] == "}":
            indent, at = indent - 1, at + 1
        else:
            end = rest.index(";")
            statement, at = rest[:end], at + end + 1
            if statement.startswith("return "):
                put("return " + expression(statement[7:]))
                continue
            assign = re.match(r"(?:%s )?(\w+) (\+=|\*=|=) (.+)" % KINDS, statement, re.S)
            if assign is None:
                raise SyntaxError("not understood: " + statement)
            target, operator, value = assign.groups()
            put("%s = %s" % (target, expression(value)) if operator == "="
                else "%s = %s %s (%s)" % (target, target, operator[0], expression(value)))
    if outputs:
        put("return (%s,)" % ", ".join(outputs))
    return "\n".join(lines)


def load(source, names, lib=math, overrides=None, outputs=("ALBEDO",)):
    """A dictionary with every named function of the source ready to call. Uniforms, varyings and texture reads come from
    `overrides` and may be changed in the returned dictionary between calls."""
    scope = builtins(lib)
    scope.update(overrides or {})
    for name in names:
        exec(translate(source, name, outputs if name == "fragment" else ()), scope)  # noqa: S102 - our own shader text
    return scope


def adapter_source(header_text, *literals):
    """The joined raw-string literals of an adapter header, by variable name."""
    found = []
    for literal in literals:
        match = re.search(r"%s = R\"GODOT\((.*?)\)GODOT\"" % re.escape(literal), header_text, re.S)
        if match is None:
            raise KeyError(literal)
        found.append(match.group(1))
    return "".join(found)
