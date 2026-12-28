"""The movie decoder package (third_party/ffmpeg/README.md): its lock, its checks and its staging, on invented files."""
from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from ffmpeg_package import package  # noqa: E402

CONFIG = '#define FFMPEG_LICENSE "LGPL version 2.1 or later"\n#define CC_IDENT "cc 1"\n#define CONFIG_GPL 0\n#define CONFIG_NONFREE 0\n#define CONFIG_VERSION3 0\n'


def fixture(folder: Path, platform: str = "windows-x64", archive: bytes = b"invented source archive") -> tuple[Path, dict]:
    """A package folder of invented bytes and the lock that describes it."""
    lock = package.load_lock()
    name = lock["source"]["url"].rsplit("/", 1)[1]
    spec = lock["platforms"][platform]
    mark = lock["reported_license"].encode()
    files = {f"bin/{spec['library']}": b"own library", f"sources/{name}": archive,
             **{f"bin/{item}": b"library " + mark + item.encode() for item in spec["ffmpeg_libraries"]},
             **{f"licenses/ffmpeg/{item}": item.encode()
                for item in ("AUTHORS.txt", "BUILD.txt", "COPYING.LGPLv2.1", "LICENSE.md", "SOURCE-OFFER.md")}}
    for path, data in files.items():
        (folder / path).parent.mkdir(parents=True, exist_ok=True)
        (folder / path).write_bytes(data)
    lock["source"]["sha256"] = package.digest(folder / f"sources/{name}")
    write_manifest(folder, platform, lock)
    return folder, lock


def write_manifest(folder: Path, platform: str, lock: dict) -> None:
    (folder / "manifest.json").write_text(json.dumps({
        "schema": package.MANIFEST_SCHEMA, "platform": platform, "ffmpeg": lock["source"]["version"],
        "files": [{"path": path, "sha256": package.digest(folder / path), "size": (folder / path).stat().st_size}
                  for path in package.members(folder)]}), encoding="utf-8")


class LockTests(unittest.TestCase):
    def test_only_the_bink_parts_and_the_lgpl(self):
        lock = package.load_lock()
        self.assertEqual(lock["license"], "LGPL-2.1-or-later")
        self.assertFalse(lock["source"]["modified"])
        self.assertRegex(lock["source"]["sha256"], "^[0-9a-f]{64}$")
        self.assertTrue(lock["source"]["url"].startswith("https://ffmpeg.org/releases/"))
        self.assertEqual(lock["components"], ["BINKAUDIO_DCT_DECODER", "BINKAUDIO_RDFT_DECODER", "BINK_DECODER", "BINK_DEMUXER"])
        enabled = [option for option in lock["configure"] if option.startswith("--enable")]
        self.assertEqual(enabled, ["--enable-shared", "--enable-decoder=bink,binkaudio_dct,binkaudio_rdft", "--enable-demuxer=bink"])
        self.assertIn("--disable-everything", lock["configure"])
        self.assertIn("--disable-network", lock["configure"])
        for spec in lock["platforms"].values():
            self.assertTrue(all("-eawr" in name for name in spec["ffmpeg_libraries"]))

    def test_a_lock_with_gpl_parts_is_refused(self):
        with tempfile.TemporaryDirectory() as temporary:
            for option in ("--enable-gpl", "--enable-nonfree", "--enable-version3"):
                lock = json.loads(package.LOCK.read_text(encoding="utf-8"))
                lock["platforms"]["linux-x64"]["configure"].append(option)
                path = Path(temporary) / "lock.json"
                path.write_text(json.dumps(lock), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, option):
                    package.load_lock(path)

    def test_the_documents_name_the_pinned_version(self):
        lock = package.load_lock()
        for name in ("THIRD_PARTY_NOTICES.md", "third_party/ffmpeg/README.md", "third_party/ffmpeg/SOURCE-OFFER.md"):
            text = (ROOT / name).read_text(encoding="utf-8")
            self.assertIn(f"FFmpeg {lock['source']['version']}", text, name)
            self.assertIn(lock["source"]["sha256"], text, name)
        self.assertIn("This software uses libraries from the FFmpeg project under the LGPLv2.1",
                      (ROOT / "THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8"))

    def test_the_package_states_its_own_build_commands(self):
        lock = package.load_lock()
        for platform, spec in lock["platforms"].items():
            with self.subTest(platform=platform):
                text = package.build_info(lock, platform, "cc 1")
                self.assertNotIn("github.com", text)
                self.assertNotIn("package.py", text)
                self.assertIn("tar -xf ffmpeg-8.1.4.tar.xz", text)
                self.assertIn("make install DESTDIR=../installed", text)
                for option in lock["configure"] + spec["configure"]:
                    self.assertIn(option, text)
                self.assertEqual("<windows-sdk>/crt/include;" in text, platform == "windows-x64")
        self.assertNotIn("package.py", package.SOURCE_OFFER.read_text(encoding="utf-8"))

    def test_the_credit_names_the_licence_and_the_source_once(self):
        lock = package.load_lock()
        text = package.with_credit("notes", lock)
        for part in ("notes\n\n", package.CREDIT, package.LICENSE_URL, lock["source"]["url"]):
            self.assertIn(part, text)
        self.assertEqual(package.with_credit(text, lock), text)
        self.assertEqual(package.with_credit("", lock), package.credit(lock))
        template = (ROOT / "docs/releasing.md").read_text(encoding="utf-8")
        for part in ("This software uses libraries from the FFmpeg project under the LGPLv2.1", package.LICENSE_URL, lock["source"]["url"]):
            self.assertIn(part, template)

    def test_the_release_lists_name_the_libraries(self):
        sys.path.insert(0, str(ROOT / "tools/release"))
        import finish_kit
        import sign_release
        spec = package.load_lock()["platforms"]["windows-x64"]
        names = {f"project/bin/{name}" for name in (spec["library"], *spec["ffmpeg_libraries"])}
        self.assertEqual(finish_kit.MOVIE_DECODER, names)
        targets = sign_release.load_targets()
        self.assertEqual(targets.classify(f"project/bin/{spec['library']}", False), "sign")
        for name in spec["ffmpeg_libraries"]:
            self.assertEqual(targets.classify(f"project/bin/{name}", False), "never")


class BuildCheckTests(unittest.TestCase):
    def configured(self, folder: Path, config: str = CONFIG, components=None) -> Path:
        names = package.load_lock()["components"] if components is None else components
        (folder / "config.h").write_text(config, encoding="utf-8")
        (folder / "config_components.h").write_text(
            "".join(f"#define CONFIG_{name} 1\n" for name in names) + "#define CONFIG_H264_DECODER 0\n", encoding="utf-8")
        return folder

    def test_licence_and_parts(self):
        lock = package.load_lock()
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary)
            package.check_configuration(lock, self.configured(folder))
            for config, reason in ((CONFIG.replace("LGPL version 2.1", "GPL version 2"), "licence"), ("", "licence"),
                                   (CONFIG.replace("CONFIG_GPL 0", "CONFIG_GPL 1"), "GPL"),
                                   (CONFIG.replace("CONFIG_NONFREE 0", "CONFIG_NONFREE 1"), "NONFREE")):
                with self.assertRaisesRegex(ValueError, reason):
                    package.check_configuration(lock, self.configured(folder, config))
            for components in (lock["components"] + ["FILE_PROTOCOL"], lock["components"][1:]):
                with self.assertRaisesRegex(ValueError, "other parts"):
                    package.check_configuration(lock, self.configured(folder, components=components))

    def test_a_library_outside_the_package_is_refused(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder, lock = fixture(Path(temporary) / "p")
            with patch.object(package, "pe_imports", return_value=["kernel32.dll", "avutil-eawr-60.dll"]):
                package.check_libraries(lock, "windows-x64", folder / "bin")
            with patch.object(package, "pe_imports", return_value=["kernel32.dll", "zlib1.dll"]):
                with self.assertRaisesRegex(ValueError, "zlib1.dll"):
                    package.check_libraries(lock, "windows-x64", folder / "bin")

    def test_a_changed_download_is_refused(self):
        with tempfile.TemporaryDirectory() as temporary:
            lock = package.load_lock()
            cache = Path(temporary)
            (cache / lock["source"]["url"].rsplit("/", 1)[1]).write_bytes(b"something else")
            with self.assertRaisesRegex(ValueError, "pinned source archive"):
                package.fetch(lock, cache)

    def test_two_builds_are_compared_by_name_and_bytes(self):
        with tempfile.TemporaryDirectory() as temporary:
            one, _ = fixture(Path(temporary) / "one")
            two, _ = fixture(Path(temporary) / "two")
            self.assertEqual(package.differences(one, two), [])
            (two / "bin/eawr_movie.dll").write_bytes(b"other bytes")
            (two / "bin/extra.dll").write_bytes(b"")
            self.assertEqual(package.differences(one, two), ["bin/extra.dll", "bin/eawr_movie.dll"])

    def test_every_author_file_must_name_an_author(self):
        lock = package.load_lock()
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            for name in lock["author_files"]:
                (source / name).parent.mkdir(parents=True, exist_ok=True)
                (source / name).write_text("/*\n * Copyright (c) 2000 A. Person\n */\n", encoding="utf-8")
            self.assertEqual(package.authors(source, lock).count("2000 A. Person"), len(lock["author_files"]))
            (source / lock["author_files"][0]).write_text("int x;\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "no author"):
                package.authors(source, lock)


class PackageTests(unittest.TestCase):
    def test_verify_and_stage(self):
        for platform in package.load_lock()["platforms"]:
            with self.subTest(platform=platform), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                folder, lock = fixture(root / "package", platform)
                with patch.object(package, "load_lock", return_value=lock):
                    package.verify(folder, platform)
                    written = package.stage(folder, platform, root / "game/project/bin", root / "game")
                    self.assertEqual(len(written), 10)
                    spec = lock["platforms"][platform]
                    self.assertEqual({path.name for path in (root / "game/project/bin").iterdir()}, {spec["library"], *spec["ffmpeg_libraries"]})
                    self.assertTrue((root / "game/licenses/ffmpeg/COPYING.LGPLv2.1").is_file())
                    self.assertEqual(len(list((root / "game/sources").iterdir())), 1)
                    with self.assertRaisesRegex(ValueError, "already exists"):
                        package.stage(folder, platform, root / "game/project/bin", root / "game")
                    package.stage(folder, platform, root / "game/project/bin", root / "game", replace=True)
                    other = next(name for name in lock["platforms"] if name != platform)
                    with self.assertRaisesRegex(ValueError, f"not {other}"):
                        package.verify(folder, other)

    def test_changed_missing_and_extra_files_are_refused(self):
        def change(folder): (folder / "bin/eawr_movie.dll").write_bytes(b"own librarY")
        def remove(folder): (folder / "licenses/ffmpeg/AUTHORS.txt").unlink()
        def add(folder): (folder / "bin/other.dll").write_bytes(b"")
        for edit, reason in ((change, "integrity"), (remove, "members differ"), (add, "members differ")):
            with self.subTest(edit=edit.__name__), tempfile.TemporaryDirectory() as temporary:
                folder, lock = fixture(Path(temporary) / "package")
                edit(folder)
                with patch.object(package, "load_lock", return_value=lock), self.assertRaisesRegex(ValueError, reason):
                    package.verify(folder)

    def test_another_source_archive_or_licence_is_refused_even_with_a_matching_manifest(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder, lock = fixture(Path(temporary) / "package")
            archive = next((folder / "sources").iterdir())
            archive.write_bytes(b"another archive")
            write_manifest(folder, "windows-x64", lock)
            with patch.object(package, "load_lock", return_value=lock), self.assertRaisesRegex(ValueError, "not the pinned one"):
                package.verify(folder)
        with tempfile.TemporaryDirectory() as temporary:
            folder, lock = fixture(Path(temporary) / "package")
            (folder / "bin/avcodec-eawr-62.dll").write_bytes(b"GPL version 2 or later")
            write_manifest(folder, "windows-x64", lock)
            with patch.object(package, "load_lock", return_value=lock), self.assertRaisesRegex(ValueError, "does not report"):
                package.verify(folder)


if __name__ == "__main__":
    unittest.main()
