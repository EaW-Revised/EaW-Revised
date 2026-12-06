"""Draft GPU regression: opaque backdrop beyond a nearer sky panel."""
import os
import pathlib
import struct
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tests/presentation/renderer'))
from space_map_test_support import SpaceMapRunner, decode_png, fixture, scene_fixture


def rewrite(blob, fn):
    out = bytearray()
    offset = 0
    while offset < len(blob):
        kind, word = struct.unpack_from('<II', blob, offset)
        length = word & 0x7fffffff
        data = blob[offset + 8:offset + 8 + length]
        if word & 0x80000000:
            data = rewrite(data, fn)
        data = fn(kind, data)
        out += struct.pack('<II', kind, len(data) | (word & 0x80000000)) + data
        offset += 8 + length
    return bytes(out)


def one_quad(shader, surface, fields):
    old = fixture.SURFACES
    try:
        fixture.SURFACES = [surface]
        return fixture.alo_bytes([shader], materials=[fields])
    finally:
        fixture.SURFACES = old


def body_with_rim(body, rim, fields):
    old = fixture.SURFACES
    try:
        fixture.SURFACES = [body, rim]
        return fixture.alo_bytes(['Planet_Deathstar.fx', 'MeshAdditive.fx'], materials=[fields,
            [('Color', (0.2, 0.4, 0.8, 1.0)), ('UVScrollRate', (0.0, 0.0, 0.0, 0.0))]])
    finally:
        fixture.SURFACES = old


@unittest.skipUnless(os.environ.get('EAWR_GODOT_VIEWER_RUNTIME_TEST'), 'GPU viewer required')
class HorizonSkyDepth(SpaceMapRunner, unittest.TestCase):
    def test_far_planet_remains_in_front_of_nearer_sky(self):
        with tempfile.TemporaryDirectory(prefix='eawr-sky-depth-') as temporary:
            directory = pathlib.Path(temporary)
            root = fixture.write_fixture_root(directory / 'fixture', 'meshgloss')
            data = root / 'GameData/Data'
            models, textures = data / 'Art/Models', data / 'Art/Textures'
            # Environment objects receive a quarter-turn from model to source space.
            sky = ('Sky', 'eawr_space_a.tga', (60000, -60000, 60000), (0, 120000, 0), (0, 0, -120000))
            body = ('Planet', 'eawr_space_b.dds', (80000, -15000, 15000), (0, 30000, 0), (0, 0, -30000))
            rim = ('Rim', 'eawr_space_b.dds', (80000, -18000, 18000), (0, 36000, 0), (0, 0, -3000))
            (models / fixture.SKY_MODEL).write_bytes(one_quad('MeshGloss.fx', sky, fixture.MESHGLOSS[0]))
            fields = [('CityColor', (0.0, 0.0, 0.0)), ('Atmosphere', (0.0, 0.0, 0.0, 0.0)),
                      ('CloudScrollRate', 0.0), ('ambient_factor', 1.0), ('light_factor', 0.0), ('fill_factor', 0.0)]
            planet = body_with_rim(body, rim, fields)
            def parameter(name, texture):
                return scene_fixture._chunk(0x10105, scene_fixture._mini(1, scene_fixture._cstring(name))
                                            + scene_fixture._mini(2, scene_fixture._cstring(texture)))
            def add_samplers(kind, blob):
                if kind != 0x10100 or b'Planet_Deathstar.fx' not in blob:
                    return blob
                return blob + b''.join(parameter(n, t) for n, t in (
                    ('NormalTexture', 'eawr_normal.tga'), ('CloudTexture', 'eawr_cloud.tga'),
                    ('CloudNormalTexture', 'eawr_normal.tga')))
            (models / 'eawr_far_planet.alo').write_bytes(rewrite(planet, add_samplers))
            fixture.write_effect_presence(data, ['Planet_Deathstar.fx', 'MeshGloss.fx', 'MeshAdditive.fx'])
            (textures / 'eawr_normal.tga').write_bytes(fixture.tga_bytes([(128, 128, 255)] * 4))
            cloud = bytearray(fixture.tga_bytes([(0, 0, 0)] * 4))
            cloud[21::4] = bytes(len(cloud[21::4]))
            (textures / 'eawr_cloud.tga').write_bytes(cloud)
            objects = data / 'XML/eawr_space_objects.xml'
            objects.write_text(objects.read_text().replace('</SpaceProps>',
                '<SpaceProp Name="EAWR_FAR_PLANET"><Space_Model_Name>eawr_far_planet.alo</Space_Model_Name>'
                '<In_Background>Yes</In_Background></SpaceProp></SpaceProps>'), encoding='utf-8')
            original = (data / 'Art/Maps/EAWR_SPACE_SYNTHETIC.TED').read_bytes()
            def prepare(show_sky):
                def edit(kind, blob):
                    if kind == 1200:
                        return (scene_fixture._mini(0, struct.pack('<I', 700))
                                + scene_fixture._mini(1, struct.pack('<I', fixture.type_crc('EAWR_FAR_PLANET')))
                                + scene_fixture._mini(4, struct.pack('<3f', 0, 0, 0))
                                + scene_fixture._mini(5, struct.pack('<3f', 0, 0, 0)))
                    if kind == 6 and not show_sky:
                        cursor, kept = 0, bytearray()
                        while cursor < len(blob):
                            key, length = struct.unpack_from('BB', blob, cursor)
                            if key not in (0x19, 0x1a):
                                kept += blob[cursor:cursor + 2 + length]
                            cursor += 2 + length
                        return bytes(kept)
                    return blob
                return rewrite(original, edit)
            map_path = data / 'Art/Maps/EAWR_SPACE_SYNTHETIC.TED'
            images = []
            for name, enabled in [('without-sky', False), ('with-sky', True)]:
                map_path.write_bytes(prepare(enabled))
                code, report, capture = self._run(root, fixture.MAP_LOGICAL_PATH, directory, name,
                    ('--eawr-populate', '--eawr-space-camera', '0,0,0,0,0,-1,0,1,0,60,1,200000'))
                self.assertEqual(code, 0, report.get('failure'))
                self.assertTrue(any(x.get('object') == 'EAWR_FAR_PLANET' and x.get('status') == 'drawn'
                                    for x in report['space']['surfaces']))
                self.assertTrue(any(x.get('object') == 'EAWR_FAR_PLANET' and x.get('mesh') == 'Rim'
                                    and x.get('status') == 'drawn' for x in report['space']['surfaces']))
                if enabled:
                    self.assertTrue(any(x.get('role') == 'primary_sky' and x.get('status') == 'drawn'
                                        for x in report['space']['surfaces']))
                images.append(decode_png(capture.read_bytes()))
            w, h, reference = images[0]
            observed = images[1][2]
            samples = [(x, y) for y in range(h * 2 // 5, h * 3 // 5, 4)
                       for x in range(w * 21 // 50, w * 29 // 50, 4)]
            clear = reference[0][0]
            self.assertGreater(sum(max(abs(a - b) for a, b in zip(reference[y][x], clear)) > 8
                                   for x, y in samples), len(samples) // 2,
                               'the opaque reference must be visible over the clear colour')
            self.assertLess(sum(max(abs(a - b) for a, b in zip(reference[y][x], observed[y][x])) > 3
                                for x, y in samples), len(samples) // 100)
            self.assertGreater(sum(max(abs(a - b) for a, b in zip(reference[y][x], observed[y][x])) > 3
                                   for y in range(0, h, 8) for x in range(0, w, 8)), 100)
