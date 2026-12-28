"""Synthetic PE files, plain or with a fake certificate table, for the signing and upload tests."""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "release"))
import sign_release  # noqa: E402


def make_pe(payload: bytes = b"code", overlay: bytes = b"", signed: bool = False) -> bytes:
    """A minimal PE32+ file: one 0x200-byte section, optional overlay, optionally already carrying a fake signature."""
    head = bytearray(0x200)
    head[0:2] = b"MZ"
    struct.pack_into("<I", head, 0x3C, 0x80)
    head[0x80:0x84] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", head, 0x84, 0x8664, 1, 0, 0, 0, 240, 0x22)
    opt = 0x98
    struct.pack_into("<H", head, opt, 0x20B)
    struct.pack_into("<I", head, opt + 60, 0x200)
    struct.pack_into("<I", head, opt + 108, 16)
    table = opt + 240
    head[table:table + 8] = b".text\0\0\0"
    struct.pack_into("<IIII", head, table + 8, 0x200, 0x1000, 0x200, 0x200)
    section = payload.ljust(0x200, b"\0")
    data = bytes(head) + section + overlay
    return fake_sign(data) if signed else data


def fake_sign(data: bytes, blob: bytes = b"FAKE-PKCS7") -> bytes:
    """Pad to 8 bytes, append a WIN_CERTIFICATE and point the certificate directory at it (what a signer does)."""
    out = bytearray(data)
    while len(out) % 8:
        out.append(0)
    offset = len(out)
    entry = struct.pack("<IHH", 8 + len(blob), 0x200, 2) + blob
    entry += b"\0" * (-len(entry) % 8)
    out += entry
    pe = sign_release.parse_pe(bytes(out[:65536]))
    struct.pack_into("<II", out, pe.cert_dir, offset, len(entry))
    struct.pack_into("<I", out, pe.checksum, 0xABCD)  # checksum changes too
    return bytes(out)
