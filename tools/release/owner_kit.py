"""Run the owner kit chain from a clean kit checkout or a previously cut work directory."""
import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import time
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/common"))
import hidden_console
hidden_console.install()

ROOT = Path(__file__).resolve().parents[2]


def run(cmd, cwd=ROOT):
    result = subprocess.run([str(x) for x in cmd], cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(result.stdout.decode('utf-8', errors='replace'), end='', flush=True)
    result.check_returncode()


def assemble(source, name, destination, launcher_zip, readme, starter):
    with zipfile.ZipFile(source) as src, zipfile.ZipFile(launcher_zip) as launcher, zipfile.ZipFile(destination, 'x', zipfile.ZIP_DEFLATED, compresslevel=6) as out:
        tops = {n.split('/', 1)[0] for n in src.namelist()}
        if len(tops) != 1:
            raise ValueError('player archive must have one top folder')
        for info in src.infolist():
            rel = info.filename.partition('/')[2]
            if not rel or rel == 'launcher' or rel.startswith('launcher/'):
                continue
            item = zipfile.ZipInfo(f'{name}/{rel}', info.date_time)
            item.external_attr, item.compress_type = info.external_attr, zipfile.ZIP_DEFLATED
            out.writestr(item, b'' if info.is_dir() else src.read(info))
        # Exports may have a wrapper directory; the caller names it explicitly.
        for info in launcher.infolist():
            if info.is_dir():
                continue
            rel = info.filename.replace('\\', '/')
            if rel.startswith('/') or '..' in Path(rel).parts or ':' in rel:
                raise ValueError(f'unsafe launcher path: {rel}')
            out.writestr(f'{name}/launcher/{rel}', launcher.read(info))
        out.write(starter, f'{name}/{starter.name}')
        out.write(readme, f'{name}/{readme.name}')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--scratch', required=True, type=Path)
    p.add_argument('--reference', required=True, type=Path)
    p.add_argument('--readme', required=True, type=Path)
    p.add_argument('--starter', required=True, type=Path)
    p.add_argument('--launcher-version', required=True)
    p.add_argument('--launcher-repo', type=Path)
    p.add_argument('--launcher-ref')
    p.add_argument('--launcher-export', type=Path, help='reuse an existing launcher export zip')
    p.add_argument('--from-cut', type=Path)
    p.add_argument('--kit-tooling-commit', help='later committed finish fix for a reused cut')
    p.add_argument('--suffix')
    p.add_argument('--engine-dir', type=Path)
    p.add_argument('--launcher-artifact', type=Path)
    p.add_argument('--changes', type=Path)
    p.add_argument('--cross-host')
    p.add_argument('--linux-godot')
    p.add_argument('--route', choices=['p1', 'direct'], default='direct')
    p.add_argument('--priority-reason')
    p.add_argument('--sched-token-file', type=Path)
    a = p.parse_args()
    scratch = a.scratch.resolve()
    if scratch.exists():
        p.error('scratch must not already exist')
    if not a.launcher_export and not (a.launcher_repo and a.launcher_ref):
        p.error('provide --launcher-export or both --launcher-repo and --launcher-ref')
    if not a.from_cut and not all((a.suffix, a.engine_dir, a.launcher_artifact, a.changes, a.cross_host, a.linux_godot)):
        p.error('a new cut needs --suffix, --engine-dir, --launcher-artifact, --changes, --cross-host and --linux-godot')
    if a.route == 'p1' and not (a.priority_reason and a.sched_token_file):
        p.error('P1 requires --priority-reason and --sched-token-file')
    scratch.mkdir(parents=True)
    timings = []
    def step(name, action):
        print(f'== {name} ==', flush=True)
        start = time.monotonic()
        try:
            result = action()
        except Exception as error:
            raise RuntimeError(f'{name} failed: {error}') from error
        elapsed = time.monotonic() - start
        timings.append((name, elapsed))
        print(f'{name}: {elapsed:.1f}s', flush=True)
        return result
    try:
        step('main_guards', lambda: run([sys.executable, ROOT/'tools/ci/main_guards.py', '--root', ROOT]))
        if not a.from_cut and subprocess.check_output(['git', 'status', '--porcelain'], cwd=ROOT, text=True).strip():
            raise ValueError('kit checkout must be clean')
        work = scratch / 'work'
        if a.from_cut:
            def copy_cut():
                work.mkdir()
                for name in ('cut.json', 'kit-manifest.json', 'pkg.json', 'owner-changes.md'):
                    shutil.copy2(a.from_cut / name, work / name)
                manifest_path = work/'kit-manifest.json'
                manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
                manifest.pop('finish', None)
                manifest.pop('finish_sha256', None)
                manifest_path.write_text(json.dumps(manifest, indent=2), encoding='utf-8')
                meta = json.loads((work/'cut.json').read_text(encoding='utf-8'))
                meta['changes'] = str(work/'owner-changes.md')
                (work/'cut.json').write_text(json.dumps(meta, indent=2), encoding='utf-8')
            step('reuse cut', copy_cut)
        else:
            cmd = [sys.executable, ROOT/'tools/release/cut_kit.py', '--sha', 'HEAD', '--suffix='+a.suffix, '--short-name', '--engine-dir', a.engine_dir, '--launcher-artifact', a.launcher_artifact, '--changes', a.changes, '--cross-host', a.cross_host, '--linux-godot', a.linux_godot, '--admission-cap-minutes', '0', '--work', work]
            if a.route == 'p1':
                cmd += ['--priority-reason', a.priority_reason, '--sched-token-file', a.sched_token_file]
            step('cut', lambda: run(cmd))
        meta = json.loads((work/'cut.json').read_text(encoding='utf-8'))
        base = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=ROOT, text=True).strip()
        if base != meta['base_sha'] and not (a.from_cut and a.kit_tooling_commit and subprocess.run(['git', 'merge-base', '--is-ancestor', meta['base_sha'], base], cwd=ROOT).returncode == 0):
            raise ValueError('checkout HEAD differs from cut base')
        layer = scratch/'layer'/'Revised'
        step('build layer', lambda: run([sys.executable, ROOT/'tools/release/build_layer.py', ROOT, a.reference/'Revised', layer, meta['base_sha']]))
        cmd = [sys.executable, ROOT/'tools/release/finish_kit.py', '--work', work, '--out-root', scratch/'finished', '--layer', layer, '--reference', a.reference]
        if a.kit_tooling_commit:
            cmd += ['--kit-tooling-commit', a.kit_tooling_commit]
        step('finish kit', lambda: run(cmd))
        meta = json.loads((work/'cut.json').read_text(encoding='utf-8'))
        if a.launcher_export:
            launcher = a.launcher_export.resolve()
        else:
            def export():
                # A detached local clone lets the launcher exporter inspect tracked files at the requested ref.
                checkout = scratch/'launcher-source'
                run(['git', 'clone', '--shared', '--no-checkout', a.launcher_repo.resolve(), checkout])
                run(['git', '-C', checkout, 'checkout', '--detach', a.launcher_ref])
                run([sys.executable, checkout/'tools/release.py', '--version', a.launcher_version, '--out', scratch/'launcher-out'], cwd=checkout)
                return scratch/'launcher-out'/f'eawr-launcher-{a.launcher_version}.zip'
            launcher = step('launcher export', export)
        name = Path(meta['zip']).stem
        final = scratch/(name+'.zip')
        step('assemble', lambda: assemble(Path(meta['zip']), name, final, launcher, a.readme, a.starter))
        def checksum():
            h = hashlib.sha256()
            with final.open('rb') as f:
                for chunk in iter(lambda: f.read(1024*1024), b''):
                    h.update(chunk)
            digest = h.hexdigest()
            final.with_suffix('.zip.sha256').write_text(f'{digest} *{final.name}\n', encoding='utf-8')
            return digest
        digest = step('sha256', checksum)
        print(f'final: {final}\nsha256: {digest}\ntimings: ' + ', '.join(f'{n} {s:.1f}s' for n,s in timings))
        return 0
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        print(f'owner-kit: {error}', file=sys.stderr)
        return 1

if __name__ == '__main__':
    sys.exit(main())
