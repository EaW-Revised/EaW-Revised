"""Records what the system effect runtime computes for invented parameter-only expressions (#3824, SH-PRE-08).

Manual rig tool, not a test: it needs a Windows host with a Direct3D 9 adapter and the system D3DX effect runtime
(d3dx9_43.dll, the one the stock effects came from). Each case is invented HLSL (`return <expression of uniforms>`), compiled
with the public effect compiler into a compiled effect (the bytes our parser reads), then run by the runtime: the effect is
drawn once into a float render target and the pixel is read back, which is what the runtime's own preshader made of the
parameter values. Only public API is used. No retail effect, code or data is read.

    python capture_preshader_oracle.py <out.json>

The JSON (cases: name, hlsl, effect hex, parameters, result) is committed beside the C++ test that replays the same effect
bytes with the same parameter values through shader_preshader and compares the results.
"""

from __future__ import annotations

import ctypes
from ctypes import POINTER, byref, c_void_p, c_uint, c_float, c_char_p, wintypes
import json
import math
import struct
import sys

HR = ctypes.c_long


def vt(obj: c_void_p, index: int, restype, *argtypes):
    table = ctypes.cast(ctypes.cast(obj, POINTER(c_void_p))[0], POINTER(c_void_p))
    return ctypes.WINFUNCTYPE(restype, c_void_p, *argtypes)(table[index])


def check(hr: int, what: str) -> None:
    if hr < 0:
        raise RuntimeError(f"{what} failed: 0x{hr & 0xFFFFFFFF:08X}")


def release(obj) -> None:
    if obj and obj.value:
        vt(obj, 2, c_uint)(obj)


def buffer_bytes(buf: c_void_p) -> bytes:
    pointer = vt(buf, 3, c_void_p)(buf)
    size = vt(buf, 4, wintypes.DWORD)(buf)
    return ctypes.string_at(pointer, size)


def load_d3dx():
    last = None
    for version in range(43, 23, -1):
        try:
            return ctypes.WinDLL(f"d3dx9_{version}.dll")
        except OSError as error:
            last = error
    raise RuntimeError(f"no d3dx9 runtime: {last}")


class Device:
    """A hidden window and a NULLREF device: no adapter or render target is needed. The effect runtime runs its preshaders
    when a pass begins and sets the stage constants on the device; the first pixel constant registers are read back."""

    def __init__(self) -> None:
        user32 = ctypes.WinDLL("user32")
        user32.CreateWindowExW.restype = wintypes.HWND
        user32.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD, c_uint, c_uint,
                                           c_uint, c_uint, wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, c_void_p]
        self.hwnd = user32.CreateWindowExW(0, "STATIC", "oracle", 0x80000000, 0, 0, 16, 16, None, None, None, None)
        if not self.hwnd:
            raise RuntimeError("CreateWindowEx failed")
        d3d9 = ctypes.WinDLL("d3d9.dll")
        d3d9.Direct3DCreate9.restype = c_void_p
        self.d3d = c_void_p(d3d9.Direct3DCreate9(32))
        if not self.d3d.value:
            raise RuntimeError("Direct3DCreate9 failed")

        class Params(ctypes.Structure):
            _fields_ = [("BackBufferWidth", c_uint), ("BackBufferHeight", c_uint), ("BackBufferFormat", c_uint),
                        ("BackBufferCount", c_uint), ("MultiSampleType", c_uint), ("MultiSampleQuality", wintypes.DWORD),
                        ("SwapEffect", c_uint), ("hDeviceWindow", wintypes.HWND), ("Windowed", wintypes.BOOL),
                        ("EnableAutoDepthStencil", wintypes.BOOL), ("AutoDepthStencilFormat", c_uint),
                        ("Flags", wintypes.DWORD), ("FullScreen_RefreshRateInHz", c_uint), ("PresentationInterval", c_uint)]

        self.device = c_void_p()
        failures = []
        user = ctypes.WinDLL("user32")
        user.GetDesktopWindow.restype = wintypes.HWND
        desktop = user.GetDesktopWindow()
        caps = (ctypes.c_ubyte * 512)()
        for dt in (1, 4):
            failures.append(f"type {dt}: CheckDeviceType 0x{vt(self.d3d, 9, HR, c_uint, c_uint, c_uint, c_uint, wintypes.BOOL)(self.d3d, 0, dt, 22, 22, True) & 0xFFFFFFFF:08X}"
                            f" GetDeviceCaps 0x{vt(self.d3d, 14, HR, c_uint, c_uint, c_void_p)(self.d3d, 0, dt, caps) & 0xFFFFFFFF:08X}"
                            f" caps {bytes(caps[:16]).hex()} pixelshader {struct.unpack_from('<I', bytes(caps), 0x100)[0]:#x}")
        class Mode(ctypes.Structure):
            _fields_ = [("Width", c_uint), ("Height", c_uint), ("RefreshRate", c_uint), ("Format", c_uint)]
        mode = Mode()
        failures.append(f"adapters {vt(self.d3d, 4, c_uint)(self.d3d)} displaymode 0x{vt(self.d3d, 8, HR, c_uint, c_void_p)(self.d3d, 0, byref(mode)) & 0xFFFFFFFF:08X} {mode.Width}x{mode.Height} fmt {mode.Format}")
        for device_type in (4, 1):  # NULLREF first, then HAL
            for focus, window in ((self.hwnd, self.hwnd), (desktop, None), (self.hwnd, None)):
                for size, fmt, flags in ((16, 22, 0x22), (0, 0, 0x22), (16, 22, 0x42), (0, 0, 0x42), (16, 22, 0x20), (640, 22, 0x22), (640, 22, 0x20)):
                    full = size == 640
                    params = Params(size, size if not full else 480, fmt, 1 if window else 0, 0, 0, 1, window, not full, False, 0, 0, 60 if full else 0, 0x80000000 if full else 0)
                    hr = vt(self.d3d, 16, HR, c_uint, c_uint, wintypes.HWND, wintypes.DWORD, c_void_p, c_void_p)(
                        self.d3d, 0, device_type, focus, flags, byref(params), byref(self.device))
                    if hr >= 0:
                        break
                    failures.append(f"t{device_type} w{bool(window)} f{focus == desktop} s{size} fl{flags:#x}: 0x{hr & 0xFFFFFFFF:08X}")
                if self.device.value:
                    break
            if self.device.value:
                break
        if not self.device.value:
            raise RuntimeError("CreateDevice failed: " + "; ".join(failures))

    def run(self, effect: c_void_p) -> list[float]:
        passes = c_uint()
        check(vt(effect, 63, HR, c_void_p, wintypes.DWORD)(effect, byref(passes), 0), "Effect::Begin")
        check(vt(effect, 64, HR, c_uint)(effect, 0), "Effect::BeginPass")
        registers = (c_float * 32)()
        check(vt(self.device, 110, HR, c_uint, c_void_p, c_uint)(self.device, 0, registers, 8), "GetPixelShaderConstantF")
        check(vt(effect, 66, HR)(effect), "Effect::EndPass")
        check(vt(effect, 67, HR)(effect), "Effect::End")
        return list(registers)


def run_state_case(device: Device, effect: c_void_p) -> int:
    """The value a pass's AlphaBlendEnable assignment (an effect expression) leaves on the device after BeginPass."""
    passes = c_uint()
    check(vt(effect, 63, HR, c_void_p, wintypes.DWORD)(effect, byref(passes), 0), "Effect::Begin")
    check(vt(effect, 64, HR, c_uint)(effect, 0), "Effect::BeginPass")
    value = wintypes.DWORD()
    check(vt(device.device, 58, HR, c_uint, c_void_p)(device.device, 27, byref(value)), "GetRenderState")
    check(vt(effect, 66, HR)(effect), "Effect::EndPass")
    check(vt(effect, 67, HR)(effect), "Effect::End")
    return int(value.value)


def compile_effect(d3dx, hlsl: str) -> bytes:
    compiler, errors = c_void_p(), c_void_p()
    source = hlsl.encode()
    check(d3dx.D3DXCreateEffectCompiler(source, len(source), None, None, 0, byref(compiler), byref(errors)), "D3DXCreateEffectCompiler")
    compiled, errors = c_void_p(), c_void_p()
    hr = vt(compiler, 59, HR, wintypes.DWORD, c_void_p, c_void_p)(compiler, 0, byref(compiled), byref(errors))
    if hr < 0:
        message = buffer_bytes(errors).decode(errors="replace") if errors.value else ""
        raise RuntimeError(f"CompileEffect failed 0x{hr & 0xFFFFFFFF:08X}: {message}")
    data = buffer_bytes(compiled)
    release(compiled)
    release(compiler)
    return data


def run_case(d3dx, device: Device, data: bytes, parameters: dict[str, list[float]]) -> list[float]:
    effect, errors = c_void_p(), c_void_p()
    check(d3dx.D3DXCreateEffect(device.device, data, len(data), None, None, 0, None, byref(effect), byref(errors)), "D3DXCreateEffect")
    try:
        check(vt(effect, 58, HR, c_char_p)(effect, b"T"), "SetTechnique")
        for name, values in parameters.items():
            blob = (c_float * len(values))(*values)
            check(vt(effect, 20, HR, c_char_p, c_void_p, c_uint)(effect, name.encode(), blob, 4 * len(values)), f"SetValue {name}")
        return device.run(effect)
    finally:
        release(effect)


def wrap(body: str) -> str:
    return ("float4 a; float4 b; float4 c; float s; float t; float3 v; float3 w;\n"
            "float4 PS() : COLOR { return " + body + "; }\n"
            "technique T { pass P0 { PixelShader = compile ps_2_0 PS(); } }\n")


EXPRESSIONS = [
    "c * (a + b)", "c * (a - b)", "c * (a * b)", "c * (a * s)", "c * (s + t)", "c * (s - t)", "c * (s * t)",
    "c * dot(a, b)", "c * dot(v, w)", "c * (1.0 / s)", "c * rcp_s", "c * sqrt(abs(s))", "c * rsqrt_s",
    "c * length(v)", "c * normalize(a)", "c * frac(s)", "c * floor(s)", "c * exp2(s)", "c * exp(s)", "c * log2(abs(s) + 1.0)",
    "c * pow(abs(s) + 0.5, t)", "c * sin(s)", "c * cos(s)", "c * saturate(s)", "c * min(s, t)", "c * max(s, t)",
    "c * ((s > t) ? a : b)", "c * abs(s)", "c * (a * s + b * t)", "c * lerp(a, b, saturate(s))", "c * smoothstep(0.0, 1.0, s)",
    # SH-PRE-09: the logarithm and the power of zero and of a negative.
    "c * log2(s)", "c * log2(a)", "c * pow(s, t)", "c * pow(a, 2.2)", "c * pow(s, 2.2)", "s * (1.0 / t)",
]
# Effect-level render state expressions: the value left in AlphaBlendEnable is recorded per parameter set.
STATE_EXPRESSIONS = ["s < t", "s >= t", "s > t", "s <= t", "s == t", "s != t", "a.x < t", "s < 1.0", "s", "s * t", "c.x < b.x"]
VALUES = {
    "a": [[1, 2, 3, 4], [-1.5, 0, 2.25, -7], [0, 0, 0, 0], [1e4, -1e4, 123.456, 0.001], [0.3, 0.6, 0.9, 0.5]],
    "b": [[4, 3, 2, 1], [0.5, -0.5, 8, 9], [0, 0, 0, 0], [-3e3, 5e3, 1.0, 2.0], [0.7, 0.2, 0.1, 0.5]],
    "c": [[1, 1, 1, 1], [0.5, 2, -1, 3], [1, 1, 1, 1], [1, 1, 1, 1], [1, 0.5, 0.25, 2]],
    "s": [[0.25], [-3.5], [0.0], [123.456], [1000.0]],
    "t": [[2.0], [0.75], [0.0], [-9.5], [4.0]],
    "v": [[1, 2, 2], [-3, 0, 4], [0, 0, 0], [0.1, 0.2, 0.3], [100, -200, 300]],
    "w": [[2, 1, -1], [0.5, 0.5, 0.5], [0, 0, 0], [3, -3, 3], [-1, 1, -1]],
}


def main() -> int:
    d3dx = load_d3dx()
    d3dx.D3DXCreateEffectCompiler.argtypes = [c_char_p, c_uint, c_void_p, c_void_p, wintypes.DWORD, c_void_p, c_void_p]
    d3dx.D3DXCreateEffect.argtypes = [c_void_p, c_char_p, c_uint, c_void_p, c_void_p, wintypes.DWORD, c_void_p, c_void_p, c_void_p]
    device = Device()
    cases = []
    for expression in EXPRESSIONS:
        expression = expression.replace("rcp_s", "(1.0 / s)").replace("rsqrt_s", "rsqrt(s)")
        hlsl = wrap(expression)
        try:
            data = compile_effect(d3dx, hlsl)
        except RuntimeError as error:
            cases.append({"expression": expression, "error": str(error)})
            continue
        for index in range(5):
            parameters = {name: rows[index] for name, rows in VALUES.items()}
            try:
                result = run_case(d3dx, device, data, parameters)
            except RuntimeError as error:
                cases.append({"expression": expression, "index": index, "error": str(error)})
                continue
            cases.append({"expression": expression, "hlsl": hlsl, "effect_hex": data.hex(), "index": index,
                          "parameters": parameters, "result": result[:4], "registers": result,
                          "result_bits": [struct.unpack("<I", struct.pack("<f", value))[0] for value in result[:4]]})
    state_cases = []
    for expression in STATE_EXPRESSIONS:
        hlsl = ("float4 a; float4 b; float4 c; float s; float t; float3 v; float3 w;"+chr(10)+"float4 PS() : COLOR { return c; }"+chr(10)
                + "technique T { pass P0 { AlphaBlendEnable = (" + expression + "); PixelShader = compile ps_2_0 PS(); } }"+chr(10))
        try:
            data = compile_effect(d3dx, hlsl)
        except RuntimeError as error:
            state_cases.append({"expression": expression, "error": str(error)}); continue
        for index in range(5):
            parameters = {name: rows[index] for name, rows in VALUES.items()}
            effect, errors = c_void_p(), c_void_p()
            try:
                check(d3dx.D3DXCreateEffect(device.device, data, len(data), None, None, 0, None, byref(effect), byref(errors)), "D3DXCreateEffect")
                check(vt(effect, 58, HR, c_char_p)(effect, b"T"), "SetTechnique")
                for name, values in parameters.items():
                    blob = (c_float * len(values))(*values)
                    check(vt(effect, 20, HR, c_char_p, c_void_p, c_uint)(effect, name.encode(), blob, 4 * len(values)), f"SetValue {name}")
                state_cases.append({"expression": expression, "index": index, "effect_hex": data.hex(), "parameters": parameters,
                                    "alpha_blend_enable": run_state_case(device, effect)})
            except RuntimeError as error:
                state_cases.append({"expression": expression, "index": index, "error": str(error)})
            finally:
                release(effect)
    with open(sys.argv[1], "w", encoding="utf-8") as handle:
        json.dump({"runtime": d3dx._name, "cases": cases, "state_cases": state_cases}, handle, indent=1)
    bad = [case for case in cases if "error" in case]
    print(f"cases {len(cases)} errors {len(bad)} runtime {d3dx._name}")
    for case in bad[:10]:
        print(case["expression"], case["error"])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
