#!/usr/bin/env python3
"""Tests for scripts/check_test_registration.py over a small temporary tree."""
from __future__ import annotations

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parent / 'check_test_registration.py'

CMAKE = """set(TEST_SOURCES
    test_alpha
    test_old
)
list(REMOVE_ITEM TEST_SOURCES test_old)
foreach(test_name ${TEST_SOURCES})
    pineforge_add_unit_test(${test_name})
endforeach()
if(PINEFORGE_BUILD_CORPUS_STRATEGIES)
    add_test(NAME test_corpus COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_corpus.py)
endif()
"""

CORPUS_ENTRY = 'reason: needs a corpus strategy\ntests/test_corpus.py\n'
LIST = 'reason: retired\ntests/test_old.cpp\n' + CORPUS_ENTRY


class TestRegistrationTests(unittest.TestCase):
    def setUp(self) -> None:
        self.root = Path(tempfile.mkdtemp(prefix='pineforge-registration-'))
        self.addCleanup(shutil.rmtree, self.root, True)
        self.write('tests/CMakeLists.txt', CMAKE)
        self.write('tests/test_alpha.cpp', '#include "test_shared.cpp"\n')
        self.write('tests/test_shared.cpp', '')
        self.write('tests/test_old.cpp', '')
        self.write('tests/test_corpus.py', '')
        self.write('scripts/unregistered_tests.txt', LIST)

    def write(self, path: str, text: str) -> None:
        target = self.root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding='utf-8')

    def run_check(self) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [sys.executable, '-B', str(SCRIPT), '--root', str(self.root)],
            capture_output=True, text=True)

    def test_passes_with_every_source_run_or_listed(self) -> None:
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('sources=4 run=2 listed=2 missing=0', result.stdout)

    def test_fails_on_a_new_source_that_nothing_runs(self) -> None:
        self.write('tests/test_new.cpp', '')
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL tests/test_new.cpp', result.stdout)
        self.assertIn('missing=1', result.stdout)

    def test_a_corpus_only_row_does_not_count(self) -> None:
        self.write('scripts/unregistered_tests.txt', LIST.replace(CORPUS_ENTRY, ''))
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL tests/test_corpus.py', result.stdout)

    def test_a_loop_compiles_a_source_for_each_name(self) -> None:
        self.write('runner/CMakeLists.txt', 'foreach(name test_live_a test_live_b)\n'
                   '    add_executable(${name} ${PROJECT_SOURCE_DIR}/tests/${name}.cpp)\n'
                   '    add_test(NAME ${name} COMMAND ${name})\n'
                   'endforeach()\n')
        for name in ('test_live_a', 'test_live_b', 'test_live_c'):
            self.write(f'tests/{name}.cpp', '')
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL tests/test_live_c.cpp', result.stdout)
        self.assertIn('missing=1', result.stdout)

    def test_a_registration_that_cmake_never_reads_does_not_count(self) -> None:
        self.write('tests/test_new.cpp', '')
        for label, text in (
            ('comment', '# pineforge_add_unit_test(test_new)\n'),
            ('bracket comment', '#[[\npineforge_add_unit_test(test_new)\n]]\n'),
            ('disabled', 'if(FALSE)\n    pineforge_add_unit_test(test_new)\nendif()\n'),
        ):
            with self.subTest(kind=label):
                self.write('tests/lanes.d/lane.cmake', text)
                result = self.run_check()
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn('FAIL tests/test_new.cpp', result.stdout)
                self.assertIn('missing=1', result.stdout)

    def test_refuses_a_build_file_that_it_cannot_parse(self) -> None:
        self.write('tests/lanes.d/lane.cmake', 'pineforge_add_unit_test(test_alpha\n')
        result = self.run_check()
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn('NOT COMPARED: tests/lanes.d/lane.cmake: unclosed "("', result.stderr)

    def test_fails_when_a_listed_header_is_gone(self) -> None:
        self.write('scripts/unregistered_tests.txt',
                   LIST + 'reason: only private tests include it\ntests/shared.hpp\n')
        self.write('tests/shared.hpp', '')
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn('tests/shared.hpp', result.stdout)
        (self.root / 'tests/shared.hpp').unlink()
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL tests/shared.hpp', result.stdout)

    def test_a_program_without_a_row_is_named(self) -> None:
        self.write('runner/CMakeLists.txt', """
add_executable(test_lonely ${PROJECT_SOURCE_DIR}/tests/test_lonely.cpp)
add_executable(test_frame frame.cpp)
add_executable(test_corpus_tool tool.cpp)
if(PINEFORGE_BUILD_CORPUS_STRATEGIES)
    add_test(NAME test_corpus_tool COMMAND test_corpus_tool)
endif()
""")
        self.write('tests/test_lonely.cpp', '')
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL tests/test_lonely.cpp: no test row starts test_lonely', result.stdout)
        for name in ('test_corpus_tool', 'test_frame'):
            self.assertIn(f'FAIL runner/CMakeLists.txt: no test row starts the program {name}\n',
                          result.stdout)
        self.assertIn('missing=3', result.stdout)

    def test_every_way_to_start_a_program_counts(self) -> None:
        self.write('runner/CMakeLists.txt', """
add_executable(test_twin ${PROJECT_SOURCE_DIR}/tests/test_twin.cpp)
target_sources(test_twin PRIVATE ${PROJECT_SOURCE_DIR}/tests/test_twin_c.c)
pineforge_add_twin_test(test_twin test_twin)
add_executable(probe ${PROJECT_SOURCE_DIR}/tests/test_probe.cpp)
add_test(NAME handed COMMAND python3 handed.py --probe=$<TARGET_FILE:probe>)
foreach(kind plain probed)
    set(program test_quiet_${kind})
    add_executable(${program} ${PROJECT_SOURCE_DIR}/tests/test_quiet.cpp)
endforeach()
add_test(NAME test_quiet_plain COMMAND test_quiet_plain)
add_test(NAME test_quiet COMMAND test_quiet_probed)
foreach(kind IN LISTS kinds_of_another_file)
    add_executable(test_kind_${kind} ${PROJECT_SOURCE_DIR}/tests/test_kind.cpp)
    add_test(NAME test_kind_${kind} COMMAND test_kind_${kind})
endforeach()
""")
        for name in ('test_twin.cpp', 'test_twin_c.c', 'test_probe.cpp', 'test_quiet.cpp',
                     'test_kind.cpp'):
            self.write(f'tests/{name}', '')
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('missing=0', result.stdout)

    def test_refuses_an_entry_without_a_reason(self) -> None:
        self.write('scripts/unregistered_tests.txt', 'tests/test_old.cpp\n')
        result = self.run_check()
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn('has no reason above it', result.stderr)


if __name__ == '__main__':
    unittest.main()
