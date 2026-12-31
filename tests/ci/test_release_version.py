"""The one release version: config/release-version.json, its CMake reader and the derived version strings."""
import importlib.util
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/release"))
import release_version as rv  # noqa: E402
import update_manifest  # noqa: E402

CMAKE = os.environ.get("EAWR_CMAKE_COMMAND") or shutil.which("cmake")
# A hotfix is <major>.<minor>.<patch>.<n>, n from 1 to 999, with no prerelease form.
BAD_HOTFIXES = ("0.3.14.0", "0.3.14.01", "0.3.14.1000", "0.3.14.1.2", "0.3.14.", "0.3.14.1-rc1", "0.3.14.1-preview.1")


def configure_version(tree: pathlib.Path) -> str:
    """Configure a stand-in project that takes its VERSION from the tree's release version include."""
    (tree / "CMakeLists.txt").write_text(
        'cmake_minimum_required(VERSION 3.25)\n'
        'include("${CMAKE_CURRENT_LIST_DIR}/cmake/EawrReleaseVersion.cmake")\n'
        'project(Stand VERSION ${EAWR_RELEASE_VERSION} LANGUAGES NONE)\n'
        'message(STATUS "PROJECT_VERSION=${PROJECT_VERSION}")\n', encoding="utf-8")
    result = subprocess.run([CMAKE, "-S", str(tree), "-B", str(tree / "b")], capture_output=True, text=True, check=False)
    if result.returncode:
        raise ValueError(result.stdout + result.stderr)
    return re.search(r"PROJECT_VERSION=(\S+)", result.stdout).group(1)


class ReleaseVersionTests(unittest.TestCase):
    def stand_in(self, text: str) -> pathlib.Path:
        tree = pathlib.Path(tempfile.mkdtemp(prefix="eawr-version-"))
        self.addCleanup(shutil.rmtree, tree, True)
        (tree / "cmake").mkdir()
        (tree / "config").mkdir()
        shutil.copyfile(ROOT / "cmake/EawrReleaseVersion.cmake", tree / "cmake/EawrReleaseVersion.cmake")
        (tree / "config/release-version.json").write_text(text, encoding="utf-8")
        return tree

    def test_committed_file_is_valid(self):
        self.assertRegex(rv.read(), r"^\d+\.\d+\.\d+(\.[1-9]\d{0,2})?$")

    def test_cmake_project_version_follows_the_file(self):
        self.assertTrue(CMAKE, "cmake is needed to prove the CMake reader")
        self.assertEqual(configure_version(self.stand_in('{"version": "4.5.6"}')), "4.5.6")
        self.assertEqual(configure_version(self.stand_in('{\r\n  "version": "0.3.3"\r\n}\r\n')), "0.3.3")
        for hotfix in ("0.3.14.1", "0.3.14.999"):
            self.assertEqual(configure_version(self.stand_in(json.dumps({"version": hotfix}))), hotfix)

    def test_cmake_refuses_a_bad_file(self):
        self.assertTrue(CMAKE)
        for text in ('{"version": "0.3"}', '{"version": "0.3.3c"}', '{"release": "0.3.3"}', '{"version": 3}', 'not json',
                     '{"version": "0x3x14"}', *(json.dumps({"version": bad}) for bad in BAD_HOTFIXES)):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "release-version.json|JSON"):
                configure_version(self.stand_in(text))

    def test_byte_order_mark_is_accepted_by_both_readers(self):
        self.assertTrue(CMAKE)
        text = chr(0xFEFF) + '{"version": "1.2.3"}'
        self.assertEqual(configure_version(self.stand_in(text)), "1.2.3")
        with tempfile.TemporaryDirectory() as temporary:
            path = pathlib.Path(temporary) / "release-version.json"
            path.write_bytes(text.encode("utf-8"))
            self.assertEqual(rv.read(path), "1.2.3")

    def test_missing_file_is_refused(self):
        self.assertTrue(CMAKE)
        tree = self.stand_in('{"version": "1.2.3"}')
        (tree / "config/release-version.json").unlink()
        with self.assertRaisesRegex(ValueError, "release-version.json"):
            configure_version(tree)
        with self.assertRaises(OSError):
            rv.read(tree / "config/release-version.json")

    def test_launcher_resources_follow_the_release_version(self):
        self.assertTrue(CMAKE)
        launcher = ROOT / "apps/launcher"
        cmake_text = (launcher / "CMakeLists.txt").read_text(encoding="utf-8")
        # The launcher's own version lines, run as they are written.
        block = re.search(r'set\(EAWR_VERSION_HOTFIX .*?set\(EAWR_VERSION_DOTTED [^\n]*\)', cmake_text, re.S)
        self.assertIsNotNone(block, "the launcher's version fields moved")
        for name in ("eawr_launcher.rc", "mods_start.rc", "eawr_launcher.manifest"):
            self.assertFalse((launcher / "src" / name).exists(), f"{name} must be generated, not committed")
            self.assertIn(f"configure_file(src/{name}.in", cmake_text)
        for version, fields in (("4.5.6", "4.5.6.0"), ("4.5.6.7", "4.5.6.7")):
            with self.subTest(version=version):
                self.check_launcher_resources(launcher, block.group(0), version, fields)

    def check_launcher_resources(self, launcher, version_lines, version, fields):
        tree = self.stand_in(json.dumps({"version": version}))
        for name in ("eawr_launcher.rc.in", "mods_start.rc.in", "eawr_launcher.manifest.in"):
            shutil.copyfile(launcher / "src" / name, tree / name)
        lines = ['cmake_minimum_required(VERSION 3.25)',
                 'include("${CMAKE_CURRENT_LIST_DIR}/cmake/EawrReleaseVersion.cmake")',
                 'project(Stand VERSION ${EAWR_RELEASE_VERSION} LANGUAGES NONE)', version_lines,
                 'set(EAWR_LAUNCHER_VERSION "${PROJECT_VERSION}-preview.2.kit.6")',
                 'foreach(name eawr_launcher.rc mods_start.rc eawr_launcher.manifest)',
                 '    configure_file(${name}.in ${CMAKE_CURRENT_BINARY_DIR}/out/${name} @ONLY)',
                 'endforeach()']
        (tree / "CMakeLists.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
        result = subprocess.run([CMAKE, "-S", str(tree), "-B", str(tree / "b")], capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for name in ("eawr_launcher.rc", "mods_start.rc"):
            text = (tree / "b/out" / name).read_text(encoding="utf-8")
            self.assertIn("FILEVERSION " + fields.replace(".", ","), text)
            self.assertIn("PRODUCTVERSION " + fields.replace(".", ","), text)
            self.assertIn(f'VALUE "FileVersion", "{version}-preview.2.kit.6"', text)
            self.assertIn(f'VALUE "ProductVersion", "{version}-preview.2.kit.6"', text)
            self.assertNotIn("@", text)
        manifest = (tree / "b/out/eawr_launcher.manifest").read_text(encoding="utf-8")
        self.assertIn(f'version="{fields}"', manifest)
        self.assertNotIn("@", manifest)

    def test_both_projects_read_the_file_before_project(self):
        for path in ("CMakeLists.txt", "apps/viewer/CMakeLists.txt"):
            with self.subTest(path=path):
                text = (ROOT / path).read_text(encoding="utf-8")
                include = text.index("EawrReleaseVersion.cmake")
                project = re.search(r"^project\(", text, re.M).start()
                self.assertLess(include, project)
                self.assertIn("VERSION ${EAWR_RELEASE_VERSION}", text[project:project + 200])
                self.assertIsNone(re.search(r"project\([^)]*VERSION\s+\d", text, re.S))

    def test_python_reader_rejects_other_shapes(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = pathlib.Path(temporary) / "release-version.json"
            for text in ('{"version": "0.3"}', '{"version": "0.3.3", "extra": 1}', '[]', '{"version": 3}'):
                with self.subTest(text=text):
                    path.write_text(text, encoding="utf-8")
                    with self.assertRaises(ValueError):
                        rv.read(path)
            for bad in BAD_HOTFIXES:
                with self.subTest(version=bad):
                    path.write_text(json.dumps({"version": bad}), encoding="utf-8")
                    with self.assertRaises(ValueError):
                        rv.read(path)
            for good in ("1.2.3", "0.3.14.1", "0.3.14.999"):
                path.write_text(json.dumps({"version": good}), encoding="utf-8")
                self.assertEqual(rv.read(path), good)

    def test_kit_label_is_version_plus_suffix(self):
        self.assertEqual(rv.kit_label("-preview.2.kit.6", "0.3.3"), "0.3.3-preview.2.kit.6")
        self.assertEqual(rv.kit_label("-preview.0.kit.999", "0.3.14.1"), "0.3.14.1-preview.0.kit.999")
        for bad in ("a b", "x" * 25, "../x", "é", "1", ".1", "", "c", "-kit.6", "-kit6", "-preview.2", "-rc1", "-preview.2.kit.0",
                    "-preview.02.kit.6", "-preview.2.kit.06", "-preview.2.kit.6c", "-preview.2.kit.1000"):
            with self.subTest(suffix=bad), self.assertRaises(ValueError):
                rv.kit_label(bad, "0.3.3")

    def test_the_python_rule_reports_what_the_game_reports(self):
        """Every game_release() expectation of tests/core/main.cpp, run through reported_release()."""
        source = (ROOT / "tests/core/main.cpp").read_text(encoding="utf-8")
        cases = re.findall(r'game_release\("([^"]*)"(?: \+ sha)?(?: \+ "[^"]*")?, "([^"]+)"\) == "([^"]*)"', source)
        self.assertEqual(len(cases), source.count("core::game_release(") - 1)  # all but the empty project version
        for identity, version, reported in cases:
            with self.subTest(identity=identity):
                self.assertEqual(rv.reported_release(identity.split("+")[0], version), reported)
        self.assertTrue(rv.reports_kit_labels((ROOT / rv.BUILD_LABEL).read_text(encoding="utf-8")))

    def test_an_identity_must_show_its_label(self):
        commit = "+" + "a" * 40 + "+gcsync2"
        self.assertIsNone(rv.identity_problem("0123456789abcdef0.3.16-preview.2" + commit, "0.3.16-preview.2"))
        self.assertIsNone(rv.identity_problem("0.3.16" + commit, "0.3.16"))
        self.assertEqual(rv.identity_problem("0.3.16" + commit, "0.3.16-preview.2"), "calls itself 0.3.16, not 0.3.16-preview.2")
        self.assertEqual(rv.identity_problem("0.3.16-kit.6" + commit, "0.3.16-kit.6"), "is labelled 0.3.16-kit.6, which the launcher shows as 0.3.16")

    def test_the_order_is_the_launchers(self):
        """Checked against update_version.gd of the launcher 0.3.4: previews, their kits, the release, the next version."""
        order = ["0.3.15.1", "0.3.16-kit.6", "0.3.16-preview.0.kit.1", "0.3.16-preview.1", "0.3.16-preview.1.kit.9", "0.3.16-preview.2",
                 "0.3.16-preview.2.kit.6", "0.3.16-preview.2.kit.10", "0.3.16-preview.3", "0.3.16-preview.10", "0.3.16", "0.3.16.1",
                 "0.3.17-preview.0.kit.1", "0.3.17-preview.1"]
        self.assertEqual(sorted(reversed(order), key=rv.order_key), order)
        self.assertEqual(len({rv.order_key(version) for version in order}), len(order))

    def test_label_must_start_with_the_version_without_extending_it(self):
        self.assertEqual(rv.check_label("0.3.3c", "0.3.3"), "c")
        self.assertEqual(rv.check_label("0.3.3", "0.3.3"), "")
        for bad in ("0.3.2c", "10.3.3c", "0.3.33", "0.3.3.1", "0.3.3.1c", "0.3.3 c", "", "0.3.3" + "c" * 30):
            with self.subTest(label=bad), self.assertRaises(ValueError):
                rv.check_label(bad, "0.3.3")

    def test_hotfix_label_does_not_extend_the_hotfix_number(self):
        for suffix in ("", "c", "c-clang", "-M1209", "-v2.1"):
            with self.subTest(suffix=suffix):
                self.assertEqual(rv.check_label("0.3.14.1" + suffix, "0.3.14.1"), suffix)
        for bad in ("0.3.14", "0.3.14c", "0.3.14.2", "0.3.14.12", "0.3.14.1.2"):
            with self.subTest(label=bad), self.assertRaises(ValueError):
                rv.check_label(bad, "0.3.14.1")

    def test_hotfix_tag_has_no_prerelease_form(self):
        rv.check_tag("v0.3.14.1", "0.3.14.1")
        self.assertEqual(rv.tag_label("v0.3.14.1", "0.3.14.1"), "0.3.14.1")
        for bad in ("0.3.14.1", "v0.3.14", "v0.3.14.2", "v0.3.14.12", "v0.3.14.1-rc1", "v0.3.14.1-preview.1",
                    "v0.3.14.1.1", "v0.3.14.1c"):
            with self.subTest(tag=bad), self.assertRaises(ValueError):
                rv.check_tag(bad, "0.3.14.1")
        # The hotfix tag is refused until the release version names it.
        with self.assertRaises(ValueError):
            rv.check_tag("v0.3.14.1", "0.3.14")
        # The kit commit and the updater read the same version.
        commit = "4c7035bb" + "0" * 32
        for label in ("0.3.14.1", "0.3.14.1c-clang"):
            update_manifest.split_version(rv.kit_version(label, commit, "0.3.14.1"))
        self.assertEqual(update_manifest.split_version("v0.3.14.1"), ("v0.3.14.1", "0.3.14.1", False))

    def test_kit_version_is_a_valid_manifest_version(self):
        commit = "4c7035bb" + "0" * 32
        for label in ("0.3.3", "0.3.3c-clang", "0.3.3a"):
            version = rv.kit_version(label, commit, "0.3.3")
            with self.subTest(version=version):
                self.assertEqual(version, f"{label}-4c7035bb")
                update_manifest.split_version(version)
        with self.assertRaises(ValueError):
            rv.kit_version("0.3.3c", "4c7035bb", "0.3.3")

    def test_tag_must_equal_v_plus_version(self):
        rv.check_tag("v0.3.3", "0.3.3")
        for bad in ("0.3.3", "v0.3.2", "V0.3.3", "v0.3.3-rc", "v0.3.3-rc0", "v0.3.3-rc01", "v0.3.3-rc1000", "v0.3.3-beta1",
                    "v0.3.3rc1", "v0.3.3-rc1-x", "v0.3.30-rc1", "v0.3.3-rc1\n", "v0.3.2-rc1"):
            with self.subTest(tag=bad), self.assertRaises(ValueError):
                rv.check_tag(bad, "0.3.3")

    def test_a_release_candidate_tag_is_the_version_plus_rc_n(self):
        for tag in ("v0.3.3-rc1", "v0.3.3-rc12", "v0.3.3-rc999"):
            with self.subTest(tag=tag):
                rv.check_tag(tag, "0.3.3")
                self.assertEqual(rv.tag_label(tag, "0.3.3"), tag[1:])
                self.assertEqual(rv.check_label(tag[1:], "0.3.3"), tag[len("v0.3.3"):])
                update_manifest.split_version(tag)
        self.assertEqual(rv.tag_label("v0.3.3", "0.3.3"), "0.3.3")
        self.assertEqual(update_manifest.split_version("v0.3.3-rc1"), ("v0.3.3-rc1", "0.3.3-rc1", True))

    def test_numbered_preview_tags(self):
        for number in ("1", "12", "999"):
            tag = "v0.3.13-preview." + number
            with self.subTest(tag=tag):
                rv.check_tag(tag, "0.3.13")
                self.assertEqual(rv.tag_label(tag, "0.3.13"), tag[1:])
        for suffix in ("-preview", "-preview.", "-preview.0", "-preview.01", "-preview.1000",
                       "-preview1", "-preview.-1", "-preview.1-x", "-Preview.1"):
            with self.subTest(suffix=suffix), self.assertRaises(ValueError):
                rv.check_tag("v0.3.13" + suffix, "0.3.13")
        with self.assertRaises(ValueError):
            rv.check_tag("v0.3.12-preview.1", "0.3.13")

    def test_command_line(self):
        run = lambda *args: subprocess.run([sys.executable, str(ROOT / "tools/release/release_version.py"), *args],
                                           capture_output=True, text=True, check=False)
        self.assertEqual(run().stdout.strip(), rv.read())
        self.assertEqual(run("check-tag", "v" + rv.read()).returncode, 0)
        self.assertEqual(run("check-tag", "v0.0.1").returncode, 1)
        self.assertEqual(run("check-tag", "v" + rv.read() + "-rc1").returncode, 1 if rv.is_hotfix(rv.read()) else 0)
        self.assertEqual(run("check-tag", "v" + rv.read() + "-rc0").returncode, 1)
        self.assertEqual(run("label", "-preview.2.kit.6").stdout.strip(), rv.read() + "-preview.2.kit.6")
        self.assertEqual(run("label", "c").returncode, 1)
        self.assertEqual(run("bogus").returncode, 2)

    def test_release_docs_point_at_the_file(self):
        text = (ROOT / "docs/releasing.md").read_text(encoding="utf-8")
        self.assertIn("config/release-version.json", text)
        self.assertNotIn("the next candidate is v0.3.2", text)
        self.assertIn("cherry-picks only", text)


if __name__ == "__main__":
    unittest.main()
