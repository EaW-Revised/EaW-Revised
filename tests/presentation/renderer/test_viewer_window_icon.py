"""The REAL icon of the viewer's window (owner requests 12-02 and 12-10; not a retail behaviour).

A separate chooser unit test proves which file is picked. This opt-in GPU case starts the
viewer on a GPU desktop the way a player does (front end), asks the OS for the icon the viewer's top-level window
carries (user32 WM_GETICON, the title-bar and taskbar icon), draws it into a bitmap and compares it with the pixels of
the expected .ico file (and of the other candidate): the actual icon must be nearer to the expected file than to the
other one. A stock start expects the Revised layer's revised.ico (a staged layer folder named by the settings file);
with the layer switched off it expects the viewer project's own copy; a start on the Remake mod expects that mod's own
icon file (EAWR_REMAKE_MOD_ROOT, skipped when unset). A mod whose "logo.ico" is really a Windows bitmap expects that
picture: once as a synthetic 8-bit bitmap, and once as Awakening of the Rebellion itself when the Workshop folder
beside the Remake holds it (skipped otherwise).

    pwsh tools/rig/Invoke-RigSuite.ps1 -Suite tests/presentation/renderer/test_viewer_window_icon.py -RemoteViewer

Evidence in EAWR_JOB_ICON_OUT (or a temp folder): the viewer log (it prints "EAWR window icon: ..."), the actual and
the expected icon as PNG, and a title-bar crop of the window (PrintWindow; it can be black on a private desktop).
"""
import ctypes
import json
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import time
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))

from test_viewer_window_title import MENU_UP_MARKER, ROOT, Win32, viewer_window

REVISED_ICON = ROOT / "tools" / "revised_icon" / "revised.ico"
SIZE = 32
AOTR_ID = "1397421866"


def synthetic_bitmap():
    """A 64x64 8-bit BMP: four solid quadrants, so any scaler gives the same colours."""
    palette = [(0, 0, 255), (0, 255, 255), (255, 0, 0), (255, 0, 255)]  # BGR
    rows = b"".join(bytes((2 if y >= 32 else 0) + (1 if x >= 32 else 0) for x in range(64)) for y in range(64))
    colours = b"".join(bytes(colour) + bytes(1) for colour in palette) + bytes(4 * (256 - len(palette)))
    offset = 14 + 40 + len(colours)
    return (b"BM" + struct.pack("<IHHI", offset + len(rows), 0, 0, offset)
            + struct.pack("<IiiHHIIiiII", 40, 64, 64, 1, 8, 0, len(rows), 0, 0, 0, 0) + colours + rows)


def bitmap_as_icon(bitmap, target):
    """The same picture as a real .ico (one 32-bit entry), so Windows can load it as the expected side."""
    offset = struct.unpack_from("<I", bitmap, 10)[0]
    header, width, height, _, bits = struct.unpack_from("<IiiHH", bitmap, 14)
    if bits != 8 or height <= 0:
        raise ValueError("expected a bottom-up 8-bit bitmap, got %d bit, height %d" % (bits, height))
    palette = bitmap[14 + header:offset]
    stride = (width + 3) // 4 * 4
    pixels = b"".join(palette[index * 4:index * 4 + 3] + bytes((255,))
                      for y in range(height) for index in bitmap[offset + y * stride:offset + y * stride + width])
    mask = bytes((width + 31) // 32 * 4 * height)
    entry = struct.pack("<IiiHHIIiiII", 40, width, height * 2, 1, 32, 0, len(pixels), 0, 0, 0, 0) + pixels + mask
    Path(target).write_bytes(struct.pack("<HHHBBBBHHII", 0, 1, 1, width % 256, height % 256, 0, 0, 1, 32,
                                         len(entry), 22) + entry)


def write_png(path, width, height, bgra):
    """A minimal RGBA PNG from top-down BGRA bytes."""
    rows = []
    for y in range(height):
        row = bytearray(b"\x00")
        for x in range(width):
            b, g, r, a = bgra[(y * width + x) * 4:(y * width + x) * 4 + 4]
            row += bytes((r, g, b, a))
        rows.append(bytes(row))
    raw = b"".join(rows)

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
                           + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


class IconReader:
    """Draws an HICON into a SIZE x SIZE top-down BGRA bitmap on a fixed opaque backdrop (so alpha compares fairly)."""

    def __init__(self):
        from ctypes import wintypes
        self.wintypes = wintypes
        self.user32 = ctypes.WinDLL("user32", use_last_error=True)
        self.gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
        u, g = self.user32, self.gdi32
        u.SendMessageW.restype = ctypes.c_ssize_t
        u.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT, ctypes.c_size_t, ctypes.c_ssize_t]
        u.GetDC.restype = wintypes.HDC
        u.GetDC.argtypes = [wintypes.HWND]
        u.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
        u.DrawIconEx.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_void_p, ctypes.c_int, ctypes.c_int,
                                 wintypes.UINT, ctypes.c_void_p, wintypes.UINT]
        u.CreateIconFromResourceEx.restype = ctypes.c_void_p
        u.CreateIconFromResourceEx.argtypes = [ctypes.c_void_p, wintypes.DWORD, wintypes.BOOL, wintypes.DWORD, ctypes.c_int,
                                               ctypes.c_int, wintypes.UINT]
        u.GetIconInfo.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        g.GetObjectW.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p]
        u.DestroyIcon.argtypes = [ctypes.c_void_p]
        u.PrintWindow.argtypes = [wintypes.HWND, wintypes.HDC, wintypes.UINT]
        u.GetWindowRect.argtypes = [wintypes.HWND, ctypes.c_void_p]
        g.CreateCompatibleDC.restype = wintypes.HDC
        g.CreateCompatibleDC.argtypes = [wintypes.HDC]
        g.CreateDIBSection.restype = ctypes.c_void_p
        g.CreateDIBSection.argtypes = [wintypes.HDC, ctypes.c_void_p, wintypes.UINT, ctypes.POINTER(ctypes.c_void_p),
                                       wintypes.HANDLE, wintypes.DWORD]
        g.SelectObject.restype = ctypes.c_void_p
        g.SelectObject.argtypes = [wintypes.HDC, ctypes.c_void_p]
        g.DeleteObject.argtypes = [ctypes.c_void_p]
        g.DeleteDC.argtypes = [wintypes.HDC]
        g.GdiFlush.argtypes = []

    def _bitmap_info(self, width, height):
        class Header(ctypes.Structure):
            _fields_ = [("size", ctypes.c_uint32), ("width", ctypes.c_int32), ("height", ctypes.c_int32),
                        ("planes", ctypes.c_uint16), ("bits", ctypes.c_uint16), ("compression", ctypes.c_uint32),
                        ("image_size", ctypes.c_uint32), ("x", ctypes.c_int32), ("y", ctypes.c_int32),
                        ("used", ctypes.c_uint32), ("important", ctypes.c_uint32)]
        header = Header(ctypes.sizeof(Header), width, -height, 1, 32, 0, 0, 0, 0, 0, 0)  # negative height = top-down
        return header

    def _draw(self, paint, width, height):
        screen = self.user32.GetDC(None)
        memory = self.gdi32.CreateCompatibleDC(screen)
        bits = ctypes.c_void_p()
        header = self._bitmap_info(width, height)
        bitmap = self.gdi32.CreateDIBSection(memory, ctypes.byref(header), 0, ctypes.byref(bits), None, 0)
        previous = self.gdi32.SelectObject(memory, bitmap)
        try:
            ctypes.memset(bits, 0x7F, width * height * 4)  # a mid-grey opaque backdrop
            paint(memory)
            self.gdi32.GdiFlush()
            return bytes(ctypes.string_at(bits, width * height * 4))
        finally:
            self.gdi32.SelectObject(memory, previous)
            self.gdi32.DeleteObject(bitmap)
            self.gdi32.DeleteDC(memory)
            self.user32.ReleaseDC(None, screen)

    def draw_icon(self, handle):
        return self._draw(lambda dc: self.user32.DrawIconEx(dc, 0, 0, handle, SIZE, SIZE, 0, None, 3), SIZE, SIZE)  # DI_NORMAL

    def window_icon(self, hwnd):
        """The window icon from WM_GETICON, preferring the big icon."""
        for kind in (1, 0, 2):  # ICON_BIG, ICON_SMALL, ICON_SMALL2
            handle = self.user32.SendMessageW(hwnd, 0x7F, kind, 0)  # WM_GETICON
            if handle:
                return handle
        return 0

    def icon_side(self, handle):
        """The pixel width Windows made this HICON."""
        wintypes = self.wintypes

        class Info(ctypes.Structure):
            _fields_ = [("icon", wintypes.BOOL), ("x", wintypes.DWORD), ("y", wintypes.DWORD),
                        ("mask", ctypes.c_void_p), ("color", ctypes.c_void_p)]

        class Bitmap(ctypes.Structure):
            _fields_ = [("kind", ctypes.c_long), ("width", ctypes.c_long), ("height", ctypes.c_long),
                        ("stride", ctypes.c_long), ("planes", ctypes.c_uint16), ("bits", ctypes.c_uint16),
                        ("data", ctypes.c_void_p)]

        info, bitmap = Info(), Bitmap()
        if not self.user32.GetIconInfo(handle, ctypes.byref(info)):
            raise RuntimeError("cannot read the icon's size")
        try:
            self.gdi32.GetObjectW(info.color, ctypes.sizeof(bitmap), ctypes.byref(bitmap))
            return bitmap.width
        finally:
            self.gdi32.DeleteObject(info.mask)
            self.gdi32.DeleteObject(info.color)

    def file_icon(self, path, side):
        """The file as the engine's native icon call shows it: not the entry drawn for this size, but the last one
        that is at least as wide and as deep as those before it (for most files the largest), shrunk by Windows."""
        data = Path(path).read_bytes()
        chosen, widest, deepest = None, 16, 0
        for index in range(struct.unpack_from("<H", data, 4)[0]):
            width, _, colours, _, _, _, size, offset = struct.unpack_from("<BBBBHHII", data, 6 + 16 * index)
            width, colours = width or 256, colours or 32768
            if width >= widest and colours >= deepest:
                chosen, widest, deepest = data[offset:offset + size], width, colours
        if chosen is None:
            raise RuntimeError("no icon entry in %s" % path)
        buffer = ctypes.create_string_buffer(chosen, len(chosen))
        handle = self.user32.CreateIconFromResourceEx(buffer, len(chosen), True, 0x00030000, side, side, 0)
        if not handle:
            raise RuntimeError("cannot load icon %s" % path)
        try:
            return self.draw_icon(handle)
        finally:
            self.user32.DestroyIcon(handle)

    def title_bar(self, hwnd, height=48):
        """The top `height` rows of the window drawn by PrintWindow(PW_RENDERFULLCONTENT); (width, bytes)."""
        rect = (ctypes.c_long * 4)()
        self.user32.GetWindowRect(hwnd, rect)
        width = rect[2] - rect[0]
        full_height = rect[3] - rect[1]
        data = self._draw(lambda dc: self.user32.PrintWindow(hwnd, dc, 2), width, full_height)
        return width, data[:width * height * 4], height


def distance(a, b):
    """Mean absolute difference over the colour channels (0 = identical, 255 = opposite)."""
    total = sum(abs(x - y) for i, (x, y) in enumerate(zip(a, b)) if i % 4 != 3)
    return total / (len(a) / 4 * 3)


def run_viewer(output, *, mod_root=None, revised_layer=True):
    """Start the front end like a player, wait for the menu, read the main window's icon; returns the evidence dict."""
    output.mkdir(parents=True, exist_ok=True)
    layer = output / "Revised"
    (layer / "Data").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(REVISED_ICON, layer / "revised.ico")
    settings = output / "settings.cfg"
    # The settings file needs its "eawr-settings <version>" header line, else the loader uses defaults.
    settings.write_text("eawr-settings 1\nrevised_layer_path=%s\nrevised_layer_enabled=%d\n"
                        % (layer.as_posix(), int(revised_layer)), encoding="utf-8")
    command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--render-thread", "separate", "--resolution", "1280x720",
               "--log-file", str(output / "engine.log"), "--path", str(ROOT / "apps/viewer/project"), "--",
               "--eawr-front-end", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
               "--eawr-report", str(output / "report.json"), "--eawr-settings-file", str(settings)]
    if mod_root:
        command += ["--eawr-mod-root", str(mod_root)]
    import subprocess
    win, reader = Win32(), IconReader()
    log_path = output / "viewer.log"
    evidence = {"command": command, "icon": None, "title_bar": None}
    with open(log_path, "wb") as log:
        process = subprocess.Popen(command, cwd=ROOT, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
        started = time.monotonic()
        try:
            while time.monotonic() - started < 150:
                text = log_path.read_text(encoding="utf-8", errors="replace")
                main = viewer_window(win.windows(win.tree(process.pid)))
                if MENU_UP_MARKER in text and main:
                    time.sleep(2.0)
                    main = viewer_window(win.windows(win.tree(process.pid))) or main
                    handle = reader.window_icon(main["hwnd"])
                    evidence["title"] = main["title"]
                    evidence["icon"] = reader.draw_icon(handle) if handle else None
                    evidence["side"] = reader.icon_side(handle) if handle else None
                    try:
                        width, data, height = reader.title_bar(main["hwnd"])
                        write_png(output / "title-bar.png", width, height, data)
                        evidence["title_bar"] = str(output / "title-bar.png")
                    except Exception as error:  # evidence only
                        evidence["title_bar_error"] = str(error)
                    break
                time.sleep(0.5)
        finally:
            for pid in sorted(win.tree(process.pid), reverse=True):
                subprocess.run(["taskkill", "/PID", str(pid), "/F", "/T"], capture_output=True, timeout=60)
    evidence["log"] = log_path.read_text(encoding="utf-8", errors="replace")
    return evidence, reader


@unittest.skipUnless(os.name == "nt" and os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT")
                     and os.environ.get("EAWR_GODOT_EXECUTABLE"),
                     "requires the viewer GPU lane (Windows desktop) and installed game data")
class ViewerWindowIconGpu(unittest.TestCase):
    def out(self, name):
        return Path(os.environ.get("EAWR_JOB_ICON_OUT") or tempfile.mkdtemp(prefix="viewer-icon-")).resolve() / name

    def check(self, name, expected, other, *, mod_root=None, revised_layer=True, log_marker):
        output = self.out(name)
        evidence, reader = run_viewer(output, mod_root=mod_root, revised_layer=revised_layer)
        self.assertIsNotNone(evidence["icon"], "the viewer window carried no icon: %s" % json.dumps(evidence, default=str)[:2000])
        want, alt = reader.file_icon(expected, evidence["side"]), reader.file_icon(other, evidence["side"])
        write_png(output / "icon-actual.png", SIZE, SIZE, evidence["icon"])
        write_png(output / "icon-expected.png", SIZE, SIZE, want)
        near, far = distance(evidence["icon"], want), distance(evidence["icon"], alt)
        summary = {"name": name, "expected": str(expected), "other": str(other), "distance_expected": round(near, 2),
                   "distance_other": round(far, 2), "icon_side": evidence["side"], "title": evidence.get("title"), "title_bar": evidence["title_bar"]}
        (output / "icon-probe.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
        print("EAWR icon probe: %s" % json.dumps(summary))
        self.assertIn(log_marker, evidence["log"].replace("\\", "/"), "the viewer did not name the chosen icon")
        self.assertLess(near, far, "the window icon is nearer the other candidate: %s" % json.dumps(summary))
        self.assertLess(near, 12.0, "the window icon differs from the expected file: %s" % json.dumps(summary))

    def test_stock_start_shows_the_revised_icon(self):
        # The other candidate is any different .ico of the repo (the Lua interpreter's), to tell the two apart.
        self.check("stock", REVISED_ICON, ROOT / "third_party" / "lua" / "etc" / "lua.ico",
                   log_marker="EAWR window icon: revised ")

    def test_layer_off_still_shows_the_revised_icon(self):
        self.check("layer-off", REVISED_ICON, ROOT / "third_party" / "lua" / "etc" / "lua.ico", revised_layer=False,
                   log_marker="EAWR window icon: revised res://revised.ico")

    def check_bitmap_mod(self, name, mod_root):
        output = self.out(name)
        output.mkdir(parents=True, exist_ok=True)
        expected = output / "expected-from-bitmap.ico"
        bitmap_as_icon((Path(mod_root) / "logo.ico").read_bytes(), expected)
        self.check(name, expected, REVISED_ICON, mod_root=mod_root, log_marker="EAWR window icon: mod ")

    def test_a_bitmap_named_ico_is_shown(self):
        mod = self.out("bitmap-mod-folder")
        (mod / "Data").mkdir(parents=True, exist_ok=True)
        (mod / "logo.ico").write_bytes(synthetic_bitmap())
        self.check_bitmap_mod("bitmap-mod", mod)

    def test_awakening_of_the_rebellion_shows_its_own_icon(self):
        remake = os.environ.get("EAWR_REMAKE_MOD_ROOT")
        mod = Path(remake).parent / AOTR_ID if remake else None
        if mod is None or not (mod / "logo.ico").is_file():
            self.skipTest("the Workshop folder beside the Remake does not hold %s" % AOTR_ID)
        self.check_bitmap_mod("aotr", mod)

    def test_mod_start_shows_the_mods_own_icon(self):
        mod = os.environ.get("EAWR_REMAKE_MOD_ROOT")
        if not mod or not Path(mod).is_dir():
            self.skipTest("EAWR_REMAKE_MOD_ROOT is not set")
        icons = sorted(Path(mod).glob("*.ico"), key=lambda p: (p.name.lower() != "icon.ico", p.name.lower()))
        if not icons:
            self.skipTest("the mod has no .ico at its root")
        self.check("remake", icons[0], REVISED_ICON, mod_root=mod, log_marker="EAWR window icon: mod ")


if __name__ == "__main__":
    unittest.main(verbosity=2)
