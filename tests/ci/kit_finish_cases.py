import importlib.util
import json
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('finish_kit', ROOT / 'tools/release/finish_kit.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def windows_program(*libraries, loads_late=False, ends=True):
    """The smallest Windows x64 program whose import table names these libraries. `ends`: the table has its empty last record."""
    names, start = b'', 0x1000 + 20 * (len(libraries) + 1)
    table = b''
    for library in libraries:
        table += struct.pack('<5I', 0, 0, 0, start + len(names), 0)
        names += library.encode() + b'\0'
    data = (table + bytes(20) + names).ljust(0x200, b'\0')
    optional = bytearray(240)
    struct.pack_into('<H', optional, 0, 0x20b)
    struct.pack_into('<I', optional, 108, 16)
    struct.pack_into('<II', optional, 120, 0x1000, len(table) + 20 * ends)
    struct.pack_into('<II', optional, 112 + 13 * 8, 0x1000 * loads_late, 0x20 * loads_late)
    head = (b'MZ'.ljust(60, b'\0') + struct.pack('<I', 64) + b'PE\0\0' + struct.pack('<HHIIIHH', 0x8664, 1, 0, 0, 0, len(optional), 0x22)
            + optional + b'.rdata\0\0' + struct.pack('<IIIIIIHHI', len(data), 0x1000, len(data), 0x200, 0, 0, 0, 0, 0))
    return head.ljust(0x200, b'\0') + data


class FinishKitTests(unittest.TestCase):
    def test_release_finish_rejects_land_in_either_tree_and_missing_receipt(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            (root / 'cut.json').write_text(json.dumps({'ok': True}))
            plan = {'source': {'kit_sha': 'a' * 40, 'base_sha': 'b' * 40}, 'version': {'label': 'v1'},
                    'inputs': {'changes_sha256': ''}}
            for receipt in ({'land_skirmish': {'root': 1, 'viewer': 0}},
                            {'land_skirmish': {'root': 0, 'viewer': 1}}, {}):
                manifest = {'mode': 'release', 'plan': plan, 'plan_sha256': '', 'host': {'receipt': receipt}}
                argv = ['finish_kit.py', '--work', str(root), '--out-root', str(root / 'out'), '--reference', str(root)]
                with self.subTest(receipt=receipt), mock.patch.object(sys, 'argv', argv), \
                     mock.patch.object(module.kit_manifest, 'read', return_value=manifest):
                    self.assertEqual(module.main(), 4)
                self.assertIn('owner rule: releases require land skirmish disabled', (root / 'finish-report.txt').read_text())
                self.assertFalse((root / 'out').exists())

    def test_every_program_must_report_the_label_of_the_kit_or_preview(self):
        source = (ROOT / module.release_version.BUILD_LABEL).read_text(encoding='utf-8')
        kit = {'release_version': '0.3.16', 'label': '0.3.16-preview.2.kit.6'}
        programs = {'eawr_mods_service.exe': {kit['label']}, 'eawr_loadcheck.exe': {kit['label']}}
        self.assertEqual(module.label_problems('kit', kit, programs, source), [])
        plain = module.label_problems('kit', kit, {**programs, 'eawr_mods_service.exe': {'0.3.16'}}, source)
        self.assertEqual(plain, ['eawr_mods_service.exe calls itself 0.3.16, not 0.3.16-preview.2.kit.6'])
        self.assertIn('reports a plain version', module.label_problems('kit', kit, programs, 'kPreview = "-preview."')[0])
        for label in ('0.3.16', '0.3.16c', '0.3.16-kit.6', '0.3.16-preview.2'):
            with self.subTest(label=label):
                found = module.label_problems('kit', {**kit, 'label': label}, {'eawr_mods_service.exe': {label}}, source)
                self.assertIn('is refused: a kit is 0.3.16-preview.<P>.kit.<N>', found[0])
        preview = {'release_version': '0.3.16', 'label': '0.3.16-preview.2'}
        self.assertEqual(module.label_problems('release', preview, {'a.exe': {'0.3.16-preview.2'}}, ''), [])
        self.assertEqual(len(module.label_problems('release', preview, {'a.exe': {'0.3.16'}}, '')), 1)
        self.assertEqual(module.label_problems('release', {**preview, 'label': '0.3.16'}, {'a.exe': {'0.3.16'}}, ''), [])
        self.assertEqual(module.LABEL_RE.findall(b'0123456789abcdef0.3.16-preview.2.kit.6+' + b'a' * 40), [b'0.3.16-preview.2.kit.6'])

    def test_the_launcher_programs_carry_the_label_as_their_product_version(self):
        with tempfile.TemporaryDirectory() as tmp:
            top = pathlib.Path(tmp)
            for name, value in zip(module.PRODUCT_VERSION_FILES, ('0.3.16-preview.2.kit.6', '0.3.16')):
                (top / name).write_bytes(b'MZ..' + 'ProductVersion\0\0{}\0'.format(value).encode('utf-16-le') + b'tail')
            self.assertEqual(module.product_version_problems(top, '0.3.16-preview.2.kit.6'),
                             ['Revised Launcher.exe has the product version 0.3.16, not 0.3.16-preview.2.kit.6'])
            (top / 'EAWR.exe').unlink()
            self.assertEqual(len(module.product_version_problems(top, '0.3.16')), 1)

    def test_manifest_additions_are_reported_but_unlisted_and_removed_fail(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            top, ref = root / 'top', root / 'ref'
            for path in (top, ref):
                (path / 'Revised').mkdir(parents=True)
            (ref / 'Revised/old.xml').write_text('old')
            (ref / 'SHA256SUMS').write_text('x  Revised/old.xml\n')
            (top / 'Revised/new.xml').write_text('new')
            (top / 'Revised/extra.xml').write_text('extra')
            result = module.compare_layout(top, ref, ['SHA256SUMS'], manifest_files={'Revised/new.xml'})
            self.assertEqual(result['added_by_manifest'], ['Revised/new.xml'])
            self.assertEqual(result['added'], ['Revised/extra.xml'])
            self.assertEqual(result['removed'], ['Revised/old.xml'])

    def test_the_steam_stand_in_is_an_expected_addition_and_a_kit_must_hold_it(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            top, ref = root / 'top', root / 'ref'
            top.mkdir()
            ref.mkdir()
            (ref / 'EAWR.exe').write_text('old')
            (ref / 'SHA256SUMS').write_text('x  EAWR.exe\n')
            (top / 'EAWR.exe').write_text('old')
            self.assertIn('is missing from the kit', module.stand_in_problem(top))
            (top / module.STAND_IN).write_bytes(b'MZ some other program')
            self.assertIn('stand-in mark', module.stand_in_problem(top))
            (top / module.STAND_IN).write_bytes(b'MZ EAWR-STEAM-STANDIN-1')
            self.assertIsNone(module.stand_in_problem(top))
            # A reference cut before the stand-in existed does not list it; naming it as expected is what lets finish pass.
            self.assertEqual(module.compare_layout(top, ref, ['SHA256SUMS'])['added'], [module.STAND_IN])
            result = module.compare_layout(top, ref, ['SHA256SUMS'], manifest_files={module.STAND_IN})
            self.assertEqual((result['added'], result['added_by_manifest']), ([], [module.STAND_IN]))
            # It embeds no build identity, like the other launcher stubs.
            self.assertIn(module.STAND_IN, module.IDENTITYLESS)
            self.assertIn(module.STAND_IN, module.PDB_WARN_ONLY)
            import launcher_artifact
            self.assertEqual((module.STAND_IN, module.STAND_IN_MARK),
                             (launcher_artifact.STEAM_STAND_IN, launcher_artifact.STEAM_STAND_IN_MARK))

    def test_the_first_kit_with_a_movie_decoder_names_its_new_files(self):
        runbook = (ROOT / 'tools/release/KIT-RUNBOOK.md').read_text(encoding='utf-8')
        allow, binary = ['licenses/ffmpeg/*', 'sources/ffmpeg-*'], ['project/bin/av*-eawr-6?.dll', 'project/bin/eawr_movie.dll']
        for pattern in allow + binary:
            self.assertIn(pattern, runbook)
        with tempfile.TemporaryDirectory() as tmp:
            top, ref = pathlib.Path(tmp) / 'top', pathlib.Path(tmp) / 'ref'
            ref.mkdir()
            (ref / 'SHA256SUMS').write_text('')
            names = sorted(module.MOVIE_DECODER | {'licenses/ffmpeg/LICENSE.md', 'sources/ffmpeg-8.1.4.tar.xz'})
            for name in names:
                (top / name).parent.mkdir(parents=True, exist_ok=True)
                (top / name).write_text('new')
            self.assertEqual(module.compare_layout(top, ref, ['SHA256SUMS'])['added'], names)
            self.assertEqual(module.compare_layout(top, ref, ['SHA256SUMS', *allow], binary)['added'], [])
        self.assertEqual(module.refused_patterns(allow) + module.refused_by_name(allow, names) + module.refused_binary_allowances(binary), [])

    def translator_kit(self, tmp):
        """A kit folder with an invented package that has the reviewed lock's file names; returns (top, lock bytes, its hash)."""
        top = pathlib.Path(tmp) / 'top'
        lock = json.loads((ROOT / module.SHADER_RUNTIME_LOCK).read_text(encoding='utf-8'))
        for item in lock['files']:
            data = ('invented ' + item['path']).encode()
            item.update(sha256=module.kit_manifest.sha256_bytes(data), size=len(data))
            path = top / 'shader-runtime' / item['path']
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        data = json.dumps(lock).encode()
        (top / 'shader-runtime/manifest.json').write_bytes(data)
        (top / module.SHADER_RUNTIME_OFFER).write_bytes(b'invented SOURCE-OFFER.md')
        asked = module.kit_manifest.sha256_bytes(data)
        (top / module.HELPER).write_bytes(b'invented launcher')
        (top / 'runtime.json').write_text(json.dumps({'shader_runtime_manifest_sha256': asked}))
        return top, data, asked

    def test_a_kit_with_the_shader_translator_holds_every_file_of_the_lock(self):
        with tempfile.TemporaryDirectory() as tmp:
            top, lock, asked = self.translator_kit(tmp)
            files = module.shader_runtime_files(lock)
            self.assertEqual(module.shader_runtime_problems(top, lock, asked), [])
            for name in files:
                with self.subTest(missing=name):
                    data = (top / name).read_bytes()
                    (top / name).unlink()
                    self.assertEqual(module.shader_runtime_problems(top, lock, asked), [f'missing: {name}'])
                    (top / name).write_bytes(data + b'x')
                    self.assertEqual(module.shader_runtime_problems(top, lock, asked), [f'other bytes than the lock: {name}'])
                    (top / name).write_bytes(data)
            (top / module.HELPER).rename(top / 'helper')
            self.assertEqual(module.shader_runtime_problems(top, lock, asked),
                             [f"the translator's helper program is missing: {module.HELPER}"])
            (top / 'helper').rename(top / module.HELPER)
            (top / 'shader-runtime/extra.dll').write_bytes(b'x')
            self.assertEqual(module.shader_runtime_problems(top, lock, asked), ['not in the lock: shader-runtime/extra.dll'])
            (top / 'shader-runtime/extra.dll').unlink()
            self.assertIn('is not the one', module.shader_runtime_problems(top, lock + b' ', asked)[0])
            (top / 'runtime.json').write_text('{}')
            self.assertEqual(module.shader_runtime_problems(top, lock, asked), ['runtime.json does not name the package of the cut'])
            # Checked against the lock, the files are expected additions; nothing else is.
            ref = pathlib.Path(tmp) / 'ref'
            ref.mkdir()
            (ref / 'SHA256SUMS').write_text('')
            result = module.compare_layout(top, ref, ['SHA256SUMS'], manifest_files=set(files))
            self.assertEqual((result['added'], result['added_by_manifest']), ([module.HELPER, 'runtime.json'], sorted(files)))

    def test_the_exemptions_for_the_shader_translator_come_from_the_kits_own_lock(self):
        lock = json.dumps({'files': [{'path': 'new-library.dll', 'sha256': '0' * 64}, {'path': 'SOURCE-OFFER.md', 'sha256': '1' * 64}]}).encode()
        name = 'shader-runtime/new-library.dll'
        package = module.shader_runtime_binaries(lock)
        self.assertEqual(package, {name})
        self.assertEqual(module.shader_runtime_binaries(None), set())
        self.assertEqual(module.unexplained_binaries([name], set(), package), [])
        self.assertEqual(module.unexplained_binaries([name], set()), [name])
        with tempfile.TemporaryDirectory() as tmp:
            (pathlib.Path(tmp) / 'shader-runtime').mkdir()
            (pathlib.Path(tmp) / name).write_bytes(b'MZ library')
            self.assertEqual(list(module.describe_identityless(tmp, package)), [name])
            self.assertEqual(module.describe_identityless(tmp), {})

    def test_the_tool_starts_from_an_archive_of_the_tools_alone(self):
        # The tool itself asks to be run from `git archive` of the kit commit's tools, which has no third_party folder.
        with tempfile.TemporaryDirectory() as tmp:
            for part in ('tools/common', 'tools/release'):
                shutil.copytree(ROOT / part, pathlib.Path(tmp) / part, ignore=shutil.ignore_patterns('__pycache__'))
            done = subprocess.run([sys.executable, str(pathlib.Path(tmp) / 'tools/release/finish_kit.py'), '--help'],
                                  capture_output=True, text=True, timeout=120)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_a_program_that_reads_effect_source_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            top = pathlib.Path(tmp)
            names = ('EAWR.exe', 'project/bin/libeawr_viewer.windows.template_release.x86_64.dll', *module.OLD_HELPERS)
            for name in names:
                (top / name).parent.mkdir(parents=True, exist_ok=True)
                (top / name).write_bytes(b'MZ vkd3d_shader_compile')
            self.assertEqual(module.source_translation_problems(top), [])
            for name in names:
                (top / name).write_bytes(b'MZ vkd3d_shader_preprocess')
            self.assertEqual(module.source_translation_problems(top), [f'translates effects from source: {name}' for name in names])
        # The marker is the one the code uses, and only the code that reads source names it.
        found = [path.relative_to(ROOT).as_posix() for folder in ('src', 'include', 'apps') for path in (ROOT / folder).rglob('*.[ch]pp')
                 if 'vkd3d_shader_preprocess' in path.read_text(encoding='utf-8', errors='replace')]
        self.assertEqual(found, ['src/presentation/shader_stage/source.cpp'])

    def test_the_launcher_must_offer_the_helper_role_for_this_kit(self):
        label, commit = '0.3.16-preview.2.kit.8', 'a' * 40
        build = f'{label}+{commit}+gcsync12'

        def record(build, role=module.HELPER_ROLE_VERSION):
            return module.HELPER_ROLE.pack(module.HELPER_ROLE_MARK, role, 1, 1, 2, len(build), build.encode())

        def problems():
            return module.helper_role_problems(top, label, commit, ROOT / 'tools')

        with tempfile.TemporaryDirectory() as tmp:
            top = pathlib.Path(tmp)
            self.assertEqual(problems(), ['EAWR.exe is missing'])
            plain = windows_program('KERNEL32.dll', loads_late=True)
            (top / 'EAWR.exe').write_bytes(plain + record(build))
            self.assertEqual(problems(), [])
            viewer = top / 'project/bin/libeawr_viewer.windows.template_release.x86_64.dll'
            viewer.parent.mkdir(parents=True)
            for text, right in ((build, True), (build + '0', False), (build.replace('gcsync12', 'gcsync13'), False)):
                with self.subTest(viewer=text):
                    viewer.write_bytes(b'MZ 0123456789abcdef' + text.encode() + b'\0')
                    self.assertEqual(problems(), [] if right else [f'{viewer.name} belongs to another build than the helper role of EAWR.exe: {build}'])
            viewer.unlink()
            others = [label, build.replace(commit, 'b' * 40), build.replace('kit.8', 'kit.9'), build.replace('+gcsync', '+dirty+gcsync')]
            for data, found in ((plain, 'no build'), (plain + record(build)[:-1], 'no build'), (plain + record(build, 1), [(1, build)]),
                                (plain + record(build) + record(others[1]), sorted([(2, build), (2, others[1])])),
                                *((plain + record(other), [(2, other)]) for other in others)):
                with self.subTest(found=found):
                    (top / 'EAWR.exe').write_bytes(data)
                    self.assertEqual(problems(), [f'EAWR.exe offers the helper role for {found}, not for {label}+{commit}'])
            (top / 'EAWR.exe').write_bytes(windows_program('KERNEL32.dll', 'USER32.dll') + record(build))
            self.assertEqual(problems(), ['EAWR.exe loads user32.dll at its start; the helper role may need kernel32.dll only'])
            (top / 'EAWR.exe').write_bytes(b'MZ damaged' + record(build))
            self.assertEqual(problems(), ['EAWR.exe is refused: it is not a Windows x64 program or library'])
            (top / 'EAWR.exe').write_bytes(b'MZ cut short')
            self.assertEqual(problems(), [f'EAWR.exe offers the helper role for no build, not for {label}+{commit}',
                                          'EAWR.exe is refused: it is cut short or malformed'])
            (top / 'EAWR.exe').write_bytes(windows_program('KERNEL32.dll', ends=False) + record(build))
            self.assertEqual(problems(), ['EAWR.exe is refused: its import table has no end'])
            (top / 'EAWR.exe').write_bytes(plain + record(build))
            for name in module.OLD_HELPERS:
                with self.subTest(name=name):
                    (top / name).parent.mkdir(parents=True, exist_ok=True)
                    (top / name).write_bytes(b'MZ')
                    self.assertEqual(problems(), [f'{name} belongs into a source tree only'])
                    (top / name).unlink()
        # Both sides read the same record.
        source = (ROOT / 'src/presentation/shader_stage/helper_role.hpp').read_text(encoding='utf-8')
        self.assertIn(f'role_version = {module.HELPER_ROLE_VERSION}U;', source)
        self.assertIn(f'sizeof(RoleRecord) == {module.HELPER_ROLE.size}U', source)
        self.assertIn(', '.join(f"'{letter}'" for letter in module.HELPER_ROLE_MARK.rstrip(b'\0').decode()), source)

    def test_the_separate_helpers_may_be_gone_against_an_older_kit(self):
        with tempfile.TemporaryDirectory() as tmp:
            top, ref = pathlib.Path(tmp) / 'top', pathlib.Path(tmp) / 'ref'
            for folder, names in ((top, ['a.txt']), (ref, ['a.txt', *module.OLD_HELPERS, 'other.exe'])):
                for name in names:
                    (folder / name).parent.mkdir(parents=True, exist_ok=True)
                    (folder / name).write_bytes(b'x')
            self.assertEqual(module.compare_layout(top, ref, [])['removed'], ['other.exe'])

    def test_a_program_cut_short_anywhere_is_refused(self):
        # Two records, the empty last one and two names. Cut inside a record, it must not look like the end of the table.
        whole = windows_program('KERNEL32.dll', 'MSVCP140.dll')
        end = 0x200 + 3 * 20 + len('KERNEL32.dll') + len('MSVCP140.dll') + 2
        label = '0.3.16'

        def last(top):
            return module.helper_role_problems(top, label, 'a' * 40, ROOT / 'tools')[-1]

        with tempfile.TemporaryDirectory() as tmp:
            program = pathlib.Path(tmp) / module.HELPER
            for size in range(end):
                program.write_bytes(whole[:size])
                self.assertIn('is refused: ', last(tmp), size)
            program.write_bytes(whole[:end])
            self.assertIn('loads msvcp140.dll at its start', last(tmp))
            # The file is whole, but its section says that it ends earlier.
            for size in range(end - 0x200 + 1):
                shorter = bytearray(whole)
                struct.pack_into('<I', shorter, 64 + 24 + 240 + 16, size)
                program.write_bytes(shorter)
                self.assertIn('loads msvcp140.dll at its start' if size == end - 0x200 else 'is refused: its import table points outside the file', last(tmp), size)

    def test_a_lost_or_unnamed_shader_translator_is_refused_and_a_plain_kit_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            top, lock, asked = self.translator_kit(tmp)
            self.assertIn('did not name it', module.shader_runtime_problems(top, lock, None)[0])
            plain = pathlib.Path(tmp) / 'plain'
            plain.mkdir()
            (plain / 'runtime.json').write_text('{}')
            self.assertEqual(module.shader_runtime_problems(plain, lock, None), [])
            lost = module.shader_runtime_problems(plain, lock, asked)
            self.assertEqual(lost[0], 'runtime.json does not name the package of the cut')
            self.assertIn(module.HELPER, lost[1])
            for name in ('shader-runtime/libvkd3d-shader-1.dll', 'shader-runtime/licenses/vkd3d-LICENSE', 'shader-runtime/sources/vkd3d-2.1.tar.xz'):
                self.assertIn(name, lost[2])

    def test_assembly_swaps_launcher_and_preserves_player_files(self):
        import owner_kit as owner
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            player, launcher, result = root / 'player.zip', root / 'launcher.zip', root / 'out.zip'
            with zipfile.ZipFile(player, 'w') as archive:
                archive.writestr('old/launcher/old.txt', 'old')
                archive.writestr('old/Revised/file.xml', 'layer')
            with zipfile.ZipFile(launcher, 'w') as archive:
                archive.writestr('project.godot', 'new')
            readme, starter = root / 'README.txt', root / 'start.cmd'
            readme.write_text('readme')
            starter.write_text('start')
            owner.assemble(player, 'kit', result, launcher, readme, starter)
            with zipfile.ZipFile(result) as archive:
                self.assertEqual(set(archive.namelist()), {'kit/Revised/file.xml', 'kit/launcher/project.godot',
                                                          'kit/README.txt', 'kit/start.cmd'})
                self.assertEqual(archive.read('kit/launcher/project.godot'), b'new')
                self.assertEqual(archive.read('kit/Revised/file.xml'), b'layer')

    def test_existing_delivery_files_are_not_overwritten(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            for name in ('kit', 'kit.zip', 'kit.zip.sha256'):
                path = root / name
                path.write_bytes(b'keep')
                with self.assertRaisesRegex(SystemExit, 'refusing to overwrite'):
                    module.delivery_paths(root, 'kit')
                self.assertEqual(path.read_bytes(), b'keep')
                path.unlink()

    def test_readme_claims_land_only_from_what_the_host_counted_in_the_build(self):
        both = {'host': {'receipt': {'land_skirmish': {'root': 12, 'viewer': 7}}}}
        extras = ['CMakeLists.txt', 'apps/viewer/CMakeLists.txt']
        self.assertEqual(module.extras_text(extras, both),
                         'Extra files: `CMakeLists.txt`, `apps/viewer/CMakeLists.txt`. Land skirmish: ON in this kit.')
        self.assertEqual(module.extras_text([], both), 'Land skirmish: ON in this kit.')
        # a partial --extra: both overlay paths are listed, but the root build has no define: no claim
        partial = {'host': {'receipt': {'land_skirmish': {'root': 0, 'viewer': 7}}}}
        self.assertEqual(module.extras_text(extras, partial), 'Extra files: `CMakeLists.txt`, `apps/viewer/CMakeLists.txt`.')
        for manifest in ({}, {'host': {}}, {'host': {'receipt': {}}}, {'host': {'receipt': {'land_skirmish': {'root': 1, 'viewer': None}}}}):
            self.assertNotIn('Land skirmish', module.extras_text(extras, manifest))
        self.assertEqual(module.extras_text([], {}), '')

    def test_rejects_unsafe_archive_without_extracting_anything(self):
        for bad in ('../outside', '/absolute', 'C:/outside', 'a\\..\\outside'):
            with self.subTest(member=bad), tempfile.TemporaryDirectory() as tmp:
                root = pathlib.Path(tmp)
                archive = root / 'player.zip'
                with zipfile.ZipFile(archive, 'w') as z:
                    z.writestr('good/file', 'good')
                    z.writestr(bad, 'bad')
                target = root / 'target'
                with self.assertRaises(ValueError):
                    module.extract_player(archive, target)
                self.assertFalse(target.exists())

    def test_unbound_lua_report_has_one_line_per_host(self):
        baseline = b'{"schema_version": 1, "unbound": ["a|gh|global|X", "b|gh|global|X", "b|gh|member|Y", "a|th|global|Z"]}'
        self.assertEqual(module.unbound_lua_lines(baseline),
                         ['note: Lua unbound names, gh: 2', 'note: Lua unbound names, th: 1'])

    def test_garbled_baseline_degrades_to_a_warning(self):
        warning = ['note: Lua unbound names: baseline.json not readable at the kit commit']
        for label, content in (('missing', b''), ('not json', b'nope'), ('list', b'[1, 2]'), ('null', b'{"unbound": null}'),
                               ('missing key', b'{}'), ('non-string entry', b'{"unbound": [1]}'),
                               ('short key', b'{"unbound": ["a|b"]}')):
            with self.subTest(content=label), mock.patch.object(module.kit_manifest, 'git', return_value=content):
                self.assertEqual(module.unbound_lua_report(pathlib.Path('.'), 'abc'), warning)

    def test_readable_baseline_gives_the_host_lines(self):
        baseline = b'{"unbound": ["a|gh|global|X", "b|gh|member|Y"]}'
        with mock.patch.object(module.kit_manifest, 'git', return_value=baseline):
            self.assertEqual(module.unbound_lua_report(pathlib.Path('.'), 'abc'), ['note: Lua unbound names, gh: 2'])


if __name__ == '__main__':
    unittest.main()

