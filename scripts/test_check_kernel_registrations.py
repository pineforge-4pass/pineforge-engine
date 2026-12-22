#!/usr/bin/env python3
"""Tests for scripts/check_kernel_registrations.py over private temporary trees and this checkout."""
from __future__ import annotations

from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

import check_kernel_registrations

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / 'scripts/check_kernel_registrations.py'
OPTION = 'PINEFORGE_BUILD_SOURCE_LAYER'
PREFIX = 'kernel registrations: '
MAIN = f'''set(TEST_SOURCES
    test_listed
)
if(NOT {OPTION})
    list(REMOVE_ITEM TEST_SOURCES ${{_pf_source_bound_tests}})
endif()
foreach(test_name ${{TEST_SOURCES}})
    pineforge_add_unit_test(${{test_name}})
endforeach()
'''
PINE = '#include <pineforge/source/pine_strategy_host.hpp>\nint main() { return 0; }\n'
KERNEL = '#include <pineforge/native_host.hpp>\nint main() { return 0; }\n'


class KernelRegistrations(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.addCleanup(self.scratch.cleanup)
        self.root = Path(self.scratch.name)
        (self.root / 'tests/lanes.d').mkdir(parents=True)
        self.write('tests/CMakeLists.txt', MAIN)
        self.write('tests/test_listed.cpp', PINE)
        self.write('tests/test_kernel.cpp', KERNEL)
        self.write('tests/test_pine.cpp', PINE)
        self.write('tests/lanes.d/kernel.cmake', 'pineforge_add_unit_test(test_kernel)\n')

    def write(self, path, text):
        (self.root / path).write_text(text, encoding='utf-8')

    def run_check(self, root=None):
        ran = subprocess.run([sys.executable, str(SCRIPT), '--root', str(root or self.root)],
                             capture_output=True, text=True, check=False)
        self.assertEqual(ran.stderr, '')
        return ran.returncode, ran.stdout

    def lane(self, text):
        self.write('tests/lanes.d/lane.cmake', text)
        return self.run_check()

    def assert_red(self, answer, *words):
        code, said = answer
        self.assertEqual(code, 1, said)
        for word in (f'{PREFIX}FAIL ', 'test_pine', f'if({OPTION}) and endif()', *words):
            self.assertIn(word, said)

    def assert_green(self, answer):
        code, said = answer
        self.assertEqual(code, 0, said)
        self.assertNotIn('FAIL', said)

    def test_a_registration_without_the_block_is_red_with_file_line_and_cure(self):
        self.assert_red(
            self.lane('list(APPEND TEST_SOURCES test_pine)\npineforge_add_unit_test(test_pine)\n'),
            'tests/lanes.d/lane.cmake:2: test_pine',
            'tests/test_pine.cpp:1: #include <pineforge/source/pine_strategy_host.hpp>')

    def test_the_same_registration_inside_the_block_is_green(self):
        self.assert_green(self.lane(
            f'if({OPTION})\n    list(APPEND TEST_SOURCES test_pine)\n'
            '    pineforge_add_unit_test(test_pine)\nendif()\n'))

    def test_a_kernel_test_needs_no_block(self):
        code, said = self.run_check()
        self.assertEqual((code, said), (
            0, f'{PREFIX}1 registrations read, 0 left out of the kernel profile, 0 to repair\n'))

    def test_the_private_rows_and_the_opt_in_builds_of_the_main_file_are_left_out(self):
        body = '\n    pineforge_add_unit_test(test_pine)\n'
        for condition in ('NOT test_pine IN_LIST _pf_kernel_absent_rows AND EXISTS "x.csv"',
                          'PINEFORGE_LAB_ONLY_TESTS', 'PINEFORGE_VALUE_INVALID_FIXTURES'):
            with self.subTest(green=condition):
                self.write('tests/CMakeLists.txt', f'{MAIN}if({condition}){body}endif()\n')
                self.assert_green(self.run_check())
        for condition in ('test_pine IN_LIST _pf_kernel_absent_rows', 'EXISTS "x.csv"'):
            with self.subTest(red=condition):
                self.write('tests/CMakeLists.txt', f'{MAIN}if({condition}){body}endif()\n')
                self.assert_red(self.run_check())

    def test_an_include_behind_a_test_header_counts(self):
        self.write('tests/pine_fixture.hpp', '#pragma once\n#include <pineforge/compat/pine/quirks.hpp>\n')
        self.write('tests/test_pine.cpp', '#include "pine_fixture.hpp"\nint main() { return 0; }\n')
        self.assert_red(self.lane('pineforge_add_unit_test(test_pine)\n'), 'tests/pine_fixture.hpp:2: ')

    def test_an_include_that_a_macro_asks_for_is_not_judged_but_a_header_guard_is_no_macro(self):
        self.write('tests/test_pine.cpp', '#ifdef PF_WITH_PINE\n#if 1\n#endif\n'
                   '#include <pineforge/source/pine_strategy_host.hpp>\n#endif\nint main() { return 0; }\n')
        self.assert_green(self.lane('pineforge_add_unit_test(test_pine)\n'))
        self.write('tests/pine_fixture.hpp', '#ifndef PINE_FIXTURE_HPP\n#define PINE_FIXTURE_HPP\n'
                   '#include <pineforge/source/pine_strategy_host.hpp>\n#endif\n')
        self.write('tests/test_pine.cpp', '#include "pine_fixture.hpp"\nint main() { return 0; }\n')
        self.assert_red(self.lane('pineforge_add_unit_test(test_pine)\n'), 'tests/pine_fixture.hpp:3: ')

    def test_only_a_condition_that_needs_the_layer_protects(self):
        body = '\n    pineforge_add_unit_test(test_pine)\n'
        for condition in (f'{OPTION} AND UNIX', f'UNIX AND {OPTION}'):
            with self.subTest(green=condition):
                self.assert_green(self.lane(f'if({condition}){body}endif()\n'))
        for condition in ('UNIX', f'NOT {OPTION}', f'{OPTION} OR UNIX', 'NOT UNIX'):
            with self.subTest(red=condition):
                self.assert_red(self.lane(f'if({condition}){body}endif()\n'))

    def test_else_and_an_early_return_follow_their_condition(self):
        self.assert_green(self.lane(
            f'if(NOT {OPTION})\nelse()\n    pineforge_add_unit_test(test_pine)\nendif()\n'))
        self.assert_red(self.lane(
            f'if({OPTION})\nelse()\n    pineforge_add_unit_test(test_pine)\nendif()\n'))
        self.assert_green(self.lane(
            f'if(NOT {OPTION})\n    return()\nendif()\npineforge_add_unit_test(test_pine)\n'))
        self.assert_red(self.lane(
            f'if({OPTION})\nendif()\npineforge_add_unit_test(test_pine)\n'))

    def test_a_program_of_its_own_counts(self):
        self.assert_red(self.lane('add_executable(test_pine_twice\n    test_pine.cpp test_kernel.cpp)\n'),
                        'tests/lanes.d/lane.cmake:1: test_pine_twice')

    def test_the_main_file_counts_behind_its_filter_only(self):
        self.write('tests/CMakeLists.txt', 'pineforge_add_unit_test(test_pine)\n' + MAIN)
        self.assert_green(self.run_check())
        self.write('tests/CMakeLists.txt', MAIN + 'pineforge_add_unit_test(test_pine)\n')
        self.assert_red(self.run_check(), f'tests/CMakeLists.txt:{MAIN.count(chr(10)) + 1}: test_pine')

    def test_a_tree_without_a_registration_is_not_called_clean(self):
        (self.root / 'tests/lanes.d/kernel.cmake').unlink()
        code, said = self.run_check()
        self.assertEqual(code, 2, said)
        self.assertIn('NOT COMPARED no registration found', said)

    def test_this_checkout_is_clean_and_is_read(self):
        code, said = self.run_check(ROOT)
        self.assertEqual(code, 0, said)
        read, out = map(int, re.search(r'(\d+) registrations read, (\d+) left out', said).groups())
        self.assertGreater(read, 1000)
        self.assertGreater(out, 500)

    def test_each_name_that_links_alone_still_reaches_the_layer(self):
        for name in check_kernel_registrations.LINK_ALONE:
            with self.subTest(name=name):
                self.assertIsNotNone(check_kernel_registrations.pine_layer_include(ROOT / f'tests/{name}.cpp'))

    def test_a_block_taken_away_in_this_checkout_turns_it_red(self):
        lanes = [path for path in sorted((ROOT / 'tests/lanes.d').glob('*.cmake'))
                 if path.read_text(encoding='utf-8').startswith(f'if({OPTION})\n')]
        for lane in lanes:
            text = lane.read_text(encoding='utf-8')
            name = re.search(r'(?m)^ *pineforge_add_unit_test\((test_\w+)\)$', text)
            if (text.count('if(') == 2 and text.count('pineforge_add_unit_test(') == 1 and name
                    and check_kernel_registrations.pine_layer_include(ROOT / f'tests/{name.group(1)}.cpp')):
                break
        else:
            self.fail('no plain registration inside the block found')
        shutil.copytree(ROOT / 'tests', self.root / 'whole/tests', symlinks=True,
                        ignore=shutil.ignore_patterns('data', 'fixtures', '*.csv', '*.json', '*.tsv', '*.pine'))
        copy = self.root / 'whole/tests/lanes.d' / lane.name
        copy.write_text(text.replace(f'if({OPTION})\n', '', 1).replace('endif()\n', '', 1), encoding='utf-8')
        code, said = self.run_check(self.root / 'whole')
        self.assertEqual(code, 1, said)
        self.assertEqual(said.count('FAIL'), 1, said)
        self.assertIn(f'tests/lanes.d/{lane.name}:', said)
        self.assertIn(name.group(1), said)


if __name__ == '__main__':
    unittest.main()
