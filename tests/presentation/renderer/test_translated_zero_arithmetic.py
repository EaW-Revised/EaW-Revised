"""S-40: what the translated programs' arithmetic gives for zero, a negative and an infinite operand, on a real graphics card.

The definitions are read from the tracked source of the lowering step, so the test runs the text a translated material
carries. Every operand reaches the shader through a uniform: nothing can be worked out before the card sees it. One pixel
per case: white for the expected result, black for any other, also for a value that is not a number. No game data.
"""
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / "src/presentation/shader_lowering.cpp"
HUGE = "3.4e+38"

# The squared length of (1e-20, 0, 0): below the smallest normal number, so some cards keep it and others make it 0.
SHORT = "eawr_dot3(vec3(tiny, zero, zero), vec3(tiny, zero, zero))"

# name, condition. zero = 0, tiny = 1e-20, minus = -2.2, two = 2, four = 4, dark = -0.0049 (a green fill light slightly below zero), gamma = 2.2,
# endless = an infinity made on the card.
CASES = [
    ("log of zero is the lowest number", f"eawr_log1(zero) <= -{HUGE} && !isinf(eawr_log1(zero))"),
    ("log takes the magnitude", "abs(eawr_log1(minus) - 1.1375) < 0.001 && abs(eawr_log1(four) - 2.0) < 0.001"),
    ("log by component", f"abs(eawr_log3(vec3(four, zero, minus)).x - 2.0) < 0.001 && eawr_log3(vec3(four, zero, minus)).y <= -{HUGE}"
                         " && abs(eawr_log3(vec3(four, zero, minus)).z - 1.1375) < 0.001"),
    ("power of zero", "eawr_pow1(zero, gamma) == 0.0"),
    ("power of a negative", "abs(eawr_pow1(minus, two) - 4.84) < 0.01"),
    ("anything to the power of zero", "abs(eawr_pow1(zero, zero) - 1.0) < 0.001 && abs(eawr_pow1(minus, zero) - 1.0) < 0.001"),
    ("power by component", "eawr_pow3(vec3(zero, minus, zero), vec3(gamma, two, zero)).x == 0.0"
                           " && abs(eawr_pow3(vec3(zero, minus, zero), vec3(gamma, two, zero)).y - 4.84) < 0.01"
                           " && abs(eawr_pow3(vec3(zero, minus, zero), vec3(gamma, two, zero)).z - 1.0) < 0.001"),
    ("reciprocal of zero is the highest number", f"eawr_rcp1(zero) >= {HUGE} && !isinf(eawr_rcp1(zero))"),
    ("reciprocal keeps the sign", "abs(eawr_rcp1(four) - 0.25) < 0.0001 && abs(eawr_rcp1(-four) + 0.25) < 0.0001"),
    ("reciprocal by component", f"abs(eawr_rcp2(vec2(four, zero)).x - 0.25) < 0.0001 && eawr_rcp2(vec2(four, zero)).y >= {HUGE}"),
    ("reciprocal root of zero is the highest number", f"eawr_rsq1(zero) >= {HUGE} && !isinf(eawr_rsq1(zero))"),
    ("reciprocal root takes the magnitude", "abs(eawr_rsq1(four) - 0.5) < 0.0001 && abs(eawr_rsq1(-four) - 0.5) < 0.0001"),
    ("reciprocal root by component", f"eawr_rsq2(vec2(zero, -four)).x >= {HUGE} && abs(eawr_rsq2(vec2(zero, -four)).y - 0.5) < 0.0001"),
    ("the infinity is one", "isinf(endless)"),
    ("zero times infinity", "eawr_mul1(zero, endless) == 0.0 && eawr_mul1(endless, zero) == 0.0"),
    ("zero times infinity by component", "eawr_mul3(vec3(zero, two, endless), vec3(endless, two, zero)) == vec3(0.0, 4.0, 0.0)"),
    ("other products are unchanged", "eawr_mul1(minus, two) == minus * two && isinf(eawr_mul1(endless, two))"),
    ("dot product past an infinity", "abs(eawr_dot3(vec3(zero, two, endless), vec3(endless, two, zero)) - 4.0) < 0.001"),
    ("a zero vector normalizes to zero", "eawr_mul3(vec3(zero), vec3(eawr_rsq1(eawr_dot3(vec3(zero), vec3(zero))))) == vec3(0.0)"),
    ("the guard takes a tiny length for zero", f"tiny > 0.0 && eawr_bits1({SHORT}) == 0u && eawr_bits1(two) == floatBitsToUint(two)"),
    ("the guard by component", f"eawr_bits3(vec3({SHORT}, two, zero)) == uvec3(0u, floatBitsToUint(two), 0u)"),
    ("a very short vector normalizes to zero",
     f"abs(eawr_bits1({SHORT}) != 0u ? eawr_mul1(tiny, eawr_rsq1({SHORT})) : {SHORT}) < 0.001"),
    ("the planet's green", "abs(exp2(eawr_mul1(eawr_log1(dark), gamma)) * 1000000.0 - 8.3) < 0.2"),
]

DRIVER = r'''extends SceneTree
func _initialize():
    call_deferred("run")
func run():
    var folder := OS.get_environment("EAWR_ZERO_FOLDER")
    var count := int(OS.get_environment("EAWR_ZERO_COUNT"))
    var shader := Shader.new()
    shader.code = FileAccess.get_file_as_string(folder.path_join("cases.gdshader"))
    var material := ShaderMaterial.new()
    material.shader = shader
    for pair in [["zero", 0.0], ["minus", -2.2], ["two", 2.0], ["four", 4.0], ["dark", -0.0049], ["gamma", 2.2], ["large", 200.0], ["tiny", 1.0e-20]]:
        material.set_shader_parameter(pair[0], pair[1])
    var view := SubViewport.new()
    view.size = Vector2i(count * 4, 4)
    view.render_target_update_mode = SubViewport.UPDATE_ALWAYS
    var rect := ColorRect.new()
    rect.size = Vector2(count * 4, 4)
    rect.material = material
    view.add_child(rect)
    root.add_child(view)
    for frame in range(4): await process_frame
    await RenderingServer.frame_post_draw
    var image := view.get_texture().get_image()
    var rows := []
    for index in range(count):
        var pixel := image.get_pixel(index * 4 + 2, 2)
        rows.append([pixel.r, pixel.g, pixel.b])
    var file := FileAccess.open(folder.path_join("result.json"), FileAccess.WRITE)
    file.store_string(JSON.stringify({"rows": rows, "adapter": RenderingServer.get_video_adapter_name()}))
    file.close()
    quit(0)
'''


def definitions(widths=(1, 2, 3, 4)):
    """The operations' text as arithmetic_source() gives it for every width."""
    text = SOURCE.read_text(encoding="utf-8")
    body = text[text.index("constexpr std::array definitions{"):text.index("std::string out;", text.index("constexpr std::array definitions{"))]
    out = []
    for block in re.split(r"Definition\{Arithmetic::", body)[1:]:
        strings = [json.loads(match) for match in re.findall(r'"(?:[^"\\]|\\.)*"', block)]
        scalar, vector = strings if len(strings) == 2 else ("", strings[0])
        for width in widths:
            kind = "float" if width == 1 else f"vec{width}"
            total = " + ".join("p." + axis for axis in "xyzw"[:width])
            out.append((scalar if width == 1 else vector).replace("$T", kind).replace("$W", str(width)).replace("$S", total))
    return "".join(out)


class TranslatedZeroSource(unittest.TestCase):
    def test_every_operation_has_its_text(self):
        text = definitions()
        for name, widths in {"log": 4, "rcp": 4, "rsq": 4, "mul": 4, "dot": 3, "pow": 4, "bits": 4}.items():
            self.assertEqual(len(re.findall(rf"^\w+ eawr_{name}\d\(", text, re.M)), widths, name)
        self.assertNotIn("$", text)
        # The engine writes decimal constants with 14 places: a smaller one would reach the card as 0.
        self.assertEqual(re.findall(r"\d(?:\.\d+)?e-(?:1[4-9]|[2-9]\d)", text), [])


class TranslatedZeroArithmetic(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_GODOT_EXECUTABLE"),
                         "requires the viewer GPU lane")
    def test_the_card_gives_the_defined_results(self):
        branches = "".join(f"    {'else ' if i else ''}if (index == {i}) good = {condition};\n" for i, (_, condition) in enumerate(CASES))
        shader = ("shader_type canvas_item;\nuniform float zero; uniform float minus; uniform float two; uniform float four;\n"
                  "uniform float dark; uniform float gamma; uniform float large; uniform float tiny;\n" + definitions()
                  + "void fragment() {\n    float endless = exp2(large);\n"
                  + f"    int index = int(UV.x * {len(CASES)}.0);\n    bool good = false;\n" + branches
                  + "    COLOR = vec4(vec3(good ? 1.0 : 0.0), 1.0);\n}\n")
        with tempfile.TemporaryDirectory(prefix="translated-zero-") as folder:
            root = Path(folder)
            (root / "project.godot").write_text('config_version=5\n[application]\nconfig/name="translated zero"\n', encoding="utf-8")
            (root / "cases.gdshader").write_text(shader, encoding="utf-8")
            (root / "driver.gd").write_text(DRIVER, encoding="utf-8")
            run = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "320x180", "--path", str(root),
                                  "--script", str(root / "driver.gd")],
                                 env=os.environ | {"EAWR_ZERO_FOLDER": root.as_posix(), "EAWR_ZERO_COUNT": str(len(CASES))},
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace", timeout=120)
            self.assertTrue((root / "result.json").is_file(), run.stdout[-3000:])
            result = json.loads((root / "result.json").read_text(encoding="utf-8"))
        self.assertNotIn("SHADER ERROR", run.stdout)
        wrong = [name for (name, _), row in zip(CASES, result["rows"], strict=True) if min(row) < 0.9]
        print(result["adapter"], len(CASES) - len(wrong), "of", len(CASES))
        self.assertEqual(wrong, [], result["adapter"])


if __name__ == "__main__":
    unittest.main()
