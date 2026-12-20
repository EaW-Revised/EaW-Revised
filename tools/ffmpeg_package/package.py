"""Build, check and stage the optional movie decoder package (third_party/ffmpeg/README.md).

`--build` downloads the pinned FFmpeg source, builds only its four Bink parts and our own
`eawr_movie` library for one system, and writes one folder. It runs when a release is prepared,
never in a normal build, and needs `make` and a C compiler. `--verify` checks such a folder
against its manifest and the lock; `--stage` copies it into a player folder.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tools" / "common"))
import hidden_console  # noqa: E402
from shader_runtime_package.package import digest, logical_path, pe_imports  # noqa: E402

# configure, make and the compiler run without a console window of their own on Windows.
hidden_console.install()

LOCK = ROOT / "third_party/ffmpeg/lock.json"
SOURCE_OFFER = ROOT / "third_party/ffmpeg/SOURCE-OFFER.md"
# The line FFmpeg asks for, and the text of the licence it names.
CREDIT = "This software uses libraries from the FFmpeg project under the LGPLv2.1"
LICENSE_URL = "https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html"
MOVIE_SOURCES = ROOT / "apps/movie_decoder"
CACHE = ROOT / "out/ffmpeg/cache"
MANIFEST = "manifest.json"
MANIFEST_SCHEMA = "eawr-ffmpeg-package/1"
LIBRARIES, LICENSES, SOURCES = "bin", "licenses/ffmpeg", "sources"
WINDOWS_INCLUDE = ("crt/include", "sdk/include/ucrt", "sdk/include/um", "sdk/include/shared")
WINDOWS_LIB = ("crt/lib/x86_64", "sdk/lib/um/x86_64", "sdk/lib/ucrt/x86_64")
# FFmpeg's symbol export script reads its tools from the environment and needs the plain command output.
WINDOWS_TOOLS = {"V": "1", "NM": "llvm-nm", "AR": "llvm-ar"}
_COMPONENT = re.compile(r"^#define CONFIG_(\w+_(?:DECODER|ENCODER|DEMUXER|MUXER|PARSER|PROTOCOL|FILTER|BSF|HWACCEL|INDEV|OUTDEV)) 1$", re.M)


def load_lock(path: Path = LOCK) -> dict:
    lock = json.loads(path.read_text(encoding="utf-8"))
    if lock["schema"] != "eawr-ffmpeg/1":
        raise ValueError("unsupported FFmpeg lock schema")
    options = lock["configure"] + [item for spec in lock["platforms"].values() for item in spec["configure"]]
    for refused in ("--enable-gpl", "--enable-nonfree", "--enable-version3"):
        if any(option.split("=")[0] == refused for option in options):
            raise ValueError(f"the lock enables {refused}")
    return lock


def credit(lock: dict | None = None) -> str:
    """The FFmpeg line with its licence and source link, for the texts beside a download."""
    source = (lock or load_lock())["source"]
    return f"{CREDIT}. Licence: {LICENSE_URL} Source: {source['url']} (also in the download, under {SOURCES}/)."


def with_credit(text: str, lock: dict | None = None) -> str:
    """`text` with the FFmpeg line after it, unless it already carries one."""
    if CREDIT in text:
        return text
    return f"{text}\n\n{credit(lock)}".strip()


def build_commands(lock: dict, platform: str) -> list[str]:
    """The shell commands that build the three FFmpeg libraries as this package's were built."""
    archive = lock["source"]["url"].rsplit("/", 1)[1]
    options = lock["configure"] + lock["platforms"][platform]["configure"]
    commands = [f"export SOURCE_DATE_EPOCH={lock['source_date_epoch']} ZERO_AR_DATE=1 LC_ALL=C TZ=UTC"]
    if platform == "windows-x64":
        # <windows-sdk> stands for an xwin folder; build_environment names the same parts.
        for name, parts in ("INCLUDE", WINDOWS_INCLUDE), ("LIB", WINDOWS_LIB):
            commands.append(f'export {name}="' + ";".join(f"<windows-sdk>/{part}" for part in parts) + '"')
        commands.append("export " + " ".join(f"{name}={value}" for name, value in WINDOWS_TOOLS.items()))
    return [*commands, f"tar -xf {archive}", "mkdir build && cd build",
            shlex.join([f"../ffmpeg-{lock['source']['version']}/configure", *options]),
            "make -j4", "make install DESTDIR=../installed"]


def host_platform() -> str:
    machine = os.uname().machine if hasattr(os, "uname") else ""
    if sys.platform.startswith("linux") and machine == "x86_64":
        return "linux-x64"
    if sys.platform == "darwin" and machine == "arm64":
        return "macos-arm64"
    raise ValueError("name the system with --platform")


def fetch(lock: dict, cache: Path) -> Path:
    """The pinned source archive from the cache, downloaded once and checked by SHA-256 every time."""
    source = lock["source"]
    archive = cache / source["url"].rsplit("/", 1)[1]
    if not archive.is_file():
        cache.mkdir(parents=True, exist_ok=True)
        part = archive.with_suffix(".part")
        with urllib.request.urlopen(source["url"], timeout=120) as response, part.open("wb") as stream:  # noqa: S310 (pinned https URL)
            shutil.copyfileobj(response, stream)
        part.replace(archive)
    if archive.stat().st_size != source["size"] or digest(archive) != source["sha256"]:
        raise ValueError(f"{archive} is not the pinned source archive")
    return archive


def run(command: list[str], folder: Path, log: Path, env: dict) -> None:
    with log.open("ab") as stream:
        result = subprocess.run(command, cwd=folder, stdout=stream, stderr=subprocess.STDOUT, env=env, check=False)
    if result.returncode:
        tail = log.read_text(encoding="utf-8", errors="replace").splitlines()[-25:]
        raise RuntimeError("\n".join([f"{command[0]} failed ({result.returncode}), log {log}", *tail]))


def build_environment(platform: str, lock: dict, windows_sdk: Path | None) -> dict:
    env = dict(os.environ, SOURCE_DATE_EPOCH=str(lock["source_date_epoch"]), ZERO_AR_DATE="1", LC_ALL="C", TZ="UTC")
    if platform == "windows-x64":
        if windows_sdk is None:
            raise ValueError("windows-x64 needs --windows-sdk: an xwin folder with crt/ and sdk/")
        # Through the environment, so that no path of the build machine ends up in the recorded options.
        env["INCLUDE"] = ";".join(str(windows_sdk / part) for part in WINDOWS_INCLUDE)
        env["LIB"] = ";".join(str(windows_sdk / part) for part in WINDOWS_LIB)
        env.update(WINDOWS_TOOLS)
    return env


def movie_command(platform: str, installed: Path, output: Path) -> list[str]:
    source = "eawr_movie.c"
    if platform == "windows-x64":
        return ["clang-cl", "-nologo", "-O2", "-W4", "-WX", "-MT", "-LD", "-Brepro", f"-I{installed / 'include'}", source, f"-Fe{output}",
                f"-Fo{output.with_suffix('.obj')}", "-fuse-ld=lld", "-link", "-Brepro", f"-libpath:{installed / 'bin'}",
                "avformat-eawr.lib", "avcodec-eawr.lib", "avutil-eawr.lib"]
    common = ["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-fPIC", "-fvisibility=hidden", f"-I{installed / 'include'}", source, "-o", str(output),
              f"-L{installed / 'lib'}", "-lavformat-eawr", "-lavcodec-eawr", "-lavutil-eawr"]
    if platform == "macos-arm64":
        return [*common, "-dynamiclib", "-arch", "arm64", "-mmacosx-version-min=14.0", f"-Wl,-install_name,@loader_path/{output.name}"]
    # The old tag also covers the FFmpeg libraries' own dependencies, which carry no search path.
    return [*common, "-shared", "-Wl,-z,defs", "-Wl,--disable-new-dtags,-rpath,$ORIGIN", f"-Wl,-soname,{output.name}", "-s"]


def check_configuration(lock: dict, build: Path) -> None:
    config = (build / "config.h").read_text(encoding="utf-8")
    reported = re.search(r'^#define FFMPEG_LICENSE "(.*)"$', config, re.M)
    if not reported or reported[1] != lock["reported_license"]:
        raise ValueError(f"FFmpeg reports the licence {reported[1] if reported else 'nothing'!r}, not {lock['reported_license']!r}")
    for name in ("GPL", "NONFREE", "VERSION3", "GPLV3", "LGPLV3"):
        if re.search(rf"^#define CONFIG_{name} 1$", config, re.M):
            raise ValueError(f"FFmpeg was configured with {name}")
    enabled = sorted(_COMPONENT.findall((build / "config_components.h").read_text(encoding="utf-8")))
    if enabled != sorted(lock["components"]):
        raise ValueError(f"FFmpeg was configured with other parts than the lock names: {enabled}")


def check_libraries(lock: dict, platform: str, folder: Path) -> dict[str, list[str]]:
    """Every library names only its siblings and the listed system libraries. Returns what each one needs."""
    if platform == "linux-x64":
        # Imported here: the public tree has no tools/offload, and the macOS release job builds from it.
        sys.path.insert(0, str(ROOT / "tools" / "offload"))
        import linux_glibc_floor
    spec = lock["platforms"][platform]
    own = [spec["library"], *spec["ffmpeg_libraries"]]
    needed = {}
    for name in own:
        path = folder / name
        if platform == "windows-x64":
            needed[name] = pe_imports(path)
        elif platform == "linux-x64":
            image = linux_glibc_floor.read_elf(path.read_bytes())
            needed[name] = sorted(image["needed"])
            floor = linux_glibc_floor.version_key(spec["glibc_floor"])
            late = [item for item in image["versions"].get("GLIBC", []) if linux_glibc_floor.version_key(item) > floor]
            if late:
                raise ValueError(f"{name} needs glibc {late}, above the floor {spec['glibc_floor']}")
        else:
            lines = subprocess.run(["otool", "-L", str(path)], capture_output=True, text=True, check=True).stdout.splitlines()[1:]
            needed[name] = sorted({line.split(" (")[0].strip() for line in lines})
        if platform == "macos-arm64":
            allowed = {f"@loader_path/{item}" for item in own} | set(spec["system_libraries"])
        else:
            allowed = {item.lower() for item in own} | set(spec["system_libraries"])
        extra = [item for item in needed[name] if (item if platform == "macos-arm64" else item.lower()) not in allowed]
        if extra:
            raise ValueError(f"{name} needs libraries outside the package: {extra}")
    mark = lock["reported_license"].encode()
    for name in spec["ffmpeg_libraries"]:
        if mark not in (folder / name).read_bytes():
            raise ValueError(f"{name} does not report {lock['reported_license']!r}")
    return needed


def authors(source: Path, lock: dict) -> str:
    lines = ["Authors of the parts of FFmpeg that this package enables, from the copyright lines of the source files.",
             "The libraries also contain FFmpeg's shared code; its authors are named in the source archive in sources/.", ""]
    for name in lock["author_files"]:
        text = (source / name).read_text(encoding="utf-8")
        found = re.findall(r"^\s*\*\s*(Copyright .*?)\s*$", text[:3000], re.M)
        if not found:
            raise ValueError(f"{name} names no author")
        lines += [name, *(f"    {item}" for item in found)]
    return "\n".join(lines) + "\n"


def compiler_identity(build: Path) -> str:
    return re.search(r'^#define CC_IDENT "(.*)"$', (build / "config.h").read_text(encoding="utf-8"), re.M)[1]


def build_info(lock: dict, platform: str, compiler: str) -> str:
    source = lock["source"]
    return "\n".join([
        f"{CREDIT} ({source['url']}).",
        f"Licence text: {LICENSES}/COPYING.LGPLv2.1 in this package, or {LICENSE_URL}",
        "",
        f"Version:     FFmpeg {source['version']}, unmodified",
        f"Source:      {SOURCES}/{source['url'].rsplit('/', 1)[1]} in this package",
        f"SHA-256:     {source['sha256']}",
        f"System:      {platform}",
        f"Compiler:    {compiler}",
        "",
        "The commands that build the libraries, run in a POSIX shell in an empty folder that holds the archive,",
        "with make and a C compiler (Windows: clang-cl, lld-link and the LLVM tools):",
        *(f"    {command}" for command in build_commands(lock, platform)),
        "",
        f"The libraries are then under installed/eawr-movie/{'bin' if platform == 'windows-x64' else 'lib'}; each replaces the "
        "file of the same name in the game.",
        "",
        "This software is based in part on the work of the Independent JPEG Group.",
        "",
        "The libraries are separate files. You may replace them with your own build of the same major versions;",
        "the game checks no checksum of them.", ""])


def build_once(lock: dict, platform: str, archive: Path, work: Path, output: Path, jobs: int, env: dict) -> None:
    spec = lock["platforms"][platform]
    work.mkdir(parents=True)
    with tarfile.open(archive) as stream:
        # The archive is pinned by its hash; the macOS system Python has no extraction filter.
        stream.extractall(work, **({"filter": "data"} if hasattr(tarfile, "data_filter") else {}))
    source = work / f"ffmpeg-{lock['source']['version']}"
    build, installed, log = work / "build", work / "installed", work / "build.log"
    build.mkdir()
    options = lock["configure"] + spec["configure"]
    run([f"../{source.name}/configure", *options], build, log, env)
    check_configuration(lock, build)
    run(["make", f"-j{jobs}"], build, log, env)
    run(["make", "install", f"DESTDIR={installed}"], build, log, env)
    installed = installed / "eawr-movie"

    libraries = output / LIBRARIES
    libraries.mkdir(parents=True)
    folder = installed / ("bin" if platform == "windows-x64" else "lib")
    for name in spec["ffmpeg_libraries"]:
        shutil.copyfile(folder / name, libraries / name)  # follows the version link: the package holds no links
    movie = work / "movie"
    shutil.copytree(MOVIE_SOURCES, movie)
    run(movie_command(platform, installed, movie / spec["library"]), movie, log, env)
    shutil.copyfile(movie / spec["library"], libraries / spec["library"])
    needed = check_libraries(lock, platform, libraries)

    licenses = output / LICENSES
    licenses.mkdir(parents=True)
    for name in ("COPYING.LGPLv2.1", "LICENSE.md"):
        shutil.copyfile(source / name, licenses / name)
    compiler = compiler_identity(build)
    (licenses / "AUTHORS.txt").write_bytes(authors(source, lock).encode())
    (licenses / "BUILD.txt").write_bytes(build_info(lock, platform, compiler).encode())
    # From a checkout with CRLF endings too, the same bytes.
    (licenses / "SOURCE-OFFER.md").write_bytes(SOURCE_OFFER.read_text(encoding="utf-8").encode())
    (output / SOURCES).mkdir()
    shutil.copyfile(archive, output / SOURCES / archive.name)
    manifest = {
        "schema": MANIFEST_SCHEMA, "platform": platform, "ffmpeg": lock["source"]["version"], "license": lock["license"],
        "compiler": compiler, "needed": needed,
        "files": [{"path": path, "sha256": digest(output / path), "size": (output / path).stat().st_size} for path in members(output)],
    }
    (output / MANIFEST).write_bytes((json.dumps(manifest, indent=2) + "\n").encode())


def members(folder: Path) -> list[str]:
    found = []
    for path in sorted(folder.rglob("*")):
        if path.is_symlink():
            raise ValueError(f"linked package member: {path.name}")
        if path.is_file() and path.relative_to(folder).as_posix() != MANIFEST:
            found.append(path.relative_to(folder).as_posix())
    return found


def differences(first: Path, second: Path) -> list[str]:
    one, two = members(first), members(second)
    return sorted(set(one) ^ set(two)) + [name for name in one if name in two and digest(first / name) != digest(second / name)]


def build(platform: str, output: Path, jobs: int, cache: Path = CACHE, windows_sdk: Path | None = None, repeat: bool = True,
          work_root: Path | None = None) -> list[str]:
    """Write the package folder. With `repeat`, build twice in different folders and return the files that differ."""
    lock = load_lock()
    if output.exists():
        raise ValueError(f"{output} already exists")
    env = build_environment(platform, lock, windows_sdk)
    archive = fetch(lock, cache)
    work_root = work_root or ROOT / "out/ffmpeg"
    work_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f"{platform}-", dir=work_root) as temporary:
        first, second = Path(temporary) / "one", Path(temporary) / "another-folder"
        build_once(lock, platform, archive, first, first / "package", jobs, env)
        different = []
        if repeat:
            build_once(lock, platform, archive, second, second / "package", jobs, env)
            different = differences(first / "package", second / "package")
        output.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(first / "package", output)
    verify(output, platform)
    return different


def verify(folder: Path, platform: str | None = None) -> dict:
    """Check a package folder against its manifest and the lock. Returns the manifest."""
    lock = load_lock()
    if folder.is_symlink() or not folder.is_dir():
        raise ValueError("movie decoder package missing or linked")
    manifest = json.loads((folder / MANIFEST).read_text(encoding="utf-8"))
    if manifest["schema"] != MANIFEST_SCHEMA or manifest["platform"] not in lock["platforms"]:
        raise ValueError("unsupported movie decoder package")
    if platform is not None and manifest["platform"] != platform:
        raise ValueError(f"the movie decoder package is for {manifest['platform']}, not {platform}")
    if manifest["ffmpeg"] != lock["source"]["version"]:
        raise ValueError("the movie decoder package was built from another FFmpeg version than the lock names")
    spec = lock["platforms"][manifest["platform"]]
    archive = f"{SOURCES}/{lock['source']['url'].rsplit('/', 1)[1]}"
    expected = {f"{LIBRARIES}/{name}" for name in (spec["library"], *spec["ffmpeg_libraries"])} | {archive}
    expected |= {f"{LICENSES}/{name}" for name in ("AUTHORS.txt", "BUILD.txt", "COPYING.LGPLv2.1", "LICENSE.md", "SOURCE-OFFER.md")}
    listed = {logical_path(item["path"]): item for item in manifest["files"]}
    if set(listed) != expected or set(members(folder)) != expected:
        raise ValueError(f"movie decoder package members differ: {sorted((set(listed) | set(members(folder))) ^ expected)}")
    for name, item in listed.items():
        if (folder / name).stat().st_size != item["size"] or digest(folder / name) != item["sha256"]:
            raise ValueError(f"movie decoder package integrity failure: {name}")
    if listed[archive]["sha256"] != lock["source"]["sha256"]:
        raise ValueError("the packaged source archive is not the pinned one")
    mark = lock["reported_license"].encode()
    for name in spec["ffmpeg_libraries"]:
        if mark not in (folder / LIBRARIES / name).read_bytes():
            raise ValueError(f"{name} does not report {lock['reported_license']!r}")
    return manifest


def stage(source: Path, platform: str, libraries: Path, package: Path, replace: bool = False) -> list[Path]:
    """Copy a verified package: the libraries beside the viewer's own, licences and source archive under `package`."""
    manifest = verify(source, platform)
    written = []
    for item in manifest["files"]:
        name = item["path"]
        target = libraries / Path(name).name if name.startswith(f"{LIBRARIES}/") else package / name
        if target.exists() and not replace:
            raise ValueError(f"{target.name} already exists in the package")
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source / name, target)
        written.append(target)
    return written


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--build", type=Path, metavar="FOLDER", help="build the package into this new folder")
    action.add_argument("--verify", type=Path, metavar="FOLDER")
    parser.add_argument("--platform", choices=sorted(load_lock()["platforms"]))
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--cache", type=Path, default=CACHE, help="folder of the downloaded source archive")
    parser.add_argument("--work", type=Path, help="folder for the temporary build trees")
    parser.add_argument("--windows-sdk", type=Path, help="windows-x64: xwin folder with crt/ and sdk/")
    parser.add_argument("--once", action="store_true", help="skip the second build that checks for equal bytes")
    args = parser.parse_args()
    if args.verify:
        manifest = verify(args.verify, args.platform)
        print(f"movie decoder package for {manifest['platform']} verified: {len(manifest['files'])} files")
        return 0
    platform = args.platform or host_platform()
    different = build(platform, args.build.resolve(), args.jobs, args.cache.resolve(), args.windows_sdk and args.windows_sdk.resolve(), not args.once,
                      args.work and args.work.resolve())
    if args.once:
        print("built once; equal bytes not checked")
    elif different:
        print("two builds differ in: " + ", ".join(different), file=sys.stderr)
        return 1
    else:
        print("two builds gave the same bytes")
    for item in json.loads((args.build / MANIFEST).read_text(encoding="utf-8"))["files"]:
        print(f"{item['sha256']}  {item['size']:>9}  {item['path']}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError, ValueError) as error:
        print(f"ffmpeg package: {error}", file=sys.stderr)
        raise SystemExit(2)
