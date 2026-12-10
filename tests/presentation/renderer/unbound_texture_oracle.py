"""Records what the system effect runtime and a D3D9 device draw when an effect's texture parameter has no texture (legacy #9684).

Manual rig tool, not a test: it needs a Windows host with a Direct3D 9 hardware adapter and the system D3DX effect runtime
(d3dx9_43.dll, the one the stock effects came from); run it through tools/rig/Invoke-RigConsoleScript.ps1. The original binds a
texture parameter its material does not author as a null texture on the effect, every draw (debug-build evidence, see
docs/behaviour/unset-material-textures.md). This tool answers the remaining question: what a pixel stage that samples such a
stage returns. Each case is an invented effect (an alpha-gloss shaped pixel stage: RGB = 2 D.rgb x base.rgb + S x gloss.rgb) that
declares two texture parameters, leaves the second unset, sets it to null, or binds a solid texture, draws one quad into an
8 x 8 target and reads the centre pixel back. Only public API is used. No retail effect, code or data is read.

    python unbound_texture_oracle.py <out.json>
"""

from __future__ import annotations

import ctypes
from ctypes import POINTER, byref, c_void_p, c_uint, c_float, c_char_p, wintypes
import json
import struct
import sys

HR = ctypes.c_long

# IDirect3DDevice9 slots used here.
DEV_CREATE_TEXTURE, DEV_CREATE_RENDER_TARGET, DEV_GET_RT_DATA, DEV_CREATE_PLAIN = 23, 28, 32, 36
DEV_SET_RT, DEV_BEGIN_SCENE, DEV_END_SCENE, DEV_CLEAR = 37, 41, 42, 43
DEV_SET_TEXTURE, DEV_SET_FVF, DEV_DRAW_UP = 65, 89, 83
# ID3DXEffect slots used here (the base-effect SetTexture is slot 52).
FX_SET_TEXTURE, FX_SET_TECHNIQUE, FX_BEGIN, FX_BEGIN_PASS, FX_COMMIT, FX_END_PASS, FX_END = 52, 58, 63, 64, 65, 66, 67

FVF = 0x4 | 0x40 | 0x80 | 0x200  # XYZRHW | DIFFUSE | SPECULAR | TEX2
SIZE = 8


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


class Params(ctypes.Structure):
    _fields_ = [("BackBufferWidth", c_uint), ("BackBufferHeight", c_uint), ("BackBufferFormat", c_uint),
                ("BackBufferCount", c_uint), ("MultiSampleType", c_uint), ("MultiSampleQuality", wintypes.DWORD),
                ("SwapEffect", c_uint), ("hDeviceWindow", wintypes.HWND), ("Windowed", wintypes.BOOL),
                ("EnableAutoDepthStencil", wintypes.BOOL), ("AutoDepthStencilFormat", c_uint),
                ("Flags", wintypes.DWORD), ("FullScreen_RefreshRateInHz", c_uint), ("PresentationInterval", c_uint)]


class Identifier(ctypes.Structure):
    _fields_ = [("Driver", ctypes.c_char * 512), ("Description", ctypes.c_char * 512), ("DeviceName", ctypes.c_char * 32),
                ("DriverVersion", ctypes.c_longlong), ("VendorId", wintypes.DWORD), ("DeviceId", wintypes.DWORD),
                ("SubSysId", wintypes.DWORD), ("Revision", wintypes.DWORD), ("Guid", ctypes.c_ubyte * 16),
                ("WHQLLevel", wintypes.DWORD)]


class Vertex(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("x", c_float), ("y", c_float), ("z", c_float), ("rhw", c_float), ("diffuse", wintypes.DWORD),
                ("specular", wintypes.DWORD), ("u0", c_float), ("v0", c_float), ("u1", c_float), ("v1", c_float)]


class Rect(ctypes.Structure):
    _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long), ("right", ctypes.c_long), ("bottom", ctypes.c_long)]


class Locked(ctypes.Structure):
    _fields_ = [("Pitch", ctypes.c_int), ("pBits", c_void_p)]


class Device:
    def __init__(self) -> None:
        user32 = ctypes.WinDLL("user32")
        user32.CreateWindowExW.restype = wintypes.HWND
        user32.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD, c_uint, c_uint,
                                           c_uint, c_uint, wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, c_void_p]
        self.hwnd = user32.CreateWindowExW(0, "STATIC", "oracle", 0x80000000, 0, 0, 64, 64, None, None, None, None)
        if not self.hwnd:
            raise RuntimeError("CreateWindowEx failed")
        d3d9 = ctypes.WinDLL("d3d9.dll")
        d3d9.Direct3DCreate9.restype = c_void_p
        self.d3d = c_void_p(d3d9.Direct3DCreate9(32))
        if not self.d3d.value:
            raise RuntimeError("Direct3DCreate9 failed")
        identifier = Identifier()
        check(vt(self.d3d, 5, HR, c_uint, wintypes.DWORD, c_void_p)(self.d3d, 0, 0, byref(identifier)), "GetAdapterIdentifier")
        self.adapter = {"description": identifier.Description.decode(errors="replace"),
                        "driver": identifier.Driver.decode(errors="replace"), "vendor_id": identifier.VendorId,
                        "device_id": identifier.DeviceId,
                        "driver_version": ".".join(str((identifier.DriverVersion >> shift) & 0xFFFF) for shift in (48, 32, 16, 0))}
        self.device = c_void_p()
        failures = []
        for size, fmt, flags in ((64, 0, 0x42), (64, 0, 0x22), (0, 0, 0x42), (0, 0, 0x22), (64, 22, 0x42)):
            params = Params(size, size, fmt, 1, 0, 0, 1, self.hwnd, True, False, 0, 0, 0, 0)
            hr = vt(self.d3d, 16, HR, c_uint, c_uint, wintypes.HWND, wintypes.DWORD, c_void_p, c_void_p)(
                self.d3d, 0, 1, self.hwnd, flags, byref(params), byref(self.device))
            if hr >= 0:
                break
            failures.append(f"size {size} fmt {fmt} flags {flags:#x}: 0x{hr & 0xFFFFFFFF:08X}")
        if not self.device.value:
            raise RuntimeError("CreateDevice (HAL) failed: " + "; ".join(failures))
        self.target = c_void_p()
        check(vt(self.device, DEV_CREATE_RENDER_TARGET, HR, c_uint, c_uint, c_uint, c_uint, wintypes.DWORD, wintypes.BOOL,
                 c_void_p, c_void_p)(self.device, SIZE, SIZE, 21, 0, 0, False, byref(self.target), None), "CreateRenderTarget")
        self.plain = c_void_p()
        check(vt(self.device, DEV_CREATE_PLAIN, HR, c_uint, c_uint, c_uint, c_uint, c_void_p, c_void_p)(
            self.device, SIZE, SIZE, 21, 2, byref(self.plain), None), "CreateOffscreenPlainSurface")
        check(vt(self.device, DEV_SET_RT, HR, c_uint, c_void_p)(self.device, 0, self.target), "SetRenderTarget")

    def solid_texture(self, rgba: tuple[int, int, int, int]) -> c_void_p:
        texture = c_void_p()
        check(vt(self.device, DEV_CREATE_TEXTURE, HR, c_uint, c_uint, c_uint, wintypes.DWORD, c_uint, c_uint, c_void_p, c_void_p)(
            self.device, 4, 4, 1, 0, 21, 1, byref(texture), None), "CreateTexture")
        locked = Locked()
        check(vt(texture, 19, HR, c_uint, c_void_p, c_void_p, wintypes.DWORD)(texture, 0, byref(locked), None, 0), "LockRect")
        texel = bytes((rgba[2], rgba[1], rgba[0], rgba[3]))
        for y in range(4):
            ctypes.memmove(locked.pBits + y * locked.Pitch, texel * 4, 16)
        check(vt(texture, 20, HR, c_uint)(texture, 0), "UnlockRect")
        return texture

    def draw(self, effect: c_void_p, diffuse: int, specular: int) -> tuple[int, int, int, int]:
        dev = self.device
        check(vt(dev, DEV_CLEAR, HR, wintypes.DWORD, c_void_p, wintypes.DWORD, wintypes.DWORD, c_float, wintypes.DWORD)(
            dev, 0, None, 1, 0xFF336699, 1.0, 0), "Clear")
        check(vt(dev, DEV_BEGIN_SCENE, HR)(dev), "BeginScene")
        check(vt(dev, DEV_SET_FVF, HR, wintypes.DWORD)(dev, FVF), "SetFVF")
        passes = c_uint()
        check(vt(effect, FX_BEGIN, HR, c_void_p, wintypes.DWORD)(effect, byref(passes), 0), "Effect::Begin")
        check(vt(effect, FX_BEGIN_PASS, HR, c_uint)(effect, 0), "Effect::BeginPass")
        e = SIZE - 0.5
        quad = (Vertex * 6)(*[Vertex(x, y, 0.5, 1.0, diffuse, specular, u, v, u, v) for x, y, u, v in (
            (-0.5, -0.5, 0, 0), (e, -0.5, 1, 0), (-0.5, e, 0, 1), (e, -0.5, 1, 0), (e, e, 1, 1), (-0.5, e, 0, 1))])
        check(vt(dev, DEV_DRAW_UP, HR, c_uint, c_uint, c_void_p, c_uint)(dev, 4, 2, quad, ctypes.sizeof(Vertex)), "DrawPrimitiveUP")
        check(vt(effect, FX_END_PASS, HR)(effect), "Effect::EndPass")
        check(vt(effect, FX_END, HR)(effect), "Effect::End")
        check(vt(dev, DEV_END_SCENE, HR)(dev), "EndScene")
        check(vt(dev, DEV_GET_RT_DATA, HR, c_void_p, c_void_p)(dev, self.target, self.plain), "GetRenderTargetData")
        locked = Locked()
        check(vt(self.plain, 13, HR, c_void_p, c_void_p, wintypes.DWORD)(self.plain, byref(locked), None, 0x10), "LockRect readback")
        row = ctypes.string_at(locked.pBits + (SIZE // 2) * locked.Pitch, SIZE * 4)
        vt(self.plain, 14, HR)(self.plain)
        b, g, r, a = row[(SIZE // 2) * 4: (SIZE // 2) * 4 + 4]
        return r, g, b, a


EFFECT_HEAD = """texture BaseTexture; texture GlossTexture;
sampler BaseSampler = sampler_state { Texture = <BaseTexture>; MinFilter = POINT; MagFilter = POINT; MipFilter = NONE;
    AddressU = CLAMP; AddressV = CLAMP; };
sampler GlossSampler = sampler_state { Texture = <GlossTexture>; MinFilter = POINT; MagFilter = POINT; MipFilter = NONE;
    AddressU = CLAMP; AddressV = CLAMP; };
"""
STATE = ("AlphaBlendEnable = FALSE; ZEnable = FALSE; ZWriteEnable = FALSE; CullMode = NONE; Lighting = FALSE; FogEnable = FALSE;"
         " AlphaTestEnable = FALSE; ")
PS_GLOSS = ("PixelShader = asm { ps_1_1 tex t0 tex t1 mul_x2 r0.rgb, v0, t0 mad r0.rgb, v1, t1, r0 +mul r0.a, v0, t0 };")
PS_PROBE = "PixelShader = asm { ps_1_1 tex t0 tex t1 mov r0, t1 };"
PS14_PROBE = "PixelShader = asm { ps_1_4 texld r0, t0 texld r1, t1 mov r0, r1 };"
HLSL_PS20_PROBE = "float4 PS(float2 t : TEXCOORD0) : COLOR { return tex2D(GlossSampler, t); }\n"
HLSL_PS20 = ("float4 PS(float4 d : COLOR0, float4 s : COLOR1, float2 t : TEXCOORD0) : COLOR {"
             " return 2.0 * d * tex2D(BaseSampler, t) + s * tex2D(GlossSampler, t); }\n")


def effect_source(pixel_stage: str, hlsl: str = "") -> str:
    return (EFFECT_HEAD + hlsl + "technique T { pass P0 { Sampler[0] = (BaseSampler); Sampler[1] = (GlossSampler); "
            + STATE + pixel_stage + " } }\n")


def compile_and_create(d3dx, device: Device, source: str) -> c_void_p:
    effect, errors = c_void_p(), c_void_p()
    data = source.encode()
    hr = d3dx.D3DXCreateEffect(device.device, data, len(data), None, None, 0, None, byref(effect), byref(errors))
    if hr < 0:
        message = buffer_bytes(errors).decode(errors="replace") if errors.value else ""
        raise RuntimeError(f"D3DXCreateEffect failed 0x{hr & 0xFFFFFFFF:08X}: {message}")
    return effect


def main() -> int:
    d3dx = load_d3dx()
    d3dx.D3DXCreateEffect.argtypes = [c_void_p, c_char_p, c_uint, c_void_p, c_void_p, wintypes.DWORD, c_void_p, c_void_p, c_void_p]
    device = Device()
    base = device.solid_texture((128, 128, 128, 255))
    black = device.solid_texture((0, 0, 0, 255))
    white = device.solid_texture((255, 255, 255, 255))
    mid = device.solid_texture((64, 128, 192, 255))
    textures = {"unset": None, "null": None, "black": black, "white": white, "mid": mid}
    stages = {
        "ps11_gloss": effect_source(PS_GLOSS),
        "ps11_probe_t1": effect_source(PS_PROBE),
        "ps14_probe_t1": effect_source(PS14_PROBE),
        "ps20_gloss": effect_source("PixelShader = compile ps_2_0 PS();", HLSL_PS20),
        "ps20_probe_t1": effect_source("PixelShader = compile ps_2_0 PS();", HLSL_PS20_PROBE),
    }
    # D (diffuse) = (0.5, 0.5, 0.5, 1), S (specular) = (0.25, 0.5, 0.75, 0); base = 0.5 grey, so 2 D base = 0.5 grey.
    diffuse, specular = 0xFF808080, 0x00406080
    cases = []
    for stage_name, source in stages.items():
        try:
            effect = compile_and_create(d3dx, device, source)
        except RuntimeError as error:
            cases.append({"stage": stage_name, "error": str(error)})
            continue
        try:
            check(vt(effect, FX_SET_TECHNIQUE, HR, c_char_p)(effect, b"T"), "SetTechnique")
            check(vt(effect, FX_SET_TEXTURE, HR, c_char_p, c_void_p)(effect, b"BaseTexture", base), "SetTexture base")
            for name, texture in textures.items():
                if name != "unset":
                    check(vt(effect, FX_SET_TEXTURE, HR, c_char_p, c_void_p)(effect, b"GlossTexture", texture), f"SetTexture {name}")
                cases.append({"stage": stage_name, "gloss": name, "rgba": list(device.draw(effect, diffuse, specular))})
        except RuntimeError as error:
            cases.append({"stage": stage_name, "error": str(error)})
        finally:
            release(effect)
    result = {"runtime": d3dx._name, "adapter": device.adapter, "diffuse": hex(diffuse), "specular": hex(specular),
              "base_rgba": [128, 128, 128, 255], "cases": cases}
    with open(sys.argv[1], "w", encoding="utf-8") as handle:
        json.dump(result, handle, indent=1)
    print(json.dumps(result["adapter"]))
    for case in cases:
        print(case)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
