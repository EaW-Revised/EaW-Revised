"""MeshGloss cases 3–5 on the production colour expressions, before framebuffer blending."""

import ast
import math
from pathlib import Path
import re
import unittest


ADAPTER = Path(__file__).resolve().parents[3] / "src/presentation/godot/shader_adapter.hpp"


def expression(stage, output):
    """Read a shader assignment independently of line wrapping."""
    rhs = re.search(rf"\b{output}\s*=\s*([^;]+);", stage)[1]
    return ast.parse(" ".join(rhs.split()), mode="eval").body


def component(node, inputs, channel):
    """The colour expressions are component-wise after the normal/half-vector dot."""
    if isinstance(node, ast.Constant):
        return node.value
    if isinstance(node, ast.Name):
        value = inputs[node.id]
        return value[channel] if isinstance(value, tuple) else value
    if isinstance(node, ast.Attribute) and node.attr in ("rgb", "a"):
        return component(node.value, inputs, 3 if node.attr == "a" else channel)
    if isinstance(node, ast.BinOp):
        a = component(node.left, inputs, channel)
        b = component(node.right, inputs, channel)
        if isinstance(node.op, ast.Mult):
            return a * b
        if isinstance(node.op, ast.Add):
            return a + b
    if isinstance(node, ast.Call):
        if node.func.id == "dot":
            a, b = (inputs[arg.id] for arg in node.args)
            return sum(x * y for x, y in zip(a, b))
        if node.func.id == "vec4":
            rgb, alpha = node.args
            return component(alpha if channel == 3 else rgb, inputs, channel)
        functions = {"pow": pow, "max": max, "clamp": lambda x, lo, hi: min(max(x, lo), hi)}
        return functions[node.func.id](*(component(arg, inputs, channel) for arg in node.args))
    raise AssertionError(ast.dump(node))


class MeshGlossArithmetic(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        header = ADAPTER.read_text(encoding="utf-8")
        cls.programs = {}
        for variant in ("opaque", "alpha"):
            text = header.split(f'meshgloss_shader_{variant} = R"GODOT(', 1)[1].split(')GODOT"', 1)[0]
            text = re.sub(r"//[^\n]*", "", text)
            declarations, stages = text.split("void vertex()", 1)
            vertex, fragment = stages.split("void fragment()")
            for name in ("eawr_vertex_diffuse", "eawr_vertex_specular"):
                if not re.search(rf"^\s*varying\s+vec[34]\s+{name}\s*;", declarations, re.MULTILINE):
                    raise AssertionError(f"{name} must interpolate across the triangle")
            cls.programs[variant] = (vertex, fragment)

    def vertex(self, stage, cosine, shininess=4, irradiance=(0.4, 0.8, 0.2)):
        values = dict(normal_world=(math.sqrt(1 - cosine**2), 0, cosine), half_direction=(0, 0, 1),
                      Shininess=shininess, Specular=(0.6, 0.4, 0.2), eawr_light_specular=(1, 0.5, 0.25),
                      Diffuse=(0.5, 0.25, 1), irradiance=irradiance, Emissive=(0.1, 0, 0.05),
                      eawr_light_scale=(0.5, 1, 2, 0.3))
        values["specular_factor"] = component(expression(stage, "specular_factor"), values, 0)
        return {name: tuple(component(expression(stage, name), values, c) for c in range(size))
                for name, size in (("eawr_vertex_diffuse", 4), ("eawr_vertex_specular", 3))}

    def check_colour(self, actual, expected):
        self.assertEqual(len(actual), len(expected))
        for a, b in zip(actual, expected):
            self.assertAlmostEqual(a, b, delta=1e-8)

    def test_case_3_fixed_exponent(self):
        for vertex, _ in self.programs.values():
            for shine in (4, 64):
                for cosine, factor in ((1, 1), (0.5, 1 / 65536), (-0.5, 0)):
                    light = self.vertex(vertex, cosine, shine)
                    self.check_colour(light["eawr_vertex_specular"], [factor * c for c in (0.6, 0.2, 0.05)])

    def test_case_4_gloss_and_coverage(self):
        for variant, (vertex, fragment) in self.programs.items():
            values = self.vertex(vertex, 1)
            self.check_colour(values["eawr_vertex_diffuse"], (0.2, 0.2, 0.45, 0.3))
            bright = self.vertex(vertex, 1, irradiance=(2.08, 1.96, 1.82))
            self.check_colour(bright["eawr_vertex_diffuse"], (0.62, 0.49, 1, 0.3))
            for alpha, expected in ((0.4, (0.34, 0.28, 0.92)), (0, (0.10, 0.20, 0.90))):
                values["base_sample"] = (0.25, 0.5, 1, alpha)
                colour = expression(fragment, "ALBEDO")
                self.check_colour([component(colour, values, c) for c in range(3)], expected)
                if variant == "alpha":
                    self.assertAlmostEqual(component(expression(fragment, "ALPHA"), values, 3), 0.3)

    def test_case_5_interpolate_vertex_highlights(self):
        # Equal clip W. At (1/4, 1/2) in the unit right triangle the weights are 1/4, 1/4, 1/2.
        for vertex, fragment in self.programs.values():
            samples = [self.vertex(vertex, cosine) for cosine in (1, 0.5, 0)]
            values = {name: tuple((a + b + 2 * c) / 4 for a, b, c in zip(*(s[name] for s in samples)))
                      for name in samples[0]}
            values["base_sample"] = (0, 0, 0, 1)
            colour = expression(fragment, "ALBEDO")
            self.check_colour([component(colour, values, c) for c in range(3)],
                              [(1 + 1 / 65536) * c / 4 for c in (0.6, 0.2, 0.05)])
