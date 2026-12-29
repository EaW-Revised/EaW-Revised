#!/usr/bin/env python3
"""Cut a labelled owner kit using the Windows build pool."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys
import tempfile
import tarfile
import time
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools/common'))
import hidden_console
hidden_console.install()
sys.path.insert(0, str(ROOT / 'tools/release'))
sys.path.insert(0, str(ROOT / 'tools/offload'))
sys.path.insert(0, str(ROOT / 'tools'))
import build_hosts
import eawr_host_paths
from ffmpeg_package import package as movie_decoder_package
from shader_runtime_package import package as shader_runtime_package
import host_package
import kit_engine
import kit_manifest
import launcher_artifact
import linux_viewer_build
import release_version
import rig_transfer

TARGETS = ('sim_headless sim_bench path_bench asset_scan asset_validate xml_scan scene_scan sky_scan unit_scan '
           'script_smoke hud_movie_prepare eawr_launcher eawr_mods_start eawr_mods_service eawr_loadcheck').split()
SHADER_RUNTIME_LOCK = 'third_party/shader_runtime/lock.json'


def git(*args, env=None, data=None):
    return subprocess.run(['git', '-C', str(ROOT), *args], input=data, capture_output=True,
                          env=env, check=True).stdout.decode().strip()


GROUPING_OPTION = 'option(EAWR_ENABLE_KIT_FLEET_GROUPING '
LAND_OPTION = 'option(EAWR_ENABLE_LAND_SKIRMISH '
LAND_FILES = ('CMakeLists.txt', 'apps/viewer/CMakeLists.txt')
LAND_NOTE = ('# Owner kit overlay: land skirmish ON for this configure. A normal variable shadows the cache, so a reused build\n'
             '# tree that cached OFF cannot override it and nothing stays cached for the next job on that host.\n')


def land_overlay(base, skip=(), *, land=True, grouping=False):
    """The kit's land-skirmish-ON overlay: for the root and the viewer CMakeLists.txt of `base`, one normal variable set right
    after the option line (changing the option default would not reach a persistent build tree whose cache holds OFF)."""
    files = {}
    for name in LAND_FILES:
        if name in skip:
            continue
        lines = git('show', f'{base}:{name}').split('\n')
        for enabled, option, name_of_rule in ((land, LAND_OPTION, 'land skirmish'),
                                               (grouping, GROUPING_OPTION, 'fleet grouping')):
            if not enabled:
                continue
            found = [i for i, line in enumerate(lines) if line.startswith(option)]
            if len(found) != 1:
                raise ValueError(f'{name} at {base[:12]} has no single {name_of_rule} option line')
            setting = option.split('(')[1].strip()
            note = LAND_NOTE.splitlines() if option == LAND_OPTION else []
            lines[found[0] + 1:found[0] + 1] = note + [f'set({setting} ON)']
        files[name] = ('\n'.join(lines) + '\n').encode()
    return files


def check_land_built(receipt):
    """An owner kit asked for land skirmish ON must have it in the build: the host receipt counts the compile define in the root
    and the viewer build trees. Anything else fails the cut (a partial --extra, an overlay that missed the configured tree)."""
    if kit_manifest.land_skirmish_built(receipt):
        return
    counted = receipt.get('land_skirmish') if isinstance(receipt, dict) else None
    raise ValueError(f'land skirmish is not in the build: the host counted {counted!r} EAWR_LAND_SKIRMISH=1 defines in the root and '
                     'viewer build rules, both must be above 0 (a replaced --extra CMakeLists.txt without the ON line? a host script '
                     'older than the receipt field needs --extra tools/release/host_package.py; --no-land-skirmish for an OFF kit)')


def check_grouping_built(receipt):
    counts = receipt.get('fleet_grouping') if isinstance(receipt, dict) else None
    if not isinstance(counts, dict) or not all(type(counts.get(k)) is int and counts[k] > 0 for k in ('root', 'viewer')):
        raise ValueError('owner kit requires fleet grouping enabled in both build trees')


def kit_commit(base, label, pin, extras, land=False, grouping=False):
    files = {'tools/release/kit-label.txt': (label + '\n').encode(),
             'config/launcher-pin.json': pin.read_bytes()}
    if land or grouping:
        files.update(land_overlay(base, land=land, grouping=grouping, skip={destination for _, destination in extras}))
    for source, destination in extras:
        path = PurePosixPath(destination)
        if path.is_absolute() or '..' in path.parts or not path.parts or '\\' in destination or ':' in destination:
            raise ValueError(f'unsafe extra path: {destination}')
        if destination in files:
            raise ValueError(f'duplicate extra path: {destination}')
        files[destination] = source.read_bytes()
    with tempfile.TemporaryDirectory(prefix='eawr-kit-index-') as temp:
        env = dict(os.environ, GIT_INDEX_FILE=str(Path(temp) / 'index'))
        git('read-tree', base, env=env)
        for name, content in files.items():
                # --path applies the repository's line-ending rules, so a CRLF working-tree file is stored as the LF blob a commit has.
            blob = git('hash-object', '-w', '--path', name, '--stdin', data=content)
            git('update-index', '--add', '--cacheinfo', f'100644,{blob},{name}', env=env)
        tree = git('write-tree', env=env)
    env = dict(os.environ)
    env.setdefault('GIT_AUTHOR_NAME', 'EAWR Kit Builder')
    env.setdefault('GIT_AUTHOR_EMAIL', 'noreply@example.invalid')
    env.setdefault('GIT_COMMITTER_NAME', env['GIT_AUTHOR_NAME'])
    env.setdefault('GIT_COMMITTER_EMAIL', env['GIT_AUTHOR_EMAIL'])
    return git('commit-tree', tree, '-p', base, '-m', f'Kit {label}: label and launcher pin', env=env)


def engine_identity(base):
    """The pinned engine label and file hashes of the base commit."""
    return kit_engine._default_files(json.loads(git('show', base + ':tools/engine_pins.json')))


def linux_engine_identity(base):
    """The patched Linux x64 engine label and file hashes of the base commit (the Linux x64 player's engine)."""
    return kit_manifest.linux_engine_identity(json.loads(git('show', base + ':tools/engine_pins.json')))


def verify_engine(source, base):
    pins = json.loads(git('show', base + ':tools/engine_pins.json'))
    label, files = kit_engine._default_files(pins)
    for name, digest in files.items():
        path = source / name
        if not path.is_file():
            raise FileNotFoundError(f'missing pinned engine input: {path}')
        identity = kit_engine.guard.identify(path, pins)
        if not identity['patched'] or identity['label'] != label or identity['sha256'] != digest:
            raise ValueError(f'engine input does not match the cut pin: {name}')


def parse_files(path):
    raw = path.read_bytes()
    if raw.startswith(b'\xef\xbf\xbd\xef\xbf\xbd'):
        # A previously fetched UTF-16 log may have had its BOM damaged by an older client.
        data = raw.decode('utf-8', 'replace').replace('\x00', '')
    elif raw.startswith((b'\xff\xfe', b'\xfe\xff')):
        data = raw.decode('utf-16')
    elif len(raw) >= 4 and raw[1::2].count(0) > len(raw) // 4:
        data = raw.decode('utf-16le')
    else:
        data = raw.decode('utf-8-sig')
    return re.findall(r'EAWR-RELEASE FILE (\S.*?) (\d+) ([0-9a-f]{64})\s*$', data, re.M)


def parse_receipt(path):
    """The one-line host receipt a pool host prints (host_package.py receipt) in the package log."""
    raw = path.read_bytes()
    if raw.startswith((b'\xff\xfe', b'\xfe\xff')):
        data = raw.decode('utf-16')
    elif len(raw) >= 4 and raw[1::2].count(0) > len(raw) // 4:
        data = raw.decode('utf-16le')
    else:
        data = raw.decode('utf-8-sig', 'replace')
    lines = [line[len(host_package.RECEIPT_LINE):] for line in data.splitlines() if line.startswith(host_package.RECEIPT_LINE)]
    if len(lines) != 1:
        raise ValueError(f'the package log must hold exactly one host receipt line, found {len(lines)}')
    return json.loads(lines[0])


def extract_cross_player(bundle, fetched):
    fetched.mkdir()
    with tarfile.open(bundle, 'r:gz') as archive:
        players = [m for m in archive.getmembers() if m.isfile() and
                   re.fullmatch(r'package/[^/]+-player\.zip', m.name)]
        sums = [m for m in archive.getmembers() if m.isfile() and m.name == 'package/SHA256SUMS.txt']
        if len(players) != 1 or len(sums) != 1:
            raise ValueError('cross package bundle must contain one player zip and SHA256SUMS.txt')
        target = fetched / PurePosixPath(players[0].name).name
        with archive.extractfile(players[0]) as src, target.open('xb') as dst:
            for block in iter(lambda: src.read(1024 * 1024), b''):
                dst.write(block)
        expected = archive.extractfile(sums[0]).read().decode('utf-8')
        found = [m for m in archive.getmembers() if m.isfile() and m.name == 'host-receipt.json']
        if len(found) != 1:
            raise ValueError('cross package bundle must contain host-receipt.json')
        receipt = json.loads(archive.extractfile(found[0]).read().decode('utf-8'))
    with target.open('rb') as stream:
        actual = hashlib.sha256()
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            actual.update(block)
    digest = actual.hexdigest()
    if f'{digest}  {target.name}' not in expected.splitlines():
        target.unlink(missing_ok=True)
        raise ValueError('player zip does not match package SHA256SUMS.txt')
    return target, digest, receipt


def record_host(manifest, path, host_name, source, player, digest, receipt, attested=True, assets=None):
    """Write the host section: the player archive as it arrived, hashed here. `attested` is False when the pool reported no
    host name and the name is only the one the cut asked for. `receipt` is the host's own record (host_package.py): the tree
    check, the input hashes, the outputs it hashed and its toolchain; verify compares it with the plan and the outputs."""
    output = {'name': player.name, 'size': player.stat().st_size, 'sha256': digest}
    if output not in receipt.get('outputs', []):
        raise ValueError('the host receipt does not list the player archive that arrived')
    outputs = [output]
    if assets:  # a release package: every file the host wrote, not only the player archive
        outputs = [{'name': a.name, 'size': a.stat().st_size, 'sha256': kit_manifest.sha256_file(a)} for a in assets]
        if output not in outputs:
            raise ValueError('the player archive is not among the fetched assets')
    kit_manifest.add_host(manifest, {'host': host_name, 'host_attested': attested, 'received_from': source,
                                     'outputs': outputs, 'receipt': receipt})
    problems = kit_manifest.receipt_problems(manifest, manifest['host'])
    if problems:
        raise ValueError('host receipt refused: ' + '; '.join(problems))
    kit_manifest.write(path, manifest)


def base_release_version(base, extras):
    """The release version the kit commit will carry: an --extra config/release-version.json, else the base's own; None when
    neither exists (a game head older than the version file, cut with a plain --label)."""
    for source, destination in extras:
        if destination == 'config/release-version.json':
            return release_version.read(source)
    try:
        data = subprocess.run(['git', '-C', str(ROOT), 'show', f'{base}:config/release-version.json'], capture_output=True, check=True).stdout
    except subprocess.CalledProcessError:
        return None
    with tempfile.TemporaryDirectory() as scratch:
        path = Path(scratch) / 'release-version.json'
        path.write_bytes(data)
        return release_version.read(path)


def package_version(label, commit, version, release):
    """The version the host packager is given. A release is named like every release so far, v<release version>: archives
    eaw-revised-v0.3.3-..., tag v0.3.3, stable channel, no kit suffix. A release candidate is v<version>-rc<N> (label 0.3.6-rc1),
    which the update manifest puts on the preview channel. A kit carries its label and its kit commit."""
    if release:
        return 'v' + label
    return release_version.kit_version(label, commit, version) if version else f'{label}-{commit[:8]}'


def resolve_label(label, suffix, version):
    """One kit label the game reports as its version (release_version.check_kit_label): version + suffix, or the whole label."""
    if (label is None) == (suffix is None):
        raise ValueError('give exactly one of --label and --suffix')
    if version is None:
        raise ValueError('the base has no config/release-version.json (nor an --extra with it): such a game head reports a plain '
                         'version for every kit')
    if suffix is not None:
        return release_version.kit_label(suffix, version)
    release_version.check_kit_label(label, version)
    return label


def require_kit_label_support(base, extras):
    """Refuse a base whose game would show the plain release version for a kit label (cut from a newer main instead)."""
    source = next((path.read_text(encoding='utf-8') for path, destination in extras if destination == release_version.BUILD_LABEL), None)
    if source is None:
        found = subprocess.run(['git', '-C', str(ROOT), 'show', f'{base}:{release_version.BUILD_LABEL}'], capture_output=True, check=False)
        source = found.stdout.decode('utf-8', 'replace') if found.returncode == 0 else ''
    if not release_version.reports_kit_labels(source):
        raise ValueError(f'{base[:12]} reports a plain version for every kit label ({release_version.BUILD_LABEL}): the launcher '
                         'would show no kit suffix; cut from a newer main')


SHORT_NAME_MAX = kit_manifest.SHORT_NAME_MAX


def short_name_for(label, commit=None):
    """The owner kit's one short name, <label>-<sha8> (the kit version): the delivered folder, `<name>.zip` and the zip's top folder.
    Refused above SHORT_NAME_MAX, because the unzipped top folder counts toward the Windows 260-character path limit. Without
    `commit` it checks the length the name will have (the hash part is always eight characters)."""
    name = f"{label}-{commit[:8] if commit else '0' * 8}"
    if len(name) > SHORT_NAME_MAX:
        raise ValueError(f"--short-name: {name if commit else label + '-<sha8>'} is {len(name)} characters, more than {SHORT_NAME_MAX}; "
                         f"use a shorter --suffix or --label")
    return name


def subprocess_blob(commit, path, directory):
    """A file of a commit written to `directory`, for tools that read paths."""
    target = Path(directory) / PurePosixPath(path).name
    target.write_bytes(subprocess.run(['git', '-C', str(ROOT), 'show', f'{commit}:{path}'], check=True, capture_output=True).stdout)
    return target


def commit_file(commit, path):
    """A file of a commit as a checkout of it holds it: the repository's line-ending rules applied."""
    return subprocess.run(['git', '-C', str(ROOT), 'cat-file', '--filters', f'{commit}:{path}'], check=True,
                          capture_output=True).stdout


def layer_zip(layer, reviewed_manifest, target, date_time, repo_files=None):
    """Zip the reviewed Revised layer reproducibly after checking it against the reviewed manifest. The package host unpacks
    it and the packager compares it again with --public. `repo_files` (layer path -> bytes): the layer files the repository
    owns, taken from the commit in place of the layer folder's copies (#7944)."""
    import finish_kit
    with tempfile.TemporaryDirectory(prefix='eawr-layer-') as staging:
        staged = Path(staging) / 'Revised'
        finish_kit.stage_layer(layer, repo_files or {}, staged)
        state = finish_kit.check_layer(staged, reviewed_manifest, {'inputs': {'revised_layer': {'manifest_sha256': ''}}}, False)
        if state['problems']:
            raise ValueError('layer: ' + '; '.join(state['problems']))
        return zip_folder(staged, target, date_time)


def commit_stamp(commit):
    """A commit's time as a zip entry time (even seconds, never before 1980)."""
    when = time.gmtime(max(int(git('show', '-s', '--format=%ct', commit)), 315532800))
    return (when.tm_year, when.tm_mon, when.tm_mday, when.tm_hour, when.tm_min, when.tm_sec - when.tm_sec % 2)


def zip_folder(folder, target, date_time):
    """Zip a folder reproducibly: sorted names, one time stamp, plain file modes."""
    with zipfile.ZipFile(target, 'w', zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(p for p in folder.rglob('*') if p.is_file()):
            info = zipfile.ZipInfo(path.relative_to(folder).as_posix(), date_time=date_time)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            archive.writestr(info, path.read_bytes())
    return target


def movie_decoder_zip(folder, target, date_time):
    """The Windows movie decoder package as the host unpacks it; checked here first, so a wrong folder queues nothing."""
    movie_decoder_package.verify(folder, 'windows-x64')
    return zip_folder(folder, target, date_time)


def shader_runtime_for(base):
    """The assembled translator package of a commit: the folder below the setting `shaderRuntimeRoot` whose manifest is the commit's
    lock. None for a commit from before the package. The game translates by default, so a cut without its package is refused."""
    lock = subprocess.run(['git', '-C', str(ROOT), 'show', f'{base}:{SHADER_RUNTIME_LOCK}'], capture_output=True, check=False)
    if lock.returncode:
        return None
    wanted = hashlib.sha256(lock.stdout).hexdigest()
    root = eawr_host_paths.resolve('shaderRuntimeRoot', optional=True)
    for manifest in sorted(Path(root).glob('*/package/manifest.json')) if root else []:
        if hashlib.sha256(manifest.read_bytes()).hexdigest() == wanted:
            return manifest.parent
    raise ValueError(f'no shader translator package for the lock {wanted[:12]} of this commit below {root or "shaderRuntimeRoot (not set)"}: '
                     'name it with --shader-runtime, or cut without it with --no-shader-runtime (the game then draws with our own shaders only)')


def shader_runtime_zip(folder, target, date_time):
    """The Windows shader translator package as the host unpacks it; checked here first, like the movie decoder."""
    shader_runtime_package.verify(folder)
    return zip_folder(folder, target, date_time)


def extract_cross_assets(bundle, fetched):
    """Every file of a cross package bundle, each checked against the bundle's SHA256SUMS.txt; also the host receipt."""
    fetched.mkdir()
    with tarfile.open(bundle, 'r:gz') as archive:
        members = {m.name: m for m in archive.getmembers() if m.isfile()}
        if 'package/SHA256SUMS.txt' not in members or 'host-receipt.json' not in members:
            raise ValueError('cross package bundle must contain package/SHA256SUMS.txt and host-receipt.json')
        listed = {}
        for line in archive.extractfile(members['package/SHA256SUMS.txt']).read().decode('utf-8').splitlines():
            value, _, name = line.partition('  ')
            listed[name] = value
        paths = []
        for name, member in sorted(members.items()):
            if not re.fullmatch(r'package/[^/]+', name) or name == 'package/SHA256SUMS.txt':
                continue
            target = fetched / PurePosixPath(name).name
            digest = hashlib.sha256()
            with archive.extractfile(member) as source, target.open('xb') as sink:
                for block in iter(lambda: source.read(1024 * 1024), b''):
                    digest.update(block)
                    sink.write(block)
            if listed.get(target.name) != digest.hexdigest():
                target.unlink(missing_ok=True)
                raise ValueError(f'{target.name} does not match package SHA256SUMS.txt')
            paths.append(target)
        sums_copy = fetched / 'SHA256SUMS.txt'
        with archive.extractfile(members['package/SHA256SUMS.txt']) as source, sums_copy.open('xb') as sink:
            sink.write(source.read())
        receipt = json.loads(archive.extractfile(members['host-receipt.json']).read().decode('utf-8'))
    return paths + [sums_copy], receipt


def linux_viewer_command(commit, out):
    """The native Linux viewer-extension build for the Linux x64 player (tools/offload/linux_viewer_build.py)."""
    return [sys.executable, str(ROOT / 'tools/offload/linux_viewer_build.py'), '--ref', commit, '--out', str(out),
            '--preset', linux_viewer_build.PRESET, '--lock-timeout', '28800']


def check_linux_viewer(out, commit, online=True):
    """The manifest of a finished Linux viewer leg, after proving the fetched library is the one it describes and was
    built from `commit`; raises ValueError otherwise."""
    directory = Path(out) / 'viewer'
    if problem := linux_viewer_build.verify_viewer(directory):
        raise ValueError(f'Linux viewer leg: {problem}')
    manifest = json.loads((directory / 'manifest.json').read_text(encoding='utf-8'))
    if manifest['commit'] != commit:
        raise ValueError(f'Linux viewer leg built {manifest["commit"]}, not the kit commit {commit}')
    if online and manifest.get('online') is not True:
        raise ValueError('Linux viewer leg built the offline library; the release needs online play (GNS + relay) on')
    return manifest


def collect_linux_viewer(leg, work, commit, meta, meta_path):
    """Join the Linux viewer leg (a Popen, or None without --linux-viewer) and record its verified manifest in `meta`."""
    if leg is None:
        return
    try:
        if leg.wait():
            raise RuntimeError(f'Linux viewer leg failed ({leg.returncode}); see {work / "linux-viewer.log"}')
        manifest = check_linux_viewer(work / 'linux-viewer', commit)
    except (RuntimeError, ValueError):
        meta['ok'] = False  # the pool cut finished, but a release with a missing or non-conforming Linux library is not a cut
        meta_path.write_text(json.dumps(meta, indent=2), encoding='utf-8')
        raise
    meta['linux_viewer'] = manifest
    meta_path.write_text(json.dumps(meta, indent=2), encoding='utf-8')
    print(f'Linux viewer: {manifest["file"]} sha256 {manifest["sha256"]}, glibc max {manifest["glibc_max"]} '
          f'(floor {manifest["glibc_floor"]})')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sha')
    parser.add_argument('--release-tag', metavar='vX.Y.Z[.W|-rcN|-preview.N]',
                        help='cut the release package: the annotated tag (signing optional) must point at --sha (default: the tag\'s commit), '
                             'the label is the release version, and --layer is the reviewed Revised layer')
    parser.add_argument('--layer', type=Path, help='release only: the reviewed Revised layer directory')
    parser.add_argument('--notes-file', metavar='REPO_PATH',
                        help='release only: the release body as a file of the tagged commit; the update manifest carries it as its notes')
    parser.add_argument('--label', help='the full kit label; it must start with the release version (config/release-version.json)')
    parser.add_argument('--suffix', help='the part after the release version, as --suffix=-preview.2.kit.6; the label is version + suffix')
    parser.add_argument('--short-name', action='store_true',
                        help='owner kits only: deliver one short label <version><suffix>-<sha8> (at most 36 characters) as the folder, '
                             'the <label>.zip and the top folder inside it; a release package keeps its names')
    parser.add_argument('--pin', type=Path)
    parser.add_argument('--engine-dir', type=Path, required=True)
    parser.add_argument('--launcher-artifact', type=Path, required=True)
    parser.add_argument('--movie-decoder', type=Path, metavar='FOLDER',
                        help='the Windows movie decoder package (third_party/ffmpeg/README.md) for the player')
    translator = parser.add_mutually_exclusive_group()
    translator.add_argument('--shader-runtime', type=Path, metavar='FOLDER',
                            help='the Windows shader translator package with its licence texts (docs/shader-runtime-package.md); '
                                 "default: the one below the setting shaderRuntimeRoot that fits the commit's lock")
    translator.add_argument('--no-shader-runtime', action='store_true',
                            help='cut without the translator package; the game then draws with our own shaders only')
    parser.add_argument('--changes', type=Path, required=True)
    parser.add_argument('--extra', action='append', default=[], metavar='FILE=REPO_PATH')
    parser.add_argument('--host', action='append', help='pool host or any; repeat to restrict candidates')
    parser.add_argument('--cross-host', help='use this Linux cross-build host instead of the Windows pool')
    parser.add_argument('--admission-cap-minutes', type=float, metavar='MIN',
                        help='cross route only: the longest estimated wait linux_cross_build accepts (default its own 120 min; 0 = no cap, '
                             'for a release cut that has to wait behind a long queue)')
    parser.add_argument('--priority-reason', metavar='TEXT',
                        help='cross route only: build through the central scheduler as class P1 (owner kits and hotfix cuts: '
                             'the next free cross slot ahead of lane work, never preempting a running build, outside the '
                             'lane cap). Needs --sched-token-file with an MM or chief coordinator token; the scheduler logs '
                             'the reason. Without it the cut keeps the direct route (docs/scheduler.md section 3)')
    parser.add_argument('--sched-token-file', type=Path, metavar='FILE',
                        help='with --priority-reason: the MM or chief coordinator token file for the P1 submit')
    parser.add_argument('--linux-godot', help='the pinned official Linux Godot 4.7.2 editor on the cross host, relative to its base '
                        '(tools/release/godot_linux_import.py fetch provisions it); it writes the project metadata, no Wine')
    parser.add_argument('--no-land-skirmish', action='store_true',
                        help='owner kits are built with land skirmish ON (EAWR_ENABLE_LAND_SKIRMISH) until it ships on by default; '
                             "this leaves it at the base commit's default (OFF)")
    parser.add_argument('--linux-viewer', action='store_true',
                        help='also build the Linux x64 viewer extension (libeawr_viewer.linux.template_release.x86_64.so) natively '
                             'on the Linux build host, in parallel with the pool build; it fails the cut when the library needs '
                             'a glibc newer than config/linux-player-floor.json. The .so and its manifest (sha256, glibc max, '
                             'build commit) land in <work>/linux-viewer/viewer/ and the cut metadata')
    parser.add_argument('--allow-dirty-tooling', action='store_true',
                        help='cut with uncommitted changes in the orchestrating scripts; the manifest records it')
    parser.add_argument('--work', type=Path, required=True)
    args = parser.parse_args(argv)
    leg = None  # the Linux viewer leg, when --linux-viewer
    scratch = tempfile.TemporaryDirectory(prefix='eawr-release-')  # holds the tagged commit's pin and manifest of a release cut
    try:
        args.work = Path(os.path.abspath(args.work))
        if args.cross_host and (args.host or not args.linux_godot):
            raise ValueError('--cross-host needs --linux-godot and cannot be combined with --host')
        if args.admission_cap_minutes is not None and (not args.cross_host or args.admission_cap_minutes < 0):
            raise ValueError('--admission-cap-minutes is for --cross-host and must be >= 0')
        if not args.cross_host and args.linux_godot:
            raise ValueError('--linux-godot requires --cross-host')
        if bool((args.priority_reason or '').strip()) != bool(args.sched_token_file):
            raise ValueError('--priority-reason and --sched-token-file go together (P1 needs an MM or chief token and a reason)')
        if args.priority_reason and not args.cross_host:
            raise ValueError('--priority-reason is for --cross-host (the scheduler runs the cross route only)')
        if not args.changes.is_file():
            raise FileNotFoundError(f'changes file missing: {args.changes}')
        release = None
        if args.short_name and args.release_tag:
            raise ValueError('--short-name is for owner kits; a release package keeps its names')
        if args.release_tag:
            for flag, given in (('--label', args.label), ('--suffix', args.suffix), ('--pin', args.pin), ('--extra', args.extra),
                                ('--allow-dirty-tooling', args.allow_dirty_tooling)):
                if given:
                    raise ValueError(f'a release package takes exactly the tagged commit: {flag} is not allowed with --release-tag')
            if args.layer is None:
                raise ValueError('--release-tag needs --layer, the reviewed Revised layer directory')
            args.sha = args.sha or args.release_tag + '^{commit}'
        else:
            if args.notes_file:
                raise ValueError('--notes-file is for --release-tag (a kit publishes its changes file as notes)')
            if args.layer is not None:
                raise ValueError('--layer is for --release-tag (a kit gets its layer from finish_kit.py)')
            args.sha = args.sha or 'HEAD'
            args.pin = args.pin or ROOT / 'config/launcher-pin.json'
        base = git('rev-parse', '--verify', args.sha + '^{commit}')
        if args.release_tag:
            version = base_release_version(base, [])
            if version is None:
                raise ValueError('the tagged commit has no config/release-version.json')
            release_version.check_tag(args.release_tag, version)
            release = kit_manifest.tag_facts(ROOT, args.release_tag)
            if release['tag_commit'] != base:
                raise ValueError(f"{args.release_tag} points at {release['tag_commit'][:12]}, not at --sha {base[:12]}")
            release.update(version=version, public=True)
            args.label = release_version.tag_label(args.release_tag, version)  # the version or numbered prerelease
            args.pin = Path(scratch.name) / 'launcher-pin.json'  # the tagged commit's own pin: the overlay changes nothing
            args.pin.write_bytes(subprocess.run(['git', '-C', str(ROOT), 'show', f'{base}:config/launcher-pin.json'],
                                                check=True, capture_output=True).stdout)
        pin = launcher_artifact.read_pin(args.pin)
        launcher_artifact.verify_local(args.launcher_artifact, pin)
        verify_engine(args.engine_dir, base)
        if not args.shader_runtime and not args.no_shader_runtime:
            args.shader_runtime = shader_runtime_for(base)
        extras = []
        for entry in args.extra:
            source, sep, destination = entry.partition('=')
            if not sep or not Path(source).is_file():
                raise ValueError(f'bad extra: {entry}')
            extras.append((Path(source), destination))
        if not release:
            version = base_release_version(base, extras)
            args.label = resolve_label(args.label, args.suffix, version)
            require_kit_label_support(base, extras)
            if args.short_name:
                short_name_for(args.label)  # refuse an over-long name before anything is cut
        args.work.mkdir(parents=True, exist_ok=True)
        meta_path = args.work / 'cut.json'
        if meta_path.exists():
            raise ValueError(f'cut already exists: {meta_path}')
        kit_manifest.reject_path_links(args.work)
        owner_changes = args.work / kit_manifest.OWNER_CHANGES
        with owner_changes.open('xb') as target:
            target.write(args.changes.read_bytes())
        kit_manifest.owner_changes_path(args.work)
        print(f'Owner changes for this cut: {owner_changes}', flush=True)
        land = not release and not args.no_land_skirmish
        land_paths = [name for name in LAND_FILES if name not in {destination for _, destination in extras}] if not release else []
        commit = kit_commit(base, args.label, args.pin, extras, land=land, grouping=not release)
        config = {'version': package_version(args.label, commit, version, bool(release)),
                  'allow_missing_revised_layer': True,
                  'local_inputs': {'engine_dir': str(args.engine_dir.resolve()),
                                   'launcher_artifact': str(args.launcher_artifact.resolve())}}
        if args.movie_decoder:
            decoder = movie_decoder_zip(args.movie_decoder, args.work / 'movie-decoder.zip', commit_stamp(base))
            config['local_inputs']['movie_decoder'] = str(decoder.resolve())
        elif release:
            print('cut-kit: warning: this release has no movie decoder (--movie-decoder)', file=sys.stderr)
        if args.shader_runtime:
            translator = shader_runtime_zip(args.shader_runtime, args.work / 'shader-runtime.zip', commit_stamp(base))
            config['local_inputs']['shader_runtime'] = str(translator.resolve())
        if release:
            # The reviewed layer goes in as a reproducible archive; the host packages with --public and the symbols kept.
            import finish_kit
            table = finish_kit.repo_layer_table(subprocess_blob(base, 'tools/install_selection_advisor.py', scratch.name))
            archive = layer_zip(args.layer, subprocess_blob(base, 'tools/release/revised-layer-manifest.json', scratch.name),
                                args.work / 'revised-layer.zip', commit_stamp(base),
                                {name: commit_file(base, f'tools/{template}') for name, template in table.items()})
            config.update(public=True, allow_missing_revised_layer=False)
            if args.notes_file:
                try:
                    git('rev-parse', '--verify', f'{base}:{args.notes_file}')
                except subprocess.CalledProcessError as error:
                    raise ValueError(f'--notes-file {args.notes_file} is not a file of the tagged commit') from error
                config['notes_file'] = args.notes_file
            config['local_inputs']['revised_layer'] = str(archive.resolve())
        if args.cross_host:
            config['linux_godot'] = args.linux_godot
        operator = kit_manifest.orchestrator(ROOT)
        if not operator['clean'] and not args.allow_dirty_tooling:
            raise ValueError('the orchestrating scripts in this checkout have uncommitted changes (commit them, or pass '
                             '--allow-dirty-tooling; the manifest then records orchestrator.clean false)')
        route = {'kind': 'linux-xbuild' if args.cross_host else 'windows-pool',
                 'hosts': [args.cross_host] if args.cross_host else (args.host or ['any'])}
        plan = kit_manifest.build_plan(
            ROOT, base=base, kit=commit, label=args.label, kit_version=config['version'],
            overlay=['tools/release/kit-label.txt', 'config/launcher-pin.json', *[p for _, p in extras], *land_paths],
            launcher_pin=pin, engine=engine_identity(base),
            changes_sha256=kit_manifest.sha256_file(owner_changes), route=route, operator=operator,
            # a Linux cut also pins the patched Linux x64 engine of the base commit; kit_manifest.verify re-derives it from the kit commit
            linux_engine=linux_engine_identity(base) if args.linux_viewer else None,
            short_name=short_name_for(args.label, commit) if args.short_name else None)
        if release:
            plan['release'] = release
        manifest = kit_manifest.new_manifest(plan, 'release' if release else 'kit')
        if release and (refused := kit_manifest._release_problems(manifest, False)):
            raise ValueError('release plan refused: ' + '; '.join(refused))
        # The hosts verify their tree and every staged input against this file, and its hash is a literal in the host script.
        plan_path = args.work / 'plan.json'
        plan_path.write_text(json.dumps(plan, indent=2, sort_keys=True) + '\n', encoding='utf-8', newline='\n')
        config['plan'] = str(plan_path)
        cfg = args.work / 'pkg.json'
        cfg.write_text(json.dumps(config, indent=2), encoding='utf-8')
        manifest_path = args.work / kit_manifest.MANIFEST_NAME
        kit_manifest.write(manifest_path, manifest)
        meta = {'base_sha': base, 'kit_sha': commit, 'label': args.label, 'pin': str(args.pin.resolve()),
                'priority_reason': (args.priority_reason or '').strip() or None,
                'changes': str(owner_changes), 'extras': [p for _, p in extras], 'ok': False,
                'manifest': str(manifest_path), 'plan_sha256': manifest['plan_sha256']}
        if args.shader_runtime:  # finish_kit.py refuses a kit that lost the package on its way, or any file of it
            meta['shader_runtime'] = shader_runtime_package.digest(args.shader_runtime / 'manifest.json')
        meta_path.write_text(json.dumps(meta, indent=2), encoding='utf-8')
        build = args.work / 'build'
        if args.linux_viewer:
            with (args.work / 'linux-viewer.log').open('wb') as leg_log:  # the child keeps its own copy of the handle
                leg = subprocess.Popen(linux_viewer_command(commit, args.work / 'linux-viewer'), cwd=ROOT,
                                       stdout=leg_log, stderr=subprocess.STDOUT)
        if args.cross_host:
            cmd = [sys.executable, str(ROOT / 'tools/offload/linux_cross_build.py'), '--ref', commit, '--kit',
                   '--no-test', '--host', args.cross_host, '--package-on-host', str(cfg), '--out', str(build)]
            cmd += ['--via', 'sched', '--sched-purpose', 'owner-kit']
            if args.admission_cap_minutes is not None:
                cmd += ['--admission-cap-minutes', str(args.admission_cap_minutes)]
            if args.priority_reason:
                # P1 through the scheduler: the proxy runs this same packaged build on the next free cross slot.
                cmd += ['--sched-priority-reason', args.priority_reason.strip(),
                        '--sched-token-file', str(args.sched_token_file.resolve())]
        else:
            cmd = [sys.executable, str(ROOT / 'tools/offload/windows_build.py'), '--ref', commit, '--viewer',
                   '--viewer-relay-only', '--preset', 'windows-clang-ninja-relay', '--require-symbols', '--no-test',
                   '--no-probe-build', '--no-werror-probe', '--package-on-host', str(cfg), '--out', str(build),
                   # the old Windows-pool queue on purpose: windows_build.py refuses --package-on-host without it
                   '--windows-pool-ok', 'release packaging']
            for target in TARGETS:
                cmd += ['--target', target]
            for host in args.host or ['any']:
                cmd += ['--host', host]
        cmd += ['--lock-timeout', '28800']
        with (args.work / 'client.log').open('wb') as log:
            result = subprocess.run(cmd, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT)
        if result.returncode:
            raise RuntimeError(f'pool build failed ({result.returncode}); see {args.work / "client.log"}')
        summary = json.loads((build / 'summary.json').read_text(encoding='utf-8-sig'))
        if args.cross_host:
            if release:
                assets, receipt = extract_cross_assets(build / 'package.tar.gz', args.work / 'fetched')
                (target,) = [a for a in assets if a.name.endswith('-player.zip')]
                digest = kit_manifest.sha256_file(target)
            else:
                assets = None
                target, digest, receipt = extract_cross_player(build / 'package.tar.gz', args.work / 'fetched')
            if release:
                kit_manifest.check_release_land_disabled(receipt)
            else:
                if land:
                    check_land_built(receipt)
                check_grouping_built(receipt)
            record_host(manifest, manifest_path, summary.get('hostName') or args.cross_host, 'package.tar.gz', target, digest,
                        receipt, attested=bool(summary.get('hostName')), assets=assets)
            meta.update(ok=True, player_zip=str(target.resolve()), player_sha256=digest, host=summary.get('hostName') or args.cross_host)
            meta_path.write_text(json.dumps(meta, indent=2), encoding='utf-8')
            collect_linux_viewer(leg, args.work, commit, meta, meta_path)
            print(f'Cut {commit} on {meta["host"]}; run finish_kit.py --work {args.work}')
            return 0
        hosts = [h for h in build_hosts.load() if h.name == summary.get('hostName')]
        if len(hosts) != 1:
            raise ValueError('selected host missing or ambiguous in pool configuration')
        listed = parse_files(build / 'release-package.log')
        players = [item for item in listed if item[0].endswith('-player.zip')]
        if len(players) != 1:
            raise ValueError('package log must name exactly one player zip')
        fetched = args.work / 'fetched'
        fetched.mkdir()
        # A kit takes the player archive; a release takes every file the host wrote (tools, viewer, sums, update manifest).
        wanted = listed if release else players
        downloaded = {}
        for remote, size, want in wanted:
            local = fetched / remote.replace('\\', '/').rsplit('/', 1)[-1]
            if local.exists() or local.is_symlink():
                raise ValueError(f'fetched archive already exists: {local}')
            options = argparse.Namespace(source=remote, destination=str(local), download=True, recurse=False)
            command, cwd = rig_transfer.build_scp(hosts[0], options)
            subprocess.run(command, cwd=cwd, timeout=rig_transfer.transfer_timeout(int(size)), check=True)
            if kit_manifest.sha256_file(local) != want or local.stat().st_size != int(size):
                raise ValueError(f'downloaded {local.name} does not match its receipt')
            downloaded[remote] = local
        target = downloaded[players[0][0]]
        digest = players[0][2]
        receipt = parse_receipt(build / 'release-package.log')
        if release:
            kit_manifest.check_release_land_disabled(receipt)
        else:
            if land:
                check_land_built(receipt)
            check_grouping_built(receipt)
        record_host(manifest, manifest_path, hosts[0].name, 'release-package.log', target, digest,
                    receipt, assets=list(downloaded.values()) if release else None)
        meta.update(ok=True, player_zip=str(target.resolve()), player_sha256=digest, host=hosts[0].name)
        meta_path.write_text(json.dumps(meta, indent=2), encoding='utf-8')
        collect_linux_viewer(leg, args.work, commit, meta, meta_path)
        print(f'Cut {commit} on {hosts[0].name}; run finish_kit.py --work {args.work}')
        return 0
    except (OSError, ValueError, RuntimeError, kit_engine.KitEngineError, subprocess.SubprocessError) as error:
        print(f'cut-kit: {error}', file=sys.stderr)
        return 1
    finally:
        if leg is not None and leg.poll() is None:
            leg.terminate()  # only the child this run started
        scratch.cleanup()


if __name__ == '__main__':
    sys.exit(main())
