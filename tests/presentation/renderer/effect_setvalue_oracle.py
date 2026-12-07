"""Records what the system effect runtime does when a value of one size is written to an effect parameter of another (#3824).

Manual rig tool, not a test: it needs a Windows host with a Direct3D 9 device and the system D3DX effect runtime
(d3dx9_43.dll, the one the stock effects came from). Each case is an invented effect that declares one parameter of a shape
and a default, writes a value of another shape with the generic value setter at a byte count (the way the original's mesh
material parameters reach their effect: a vector4, a vector3, a float or an int, each at its own size), and reads the
parameter back. Only public API is used. No retail effect, code or data is read.

    python effect_setvalue_oracle.py <out.json>

The JSON (per case: declared shape and default, authored shape, bytes written, result code, value read back) is the evidence
the translated-material bind rule for a parameter whose authored shape differs from the declared one cites.
"""

from __future__ import annotations

import ctypes
from ctypes import POINTER, byref, c_void_p, c_uint, c_float, c_char_p, wintypes
import json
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


def make_device():
    """A hidden window and a NULLREF (else HAL) device: the effect runtime only needs a device to be created on."""
    user32 = ctypes.WinDLL("user32")
    user32.CreateWindowExW.restype = wintypes.HWND
    user32.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD, c_uint, c_uint,
                                       c_uint, c_uint, wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, c_void_p]
    hwnd = user32.CreateWindowExW(0, "STATIC", "oracle", 0x80000000, 0, 0, 16, 16, None, None, None, None)
    if not hwnd:
        raise RuntimeError("CreateWindowEx failed")
    d3d9 = ctypes.WinDLL("d3d9.dll")
    d3d9.Direct3DCreate9.restype = c_void_p
    d3d = c_void_p(d3d9.Direct3DCreate9(32))
    if not d3d.value:
        raise RuntimeError("Direct3DCreate9 failed")

    class Params(ctypes.Structure):
        _fields_ = [("BackBufferWidth", c_uint), ("BackBufferHeight", c_uint), ("BackBufferFormat", c_uint),
                    ("BackBufferCount", c_uint), ("MultiSampleType", c_uint), ("MultiSampleQuality", wintypes.DWORD),
                    ("SwapEffect", c_uint), ("hDeviceWindow", wintypes.HWND), ("Windowed", wintypes.BOOL),
                    ("EnableAutoDepthStencil", wintypes.BOOL), ("AutoDepthStencilFormat", c_uint),
                    ("Flags", wintypes.DWORD), ("FullScreen_RefreshRateInHz", c_uint), ("PresentationInterval", c_uint)]

    device = c_void_p()
    failures = []
    for device_type in (4, 1):  # NULLREF first, then HAL
        for flags in (0x22, 0x42, 0x20):
            params = Params(16, 16, 22, 1, 0, 0, 1, hwnd, True, False, 0, 0, 0, 0)
            hr = vt(d3d, 16, HR, c_uint, c_uint, wintypes.HWND, wintypes.DWORD, c_void_p, c_void_p)(
                d3d, 0, device_type, hwnd, flags, byref(params), byref(device))
            if hr >= 0:
                return device
            failures.append(f"t{device_type} fl{flags:#x}: 0x{hr & 0xFFFFFFFF:08X}")
    raise RuntimeError("CreateDevice failed: " + "; ".join(failures))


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


# (declared type, declared default words as floats, size in bytes of the declared value)
DECLARED = {
    "float": ("float p = 0.5;", 4),
    "float2": ("float2 p = float2(0.25, 0.5);", 8),
    "float3": ("float3 p = float3(0.25, 0.5, 0.75);", 12),
    "float4": ("float4 p = float4(0.125, 0.25, 0.375, 0.5);", 16),
    "int": ("int p = 7;", 4),
}
# (authored label, bytes as floats or an int word)
AUTHORED = {
    "float": [3.0],
    "float2": [3.0, 4.0],
    "float3": [3.0, 4.0, 5.0],
    "float4": [3.0, 4.0, 5.0, 6.0],
    "int": 9,
}


def authored_blob(label: str) -> bytes:
    value = AUTHORED[label]
    if isinstance(value, int):
        return struct.pack("<i", value)
    return struct.pack("<%df" % len(value), *value)


def words(blob: bytes) -> list[dict]:
    return [{"float": struct.unpack_from("<f", blob, i)[0], "int": struct.unpack_from("<i", blob, i)[0]}
            for i in range(0, len(blob) - len(blob) % 4, 4)]


def run_case(d3dx, device, declared: str, authored: str) -> dict:
    declaration, size = DECLARED[declared]
    hlsl = (declaration + "\nfloat4 PS() : COLOR { return float4(p.x, 0, 0, 1); }\n"
            if declared in ("float", "float2", "float3", "float4") else
            declaration + "\nfloat4 PS() : COLOR { return float4(p, 0, 0, 1); }\n") + \
        "technique T { pass P0 { PixelShader = compile ps_2_0 PS(); } }\n"
    data = compile_effect(d3dx, hlsl)
    effect, errors = c_void_p(), c_void_p()
    check(d3dx.D3DXCreateEffect(device, data, len(data), None, None, 0, None, byref(effect), byref(errors)), "D3DXCreateEffect")
    try:
        before = (ctypes.c_ubyte * size)()
        check(vt(effect, 21, HR, c_char_p, c_void_p, c_uint)(effect, b"p", before, size), "GetValue before")
        blob = authored_blob(authored)
        buffer = ctypes.create_string_buffer(blob, len(blob))
        hr = vt(effect, 20, HR, c_char_p, c_void_p, c_uint)(effect, b"p", buffer, len(blob))
        after = (ctypes.c_ubyte * size)()
        check(vt(effect, 21, HR, c_char_p, c_void_p, c_uint)(effect, b"p", after, size), "GetValue after")
        return {"declared": declared, "declared_bytes": size, "authored": authored, "authored_bytes": len(blob),
                "set_value_result": f"0x{hr & 0xFFFFFFFF:08X}", "ok": hr >= 0,
                "before": words(bytes(before)), "after": words(bytes(after)),
                "changed": bytes(before) != bytes(after)}
    finally:
        release(effect)


def main() -> int:
    d3dx = load_d3dx()
    d3dx.D3DXCreateEffectCompiler.argtypes = [c_char_p, c_uint, c_void_p, c_void_p, wintypes.DWORD, c_void_p, c_void_p]
    d3dx.D3DXCreateEffect.argtypes = [c_void_p, c_char_p, c_uint, c_void_p, c_void_p, wintypes.DWORD, c_void_p, c_void_p, c_void_p]
    device = make_device()
    cases = []
    for declared in DECLARED:
        for authored in AUTHORED:
            try:
                cases.append(run_case(d3dx, device, declared, authored))
            except RuntimeError as error:
                cases.append({"declared": declared, "authored": authored, "error": str(error)})
    with open(sys.argv[1], "w", encoding="utf-8") as handle:
        json.dump({"runtime": d3dx._name, "cases": cases}, handle, indent=1)
    bad = [case for case in cases if "error" in case]
    print(f"cases {len(cases)} errors {len(bad)} runtime {d3dx._name}")
    for case in cases:
        if "error" in case:
            print(case["declared"], case["authored"], case["error"])
        else:
            print(f"declared {case['declared']:7} authored {case['authored']:7} -> {case['set_value_result']} changed={case['changed']}"
                  f" after={[round(w['float'], 4) for w in case['after']]}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
