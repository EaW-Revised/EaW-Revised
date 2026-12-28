"""Reads the battle camera and control groups a save keeps (docs/checkpoint-format.md "Battle view hints")."""
import struct
import zlib

PRESENTATION_HINTS = 0x8000


def section(data, wanted):
    """The bytes of one checkpoint section, or None."""
    if data[:8] == b"EAWRDFL1":
        data = zlib.decompress(data[12:])
    assert data[:8] == b"EAWRCKP\0", data[:8]
    at = 304
    for _ in range(struct.unpack_from("<I", data, 220)[0]):
        identity, _version, _flags, _reserved, length = struct.unpack_from("<HHHHQ", data, at)
        at += 16
        if identity == wanted:
            return data[at:at + length]
        at += length
    return None


class Reader:
    def __init__(self, data, at):
        self.data, self.at = data, at

    def take(self, layout):
        values = struct.unpack_from("<" + layout, self.data, self.at)
        self.at += struct.calcsize("<" + layout)
        return values

    def skip_counted(self, width=1):
        count = self.take("I")[0]  # read first: take() moves self.at
        self.at += count * width

    def camera(self):
        names = ("x", "y", "z", "zoom", "yaw", "fov")
        return dict(zip(names, self.take("6f")))

    def groups(self):
        groups = {}
        for key in range(10):
            members = list(self.take("%dQ" % self.take("I")[0]))
            if members:
                groups[key] = members
        assert self.at == len(self.data), "bytes after the control groups"
        return groups


def skirmish_view(data):
    """(camera or None, {key: [entity, ...]}) of a skirmish battle save."""
    hints = section(data, PRESENTATION_HINTS)
    assert hints[:8] == b"EAWRSKH\x04", hints[:8]
    reader = Reader(hints, 8)
    camera = reader.camera() if reader.take("I")[0] & 1 else None
    reader.skip_counted()  # the map's name
    reader.skip_counted()  # the scoring state
    return camera, reader.groups()


def campaign_view(data):
    """(conflict, seat, camera or None, groups) of a campaign save, or None when it shows no battle."""
    hints = section(data, PRESENTATION_HINTS)
    assert hints[:8] == b"EAWRUIS\x06", hints[:8]
    reader = Reader(hints, 41)
    reader.skip_counted(16)  # fleet positions
    reader.skip_counted()  # the automatic summary
    if not reader.take("B")[0]:
        return None
    conflict, seat, has_camera = reader.take("QIB")
    return conflict, seat, reader.camera() if has_camera else None, reader.groups()


def camera_differences(first, second, tolerance=1e-3):
    return {name: (first[name], second[name]) for name in first if abs(first[name] - second[name]) > tolerance}
