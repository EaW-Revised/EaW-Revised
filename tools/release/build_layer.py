"""Build a layer from manifest-verified inputs."""
import hashlib
import json
import pathlib
import shutil
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "tools/common"))
import hidden_console
hidden_console.install()


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    repo, old, out = (pathlib.Path(a) for a in sys.argv[1:4])
    ref = sys.argv[4] if len(sys.argv) > 4 else "HEAD"
    def git_bytes(*args):
        return subprocess.run(["git", "-C", str(repo), *args], capture_output=True, check=True).stdout
    manifest = json.loads(git_bytes("show", f"{ref}:tools/release/revised-layer-manifest.json"))["files"]
    tracked = git_bytes("ls-tree", "-r", "--name-only", ref).decode().split("\n")
    by_name = {}
    for rel in tracked:
        if rel:
            by_name.setdefault(pathlib.PurePosixPath(rel).name.lower(), []).append(rel)
    plan, missing = [], []
    for rel, meta in sorted(manifest.items()):
        want = meta["sha256"]
        src = old / rel
        if src.is_file() and sha(src) == want:
            plan.append((rel, src, "old layer"))
            continue
        hit = None
        # As a checkout holds it (what the rows pin: .gitattributes may say eol=crlf), or as the commit stores it.
        for cand in by_name.get(pathlib.PurePosixPath(rel).name.lower(), []):
            for form in ("--filters", "blob"):
                data = git_bytes("cat-file", form, f"{ref}:{cand}")
                if hashlib.sha256(data).hexdigest() == want:
                    hit = (cand, data)
                    break
            if hit:
                break
        if hit:
            plan.append((rel, hit, f"repo {hit[0]}"))
        else:
            missing.append(rel)
    if missing:
        print("MISSING (no file with the manifest sha256):", *missing, sep="\n  ")
        return 1
    if out.exists():
        shutil.rmtree(out)
    for rel, src, origin in plan:
        dst = out / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(src, tuple):
            dst.write_bytes(src[1])
        else:
            shutil.copy2(src, dst)
        if origin != "old layer":
            print(f"{rel}: from {origin}")
    print(f"layer ok: {len(plan)} files -> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
