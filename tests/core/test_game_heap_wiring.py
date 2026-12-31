"""The game heap's build rules and its border with the engine (source contracts, docs/performance/game-heap.md).

A block must go back to the allocator it came from. The compiler cannot check that, so these tests hold the rules that
make it true: mimalloc is linked on Windows only, public previews start with the system heap, nobody but the game heap
calls mimalloc, and C memory is freed only where the C runtime gave it.
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CODE = [path for folder in ("src", "include", "apps/viewer/src", "apps/sim_headless")
        for path in sorted((ROOT / folder).rglob("*")) if path.suffix in (".cpp", ".hpp", ".h")]
TEXT = {path.relative_to(ROOT).as_posix(): path.read_text(encoding="utf-8", errors="ignore") for path in CODE}
HEAP = "src/platform/game_heap/game_heap.cpp"
OPERATORS = {"src/presentation/godot/ui/production_view.cpp", "apps/sim_headless/game_heap_operators.cpp"}


def read(name: str) -> str:
    return (ROOT / name).read_text(encoding="utf-8")


class BuildRules(unittest.TestCase):
    def test_mimalloc_is_linked_on_windows_only(self):
        text = read("src/platform/game_heap/CMakeLists.txt")
        guarded = text[text.index("if(WIN32)"):]
        for needle in ("third_party/mimalloc", "eawr_mimalloc", "EAWR_GAME_HEAP_MIMALLOC=1"):
            self.assertIn(needle, guarded)
            self.assertNotIn(needle, text[:text.index("if(WIN32)")])
        for name in ("CMakeLists.txt", "apps/viewer/CMakeLists.txt", "apps/sim_headless/CMakeLists.txt"):
            self.assertNotIn("mimalloc", read(name), name)

    def test_a_public_preview_or_release_starts_with_the_system_heap(self):
        text = read("src/platform/game_heap/CMakeLists.txt")
        rule = re.search(r'"\$\{EAWR_KIT_LABEL\}" STREQUAL "" OR "\$\{EAWR_KIT_LABEL\}" MATCHES "([^"]+)"\)\s*'
                         r'set\(EAWR_GAME_HEAP_DEFAULT mimalloc\)\s*else\(\)\s*set\(EAWR_GAME_HEAP_DEFAULT system\)', text)
        self.assertIsNotNone(rule)
        kit = re.compile(rule.group(1).replace("\\\\", "\\"))
        for label in ("0.3.16-preview.2.kit.6", "0.3.17-preview.0.kit.12", "0.3.16-kit.1"):
            self.assertTrue(kit.search(label), label)
        for label in ("0.3.16-preview.1", "0.3.16", "0.3.16.1", "0.3.16-kit.1-preview.2"):
            self.assertFalse(kit.search(label), label)

    def test_crash_writer_follows_the_same_kit_policy(self):
        text = read("cmake/EawrCrashWriter.cmake")
        self.assertIn('include("${CMAKE_CURRENT_LIST_DIR}/EawrCrashWriter.cmake")', read("cmake/EawrSymbols.cmake"))
        self.assertIn('set(EAWR_CRASH_WRITER_DEFAULT "" CACHE STRING', text)
        self.assertIn('if(EAWR_CRASH_WRITER_DEFAULT STREQUAL "")', text)
        for target in ("eawr_viewer", "eawr_launcher_core", "eawr_launcher_helper_role", "launcher_tests", "eawr_crash_handler_probe"):
            self.assertIn(target, text)
        self.assertIn('EAWR_CRASH_WRITER_DEFAULT_PROCESS=$<STREQUAL:${EAWR_CRASH_WRITER_DEFAULT},process>', text)
        rule = re.search(r'"\$\{EAWR_KIT_LABEL\}" STREQUAL "" OR "\$\{EAWR_KIT_LABEL\}" MATCHES "([^"]+)"\)\s*'
                         r'set\(EAWR_CRASH_WRITER_DEFAULT process\)\s*else\(\)\s*set\(EAWR_CRASH_WRITER_DEFAULT inside\)', text)
        self.assertIsNotNone(rule)
        kit = re.compile(rule.group(1).replace("\\\\", "\\"))
        for label in ("0.3.16-preview.2.kit.6", "0.3.17-preview.0.kit.12", "0.3.16-kit.1"):
            self.assertTrue(kit.search(label), label)
        for label in ("0.3.16-preview.1", "0.3.16", "0.3.16.1", "0.3.16-kit.1-preview.2"):
            self.assertFalse(kit.search(label), label)

    def test_the_licence_ships(self):
        notices = read("THIRD_PARTY_NOTICES.md")
        licence = read("third_party/mimalloc/LICENSE").strip()
        self.assertIn(licence, notices)
        self.assertIn("mimalloc 3.7.2", notices)


class Border(unittest.TestCase):
    def test_only_the_game_heap_calls_mimalloc(self):
        for name, text in TEXT.items():
            if name != HEAP:
                self.assertIsNone(re.search(r"\bmi_[a-z_]+\(|<mimalloc", text), name)

    def test_new_and_delete_are_replaced_in_these_files_only(self):
        found = {name for name, text in TEXT.items() if re.search(r"^\s*void\*? operator (?:new|delete)", text, re.M)}
        self.assertEqual(found, OPERATORS)
        for name in OPERATORS:
            text = TEXT[name]
            self.assertEqual(len(re.findall(r"^void operator delete(?:\[\])?\(void\* memory(?:, std::size_t)?\) noexcept "
                                            r"\{ eawr::platform::game_heap::give\(memory\); \}$", text, re.M)), 4, name)
            self.assertNotRegex(text, r"std::(?:malloc|free)\(")

    def test_c_memory_is_freed_only_where_the_c_runtime_gave_it(self):
        # Every std::free belongs to a _dupenv_s in the same file: neither side is the game heap.
        for name, text in TEXT.items():
            if name == HEAP:
                continue
            code = re.sub(r"//[^\n]*", "", text)
            frees = len(re.findall(r"\bstd::free\(|(?<![\w.:>])free\(", code))
            self.assertLessEqual(frees, len(re.findall(r"\b_w?dupenv_s\(", code)), name)
            self.assertNotRegex(code, r"\bstd::(?:malloc|realloc|calloc)\(", name)


if __name__ == "__main__":
    unittest.main()
